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

#ifndef CORAL_EXECUTOR_MEDIA_CANCELLATION_H
#define CORAL_EXECUTOR_MEDIA_CANCELLATION_H

#include <coral/executor/MediaTaskTypes.h>

#include <cstdint>
#include <exception>
#include <functional>
#include <memory>

namespace coral {

/**
 * Thrown by a cancellation checkpoint when the owning task has been cancelled.
 *
 * A media task is a long, blocking operation, and C++ has no safe way to terminate a thread that is
 * inside a decoder or a syscall. Cancellation is therefore *cooperative*: the executor flags the
 * token, kills the child processes the task started, wakes every wait the framework owns, and the
 * task leaves `run()` by throwing this exception at its next `throwIfCancelled()` / `checkpoint()`
 * call. The executor catches it and reports `kCancelled` (or `kTimedOut`). The alternative — killing
 * the thread — would free buffers a decoder still writes to, which is a crash rather than a cancel.
 *
 * A task that never returns is a task that ignores the token; the executor's shutdown has a hard
 * deadline and logs it, but it cannot preempt arbitrary user code.
 */
class MediaCancelledException final : public std::exception {
  public:
  explicit MediaCancelledException(MediaCancelReason reason) noexcept
          : mReason(reason) {}

  [[nodiscard]] const char* what() const noexcept override;

  [[nodiscard]] MediaCancelReason reason() const noexcept { return mReason; }

  private:
  MediaCancelReason mReason;
};

/**
 * A shared cancellation flag with notification callbacks.
 *
 * The token is a *value* that shares one state: copying it is cheap and both copies observe the same
 * cancellation. The first `cancel()` wins and defines the reason, which is why a user cancel that
 * races a shutdown is reported as `kUserRequested` rather than `kShutdown`.
 *
 * A callback runs on the thread that calls `cancel()`, outside the token's lock, and must be cheap
 * and non-blocking: the callers are `MediaThreadPoolExecutor::cancel()`, a deadline watchdog and the
 * shutdown path, and a callback that blocks delays all of them. A callback registered after the token
 * is already cancelled runs immediately, on the registering thread.
 *
 * The token is the mechanism by which cancellation reaches the resources a task cannot observe from
 * its own thread: a child process registers a callback that kills the process, and a resource
 * acquisition registers one that wakes its wait.
 */
class MediaCancelToken final {
  public:
  using CallbackId = uint64_t;
  using Callback = std::function<void(MediaCancelReason reason)>;

  /** Creates a live token that has not been cancelled. */
  MediaCancelToken();

  /**
   * Creates a token that is already cancelled, for a task that is refused before it runs.
   *
   * @param reason the cancellation reason the task observes.
   */
  explicit MediaCancelToken(MediaCancelReason reason);

  MediaCancelToken(const MediaCancelToken&) = default;
  MediaCancelToken& operator=(const MediaCancelToken&) = default;
  MediaCancelToken(MediaCancelToken&&) noexcept = default;
  MediaCancelToken& operator=(MediaCancelToken&&) noexcept = default;

  /** @return true once `cancel()` has been called on any copy. */
  [[nodiscard]] bool isCancelled() const noexcept;

  /** @return the reason of the first `cancel()`, or `kNone`. */
  [[nodiscard]] MediaCancelReason reason() const noexcept;

  /**
   * Throws `MediaCancelledException` when the token is cancelled.
   *
   * This is the checkpoint a task calls between media units: after a packet is demuxed, after a
   * frame is decoded, before a write. The check is one atomic load on the fast path.
   */
  void throwIfCancelled() const;

  /**
   * Registers a callback invoked on cancellation.
   *
   * @param callback invoked once, outside the token's lock. Ignored when empty.
   * @return an identifier for `removeCallback()`, or 0 when the callback was invoked immediately
   *         because the token was already cancelled.
   */
  CallbackId addCallback(Callback callback) const;

  /**
   * Removes a callback.
   *
   * Idempotent: a callback that has already run, an unknown identifier and 0 are ignored. The call
   * does not wait for a callback that is running on another thread; such a callback must tolerate
   * the owner being destroyed after it returns (capture a `weak_ptr`, not a raw pointer).
   */
  void removeCallback(CallbackId id) const;

  /**
   * Cancels the token and invokes its callbacks. Thread-safe.
   *
   * @return true when this call was the one that cancelled the token.
   */
  bool cancel(MediaCancelReason reason);

  private:
  struct State;

  explicit MediaCancelToken(std::shared_ptr<State> state);

  std::shared_ptr<State> mState;
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_CANCELLATION_H
