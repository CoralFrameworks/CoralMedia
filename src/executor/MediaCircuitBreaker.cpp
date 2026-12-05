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

#include "private/executor/MediaCircuitBreaker.h"

#include <algorithm>
#include <utility>

namespace coral {

MediaCircuitBreaker::MediaCircuitBreaker(MediaCircuitBreakerConfig config)
        : mConfig(std::move(config)) {}

void MediaCircuitBreaker::refreshLocked(Entry& entry, const std::chrono::steady_clock::time_point now) const {
  if (entry.state != MediaCircuitState::kOpen) {
    return;
  }
  if (now - entry.openedAt >= mConfig.openDuration) {
    entry.state = MediaCircuitState::kHalfOpen;
    entry.halfOpenInFlight = 0;
    entry.halfOpenSuccesses = 0;
  }
}

bool MediaCircuitBreaker::allow(const std::string& key, const std::chrono::steady_clock::time_point now,
        std::chrono::milliseconds* retryAfter) {
  if (!mConfig.enabled || key.empty()) {
    return true;
  }

  coral::Lock lock(mMutex);
  auto [it, inserted] = mEntries.try_emplace(key);
  Entry& entry = it->second;
  if (inserted) {
    entry.openedAt = now;
  }
  refreshLocked(entry, now);

  switch (entry.state) {
    case MediaCircuitState::kClosed:
      return true;
    case MediaCircuitState::kHalfOpen:
      if (entry.halfOpenInFlight < std::max<uint32_t>(1, mConfig.halfOpenTrials)) {
        ++entry.halfOpenInFlight;
        return true;
      }
      if (retryAfter != nullptr) {
        *retryAfter = std::chrono::milliseconds(50);
      }
      return false;
    case MediaCircuitState::kOpen: {
      if (retryAfter != nullptr) {
        const auto elapsed = now - entry.openedAt;
        const auto remaining = mConfig.openDuration - elapsed;
        *retryAfter = remaining.count() > 0 ? std::chrono::duration_cast<std::chrono::milliseconds>(remaining)
                                            : std::chrono::milliseconds(1);
      }
      return false;
    }
  }
  return false;
}

bool MediaCircuitBreaker::recordSuccess(const std::string& key) {
  if (!mConfig.enabled || key.empty()) {
    return false;
  }
  coral::Lock lock(mMutex);
  auto it = mEntries.find(key);
  if (it == mEntries.end()) {
    return false;
  }
  Entry& entry = it->second;
  if (entry.state == MediaCircuitState::kHalfOpen) {
    if (entry.halfOpenInFlight > 0) {
      --entry.halfOpenInFlight;
    }
    ++entry.halfOpenSuccesses;
    if (entry.halfOpenSuccesses >= std::max<uint32_t>(1, mConfig.halfOpenTrials)) {
      entry.state = MediaCircuitState::kClosed;
      entry.consecutiveFailures = 0;
      entry.halfOpenInFlight = 0;
      entry.halfOpenSuccesses = 0;
      return true;
    }
    return false;
  }
  entry.consecutiveFailures = 0;
  return false;
}

bool MediaCircuitBreaker::recordFailure(const std::string& key, const std::chrono::steady_clock::time_point now) {
  if (!mConfig.enabled || key.empty()) {
    return false;
  }
  coral::Lock lock(mMutex);
  auto [it, inserted] = mEntries.try_emplace(key);
  Entry& entry = it->second;
  if (inserted) {
    entry.openedAt = now;
  }

  if (entry.state == MediaCircuitState::kHalfOpen) {
    if (entry.halfOpenInFlight > 0) {
      --entry.halfOpenInFlight;
    }
    entry.state = MediaCircuitState::kOpen;
    entry.openedAt = now;
    entry.consecutiveFailures = 0;
    entry.halfOpenSuccesses = 0;
    return true;
  }

  if (entry.state == MediaCircuitState::kOpen) {
    entry.openedAt = now;
    return false;
  }

  ++entry.consecutiveFailures;
  if (entry.consecutiveFailures >= std::max<uint32_t>(1, mConfig.failureThreshold)) {
    entry.state = MediaCircuitState::kOpen;
    entry.openedAt = now;
    entry.consecutiveFailures = 0;
    return true;
  }
  return false;
}

MediaCircuitState MediaCircuitBreaker::stateFor(const std::string& key,
        const std::chrono::steady_clock::time_point now) const {
  if (!mConfig.enabled || key.empty()) {
    return MediaCircuitState::kClosed;
  }
  coral::Lock lock(mMutex);
  auto it = mEntries.find(key);
  if (it == mEntries.end()) {
    return MediaCircuitState::kClosed;
  }
  refreshLocked(it->second, now);
  return it->second.state;
}

void MediaCircuitBreaker::setConfig(MediaCircuitBreakerConfig config) {
  coral::Lock lock(mMutex);
  mConfig = std::move(config);
}

} // namespace coral
