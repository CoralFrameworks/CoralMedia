/*
 * Copyright (C) 2026 The Coral Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <coral/executor/MediaSubprocess.h>

#include <coral/core/task/ConditionVariable.h>
#include <coral/core/task/Mutex.h>

#include <minilog/log.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace coral {
namespace {

#if defined(_WIN32)

[[nodiscard]] std::wstring toWide(const std::string& text) {
  if (text.empty()) {
    return {};
  }
  const int size =
          ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring wide(static_cast<std::size_t>(size), L'\0');
  ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), size);
  return wide;
}

[[nodiscard]] std::string toNarrow(const std::wstring& text) {
  if (text.empty()) {
    return {};
  }
  const int size =
          ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return {};
  }
  std::string narrow(static_cast<std::size_t>(size), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrow.data(), size, nullptr, nullptr);
  return narrow;
}

[[nodiscard]] bool needsQuoting(const std::wstring& argument) {
  return argument.empty() || argument.find_first_of(L" \t\"") != std::wstring::npos;
}

/** Quotes one argument with the rules `CommandLineToArgvW` reads back. */
[[nodiscard]] std::wstring quoteArgument(const std::wstring& argument) {
  if (!needsQuoting(argument)) {
    return argument;
  }
  std::wstring quoted;
  quoted.push_back(L'"');
  std::size_t backslashes = 0;
  for (const wchar_t character: argument) {
    if (character == L'\\') {
      ++backslashes;
      continue;
    }
    if (character == L'"') {
      quoted.append(backslashes * 2 + 1, L'\\');
      quoted.push_back(L'"');
      backslashes = 0;
      continue;
    }
    quoted.append(backslashes, L'\\');
    backslashes = 0;
    quoted.push_back(character);
  }
  quoted.append(backslashes * 2, L'\\');
  quoted.push_back(L'"');
  return quoted;
}

[[nodiscard]] bool equalsIgnoreCase(const std::wstring& left, const std::wstring& right) {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.size(); ++index) {
    if (::towlower(left[index]) != ::towlower(right[index])) {
      return false;
    }
  }
  return true;
}

/** @return the name of an environment entry, i.e. the text before the first '='. */
[[nodiscard]] std::wstring environmentName(const std::wstring& entry) {
  const std::size_t separator = entry.find(L'=');
  return separator == std::wstring::npos ? entry : entry.substr(0, separator);
}

