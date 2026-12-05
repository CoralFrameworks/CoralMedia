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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_CONTROL_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_CONTROL_H

#include <coral/executor/MediaCancellation.h>
#include <coral/executor/MediaTask.h>
#include <coral/executor/MediaTaskHandle.h>
#include <coral/executor/MediaTaskTypes.h>

#include <coral/core/task/AtomicWait.h>
#include <coral/core/task/Mutex.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace coral {

/**
 * The shared state behind a `MediaTaskHandle`.
 *
 * One control block exists per logical task (not per attempt): a retry keeps the same handle, the same
 * id and the same cancel token, so an idempotency key stays merged while the task backs off. The
 * executor is the only writer of the state machine and the result; a handle may request cancellation
 * and read, and a waiter parks on an `EventCounter`.
 *
 * ## Locking
 *
 * The state and the progress are atomics because they are read on every snapshot and on the wait fast
 * path. The timeline and the result are guarded by `mMutex` because they are multi-field structures
 * that a reader must see coherently; the result is written before the terminal state is stored with
 * release semantics, so a waiter that observes the terminal state observes the full result.
 *
 * `complete()` signals every waiter after the state store. `waitFor()` re-checks the state after
 * reading the event sequence (and vice versa), which is the standard ordering that makes a wake-up
 * that races the wait harmless.
 */
class MediaTaskControl final : public std::enable_shared_from_this<MediaTaskControl> {
  public:
  using CancelHook = std::function<void(MediaCancelReason reason)>;
  using CompletionCallback = std::function<void(const MediaTaskResult& result)>;

  MediaTaskControl(MediaTaskSpec spec, MediaTaskRef task, std::string id, MediaCancelToken token);

  MediaTaskControl(const MediaTaskControl&) = delete;
  MediaTaskControl& operator=(const MediaTaskControl&) = delete;

  [[nodiscard]] const std::string& id() const noexcept { return mId; }

  [[nodiscard]] const MediaTaskSpec& spec() const noexcept { return mSpec; }

  [[nodiscard]] const MediaTaskRef& task() const noexcept { return mTask; }

  [[nodiscard]] MediaTaskLane lane() const noexcept { return mSpec.resolveLane(); }

  /** @return the tenant key the queue and the quota use: the tenant id, or `_default`. */
  [[nodiscard]] std::string tenantKey() const;

  [[nodiscard]] MediaCancelToken& token() noexcept { return mToken; }

  [[nodiscard]] const MediaCancelToken& token() const noexcept { return mToken; }

  [[nodiscard]] MediaTaskState state() const noexcept { return mState.load(std::memory_order_acquire); }

  void setState(MediaTaskState state) noexcept { mState.store(state, std::memory_order_release); }

  [[nodiscard]] bool isTerminal() const noexcept { return coral::isTerminal(state()); }

  /** @return true when this call cancelled the token. */
  bool cancel(MediaCancelReason reason);

  /**
   * Installs the executor's cancellation route.
   *
   * A handle's `cancel()` has to do more than flag the token: a task that is still queued has to
   * leave the queue instead of waiting for a worker to pop it and discard it. The hook is that
   * route; it is set once at admission and invoked once, after the token flips.
   */
  void setCancelHook(CancelHook hook);

  [[nodiscard]] uint32_t attempts() const noexcept { return mAttempts.load(std::memory_order_relaxed); }

  void setAttempts(uint32_t attempts) noexcept { mAttempts.store(attempts, std::memory_order_relaxed); }

  /** Marks the task as entering a queue or a delay. */
  void markQueued(std::chrono::steady_clock::time_point now);

  /** Marks the task as leaving the queue for an attempt. */
  void markAttemptStarted(uint32_t attempt, std::chrono::steady_clock::time_point now);

  /** Marks the end of the current attempt, accumulating its execution time. */
  void markAttemptFinished(std::chrono::steady_clock::time_point now);

  /** Records the current attempt's deadline. */
  void setDeadline(std::optional<std::chrono::steady_clock::time_point> deadline);

  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> deadline() const;

  /** Sets the worker thread that runs the attempt, for self-wait detection. */
  void setRunningThread(std::thread::id id);

  void clearRunningThread();

  [[nodiscard]] bool isRunningOnCurrentThread() const;

  /** Updates the progress and its message. Never regresses. */
  void setProgress(double fraction, std::string message);

  [[nodiscard]] double progress() const noexcept { return mProgress.load(std::memory_order_relaxed); }

  /** Stores the final result, publishes the terminal state, wakes every waiter and runs callbacks. */
  void complete(MediaTaskResult result);

  /**
   * Registers a callback invoked once when the task reaches a terminal state.
   *
   * A callback registered after completion runs immediately on the registering thread. Before
   * completion it runs on the thread that completes the task, after the state is published.
   */
  void addCompletionCallback(CompletionCallback callback);

  [[nodiscard]] MediaTaskResult result() const;

  [[nodiscard]] MediaTaskTimeline timeline() const;

  [[nodiscard]] MediaTaskSnapshot snapshot() const;

  [[nodiscard]] bool waitFor(std::chrono::milliseconds timeout) const;

  [[nodiscard]] bool wait() const;

  /** @return the wall-clock submission time in milliseconds since the epoch. */
  [[nodiscard]] int64_t createdEpochMs() const noexcept { return mCreatedEpochMs.load(std::memory_order_relaxed); }

  private:
  [[nodiscard]] MediaTaskTimeline timelineLocked(std::chrono::steady_clock::time_point now) const;
  [[nodiscard]] double progressLocked() const;

  MediaTaskSpec mSpec;
  MediaTaskRef mTask;
  std::string mId;
  MediaCancelToken mToken;

  mutable coral::Mutex mMutex;
  MediaTaskTimeline mTimeline;
  MediaTaskResult mResult;
  bool mResultReady = false;
  std::thread::id mRunningThread;
  std::optional<std::chrono::steady_clock::time_point> mAttemptStart;
  std::chrono::steady_clock::time_point mQueueEntered;
  std::optional<std::chrono::steady_clock::time_point> mDeadline;
  CancelHook mCancelHook;
  std::vector<CompletionCallback> mCompletionCallbacks;

  std::atomic<MediaTaskState> mState{ MediaTaskState::kCreated };
  std::atomic<uint32_t> mAttempts{ 0 };
  std::atomic<double> mProgress{ 0.0 };
  std::atomic<int64_t> mCreatedEpochMs{ 0 };

  mutable coral::EventCounter mCompleted;
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_CONTROL_H
