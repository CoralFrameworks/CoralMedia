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

#include "private/executor/MediaRateLimiter.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace coral {

MediaRateLimiter::MediaRateLimiter(MediaTenantQuota defaultQuota)
        : mDefault(std::move(defaultQuota)) {}

const MediaTenantQuota& MediaRateLimiter::quotaForLocked(const std::string& tenantId) const {
  auto it = mQuotas.find(tenantId);
  if (it != mQuotas.end()) {
    return it->second;
  }
  return mDefault;
}

MediaRateLimiter::Entry& MediaRateLimiter::entryLocked(const std::string& tenantId,
        const std::chrono::steady_clock::time_point now) {
  auto [it, inserted] = mEntries.try_emplace(tenantId);
  Entry& entry = it->second;
  const MediaTenantQuota& quota = quotaForLocked(tenantId);
  if (inserted || !entry.initialized) {
    entry.quota = quota;
    entry.tokens = static_cast<double>(quota.burst);
    entry.last = now;
    entry.initialized = true;
    return entry;
  }

  if (entry.quota.submissionsPerSecond != quota.submissionsPerSecond || entry.quota.burst != quota.burst) {
    entry.quota = quota;
    entry.tokens = std::min(entry.tokens, static_cast<double>(quota.burst));
  }

  if (entry.quota.submissionsPerSecond > 0.0) {
    const double seconds = std::chrono::duration<double>(now - entry.last).count();
    if (seconds > 0.0) {
      entry.tokens = std::min(static_cast<double>(entry.quota.burst),
              entry.tokens + seconds * entry.quota.submissionsPerSecond);
      entry.last = now;
    }
  } else {
    entry.last = now;
  }
  return entry;
}

bool MediaRateLimiter::tryAcquire(const std::string& tenantId, const std::chrono::steady_clock::time_point now,
        std::chrono::milliseconds* retryAfter) {
  coral::Lock lock(mMutex);
  Entry& entry = entryLocked(tenantId, now);
  if (entry.quota.submissionsPerSecond <= 0.0) {
    return true;
  }
  if (entry.tokens >= 1.0) {
    entry.tokens -= 1.0;
    return true;
  }

  const double missing = 1.0 - entry.tokens;
  const double seconds = missing / entry.quota.submissionsPerSecond;
  if (retryAfter != nullptr) {
    *retryAfter = std::chrono::milliseconds(std::max<int64_t>(1, static_cast<int64_t>(std::ceil(seconds * 1000.0))));
  }
  return false;
}

void MediaRateLimiter::setQuotas(MediaTenantQuota defaultQuota, std::vector<MediaTenantQuota> quotas) {
  coral::Lock lock(mMutex);
  mDefault = std::move(defaultQuota);
  mQuotas.clear();
  for (MediaTenantQuota& quota: quotas) {
    if (!quota.tenantId.empty()) {
      mQuotas.insert_or_assign(quota.tenantId, std::move(quota));
    }
  }
  mEntries.clear();
}

void MediaRateLimiter::reset() {
  coral::Lock lock(mMutex);
  mEntries.clear();
}

} // namespace coral