[[nodiscard]] std::wstring buildEnvironmentBlock(const MediaProcessOptions& options) {
  std::vector<std::wstring> entries;
  if (options.inheritEnvironment) {
    LPWCH block = ::GetEnvironmentStringsW();
    if (block != nullptr) {
      for (const wchar_t* cursor = block; *cursor != L'\0'; cursor += std::wcslen(cursor) + 1) {
        std::wstring entry(cursor);
        // Entries that start with '=' carry the per-drive current directory; they are not part of
        // an explicit environment block and make CreateProcessW reject the block.
        if (!entry.empty() && entry.front() != L'=') {
          entries.push_back(std::move(entry));
        }
      }
      ::FreeEnvironmentStringsW(block);
    }
  }

  for (const auto& [name, value]: options.environment) {
    const std::wstring wideName = toWide(name);
    for (auto it = entries.begin(); it != entries.end();) {
      if (equalsIgnoreCase(environmentName(*it), wideName)) {
        it = entries.erase(it);
      } else {
        ++it;
      }
    }
    entries.push_back(wideName + L"=" + toWide(value));
  }

  if (entries.empty() && !options.inheritEnvironment) {
    // CreateProcessW wants a block that terminates with two NULs even when it is empty.
    std::wstring block(2, L'\0');
    return block;
  }

  std::sort(entries.begin(), entries.end(), [](const std::wstring& left, const std::wstring& right) {
    return ::CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
  });

  std::wstring block;
  for (const std::wstring& entry: entries) {
    block.append(entry);
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return block;
}

[[nodiscard]] std::wstring resolveProgram(const std::string& program) {
  const std::wstring wideProgram = toWide(program);
  if (wideProgram.empty()) {
    return {};
  }

  std::error_code error;
  if (std::filesystem::exists(std::filesystem::path(wideProgram), error) && !error) {
    std::filesystem::path absolute = std::filesystem::absolute(std::filesystem::path(wideProgram), error);
    return error ? wideProgram : absolute.wstring();
  }

  std::vector<wchar_t> buffer(MAX_PATH * 4, L'\0');
  for (;;) {
    const DWORD length = ::SearchPathW(nullptr, wideProgram.c_str(), nullptr, static_cast<DWORD>(buffer.size()),
            buffer.data(), nullptr);
    if (length == 0) {
      return {};
    }
    if (length < buffer.size()) {
      return std::wstring(buffer.data(), length);
    }
    buffer.resize(static_cast<std::size_t>(length) + 1);
  }
}

#else // POSIX

[[nodiscard]] std::string resolveProgram(const std::string& program, const std::vector<std::string>& environment) {
  if (program.empty()) {
    return {};
  }
  if (program.find('/') != std::string::npos) {
    return program;
  }

  std::string path;
  for (const std::string& entry: environment) {
    if (entry.size() > 5 && entry.compare(0, 5, "PATH=") == 0) {
      path = entry.substr(5);
      break;
    }
  }
  if (path.empty()) {
    const char* inherited = ::getenv("PATH");
    path = inherited != nullptr ? inherited : "/usr/local/bin:/usr/bin:/bin";
  }

  std::size_t begin = 0;
  while (begin <= path.size()) {
    std::size_t end = path.find(':', begin);
    if (end == std::string::npos) {
      end = path.size();
    }
    const std::string directory = path.substr(begin, end - begin);
    const std::string candidate = (directory.empty() ? std::string(".") : directory) + "/" + program;
    if (::access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
    if (end >= path.size()) {
      break;
    }
    begin = end + 1;
  }
  return {};
}

[[nodiscard]] std::vector<std::string> buildEnvironment(const MediaProcessOptions& options) {
  std::vector<std::string> entries;
  if (options.inheritEnvironment && environ != nullptr) {
    for (char** cursor = environ; *cursor != nullptr; ++cursor) {
      entries.emplace_back(*cursor);
    }
  }
  for (const auto& [name, value]: options.environment) {
    const std::string prefix = name + "=";
    for (auto it = entries.begin(); it != entries.end();) {
      if (it->compare(0, prefix.size(), prefix) == 0) {
        it = entries.erase(it);
      } else {
        ++it;
      }
    }
    entries.push_back(prefix + value);
  }
  return entries;
}

#endif

[[nodiscard]] std::string quoteForLog(const std::string& value) {
  if (value.empty()) {
    return "\"\"";
  }
  if (value.find_first_of(" \t\"") == std::string::npos) {
    return value;
  }
  std::string quoted = "\"";
  for (const char character: value) {
    if (character == '"' || character == '\\') {
      quoted.push_back('\\');
    }
    quoted.push_back(character);
  }
  quoted.push_back('"');
  return quoted;
}

constexpr std::size_t kReadBufferSize = 8192;

} // namespace anonymous

bool MediaProcessOptions::validate(std::string* reason) const {
  const auto fail = [reason](std::string message) {
    if (reason != nullptr) {
      *reason = std::move(message);
    }
    return false;
  };

  if (program.empty()) {
    return fail("program is empty");
  }
  if (program.find('\0') != std::string::npos) {
    return fail("program contains a NUL byte");
  }
  for (const std::string& argument: arguments) {
    if (argument.find('\0') != std::string::npos) {
      return fail("an argument contains a NUL byte");
    }
    if (argument.size() > 32768) {
      return fail("an argument is longer than 32 KiB");
    }
  }
  if (timeout.count() < 0) {
    return fail("timeout must not be negative");
  }
  if (terminateGrace.count() < 0) {
    return fail("terminateGrace must not be negative");
  }
  if (maxCapturedBytes == 0) {
    return fail("maxCapturedBytes must be at least 1");
  }
  if (!workingDirectory.empty()) {
    std::error_code error;
    if (!std::filesystem::is_directory(workingDirectory, error) || error) {
      return fail("working directory does not exist: " + workingDirectory.string());
    }
  }
  return true;
}

std::string MediaProcessOptions::commandLineForLog() const {
  std::string line = quoteForLog(program);
  for (const std::string& argument: arguments) {
    line.push_back(' ');
    line.append(quoteForLog(argument));
  }
  return line;
}

class MediaSubprocess::Impl final : public std::enable_shared_from_this<MediaSubprocess::Impl> {
  public:
  explicit Impl(MediaProcessOptions processOptions)
          : options(std::move(processOptions)) {}

  ~Impl() = default;

  [[nodiscard]] bool start(const MediaCancelToken& cancelToken);
  [[nodiscard]] bool isRunning() const noexcept { return !exited.load(std::memory_order_acquire); }

  bool waitFor(std::chrono::milliseconds timeout);
  bool wait();
  bool terminate(std::chrono::milliseconds grace);
  bool kill();
  [[nodiscard]] int32_t exitCode() const noexcept { return exitCodeValue.load(std::memory_order_relaxed); }

  [[nodiscard]] MediaProcessResult result();
  [[nodiscard]] std::string output() const;
  [[nodiscard]] uint64_t capturedBytes() const noexcept { return capturedTotal.load(std::memory_order_relaxed); }

  void stop();

  MediaProcessOptions options;
  MediaCancelToken token;
  MediaCancelToken::CallbackId callbackId = 0;

  mutable coral::Mutex mutex;
  coral::ConditionVariable exitCv;
  std::string captured;
  std::chrono::steady_clock::time_point startTime;
  std::chrono::steady_clock::time_point exitTime;
  MediaTaskError startError;

  std::atomic<bool> exited{ false };
  std::atomic<bool> processExited{ false };
  std::atomic<bool> stdoutPumpDone{ false };
  std::atomic<bool> stderrPumpDone{ true };
  std::atomic<bool> timedOut{ false };
  std::atomic<bool> cancelled{ false };
  std::atomic<bool> killed{ false };
  std::atomic<bool> stopping{ false };
  std::atomic<bool> destroyed{ false };
  std::atomic<int32_t> exitCodeValue{ -1 };
  std::atomic<uint64_t> capturedTotal{ 0 };

  coral::Mutex handleMutex;

#if defined(_WIN32)
  HANDLE process = nullptr;
  HANDLE job = nullptr;
  HANDLE stdoutRead = nullptr;
  HANDLE stderrRead = nullptr;
  DWORD pid = 0;
#else
  pid_t pid = 0;
  int stdoutFd = -1;
  int stderrFd = -1;
  bool reaped = false;
#endif

  std::thread monitorThread;
  std::thread stdoutThread;
  std::thread stderrThread;

  private:
  bool pollExit(int milliseconds);
  void monitorLoop(const std::shared_ptr<Impl>& self);
  void pumpLoop(const std::shared_ptr<Impl>& self, bool standardOutput);
  void appendOutput(const char* data, std::size_t size, bool standardOutput);
  void killTree();
  void closeHandles();
  void notifyExited();
};

bool MediaSubprocess::Impl::start(const MediaCancelToken& cancelToken) {
  token = cancelToken;

  if (!options.validate(&startError.message)) {
    startError.code = MediaTaskErrorCode::kInvalidArgument;
    startError.domain = "subprocess";
    return false;
  }

  startTime = std::chrono::steady_clock::now();

#if defined(_WIN32)
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;

  HANDLE stdoutWrite = nullptr;
  HANDLE stderrWrite = nullptr;
  if (!::CreatePipe(&stdoutRead, &stdoutWrite, &attributes, 0)) {
    startError = MediaTaskError::subprocessFailed("CreatePipe failed", static_cast<int32_t>(::GetLastError()));
    return false;
  }
  ::SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);

  if (options.captureStderr) {
    if (!::CreatePipe(&stderrRead, &stderrWrite, &attributes, 0)) {
      ::CloseHandle(stdoutRead);
      ::CloseHandle(stdoutWrite);
      stdoutRead = nullptr;
      startError = MediaTaskError::subprocessFailed("CreatePipe failed", static_cast<int32_t>(::GetLastError()));
      return false;
    }
    ::SetHandleInformation(stderrRead, HANDLE_FLAG_INHERIT, 0);
  } else {
    stderrWrite = stdoutWrite;
  }

  HANDLE nullInput = ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
          &attributes, OPEN_EXISTING, 0, nullptr);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  startup.wShowWindow = SW_HIDE;
  startup.hStdOutput = stdoutWrite;
  startup.hStdError = stderrWrite;
  startup.hStdInput = nullInput != INVALID_HANDLE_VALUE ? nullInput : nullptr;

  std::wstring commandLine = quoteArgument(toWide(options.program));
  for (const std::string& argument: options.arguments) {
    commandLine.push_back(L' ');
    commandLine.append(quoteArgument(toWide(argument)));
  }

  std::wstring environmentBlock;
  LPVOID environmentPointer = nullptr;
  if (!options.inheritEnvironment || !options.environment.empty()) {
    environmentBlock = buildEnvironmentBlock(options);
    environmentPointer = environmentBlock.data();
  }

  std::wstring workingDirectory;
  if (!options.workingDirectory.empty()) {
    workingDirectory = std::filesystem::absolute(options.workingDirectory).wstring();
  }

  const std::wstring applicationName = resolveProgram(options.program);
  PROCESS_INFORMATION processInfo{};
  // A block passed through `lpEnvironment` here is UTF-16, which CreateProcessW only reads as such
  // when CREATE_UNICODE_ENVIRONMENT is set; without the flag it interprets the bytes as ANSI and
  // rejects the call with ERROR_INVALID_PARAMETER.
  const DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
  const BOOL created = ::CreateProcessW(applicationName.empty() ? nullptr : applicationName.c_str(), commandLine.data(),
          nullptr, nullptr, TRUE, flags, environmentPointer,
          workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup, &processInfo);

  if (nullInput != INVALID_HANDLE_VALUE && nullInput != nullptr) {
    ::CloseHandle(nullInput);
  }
  ::CloseHandle(stdoutWrite);
  if (options.captureStderr) {
    ::CloseHandle(stderrWrite);
  }

  if (created == FALSE) {
    const int32_t error = static_cast<int32_t>(::GetLastError());
    ::CloseHandle(stdoutRead);
    if (stderrRead != nullptr) {
      ::CloseHandle(stderrRead);
    }
    stdoutRead = nullptr;
    stderrRead = nullptr;
    startError = MediaTaskError::subprocessFailed("CreateProcessW failed for '" + options.program + "'", error);
    return false;
  }

  process = processInfo.hProcess;
  pid = processInfo.dwProcessId;

  job = ::CreateJobObjectW(nullptr, nullptr);
  if (job != nullptr) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION information{};
    information.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &information, sizeof(information));
    if (::AssignProcessToJobObject(job, process) == FALSE) {
      // The process may already belong to a job that does not allow nesting; the kill path falls
      // back to TerminateProcess, so the tree limit is lost but the process is not.
      ::CloseHandle(job);
      job = nullptr;
    }
  }

  if (processInfo.hThread != nullptr) {
    ::ResumeThread(processInfo.hThread);
    ::CloseHandle(processInfo.hThread);
  }

