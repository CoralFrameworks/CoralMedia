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

#ifndef CORAL_EXECUTOR_MEDIA_TASK_H
#define CORAL_EXECUTOR_MEDIA_TASK_H

#include <coral/executor/MediaCancellation.h>
#include <coral/executor/MediaResourcePool.h>
#include <coral/executor/MediaSubprocess.h>
#include <coral/executor/MediaTaskTypes.h>
#include <coral/executor/MediaTempWorkspace.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace coral {

struct MediaTaskContextInit;
class MediaTaskContext;

/**
 * The interface a media task implements.
 *
 * A task is the unit of work: a transcode, a remux, a thumbnail extraction, an upload. It is handed
 * a `MediaTaskContext` that carries its metadata, its cancellation token, its resource reservations,
 * its temporary directory and its child processes. The task does not own a thread, does not know
 * which lane it runs in and must not start threads of its own for work the executor can schedule.
 *
 * ## The contract
 *
 *  - `run()` is called on a worker thread, once per attempt. It must be **re-runnable**: a retry calls
 *    it again on the same object, so it must not consume state that the next attempt needs.
 *  - It must be **cancellable**: call `context.throwIfCancelled()` (or `checkpoint()`) between media
 *    units. The framework cannot preempt a thread that ignores the token.
 *  - It must report by return value or by throwing `MediaTaskException`; an arbitrary exception is
 *    caught and reported as a non-retryable `kTaskException`.
 *  - It must not throw from its destructor and must release its own non-framework resources before
 *    `run()` returns. The context releases the resources the framework owns.
 *
 * `onCancel()` is invoked on the thread that requested cancellation, which may be an application
 * thread, the deadline watchdog or the shutdown path. It is for waking a task-specific wait; the
 * framework's own waits (child processes, resource acquisition) are already woken by the token.
 */
class MediaTask {
  public:
  virtual ~MediaTask() = default;

  MediaTask(const MediaTask&) = delete;
  MediaTask& operator=(const MediaTask&) = delete;

  /**
   * Runs one attempt.
   *
   * @param context the task's execution context. Valid only until this call returns.
   * @return the attempt's result. Returning a failure whose error is retryable lets the executor's
   *         retry policy run another attempt.
   */
  virtual MediaTaskResult run(MediaTaskContext& context) = 0;

  /**
   * Observes a cancellation request.
   *
   * Called at most once per attempt, outside the executor's locks. The default does nothing.
   */
  virtual void onCancel(MediaCancelReason reason) { (void) reason; }

  /** @return a short description for logs and the dead letter queue. */
  [[nodiscard]] virtual std::string describe() const { return {}; }

  protected:
  MediaTask() = default;
};

/** A shared, immutable task reference the executor and its queues copy freely. */
using MediaTaskRef = std::shared_ptr<MediaTask>;

/**
 * The per-attempt execution context of a media task.
 *
 * ## Ownership and RAII
 *
 * The context owns everything the framework granted the task: the resource lease, the temp
 * workspace, the child processes and the cleanup stack. Its destructor is the single place that
 * returns them, in reverse order of acquisition, and it runs on every exit path because the executor
 * constructs the context on the worker's stack. That is what makes a cancelled transcode release its
 * GPU device and delete its partial output without the task remembering to.
 *
 * ## What the task may do
 *
 * - query its metadata, priority, lane, attempt and remaining time;
 * - checkpoint for cancellation between media units;
 * - report progress, which reaches the handle, the metrics and the observers;
 * - create a temp workspace, spawn child processes, and register cleanups;
 * - sleep in a way a cancel can interrupt.
 *
 * It may not keep the context beyond `run()`: every reference is invalidated when the call returns.
 *
 * ## Threading of the context
 *
 * The context belongs to the attempt. Its containers (`workspace()`, `spawnProcess()`,
 * `addCleanup()`) are not internally synchronized and must be used from the thread that runs `run()`.
 * `reportProgress()`, `isCancelled()` and the cancellation token are safe from any thread, which is
 * what lets a subprocess output pump report progress while the task itself is blocked.
 */
class MediaTaskContext final {
  public:
  /**
   * Destroys the context.
   *
   * Runs the cleanup stack in reverse order, kills and reaps child processes, removes the workspace
   * and releases the resource lease. Never throws. A cleanup that throws is logged and ignored.
   */
  ~MediaTaskContext();

  MediaTaskContext(const MediaTaskContext&) = delete;
  MediaTaskContext& operator=(const MediaTaskContext&) = delete;
  MediaTaskContext(MediaTaskContext&&) = delete;
  MediaTaskContext& operator=(MediaTaskContext&&) = delete;

  /** @return the task's metadata. */
  [[nodiscard]] const MediaTaskMetadata& metadata() const noexcept;

  /** @return the complete specification the task was submitted with. */
  [[nodiscard]] const MediaTaskSpec& spec() const noexcept;

  /** @return the lane the task runs in. */
  [[nodiscard]] MediaTaskLane lane() const noexcept;

