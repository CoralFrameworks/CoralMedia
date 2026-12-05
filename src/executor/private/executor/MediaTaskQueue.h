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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_QUEUE_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_QUEUE_H

#include <coral/executor/MediaTask.h>
#include <coral/executor/MediaTaskHandle.h>
#include <coral/executor/MediaTaskTypes.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace coral {

/**
 * A queued task, as the lane queue stores it.
 *
 * The task and the handle are both kept: the handle gives the queue the metadata and the state, the
 * task pointer is what the worker hands to `run()`. `sequence` orders equal priorities for the
 * diagnostics and the tests; `deadline` is the earliest of the queue timeout and the total timeout,
 * computed once at enqueue so the expiry scan is a comparison rather than a clock conversion.
 */
struct MediaQueuedTask {
  MediaTaskHandle handle;
  MediaTaskRef task;
  std::chrono::steady_clock::time_point enqueuedAt;
  std::optional<std::chrono::steady_clock::time_point> deadline;
  uint64_t sequence = 0;
  bool removed = false;
};

/**
 * The bounded scheduling queue of one lane.
 *
 * ## Ordering
 *
 * Tasks are ordered by priority first, then round-robin across tenants. The two-level order is a
 * deliberate choice over a single global FIFO: a strict FIFO lets one tenant's 500 background
 * remuxes delay another tenant's first-frame thumbnail, while a strict per-tenant share would let
 * background work outrank a `kCritical` seek. Priority is the operator's lever; tenant fairness is
 * the mechanism that keeps one tenant from turning its own priority into everyone's latency.
 *
 * ## Bounded
 *
 * The queue has a hard capacity and `tryPush()` reports the bound instead of growing. The caller (the
 * lane) applies its rejection policy, which is where the decision belongs.
 *
 * ## Not thread-safe
 *
 * Every method must be called with the owning lane's mutex held. The queue holds no lock of its own so
 * that a pop, a push and a capacity change are one critical section together with the worker count the
 * lane maintains beside it.
 *
 * ## Removal
 *
 * A queued task can be cancelled, evicted by `kDiscardOldest`, or timed out. Removal marks the node and
 * erases its index entry, so the accounting is immediate while the node waits in its deque to be
 * skipped by the next `pop()`. This keeps cancellation O(1) instead of a scan of the queue.
 */
class MediaTaskQueue final {
  public:
  explicit MediaTaskQueue(std::size_t capacity);

  /**
   * Appends @p item.
   *
   * @return false when the queue is at capacity. The item is not consumed in that case.
   */
  bool tryPush(MediaQueuedTask item);

  /**
   * Takes the highest-priority, fairest task.
   *
   * @return the task, or an empty optional when the queue holds nothing runnable.
   */
  std::optional<MediaQueuedTask> pop();

  /**
   * Marks the task with @p taskId as removed.
   *
   * @return the removed handle, or an empty optional when it is not queued.
   */
  std::optional<MediaTaskHandle> remove(const std::string& taskId);

  /**
   * Removes every task of @p tenantId.
   *
   * @param removed receives the handles in queue order.
   * @return how many tasks were removed.
   */
  std::size_t removeTenant(const std::string& tenantId, std::vector<MediaTaskHandle>* removed);

  /**
   * Removes the task that has waited the longest, whatever its priority.
   *
   * This is the eviction of `MediaRejectPolicy::kDiscardOldest`: the policy trades the oldest work for
   * the newest because the newest is what the caller just asked for. The queue scans its tenants,
   * which is acceptable because the policy is rare and the queue is bounded.
   *
   * @return the evicted handle, or an empty optional when the queue is empty.
   */
  std::optional<MediaTaskHandle> removeOldest();

  /** Removes every queued task, for a shutdown. */
  std::vector<MediaTaskHandle> removeAll();

  /**
   * Removes the tasks whose queue or total deadline has passed.
   *
   * @return the expired handles in queue order.
   */
  std::vector<MediaTaskHandle> removeExpired(std::chrono::steady_clock::time_point now);

  /** @return the number of live queued tasks. */
  [[nodiscard]] std::size_t size() const noexcept { return mSize; }

  /** @return the configured capacity. */
  [[nodiscard]] std::size_t capacity() const noexcept { return mCapacity; }

  /**
   * Changes the capacity.
   *
   * A shrink below the current size does not evict anything: the queue refuses pushes until it drains
   * under the new bound, which is the only behaviour that cannot lose a task.
   */
  void setCapacity(std::size_t capacity) noexcept { mCapacity = capacity; }

  /** @return true when no live task is queued. */
  [[nodiscard]] bool empty() const noexcept { return mSize == 0; }

  /** @return the age of the oldest live task, or 0 when empty. */
  [[nodiscard]] std::chrono::milliseconds oldestWait(std::chrono::steady_clock::time_point now) const;

  /** @return up to @p limit snapshots, highest priority first. */
  void collectSnapshots(std::vector<MediaTaskSnapshot>& out, std::size_t limit) const;

  /** @return how many tasks have ever been pushed, for the tests and diagnostics. */
  [[nodiscard]] uint64_t pushedTotal() const noexcept { return mPushedTotal; }

  private:
  struct Node {
    MediaQueuedTask task;
  };

  struct TenantQueue {
    std::deque<std::shared_ptr<Node>> nodes;
    std::size_t live = 0;
  };

  struct Bucket {
    std::unordered_map<std::string, TenantQueue> tenants;
    //!< The tenant order of the round robin. Entries become stale when a tenant drains; the cursor
    //!< skips them and the bucket compacts when the stale count is worth the rebuild.
    std::vector<std::string> ring;
    std::size_t cursor = 0;
    std::size_t stale = 0;
    std::size_t live = 0;
  };

  [[nodiscard]] static std::size_t priorityIndex(MediaTaskPriority priority) noexcept;
  void compactIfNeeded(Bucket& bucket);
  void compact(Bucket& bucket);

  std::array<Bucket, kMediaTaskPriorityCount> mBuckets;
  std::unordered_map<std::string, std::weak_ptr<Node>> mIndex;
  std::size_t mCapacity;
  std::size_t mSize = 0;
  uint64_t mSequence = 0;
  uint64_t mPushedTotal = 0;
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_QUEUE_H