#else // POSIX

  const std::vector<std::string> environment = buildEnvironment(options);
  const std::string executable = resolveProgram(options.program, environment);
  if (executable.empty()) {
    startError = MediaTaskError::subprocessFailed("cannot find executable '" + options.program + "'", 0);
    return false;
  }

  std::vector<std::string> argumentStorage;
  argumentStorage.reserve(options.arguments.size() + 1);
  argumentStorage.push_back(executable);
  for (const std::string& argument: options.arguments) {
    argumentStorage.push_back(argument);
  }
  std::vector<char*> argv;
  argv.reserve(argumentStorage.size() + 1);
  for (std::string& argument: argumentStorage) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);

  std::vector<char*> envp;
  envp.reserve(environment.size() + 1);
  for (const std::string& entry: environment) {
    envp.push_back(const_cast<char*>(entry.c_str()));
  }
  envp.push_back(nullptr);

  int stdoutPipe[2] = { -1, -1 };
  int stderrPipe[2] = { -1, -1 };
  if (::pipe(stdoutPipe) != 0) {
    startError = MediaTaskError::subprocessFailed("pipe failed", errno);
    return false;
  }
  if (options.captureStderr && ::pipe(stderrPipe) != 0) {
    ::close(stdoutPipe[0]);
    ::close(stdoutPipe[1]);
    startError = MediaTaskError::subprocessFailed("pipe failed", errno);
    return false;
  }

  const pid_t child = ::fork();
  if (child < 0) {
    ::close(stdoutPipe[0]);
    ::close(stdoutPipe[1]);
    if (options.captureStderr) {
      ::close(stderrPipe[0]);
      ::close(stderrPipe[1]);
    }
    startError = MediaTaskError::subprocessFailed("fork failed", errno);
    return false;
  }

  if (child == 0) {
    // Only async-signal-safe calls from here on: the process may have other threads, and allocating
    // or taking a lock after fork can deadlock the child.
    ::setpgid(0, 0);
    ::dup2(stdoutPipe[1], STDOUT_FILENO);
    if (options.captureStderr) {
      ::dup2(stderrPipe[1], STDERR_FILENO);
    } else {
      ::dup2(stdoutPipe[1], STDERR_FILENO);
    }
    const int nullInput = ::open("/dev/null", O_RDONLY);
    if (nullInput >= 0) {
      ::dup2(nullInput, STDIN_FILENO);
      ::close(nullInput);
    }
    ::close(stdoutPipe[0]);
    ::close(stdoutPipe[1]);
    if (options.captureStderr) {
      ::close(stderrPipe[0]);
      ::close(stderrPipe[1]);
    }
    if (!options.workingDirectory.empty()) {
      ::chdir(options.workingDirectory.c_str());
    }
    ::execve(executable.c_str(), argv.data(), envp.data());
    ::_exit(127);
  }

  ::setpgid(child, child);
  ::close(stdoutPipe[1]);
  if (options.captureStderr) {
    ::close(stderrPipe[1]);
  }

  pid = child;
  stdoutFd = stdoutPipe[0];
  stderrFd = options.captureStderr ? stderrPipe[0] : -1;

  const auto makeNonBlocking = [](const int descriptor) {
    const int flags = ::fcntl(descriptor, F_GETFL, 0);
    if (flags >= 0) {
      ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
    }
  };
  makeNonBlocking(stdoutFd);
  if (stderrFd >= 0) {
    makeNonBlocking(stderrFd);
  }

