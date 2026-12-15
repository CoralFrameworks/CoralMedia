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

#include <coral/executor/MediaTempWorkspace.h>

#include <minilog/log.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace coral {
namespace {

std::atomic<uint64_t> gWorkspaceSequence{ 0 };

// A workspace is a task's scratch space, not a database: a task that creates tens of thousands of
// entries is usually leaking them. The cap bounds the inode and directory-entry cost independently of
// the byte budget.
constexpr uint32_t kMaxWorkspaceEntries = 8192;

[[nodiscard]] std::string toUtf8(const std::filesystem::path& path) {
  const std::u8string text = path.generic_u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

[[nodiscard]] bool isSeparator(const char value) { return value == '/' || value == '\\'; }

[[nodiscard]] std::string normalizedForComparison(const std::filesystem::path& path) {
  std::string text = toUtf8(path);
  for (char& value: text) {
    if (value == '\\') {
      value = '/';
    }
#if defined(_WIN32)
    value = static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
#endif
  }
  while (text.size() > 1 && text.back() == '/') {
    text.pop_back();
  }
  return text;
}

[[nodiscard]] std::filesystem::path canonicalish(const std::filesystem::path& path) {
  std::error_code error;
  std::filesystem::path canonical = std::filesystem::weakly_canonical(path, error);
  if (error) {
    canonical = std::filesystem::absolute(path, error).lexically_normal();
  }
  return canonical;
}

[[nodiscard]] uint64_t directorySize(const std::filesystem::path& root, uint32_t* files, uint32_t* directories) {
  std::error_code error;
  uint64_t total = 0;
  uint32_t fileCount = 0;
  uint32_t directoryCount = 0;
  std::filesystem::recursive_directory_iterator iterator(root, error);
  const std::filesystem::recursive_directory_iterator end;
  while (!error && iterator != end) {
    const std::filesystem::directory_entry& entry = *iterator;
    std::error_code entryError;
    if (entry.is_regular_file(entryError) && !entryError) {
      const auto size = entry.file_size(entryError);
      if (!entryError) {
        total += static_cast<uint64_t>(size);
        ++fileCount;
      }
    } else if (entry.is_directory(entryError) && !entryError) {
      ++directoryCount;
    }
    iterator.increment(error);
  }
  if (files != nullptr) {
    *files = fileCount;
  }
  if (directories != nullptr) {
    *directories = directoryCount;
  }
  return total;
}

[[nodiscard]] std::string makeUniqueSuffix() {
  const uint64_t sequence = gWorkspaceSequence.fetch_add(1, std::memory_order_relaxed) + 1;
  const auto now = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  const uint64_t mixed = now ^ (sequence * 0x9e3779b97f4a7c15ull) ^ (currentProcessId() << 16);
  char buffer[32] = {};
  std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(mixed & 0xffffffffffffffffull));
  return std::string(buffer);
}

} // namespace anonymous

MediaPathPolicy::MediaPathPolicy(std::vector<std::filesystem::path> allowedRoots) {
  for (std::filesystem::path& root: allowedRoots) {
    addAllowedRoot(std::move(root));
  }
}

void MediaPathPolicy::addAllowedRoot(std::filesystem::path root) {
  if (root.empty()) {
    return;
  }
  mAllowedRoots.push_back(canonicalish(root));
}

bool MediaPathPolicy::isWithin(const std::filesystem::path& root, const std::filesystem::path& candidate) {
  if (root.empty() || candidate.empty()) {
    return false;
  }
  const std::string rootText = normalizedForComparison(canonicalish(root));
  const std::string candidateText = normalizedForComparison(canonicalish(candidate));
  if (rootText.empty() || candidateText.empty()) {
    return false;
  }
  if (rootText == candidateText) {
    return true;
  }
  if (candidateText.size() <= rootText.size()) {
    return false;
  }
  if (candidateText.compare(0, rootText.size(), rootText) != 0) {
    return false;
  }
  return rootText.back() == '/' || candidateText[rootText.size()] == '/';
}

