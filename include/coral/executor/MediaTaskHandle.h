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

#ifndef CORAL_EXECUTOR_MEDIA_TASK_HANDLE_H
#define CORAL_EXECUTOR_MEDIA_TASK_HANDLE_H

#include <coral/executor/MediaCancellation.h>
#include <coral/executor/MediaTaskTypes.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace coral {

class MediaTaskControl;
struct MediaTaskHandleAccess;

/**
 * A copyable, type-erased handle to a submitted task.
 *
 * The handle is the application's view of the work: it reports the state, the progress and the
 * timeline, it cancels, and it waits. Every copy shares one control block, so passing the handle to a
 * completion callback, storing it in a map for `cancel(taskId)` and returning it to the caller are all
 * the same object.
 *
 * ## Waiting does not own the task
 *
 * A handle does not keep the executor alive: destroying the executor cancels the tasks, and a handle
 * outliving it reports `kCancelled` with the shutdown reason rather than a dangling reference. It does
 * keep the *result* alive, because the control block is reference counted, so a caller may collect
 * handles and read their results later.
 *
 * ## Deadlock
 *
 * `wait()` blocks until the task finishes. Calling it from the task's own `run()` returns immediately
 * with false, because a task cannot wait for itself. Waiting from a worker of the same executor for a
 * task that is queued behind it can deadlock a saturated pool; the executor exposes
 * `MediaThreadPoolExecutor::isExecutorWorkerThread()` so a task can react, and the recommended shape is
 * to submit the follow-up work rather than block on it.
 */
class MediaTaskHandle final {
  public:
  /** Creates an empty handle. `valid()` is false and every accessor returns a harmless default. */
  MediaTaskHandle() = default;
  ~MediaTaskHandle() = default;

  MediaTaskHandle(const MediaTaskHandle&) = default;
  MediaTaskHandle& operator=(const MediaTaskHandle&) = default;
  MediaTaskHandle(MediaTaskHandle&&) noexcept = default;
  MediaTaskHandle& operator=(MediaTaskHandle&&) noexcept = default;

  /** @return true when the handle refers to a submitted task. */
  [[nodiscard]] bool valid() const noexcept;

  /** @return true when the handle refers to a submitted task. */
  [[nodiscard]] explicit operator bool() const noexcept { return valid(); }

  /** @return the task identifier, or an empty string for an empty handle. */
  [[nodiscard]] std::string id() const;

  /** @return the specification the task was submitted with. */
  [[nodiscard]] const MediaTaskSpec& spec() const;

  /** @return the current state. */
  [[nodiscard]] MediaTaskState state() const;

  /** @return the lane the task runs in. */
  [[nodiscard]] MediaTaskLane lane() const;

  /** @return the latest progress in `[0, 1]`. */
  [[nodiscard]] double progress() const;

  /** @return a copy of the task's timeline. */
  [[nodiscard]] MediaTaskTimeline timeline() const;

  /** @return a detached snapshot suitable for a report, a log line or an observer callback. */
  [[nodiscard]] MediaTaskSnapshot snapshot() const;

  /** @return true when the task will not run again. */
  [[nodiscard]] bool isDone() const;

  /**
   * Requests cancellation.
   *
   * The request reaches the task's token immediately, which kills its child processes and wakes its
   * framework-owned waits. A task that has not started yet leaves its queue at once and finishes as
   * `kCancelled`; a running task becomes terminal when it observes the token and returns, because the
   * framework cannot preempt arbitrary code.
   *
   * @return false when the task had already finished.
   */
  bool cancel(MediaCancelReason reason = MediaCancelReason::kUserRequested);

  /** The callback type a completion listener registers. */
  using CompletionCallback = std::function<void(const MediaTaskResult& result)>;

  /**
   * Registers a callback invoked once when the task reaches a terminal state.
   *
   * The callback runs on the thread that completes the task: a lane worker for a normal finish, the
   * scheduler for a queue timeout, or the cancelling thread for a queued task that leaves the queue.
   * It is not the dispatcher, so a callback that calls the executor must not block. A callback
   * registered after completion runs immediately on the registering thread.
   *
   * This is the per-task "completion callback" form; `MediaExecutorObserver` is the global form and
   * is the right one for a metrics backend.
   */
  void onComplete(CompletionCallback callback) const;

  /**
   * Blocks until the task reaches a terminal state.
   *
   * @return false when called from the task's own thread (waiting for itself).
   */
  bool wait() const;

  /**
   * Blocks until the task reaches a terminal state or @p timeout elapses.
   *
   * @return true when the task finished, false on timeout or when called from the task's own thread.
   */
  bool waitFor(std::chrono::milliseconds timeout) const;

  /**
   * @return the result as it stands.
   *
   * Before the task finishes the state is the current one and the timing fields are partial; a caller
   * that needs the final result calls `wait()` first. `tryResult()` makes that distinction explicit.
   */
  [[nodiscard]] MediaTaskResult result() const;

  /**
   * @return the final result, or an empty optional while the task is still in flight.
   */
  [[nodiscard]] std::optional<MediaTaskResult> tryResult() const;

  private:
  friend class MediaThreadPoolExecutor;
  friend struct MediaTaskHandleAccess;

  explicit MediaTaskHandle(std::shared_ptr<MediaTaskControl> control);

  std::shared_ptr<MediaTaskControl> mControl;
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_TASK_HANDLE_H