#endif

  callbackId = token.addCallback([weak = weak_from_this()](MediaCancelReason) {
    if (auto self = weak.lock()) {
      self->cancelled.store(true, std::memory_order_release);
      self->killTree();
    }
  });

  if (token.isCancelled()) {
    cancelled.store(true, std::memory_order_release);
    killTree();
  }

  auto self = shared_from_this();
  stderrPumpDone.store(!options.captureStderr, std::memory_order_release);
  monitorThread = std::thread([self]() { self->monitorLoop(self); });
  stdoutThread = std::thread([self]() { self->pumpLoop(self, true); });
  if (options.captureStderr) {
    stderrThread = std::thread([self]() { self->pumpLoop(self, false); });
  }

  MINILOG_INFO("media subprocess started: {} (pid {})", options.commandLineForLog(), static_cast<uint64_t>(pid));
  return true;
}

void MediaSubprocess::Impl::notifyExited() { exitCv.notifyAll(); }

bool MediaSubprocess::Impl::pollExit(const int milliseconds) {
#if defined(_WIN32)
  const DWORD wait = ::WaitForSingleObject(process, static_cast<DWORD>(milliseconds));
  if (wait != WAIT_OBJECT_0) {
    return false;
  }
  DWORD code = 1;
  ::GetExitCodeProcess(process, &code);
  exitCodeValue.store(static_cast<int32_t>(code), std::memory_order_relaxed);
  return true;
#else
  if (reaped) {
    return true;
  }
  int status = 0;
  const pid_t result = ::waitpid(pid, &status, WNOHANG);
  if (result == pid) {
    reaped = true;
    if (WIFEXITED(status)) {
      exitCodeValue.store(static_cast<int32_t>(WEXITSTATUS(status)), std::memory_order_relaxed);
    } else if (WIFSIGNALED(status)) {
      exitCodeValue.store(static_cast<int32_t>(128 + WTERMSIG(status)), std::memory_order_relaxed);
    } else {
      exitCodeValue.store(-1, std::memory_order_relaxed);
    }
    return true;
  }
  if (result < 0 && errno == ECHILD) {
    reaped = true;
    return true;
  }
  (void) milliseconds;
  std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
  return false;
#endif
}

