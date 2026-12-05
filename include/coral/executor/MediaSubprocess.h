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

#ifndef CORAL_EXECUTOR_MEDIA_SUBPROCESS_H
#define CORAL_EXECUTOR_MEDIA_SUBPROCESS_H

#include <coral/executor/MediaCancellation.h>
#include <coral/executor/MediaTaskTypes.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace coral {

/**
 * How the executor starts a child process.
 *
 * ## No shell, ever
 *
 * `program` and `arguments` are handed to `execvp` / `CreateProcessW` as an argument vector. There is
 * no shell in between, so a quote, a `;`, a `$` or an `&` in an argument is data, not syntax, and a
 * caller cannot inject a command by way of a media path. This is a structural guarantee of the API
 * rather than a sanitizer that the next contributor can forget to call.
 *
 * The program still has to be validated: it must be non-empty, contain no NUL, and be either an
 * absolute path or a name resolvable through `PATH`. A caller that runs a bundled ffmpeg passes
 * `std::filesystem::absolute(binary).string()`.
 */
struct MediaProcessOptions {
  //!< The executable: an absolute path, or a name resolved through `PATH`.
  std::string program;
  //!< The argument vector, *not* including the program itself.
  std::vector<std::string> arguments;
  //!< The working directory; empty inherits the parent's. It must exist.
  std::filesystem::path workingDirectory;
  //!< Environment variables added to (or replacing) the parent's environment.
  std::vector<std::pair<std::string, std::string>> environment;
  //!< When true, the child inherits the parent's environment and `environment` is added to it.
  bool inheritEnvironment = true;
  //!< The wall-clock timeout of the process. 0 means no timeout; the task's own deadline still applies.
  std::chrono::milliseconds timeout{ 0 };
  //!< How long a terminate request may take before the process tree is killed.
  std::chrono::milliseconds terminateGrace{ 2000 };
  //!< The number of stdout/stderr bytes kept for diagnostics; the oldest bytes are dropped beyond it.
  uint64_t maxCapturedBytes = 1ull << 20;
  //!< Whether stderr is captured too. When false it is read and discarded.
  bool captureStderr = true;
  //!< A short label used in logs ("ffmpeg transcode", "hardware encoder helper").
  std::string label;
  //!< An optional consumer of stdout chunks, called on the process's pump thread. An ffmpeg
  //!< `-progress pipe:1` parser uses it to report progress without buffering the whole output.
  std::function<void(std::string_view)> onStdout;

  /** @return true when the program name and working directory are usable. */
  [[nodiscard]] bool validate(std::string* reason = nullptr) const;

  /** @return the command line quoted for a log; never used to start the process. */
  [[nodiscard]] std::string commandLineForLog() const;
};

/**
 * The outcome of one child process.
 *
 * `error` is set for a start failure, a timeout, a cancellation and a non-zero exit; `exitCode` is
 * the process's own status when it exited. `output` is the captured tail, which is what turns an
 * ffmpeg failure into a diagnosable log line instead of "exit code 1".
 */
struct MediaProcessResult {
  bool started = false;
  bool exited = false;
  bool timedOut = false;
  bool cancelled = false;
  bool killed = false;
  int32_t exitCode = -1;
  uint64_t capturedBytes = 0;
  std::string output;
  std::chrono::milliseconds duration{ 0 };
  MediaTaskError error;

  /** @return true when the process started, exited on its own and returned zero. */
  [[nodiscard]] bool ok() const noexcept {
    return started && exited && !timedOut && !cancelled && !killed && exitCode == 0 && error.ok();
  }
};