  /** @return the attempt number, 1 based. */
  [[nodiscard]] uint32_t attempt() const noexcept;

  /** @return true once cancellation has been requested. */
  [[nodiscard]] bool isCancelled() const noexcept;

  /** @return the cancellation reason, or `kNone`. */
  [[nodiscard]] MediaCancelReason cancelReason() const noexcept;

  /** @return the task's cancellation token, for passing to framework-owned operations. */
  [[nodiscard]] const MediaCancelToken& cancelToken() const noexcept;

  /**
   * Throws `MediaCancelledException` when cancellation has been requested.
   *
   * The checkpoint to call after every packet, frame or chunk. It is an atomic load when not
   * cancelled.
   */
  void throwIfCancelled() const;

  /** @return true when the task was cancelled, for a task that prefers a branch to an exception. */
  [[nodiscard]] bool checkpoint() const noexcept { return isCancelled(); }

  /**
   * @return the end of this attempt's deadline, or an empty optional when the task has none.
   *
   * This is the earlier of the execution timeout and the total timeout, both measured on the steady
   * clock.
   */
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> deadline() const noexcept;

  /**
   * @return the time left before `deadline()`, clamped at zero; a very large value when there is no
   *         deadline.
   */
  [[nodiscard]] std::chrono::milliseconds remainingTime() const noexcept;

  /**
   * Sleeps for @p duration, waking early on cancellation.
   *
   * @return false when the sleep ended because the task was cancelled, true when the full duration
   *         elapsed.
   */
  [[nodiscard]] bool sleepFor(std::chrono::milliseconds duration);

  /**
   * Reports progress.
   *
   * @param fraction the progress in `[0, 1]`; values outside are clamped. Progress never goes
   *                 backwards, so a retry's lower fraction does not regress the handle.
   * @param message  an optional stage description ("muxing", "uploading 40%").
   * @return false when the task has been cancelled, which lets the caller combine the report and the
   *         checkpoint in one call.
   */
  bool reportProgress(double fraction, std::string message = {});

  /**
   * @return the task's temporary workspace, created on first use.
   *
   * @throws MediaTaskException with `kResourceExhausted` or `kIoFailure` when the directory cannot be
   *         created.
   */
  [[nodiscard]] MediaTempWorkspace& workspace();

  /**
   * Starts a child process that is owned by this context.
   *
   * The process is registered for cancellation and is killed and reaped when the context is
   * destroyed, so a task never leaks an ffmpeg. The returned pointer stays valid until the context
   * is destroyed.
   *
   * @param options the program and its arguments.
   * @param error   receives the reason when the process cannot start.
   * @return the process, or null.
   */
  [[nodiscard]] MediaSubprocess* spawnProcess(const MediaProcessOptions& options, MediaTaskError* error = nullptr);

  /**
   * Registers a cleanup that runs when the context is destroyed, before the framework releases the
   * workspace and the lease.
   *
   * Cleanups run in reverse registration order, which lets a task close a sink before deleting the
   * file it wrote. @p name is for the log. Calling this after the context started its teardown, or
   * with an empty function, is ignored.
   */
  void addCleanup(std::string name, std::function<void()> cleanup);

  /** @return the number of child processes the task has started. */
  [[nodiscard]] std::size_t processCount() const noexcept;

  private:
  friend class MediaThreadPoolExecutor;
  friend std::unique_ptr<MediaTaskContext> createMediaTaskContext(MediaTaskContextInit init);

  class Impl;

  explicit MediaTaskContext(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> mImpl;
};

/**
 * @return a context built from @p init, for the executor's internal use.
 *
 * Declared here because the context's constructor is private; defined in the executor module.
 */
[[nodiscard]] std::unique_ptr<MediaTaskContext> createMediaTaskContext(MediaTaskContextInit init);

/**
 * A task backed by a callable.
 *
 * This is the adapter for work that does not need a class: a lambda that runs a transcode, a test
 * body, a callback. The callable is invoked once per attempt and must obey the contract of
 * `MediaTask::run()`.
 */
class MediaFunctionTask final : public MediaTask {
  public:
  using Handler = std::function<MediaTaskResult(MediaTaskContext&)>;

  explicit MediaFunctionTask(Handler handler, std::string description = {});

  MediaTaskResult run(MediaTaskContext& context) override;

  [[nodiscard]] std::string describe() const override;

  private:
  Handler mHandler;
  std::string mDescription;
};

/** @return a task that runs @p handler. */
[[nodiscard]] MediaTaskRef makeMediaTask(MediaFunctionTask::Handler handler, std::string description = {});

/**
 * @return a task that runs @p action and reports success when it returns and failure when it throws.
 *
 * The shape a fire-and-forget callback uses; the result carries no progress, so a caller that wants
 * progress uses `MediaFunctionTask`.
 */
[[nodiscard]] MediaTaskRef makeMediaTaskAction(std::function<void(MediaTaskContext&)> action,
        std::string description = {});

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_TASK_H