bool MediaPathPolicy::isAllowed(const std::filesystem::path& candidate) const {
  for (const std::filesystem::path& root: mAllowedRoots) {
    if (isWithin(root, candidate)) {
      return true;
    }
  }
  return false;
}

std::string MediaPathPolicy::sanitizeComponent(const std::string_view name, const std::size_t maxLength) {
  std::string result;
  result.reserve(std::min(name.size(), maxLength));
  for (const char value: name) {
    const auto character = static_cast<unsigned char>(value);
    const bool safe = std::isalnum(character) != 0 || value == '-' || value == '_' || value == '.';
    result.push_back(safe ? value : '_');
    if (result.size() >= maxLength) {
      break;
    }
  }
  if (result == "." || result == ".." || result.empty()) {
    return {};
  }
  return result;
}

bool MediaPathPolicy::isSafeRelativePath(const std::string_view relative) {
  if (relative.empty() || relative.size() > 4096) {
    return false;
  }
  if (isSeparator(relative.front())) {
    return false;
  }
  if (relative.size() >= 2 && std::isalpha(static_cast<unsigned char>(relative[0])) != 0 && relative[1] == ':') {
    return false;
  }

  std::size_t begin = 0;
  while (begin <= relative.size()) {
    std::size_t end = begin;
    while (end < relative.size() && !isSeparator(relative[end])) {
      ++end;
    }
    const std::string_view component = relative.substr(begin, end - begin);
    if (component.empty() || component == "." || component == "..") {
      return false;
    }
    if (component.size() > 255) {
      return false;
    }
    if (component.find('\0') != std::string_view::npos) {
      return false;
    }
    if (end >= relative.size()) {
      break;
    }
    begin = end + 1;
  }
  return true;
}

std::filesystem::path MediaPathPolicy::resolveWithin(const std::filesystem::path& root,
        const std::string_view relative) {
  if (!isSafeRelativePath(relative)) {
    throw MediaTaskException(MediaTaskError::invalidArgument("unsafe relative path: " + std::string(relative)));
  }
  std::filesystem::path candidate = root;
  std::size_t begin = 0;
  while (begin <= relative.size()) {
    std::size_t end = begin;
    while (end < relative.size() && !isSeparator(relative[end])) {
      ++end;
    }
    candidate /= std::string(relative.substr(begin, end - begin));
    if (end >= relative.size()) {
      break;
    }
    begin = end + 1;
  }
  candidate = candidate.lexically_normal();
  if (!isWithin(root, candidate)) {
    throw MediaTaskException(MediaTaskError::invalidArgument("path escapes its workspace: " + std::string(relative)));
  }
  return candidate;
}

uint64_t currentProcessId() noexcept {
#if defined(_WIN32)
  return static_cast<uint64_t>(::GetCurrentProcessId());
#else
  return static_cast<uint64_t>(::getpid());
#endif
}

bool isProcessAlive(const uint64_t pid) noexcept {
  if (pid == 0) {
    return false;
  }
#if defined(_WIN32)
  HANDLE handle = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (handle == nullptr) {
    return false;
  }
  DWORD exitCode = 0;
  const BOOL ok = ::GetExitCodeProcess(handle, &exitCode);
  ::CloseHandle(handle);
  return ok != FALSE && exitCode == STILL_ACTIVE;
#else
  errno = 0;
  const int result = ::kill(static_cast<pid_t>(pid), 0);
  return result == 0 || errno == EPERM;
#endif
}

MediaTempWorkspace::MediaTempWorkspace(std::filesystem::path root, const uint64_t budgetBytes,
        const uint64_t reservedBytes)
        : mRoot(std::move(root)),
          mBudgetBytes(budgetBytes),
          mReservedBytes(reservedBytes) {}

