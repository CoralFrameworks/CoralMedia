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

#include "private/executor/MediaTaskQueue.h"

#include <algorithm>
#include <utility>

namespace coral {
namespace {

constexpr const char* kDefaultTenant = "_default";

[[nodiscard]] std::string tenantKeyOf(const MediaTaskSpec& spec) {
  return spec.metadata.tenantId.empty() ? std::string(kDefaultTenant) : spec.metadata.tenantId;
}

} // namespace anonymous

MediaTaskQueue::MediaTaskQueue(const std::size_t capacity)
        : mCapacity(capacity == 0 ? 1 : capacity) {}

std::size_t MediaTaskQueue::priorityIndex(const MediaTaskPriority priority) noexcept {
  const auto value = static_cast<std::size_t>(priority);
  return value < kMediaTaskPriorityCount ? value : kMediaTaskPriorityCount - 1;
}

bool MediaTaskQueue::tryPush(MediaQueuedTask item) {
  if (mSize >= mCapacity) {
    return false;
  }

  const MediaTaskSpec& spec = item.handle.spec();
  const std::string tenant = tenantKeyOf(spec);
  const std::size_t index = priorityIndex(spec.priority);
  Bucket& bucket = mBuckets[index];

  item.sequence = ++mSequence;
  auto node = std::make_shared<Node>();
  node->task = std::move(item);

  auto tenantIt = bucket.tenants.find(tenant);
  if (tenantIt == bucket.tenants.end()) {
    tenantIt = bucket.tenants.emplace(tenant, TenantQueue{}).first;
    bucket.ring.push_back(tenant);
  }
  tenantIt->second.nodes.push_back(std::move(node));
  tenantIt->second.live++;
  bucket.live++;
  mSize++;
  mPushedTotal++;

  const std::string id = tenantIt->second.nodes.back()->task.handle.id();
  mIndex[id] = tenantIt->second.nodes.back();
  return true;
}

std::optional<MediaQueuedTask> MediaTaskQueue::pop() {
  for (std::size_t index = kMediaTaskPriorityCount; index-- > 0;) {
    Bucket& bucket = mBuckets[index];
    if (bucket.live == 0 || bucket.ring.empty()) {
      continue;
    }

    const std::size_t ringSize = bucket.ring.size();
    for (std::size_t scanned = 0; scanned < ringSize; ++scanned) {
      const std::string tenant = bucket.ring[bucket.cursor];
      bucket.cursor = (bucket.cursor + 1) % bucket.ring.size();

      auto tenantIt = bucket.tenants.find(tenant);
      if (tenantIt == bucket.tenants.end()) {
        ++bucket.stale;
        continue;
      }

      TenantQueue& queue = tenantIt->second;
      while (!queue.nodes.empty() && queue.nodes.front()->task.removed) {
        queue.nodes.pop_front();
      }
      if (queue.nodes.empty()) {
        bucket.tenants.erase(tenantIt);
        ++bucket.stale;
        continue;
      }

      std::shared_ptr<Node> node = std::move(queue.nodes.front());
      queue.nodes.pop_front();
      if (!node->task.removed) {
        queue.live--;
        bucket.live--;
        mSize--;
        mIndex.erase(node->task.handle.id());
        if (queue.live == 0) {
          bucket.tenants.erase(tenant);
          ++bucket.stale;
        }
        compactIfNeeded(bucket);
        return std::move(node->task);
      }
    }
    compactIfNeeded(bucket);
  }
  return std::nullopt;
}

void MediaTaskQueue::compactIfNeeded(Bucket& bucket) {
  if (bucket.stale > bucket.ring.size() / 2 && bucket.ring.size() > 8) {
    compact(bucket);
  }
}

void MediaTaskQueue::compact(Bucket& bucket) {
  bucket.ring.clear();
  bucket.ring.reserve(bucket.tenants.size());
  for (const auto& [tenant, queue]: bucket.tenants) {
    if (queue.live > 0) {
      bucket.ring.push_back(tenant);
    }
  }
  bucket.cursor = 0;
  bucket.stale = 0;
}

std::optional<MediaTaskHandle> MediaTaskQueue::remove(const std::string& taskId) {
  auto indexIt = mIndex.find(taskId);
  if (indexIt == mIndex.end()) {
    return std::nullopt;
  }
  std::shared_ptr<Node> node = indexIt->second.lock();
  mIndex.erase(indexIt);
  if (!node || node->task.removed) {
    return std::nullopt;
  }

  const MediaTaskSpec& spec = node->task.handle.spec();
  const std::string tenant = tenantKeyOf(spec);
  Bucket& bucket = mBuckets[priorityIndex(spec.priority)];
  auto tenantIt = bucket.tenants.find(tenant);
  if (tenantIt != bucket.tenants.end() && tenantIt->second.live > 0) {
    tenantIt->second.live--;
    bucket.live--;
  }
  mSize--;

  node->task.removed = true;
  compactIfNeeded(bucket);
  return node->task.handle;
}

std::optional<MediaTaskHandle> MediaTaskQueue::removeOldest() {
  std::shared_ptr<Node> oldest;
  Bucket* oldestBucket = nullptr;
  std::string oldestTenant;

  for (Bucket& bucket: mBuckets) {
    for (auto& [tenant, queue]: bucket.tenants) {
      for (const std::shared_ptr<Node>& node: queue.nodes) {
        if (node->task.removed) {
          continue;
        }
        if (!oldest || node->task.enqueuedAt < oldest->task.enqueuedAt) {
          oldest = node;
          oldestBucket = &bucket;
          oldestTenant = tenant;
        }
        break;
      }
    }
  }

  if (!oldest || oldestBucket == nullptr) {
    return std::nullopt;
  }

  oldest->task.removed = true;
  mIndex.erase(oldest->task.handle.id());
  mSize--;
  if (oldestBucket->live > 0) {
    oldestBucket->live--;
  }
  auto tenantIt = oldestBucket->tenants.find(oldestTenant);
  if (tenantIt != oldestBucket->tenants.end() && tenantIt->second.live > 0) {
    tenantIt->second.live--;
  }
  return oldest->task.handle;
}

std::size_t MediaTaskQueue::removeTenant(const std::string& tenantId, std::vector<MediaTaskHandle>* removed) {
  const std::string tenant = tenantId.empty() ? std::string(kDefaultTenant) : tenantId;
  std::size_t count = 0;
  for (Bucket& bucket: mBuckets) {
    auto tenantIt = bucket.tenants.find(tenant);
    if (tenantIt == bucket.tenants.end()) {
      continue;
    }
    for (const std::shared_ptr<Node>& node: tenantIt->second.nodes) {
      if (node->task.removed) {
        continue;
      }
      node->task.removed = true;
      mIndex.erase(node->task.handle.id());
      mSize--;
      bucket.live--;
      ++count;
      if (removed != nullptr) {
        removed->push_back(node->task.handle);
      }
    }
    bucket.tenants.erase(tenantIt);
    ++bucket.stale;
  }
  return count;
}

std::vector<MediaTaskHandle> MediaTaskQueue::removeAll() {
  std::vector<MediaTaskHandle> removed;
  removed.reserve(mSize);
  for (Bucket& bucket: mBuckets) {
    for (auto& [tenant, queue]: bucket.tenants) {
      for (const std::shared_ptr<Node>& node: queue.nodes) {
        if (!node->task.removed) {
          node->task.removed = true;
          removed.push_back(node->task.handle);
        }
      }
      queue.nodes.clear();
      queue.live = 0;
    }
    bucket.tenants.clear();
    bucket.ring.clear();
    bucket.cursor = 0;
    bucket.stale = 0;
    bucket.live = 0;
  }
  mIndex.clear();
  mSize = 0;
  return removed;
}

std::vector<MediaTaskHandle> MediaTaskQueue::removeExpired(const std::chrono::steady_clock::time_point now) {
  std::vector<MediaTaskHandle> expired;
  for (Bucket& bucket: mBuckets) {
    for (auto& [tenant, queue]: bucket.tenants) {
      for (const std::shared_ptr<Node>& node: queue.nodes) {
        if (node->task.removed || !node->task.deadline.has_value()) {
          continue;
        }
        if (*node->task.deadline > now) {
          continue;
        }
        node->task.removed = true;
        mIndex.erase(node->task.handle.id());
        mSize--;
        bucket.live--;
        if (queue.live > 0) {
          queue.live--;
        }
        expired.push_back(node->task.handle);
      }
    }
  }
  return expired;
}

std::chrono::milliseconds MediaTaskQueue::oldestWait(const std::chrono::steady_clock::time_point now) const {
  std::optional<std::chrono::steady_clock::time_point> oldest;
  for (const Bucket& bucket: mBuckets) {
    for (const auto& [tenant, queue]: bucket.tenants) {
      (void) tenant;
      for (const std::shared_ptr<Node>& node: queue.nodes) {
        if (node->task.removed) {
          continue;
        }
        if (!oldest.has_value() || node->task.enqueuedAt < *oldest) {
          oldest = node->task.enqueuedAt;
        }
        break;
      }
    }
  }
  if (!oldest.has_value() || now <= *oldest) {
    return std::chrono::milliseconds(0);
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(now - *oldest);
}

void MediaTaskQueue::collectSnapshots(std::vector<MediaTaskSnapshot>& out, const std::size_t limit) const {
  if (out.size() >= limit) {
    return;
  }
  for (std::size_t index = kMediaTaskPriorityCount; index-- > 0;) {
    const Bucket& bucket = mBuckets[index];
    for (const std::string& tenant: bucket.ring) {
      auto tenantIt = bucket.tenants.find(tenant);
      if (tenantIt == bucket.tenants.end()) {
        continue;
      }
      for (const std::shared_ptr<Node>& node: tenantIt->second.nodes) {
        if (node->task.removed) {
          continue;
        }
        out.push_back(node->task.handle.snapshot());
        if (out.size() >= limit) {
          return;
        }
      }
    }
  }
}

} // namespace coral