void MediaSubprocess::Impl::monitorLoop(const std::shared_ptr<Impl>& self) {
  (void) self;
  std::optional<std::chrono::steady_clock::time_point> deadline;
  if (options.timeout.count() > 0) {
    deadline = startTime + options.timeout;
  }

  for (;;) {
    if (destroyed.load(std::memory_order_acquire)) {
      break;
    }
    if (pollExit(20)) {
      break;
    }
    if (stopping.load(std::memory_order_acquire)) {
      break;
    }

    const auto now = std::chrono::steady_clock::now();
    if (deadline.has_value() && now >= *deadline && !timedOut.exchange(true, std::memory_order_acq_rel)) {
      MINILOG_WARN("media subprocess timed out after {}ms: {}", options.timeout.count(), options.commandLineForLog());
      killTree();
    }
    if (token.isCancelled() && !cancelled.exchange(true, std::memory_order_acq_rel)) {
      killTree();
    }
  }

  // The process has exited, but the pumps may still have buffered bytes in the pipes. Wait for them
  // to reach EOF before publishing the exit, so a caller that observes `exited` can read the full
  // captured output. The bound keeps a grandchild that inherited the write end from stalling the
  // caller forever.
  processExited.store(true, std::memory_order_release);
  const auto drainDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
  while (std::chrono::steady_clock::now() < drainDeadline) {
    const bool stdoutDone = stdoutPumpDone.load(std::memory_order_acquire);
    const bool stderrDone = !options.captureStderr || stderrPumpDone.load(std::memory_order_acquire);
    if (stdoutDone && stderrDone) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  {
    coral::Lock lock(mutex);
    exitTime = std::chrono::steady_clock::now();
  }
  exited.store(true, std::memory_order_release);
  notifyExited();
}

void MediaSubprocess::Impl::appendOutput(const char* data, const std::size_t size, const bool standardOutput) {
  if (size == 0) {
    return;
  }
  std::function<void(std::string_view)> callback;
  {
    coral::Lock lock(mutex);
    capturedTotal.fetch_add(size, std::memory_order_relaxed);
    captured.append(data, size);
    if (captured.size() > options.maxCapturedBytes) {
      const std::size_t excess = captured.size() - static_cast<std::size_t>(options.maxCapturedBytes);
      captured.erase(0, excess);
    }
    if (standardOutput) {
      callback = options.onStdout;
    }
  }
  if (callback) {
    try {
      callback(std::string_view(data, size));
    } catch (const std::exception& exception) {
      MINILOG_WARN("media subprocess stdout handler threw: {}", exception.what());
    } catch (...) {
      MINILOG_WARN("media subprocess stdout handler threw an unknown exception");
    }
  }
}

void MediaSubprocess::Impl::pumpLoop(const std::shared_ptr<Impl>& self, const bool standardOutput) {
  (void) self;
  struct DoneGuard {
    std::atomic<bool>& flag;
    ~DoneGuard() { flag.store(true, std::memory_order_release); }
  } done{ standardOutput ? stdoutPumpDone : stderrPumpDone };

  std::vector<char> buffer(kReadBufferSize);
#if defined(_WIN32)
  HANDLE handle = standardOutput ? stdoutRead : stderrRead;
  while (handle != nullptr && !destroyed.load(std::memory_order_acquire)) {
    DWORD available = 0;
    if (::PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr) == FALSE) {
      break;
    }
    if (available == 0) {
      if (processExited.load(std::memory_order_acquire)) {
        // The process is gone and the pipe has nothing buffered: every byte was read.
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      continue;
    }
    DWORD read = 0;
    const DWORD request = static_cast<DWORD>(std::min<std::size_t>(available, buffer.size()));
    if (::ReadFile(handle, buffer.data(), request, &read, nullptr) == FALSE || read == 0) {
      break;
    }
    appendOutput(buffer.data(), static_cast<std::size_t>(read), standardOutput);
  }
#else
  const int descriptor = standardOutput ? stdoutFd : stderrFd;
  while (descriptor >= 0 && !destroyed.load(std::memory_order_acquire)) {
    struct pollfd descriptorSet{};
    descriptorSet.fd = descriptor;
    descriptorSet.events = POLLIN;
    const int ready = ::poll(&descriptorSet, 1, 50);
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (ready == 0) {
      if (processExited.load(std::memory_order_acquire)) {
        break;
      }
      continue;
    }
    if ((descriptorSet.revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
      continue;
    }
    const ssize_t read = ::read(descriptor, buffer.data(), buffer.size());
    if (read > 0) {
      appendOutput(buffer.data(), static_cast<std::size_t>(read), standardOutput);
      continue;
    }
    if (read == 0) {
      break;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      continue;
    }
    break;
  }
#endif
}

void MediaSubprocess::Impl::killTree() {
  coral::Lock lock(handleMutex);
  if (destroyed.load(std::memory_order_acquire)) {
    return;
  }
  killed.store(true, std::memory_order_release);
#if defined(_WIN32)
  if (job != nullptr) {
    ::TerminateJobObject(job, 1);
  } else if (process != nullptr) {
    ::TerminateProcess(process, 1);
  }
#else
  if (pid > 0) {
    if (::kill(-pid, SIGKILL) != 0) {
      ::kill(pid, SIGKILL);
    }
  }
#endif
}

bool MediaSubprocess::Impl::waitFor(const std::chrono::milliseconds timeout) {
  coral::Lock lock(mutex);
  if (exited.load(std::memory_order_acquire)) {
    return true;
  }
  if (timeout.count() <= 0) {
    return exited.load(std::memory_order_acquire);
  }
  exitCv.waitFor(mutex, timeout, [this]() { return exited.load(std::memory_order_acquire); });
  return exited.load(std::memory_order_acquire);
}

bool MediaSubprocess::Impl::wait() {
  coral::Lock lock(mutex);
  while (!exited.load(std::memory_order_acquire)) {
    exitCv.wait(mutex, [this]() { return exited.load(std::memory_order_acquire); });
  }
  return true;
}

bool MediaSubprocess::Impl::terminate(const std::chrono::milliseconds grace) {
  if (exited.load(std::memory_order_acquire)) {
    return true;
  }
#if !defined(_WIN32)
  coral::Lock lock(handleMutex);
  if (!destroyed.load(std::memory_order_acquire) && pid > 0) {
    if (::kill(-pid, SIGTERM) != 0) {
      ::kill(pid, SIGTERM);
    }
  }
#endif
  if (waitFor(grace)) {
    return true;
  }
  killTree();
  return waitFor(std::chrono::milliseconds(2000));
}

bool MediaSubprocess::Impl::kill() {
  killTree();
  return waitFor(std::chrono::milliseconds(2000));
}

void MediaSubprocess::Impl::closeHandles() {
  coral::Lock lock(handleMutex);
#if defined(_WIN32)
  if (stdoutRead != nullptr) {
    ::CloseHandle(stdoutRead);
    stdoutRead = nullptr;
  }
  if (stderrRead != nullptr) {
    ::CloseHandle(stderrRead);
    stderrRead = nullptr;
  }
  if (process != nullptr) {
    ::CloseHandle(process);
    process = nullptr;
  }
  if (job != nullptr) {
    ::CloseHandle(job);
    job = nullptr;
  }
#else
  if (stdoutFd >= 0) {
    ::close(stdoutFd);
    stdoutFd = -1;
  }
  if (stderrFd >= 0) {
    ::close(stderrFd);
    stderrFd = -1;
  }
#endif
}

void MediaSubprocess::Impl::stop() {
  token.removeCallback(callbackId);
  callbackId = 0;

  stopping.store(true, std::memory_order_release);

  if (!exited.load(std::memory_order_acquire)) {
    killTree();
    waitFor(std::chrono::milliseconds(3000));
  }

  {
    coral::Lock lock(handleMutex);
    destroyed.store(true, std::memory_order_release);
  }

  if (monitorThread.joinable()) {
    monitorThread.join();
  }
  if (stdoutThread.joinable()) {
    stdoutThread.join();
  }
  if (stderrThread.joinable()) {
    stderrThread.join();
  }
  closeHandles();
}

MediaProcessResult MediaSubprocess::Impl::result() {
  MediaProcessResult processResult;
  processResult.started = true;
  processResult.exited = exited.load(std::memory_order_acquire);
  processResult.timedOut = timedOut.load(std::memory_order_acquire);
  processResult.cancelled = cancelled.load(std::memory_order_acquire);
  processResult.killed = killed.load(std::memory_order_acquire);
  processResult.exitCode = exitCode();
  processResult.capturedBytes = capturedBytes();

  {
    coral::Lock lock(mutex);
    processResult.output = captured;
    const auto end = processResult.exited ? exitTime : std::chrono::steady_clock::now();
    if (end > startTime) {
      processResult.duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - startTime);
    }
  }

  if (!startError.ok()) {
    processResult.error = startError;
  } else if (processResult.timedOut) {
    processResult.error = MediaTaskError::timedOut(options.timeout);
    processResult.error.domain = "subprocess";
  } else if (processResult.cancelled) {
    processResult.error = MediaTaskError::cancelled(token.reason());
    processResult.error.domain = "subprocess";
  } else if (processResult.killed) {
    processResult.error = MediaTaskError::subprocessFailed("subprocess was killed: " + options.commandLineForLog());
  } else if (processResult.exited && processResult.exitCode != 0) {
    processResult.error =
            MediaTaskError::subprocessFailed("subprocess exited with code " + std::to_string(processResult.exitCode) +
                                                     ": " + options.commandLineForLog(),
                    processResult.exitCode);
  }
  return processResult;
}

std::string MediaSubprocess::Impl::output() const {
  coral::Lock lock(mutex);
  return captured;
}

MediaSubprocess::MediaSubprocess(std::shared_ptr<Impl> impl)
        : mImpl(std::move(impl)) {}

MediaSubprocess::~MediaSubprocess() {
  if (mImpl) {
    mImpl->stop();
  }
}

std::unique_ptr<MediaSubprocess> MediaSubprocess::spawn(const MediaProcessOptions& options,
        const MediaCancelToken& token, MediaTaskError* error) {
  auto impl = std::make_shared<Impl>(options);
  if (!impl->start(token)) {
    if (error != nullptr) {
      *error = impl->startError;
    }
    return nullptr;
  }
  return std::unique_ptr<MediaSubprocess>(new MediaSubprocess(std::move(impl)));
}

bool MediaSubprocess::isRunning() const { return mImpl->isRunning(); }

bool MediaSubprocess::waitFor(const std::chrono::milliseconds timeout) { return mImpl->waitFor(timeout); }

bool MediaSubprocess::wait() { return mImpl->wait(); }

bool MediaSubprocess::terminate(const std::chrono::milliseconds grace) { return mImpl->terminate(grace); }

bool MediaSubprocess::kill() { return mImpl->kill(); }

int32_t MediaSubprocess::exitCode() const { return mImpl->exitCode(); }

uint64_t MediaSubprocess::pid() const { return static_cast<uint64_t>(mImpl->pid); }

uint64_t MediaSubprocess::capturedBytes() const { return mImpl->capturedBytes(); }

std::string MediaSubprocess::output() const { return mImpl->output(); }

const MediaProcessOptions& MediaSubprocess::options() const { return mImpl->options; }

MediaProcessResult MediaSubprocess::result() { return mImpl->result(); }

} // namespace coral