std::unique_ptr<MediaTempWorkspace> MediaTempWorkspace::create(const MediaTempWorkspaceOptions& options,
        MediaTaskError* error) {
  if (options.root.empty()) {
    if (error != nullptr) {
      *error = MediaTaskError::invalidArgument("workspace root is empty");
    }
    return nullptr;
  }

  const std::string tenant =
          options.tenantId.empty() ? std::string("_default") : MediaPathPolicy::sanitizeComponent(options.tenantId, 48);
  const std::string task =
          options.taskId.empty() ? std::string("task") : MediaPathPolicy::sanitizeComponent(options.taskId, 48);
  if (tenant.empty() || task.empty()) {
    if (error != nullptr) {
      *error = MediaTaskError::invalidArgument("workspace tenant or task id is not a safe path component");
    }
    return nullptr;
  }

  std::error_code filesystemError;
  std::filesystem::create_directories(options.root, filesystemError);
  if (filesystemError) {
    if (error != nullptr) {
      *error = MediaTaskError::ioFailure("cannot create the workspace root: " + filesystemError.message(),
              static_cast<int32_t>(filesystemError.value()), false);
    }
    return nullptr;
  }

  const std::filesystem::path tenantRoot = options.root / tenant;
  std::filesystem::create_directories(tenantRoot, filesystemError);
  if (filesystemError) {
    if (error != nullptr) {
      *error = MediaTaskError::ioFailure("cannot create the tenant workspace root: " + filesystemError.message(),
              static_cast<int32_t>(filesystemError.value()), false);
    }
    return nullptr;
  }

  for (int attempt = 0; attempt < 8; ++attempt) {
    const std::filesystem::path candidate = tenantRoot / (task + "-" + makeUniqueSuffix());
    std::error_code createError;
    if (std::filesystem::create_directory(candidate, createError)) {
      return std::unique_ptr<MediaTempWorkspace>(new MediaTempWorkspace(candidate, options.budgetBytes, 0));
    }
    if (createError) {
      if (error != nullptr) {
        *error = MediaTaskError::ioFailure("cannot create the task workspace: " + createError.message(),
                static_cast<int32_t>(createError.value()), true);
      }
      return nullptr;
    }
  }

  if (error != nullptr) {
    *error = MediaTaskError::ioFailure("cannot create a unique task workspace", 0, true);
  }
  return nullptr;
}

MediaTempWorkspace::~MediaTempWorkspace() { cleanup(); }

std::filesystem::path MediaTempWorkspace::createFile(const std::string_view relative, const uint64_t expectedBytes) {
  if (mEntryCount >= kMaxWorkspaceEntries) {
    throw MediaTaskException(MediaTaskError::resourceExhausted(
            "the workspace reached its entry limit of " + std::to_string(kMaxWorkspaceEntries)));
  }
  const std::filesystem::path path = MediaPathPolicy::resolveWithin(mRoot, relative);

  std::string reason;
  if (!reserveBytes(expectedBytes, &reason)) {
    throw MediaTaskException(MediaTaskError::resourceExhausted(
            "workspace budget exceeded for '" + std::string(relative) + "': " + reason));
  }

  std::error_code error;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
      releaseBytes(expectedBytes);
      throw MediaTaskException(MediaTaskError::ioFailure("cannot create '" + path.string() + "': " + error.message(),
              static_cast<int32_t>(error.value()), false));
    }
  }

  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  if (!stream) {
    releaseBytes(expectedBytes);
    throw MediaTaskException(MediaTaskError::ioFailure("cannot open '" + path.string() + "' for writing"));
  }
  ++mEntryCount;
  return path;
}

std::filesystem::path MediaTempWorkspace::createDirectory(const std::string_view relative) {
  if (mEntryCount >= kMaxWorkspaceEntries) {
    throw MediaTaskException(MediaTaskError::resourceExhausted(
            "the workspace reached its entry limit of " + std::to_string(kMaxWorkspaceEntries)));
  }
  const std::filesystem::path path = MediaPathPolicy::resolveWithin(mRoot, relative);
  std::error_code error;
  std::filesystem::create_directories(path, error);
  if (error) {
    throw MediaTaskException(MediaTaskError::ioFailure("cannot create '" + path.string() + "': " + error.message(),
            static_cast<int32_t>(error.value()), false));
  }
  ++mEntryCount;
  return path;
}

