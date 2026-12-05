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

#ifndef CORAL_EXECUTOR_MEDIA_RESOURCE_POOL_H
#define CORAL_EXECUTOR_MEDIA_RESOURCE_POOL_H

#include <coral/executor/MediaCancellation.h>
#include <coral/executor/MediaTaskTypes.h>

#include <chrono>
#include <functional>
#include <memory>

namespace coral {

class MediaResourcePool;

/**
 * An RAII reservation of executor resources.
 *
 * The lease is movable and not copyable, and its destructor returns every unit it holds. That is the
 * RAII contract the executor relies on: the lease lives in the `MediaTaskContext`, so a task that
 * returns, throws, is cancelled or is abandoned by a bug still releases its GPU device, process
 * slots, memory and temp disk when its context is destroyed.
 *
 * A default-constructed lease is empty and safe to destroy. `release()` is idempotent so a task that
 * wants to hand a process slot back before it finishes (while it still holds the memory) can do so.
 */
class MediaResourceLease final {
  public:
  MediaResourceLease() = default;
  ~MediaResourceLease();

  MediaResourceLease(const MediaResourceLease&) = delete;
  MediaResourceLease& operator=(const MediaResourceLease&) = delete;

  MediaResourceLease(MediaResourceLease&& other) noexcept;
  MediaResourceLease& operator=(MediaResourceLease&& other) noexcept;

  /** @return true when the lease still holds its reservation. */
  [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(mReleaser); }

  /** @return the units this lease reserved. */
  [[nodiscard]] const MediaResourceRequest& request() const noexcept { return mRequest; }

  /** Returns the reservation now. Idempotent. */
  void release() noexcept;

  private:
  friend class MediaResourcePool;

  MediaResourceLease(MediaResourceRequest request, std::function<void(const MediaResourceRequest&)> releaser);

  MediaResourceRequest mRequest;
  std::function<void(const MediaResourceRequest&)> mReleaser;
};

/**
 * The quota that every lane shares.
 *
 * ## Why one pool instead of one semaphore per resource
 *
 * A transcode holds a process slot and a GPU unit at the same time. Acquiring them one at a time
 * with independent semaphores deadlocks as soon as two tasks take them in different orders, and
 * rolling a partial acquisition back is easy to get wrong. This pool checks and reserves every
 * requested unit under one lock, so an acquisition either takes all of them or takes none, and there
 * is no lock ordering to reason about. The waiting is done on one condition variable that a release
 * and a cancellation both signal.
 *
 * ## Cancellation
 *
 * `acquire()` registers a callback on the task's token that wakes the wait; a task cancelled while
 * it waits for a GPU device returns immediately instead of waiting out its deadline. A task that is
 * cancelled after the reservation but before it runs sees its lease released by the context.
 *
 * ## Dynamic limits
 *
 * `setLimits()` is what a configuration change calls. Shrinking below the current usage is allowed:
 * no reservation is revoked, and no new one is admitted until usage falls below the new limit. That
 * is the only safe answer, because revoking a device from a running encoder would corrupt its
 * output.
 */
class MediaResourcePool final {
  public:
  explicit MediaResourcePool(const MediaResourceLimits& limits);
  ~MediaResourcePool();

  MediaResourcePool(const MediaResourcePool&) = delete;
  MediaResourcePool& operator=(const MediaResourcePool&) = delete;
  MediaResourcePool(MediaResourcePool&&) = delete;
  MediaResourcePool& operator=(MediaResourcePool&&) = delete;

  /**
   * Takes the reservation if every unit is free right now.
   *
   * @return true when @p lease received the reservation.
   */
  [[nodiscard]] bool tryAcquire(const MediaResourceRequest& request, MediaResourceLease* lease) const;

  /**
   * Waits until every requested unit is free, then takes the reservation.
   *
   * The wait honours the token and the deadline, whichever comes first. A request that can never fit
   * the limits fails immediately with `kResourceExhausted` rather than waiting for a limit change.
   *
   * @param request  the units to reserve.
   * @param deadline the latest point to wait until; `steady_clock::time_point::max()` waits forever.
   * @param token    the task's cancellation token.
   * @param lease    receives the reservation on success.
   * @param error    receives the reason when the call fails.
   * @return true when @p lease holds the reservation.
   */
  [[nodiscard]] bool acquire(const MediaResourceRequest& request, std::chrono::steady_clock::time_point deadline,
          const MediaCancelToken& token, MediaResourceLease* lease, MediaTaskError* error = nullptr) const;

  /** @return the units currently reserved and the current limits. */
  [[nodiscard]] MediaResourceUsage usage() const;

  /** Replaces the limits. Existing reservations are preserved; see the class comment. */
  void setLimits(const MediaResourceLimits& limits);

  /** @return true when @p request fits the limits, whether or not it fits the current usage. */
  [[nodiscard]] bool fits(const MediaResourceRequest& request) const;

  /**
   * Releases every waiter with `kResourceExhausted` and refuses new acquisitions. Called by the
   * executor's shutdown; a lease that is already held remains valid.
   */
  void shutdown();

  private:
  class Impl;
  std::shared_ptr<Impl> mImpl;
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_RESOURCE_POOL_H