/**
 * A child process with an RAII lifetime, a timeout, cancellation and process-tree termination.
 *
 * ## Why a media framework owns this
 *
 * FFmpeg is usable either as a library (`coral/ffcodec`) or as a binary. The binary path is what a
 * transcoder needs for filters the linked build does not have, and it brings the problems a thread
 * pool cannot solve: a process that hangs on a broken stream, a decode that fills a pipe because
 * nobody reads it, a tree of helper processes that outlives its parent, and a zombie left behind when
 * the pool is torn down. This class handles them:
 *
 *  - **A deadline and an explicit kill.** `timeout` starts a watchdog; `terminate()` asks politely,
 *    then `kill()` kills the whole tree.
 *  - **A process tree, not a process.** On Windows the child is placed in a Job Object with
 *    `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, so killing the job kills every descendant and closing the
 *    handle kills them too. On POSIX the child calls `setpgid(0, 0)` and the kill targets `-pid`,
 *    the process group, which is what catches an ffmpeg tee that spawned its own children.
 *  - **No pipe deadlock.** Two pump threads read stdout and stderr continuously, so a child that
 *    writes a lot of diagnostics cannot block on a full pipe while the parent waits for it to exit.
 *  - **No zombie.** `waitFor()` and the destructor both reap; a destructor that finds the process
 *    alive kills it and waits for the exit.
 *  - **Cancellation.** A callback on the task's token kills the tree, so `MediaTaskContext`'s
 *    cancellation reaches the external process without the task polling anything.
 *
 * ## Threading
 *
 * One monitor thread plus one or two pump threads are started per process. The monitor owns the
 * platform wait and the deadline; the pumps own the pipes. `waitFor()` waits on a condition variable
 * that the monitor signals, so the caller does not need to poll. `onStdout` runs on the pump thread
 * and therefore must be thread-safe with respect to the task's own state.
 */
class MediaSubprocess final {
  public:
  /**
   * Starts @p options and returns the handle.
   *
   * @param options the program, arguments, pipes and deadline.
   * @param token   the task token; cancelling it terminates the process tree.
   * @param error   receives the reason when the process could not be started.
   * @return the process, or null.
   */
  static std::unique_ptr<MediaSubprocess> spawn(const MediaProcessOptions& options, const MediaCancelToken& token,
          MediaTaskError* error = nullptr);

  ~MediaSubprocess();

  MediaSubprocess(const MediaSubprocess&) = delete;
  MediaSubprocess& operator=(const MediaSubprocess&) = delete;
  MediaSubprocess(MediaSubprocess&&) = delete;
  MediaSubprocess& operator=(MediaSubprocess&&) = delete;

  /** @return true while the process has not exited. */
  [[nodiscard]] bool isRunning() const;

  /**
   * Waits for the process to exit.
   *
   * @param timeout how long to wait; 0 checks once without waiting.
   * @return true when the process has exited (successfully or not).
   */
  bool waitFor(std::chrono::milliseconds timeout);

  /** Waits without a deadline, which is what a task does after it wrote the last frame. */
  bool wait();

  /**
   * Asks the tree to terminate, then kills it when @p grace elapses.
   *
   * @return true when the process exited.
   */
  bool terminate(std::chrono::milliseconds grace);

  /**
   * Kills the whole process tree immediately.
   *
   * @return true when the process is no longer running after the call. Killing an already exited
   *         process succeeds, which makes cleanup paths idempotent.
   */
  bool kill();

  /** @return the exit code once the process exited, or -1. */
  [[nodiscard]] int32_t exitCode() const;

  /** @return the platform process identifier, for logs. */
  [[nodiscard]] uint64_t pid() const;

  /** @return how many stdout/stderr bytes were read. */
  [[nodiscard]] uint64_t capturedBytes() const;

  /** @return the captured tail of the output. */
  [[nodiscard]] std::string output() const;

  /** @return the options the process was started with. */
  [[nodiscard]] const MediaProcessOptions& options() const;

  /**
   * @return a snapshot of the outcome. Valid while the process is running too; `exited` is then false.
   */
  [[nodiscard]] MediaProcessResult result();

  private:
  class Impl;

  explicit MediaSubprocess(std::shared_ptr<Impl> impl);

  std::shared_ptr<Impl> mImpl;
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_SUBPROCESS_H
