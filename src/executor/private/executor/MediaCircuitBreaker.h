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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_CIRCUIT_BREAKER_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_CIRCUIT_BREAKER_H

#include <coral/executor/MediaExecutorConfig.h>

#include <coral/core/task/Mutex.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace coral {

/**
 * A per-dependency circuit breaker.
 *
 * A media pipeline fails by dependency: the storage endpoint that a download needs, the ffmpeg build
 * whose filter is missing, the hardware encoder that the driver stopped answering. When one of them
 * is down, every queued task that needs it will spend its full timeout failing, and the retries keep
 * the pool busy with work that cannot succeed. The breaker is the answer: after
 * `failureThreshold` consecutive failures for a `dependencyKey`, submissions that name that key are
 * refused with `kRejectedCircuitOpen` and a `retryAfter` for the cooldown, so the caller is told
 * "later" in microseconds instead of after a timeout.
 *
 * The half-open state lets one trial through after the cooldown. A success closes the breaker; a
 * failure opens it again, so a dependency that is still down does not receive the whole backlog.
 */
class MediaCircuitBreaker final {
  public:
  explicit MediaCircuitBreaker(MediaCircuitBreakerConfig config);

  MediaCircuitBreaker(const MediaCircuitBreaker&) = delete;
  MediaCircuitBreaker& operator=(const MediaCircuitBreaker&) = delete;

  /**
   * @param key        the dependency key; empty is always allowed and never tracked.
   * @param now        the current steady time.
   * @param retryAfter receives the remaining cooldown when the call is refused.
   * @return true when a call may proceed.
   */
  [[nodiscard]] bool allow(const std::string& key, std::chrono::steady_clock::time_point now,
          std::chrono::milliseconds* retryAfter);

  /** Records a successful call. @return true when a half-open breaker closed. */
  bool recordSuccess(const std::string& key);

  /** Records a failed call. @return true when this failure opened the breaker. */
  bool recordFailure(const std::string& key, std::chrono::steady_clock::time_point now);

  /** @return the state of @p key at @p now, applying a due open-to-half-open transition. */
  [[nodiscard]] MediaCircuitState stateFor(const std::string& key, std::chrono::steady_clock::time_point now) const;

  void setConfig(MediaCircuitBreakerConfig config);

  private:
  struct Entry {
    MediaCircuitState state = MediaCircuitState::kClosed;
    uint32_t consecutiveFailures = 0;
    uint32_t halfOpenInFlight = 0;
    uint32_t halfOpenSuccesses = 0;
    std::chrono::steady_clock::time_point openedAt;
  };

  void refreshLocked(Entry& entry, std::chrono::steady_clock::time_point now) const;

  mutable coral::Mutex mMutex;
  MediaCircuitBreakerConfig mConfig;
  mutable std::unordered_map<std::string, Entry> mEntries;
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_CIRCUIT_BREAKER_H
