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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_RATE_LIMITER_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_RATE_LIMITER_H

#include <coral/executor/MediaExecutorConfig.h>

#include <coral/core/task/Mutex.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace coral {

/**
 * The per-tenant submission rate limiter.
 *
 * A token bucket per tenant, refilled at `submissionsPerSecond` up to `burst`. The bucket is the
 * right shape for media submissions because a producer is bursty by nature: a user selects twenty
 * clips at once, then submits nothing for a minute. A fixed window would refuse the legitimate burst
 * and then allow a second one at the boundary; a bucket smooths that into a sustained rate.
 *
 * The limiter is advisory: it only refuses when the tenant has configured a rate. A tenant without a
 * rate is bounded by its queue and running quotas instead.
 */
class MediaRateLimiter final {
  public:
  explicit MediaRateLimiter(MediaTenantQuota defaultQuota);

  MediaRateLimiter(const MediaRateLimiter&) = delete;
  MediaRateLimiter& operator=(const MediaRateLimiter&) = delete;

  /**
   * @param tenantId   the tenant to charge.
   * @param now        the current steady time.
   * @param retryAfter receives how long until a token is available, when the call fails.
   * @return true when a token was taken.
   */
  [[nodiscard]] bool tryAcquire(const std::string& tenantId, std::chrono::steady_clock::time_point now,
          std::chrono::milliseconds* retryAfter);

  /** Replaces the default quota and the explicit per-tenant quotas. */
  void setQuotas(MediaTenantQuota defaultQuota, std::vector<MediaTenantQuota> quotas);

  /** Forgets every bucket, for a configuration reload or a test. */
  void reset();

  private:
  struct Entry {
    MediaTenantQuota quota;
    double tokens = 0.0;
    std::chrono::steady_clock::time_point last;
    bool initialized = false;
  };

  [[nodiscard]] const MediaTenantQuota& quotaForLocked(const std::string& tenantId) const;
  Entry& entryLocked(const std::string& tenantId, std::chrono::steady_clock::time_point now);

  mutable coral::Mutex mMutex;
  MediaTenantQuota mDefault;
  std::unordered_map<std::string, MediaTenantQuota> mQuotas;
  std::unordered_map<std::string, Entry> mEntries;
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_RATE_LIMITER_H