bool MediaTempWorkspace::reserveBytes(const uint64_t bytes, std::string* reason) noexcept {
  if (bytes == 0) {
    return true;
  }
  if (bytes > std::numeric_limits<uint64_t>::max() - mReservedBytes) {
    if (reason != nullptr) {
      *reason = "reservation overflows";
    }
    return false;
  }
  if (mBudgetBytes > 0 && mReservedBytes + bytes > mBudgetBytes) {
    if (reason != nullptr) {
      *reason = "reserved " + std::to_string(mReservedBytes) + " of " + std::to_string(mBudgetBytes) + " bytes";
    }
    return false;
  }
  mReservedBytes += bytes;
  return true;
}

void MediaTempWorkspace::releaseBytes(const uint64_t bytes) noexcept {
  mReservedBytes = bytes > mReservedBytes ? 0 : mReservedBytes - bytes;
}

MediaTempWorkspaceUsage MediaTempWorkspace::usage() const {
  MediaTempWorkspaceUsage usage;
  usage.actualBytes = directorySize(mRoot, &usage.fileCount, &usage.directoryCount);
  usage.reservedBytes = mReservedBytes;
  usage.budgetBytes = mBudgetBytes;
  return usage;
}

bool MediaTempWorkspace::cleanup() noexcept {
  if (mCleaned) {
    return true;
  }
  if (mKeep) {
    return false;
  }
  std::error_code error;
  std::filesystem::remove_all(mRoot, error);
  if (error) {
    MINILOG_WARN("media workspace cleanup failed for {}: {}", toUtf8(mRoot), error.message());
    return false;
  }
  mCleaned = true;
  return true;
}

MediaTempWorkspaceSweepResult MediaTempWorkspaceSweeper::sweep(const std::filesystem::path& root,
        const std::chrono::milliseconds minAge, const std::filesystem::path& skip, const bool dryRun) {
  MediaTempWorkspaceSweepResult result;
  result.dryRun = dryRun;
  if (root.empty()) {
    return result;
  }

  std::error_code error;
  if (!std::filesystem::is_directory(root, error) || error) {
    return result;
  }

  const std::filesystem::file_time_type now = std::filesystem::file_time_type::clock::now();
  const auto minimumAge = std::chrono::duration_cast<std::filesystem::file_time_type::duration>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(minAge));

  std::filesystem::directory_iterator iterator(root, error);
  const std::filesystem::directory_iterator end;
  while (!error && iterator != end) {
    const std::filesystem::directory_entry& entry = *iterator;
    std::error_code entryError;
    const bool isDirectory = entry.is_directory(entryError) && !entryError;
    if (isDirectory) {
      const std::filesystem::path candidate = entry.path();
      if (skip.empty() || !MediaPathPolicy::isWithin(skip, candidate)) {
        const auto writeTime = entry.last_write_time(entryError);
        if (!entryError && now - writeTime >= minimumAge) {
          uint32_t files = 0;
          uint32_t directories = 0;
          const uint64_t bytes = directorySize(candidate, &files, &directories);
          if (dryRun) {
            result.directoriesRemoved++;
            result.bytesReclaimed += bytes;
          } else {
            std::error_code removeError;
            std::filesystem::remove_all(candidate, removeError);
            if (removeError) {
              result.failures++;
              MINILOG_WARN("cannot sweep workspace {}: {}", toUtf8(candidate), removeError.message());
            } else {
              result.directoriesRemoved++;
              result.bytesReclaimed += bytes;
            }
          }
        }
      }
    }
    iterator.increment(error);
  }
  if (error) {
    result.failures++;
  }
  return result;
}

} // namespace coral
