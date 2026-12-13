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

#include <coral/media/VideoDecoderPolicy.h>

#include <atomic>

namespace coral {
namespace {
/** The process-wide switch: false when a caller turned the fallback off explicitly. */
std::atomic<bool> gFallbackEnabled{ true };
/** How many scoped guards currently hold the fallback off; the policy is off while it is non-zero. */
std::atomic<int> gScopedDisableCount{ 0 };
} // namespace anonymous

void setVideoDecoderFallbackEnabled(const bool enabled) {
  gFallbackEnabled.store(enabled, std::memory_order_relaxed);
}

bool videoDecoderFallbackEnabled() {
  return gFallbackEnabled.load(std::memory_order_relaxed) &&
         gScopedDisableCount.load(std::memory_order_acquire) == 0;
}

ScopedVideoDecoderFallbackDisable::ScopedVideoDecoderFallbackDisable() noexcept {
  gScopedDisableCount.fetch_add(1, std::memory_order_acq_rel);
}

ScopedVideoDecoderFallbackDisable::~ScopedVideoDecoderFallbackDisable() {
  release();
}

void ScopedVideoDecoderFallbackDisable::release() noexcept {
  if (!mActive) {
    return;
  }
  mActive = false;
  // A guard that was constructed always added one, so the count cannot go below zero even when a
  // copy of the flag is read concurrently; the fetch_sub is the release of exactly one hold.
  gScopedDisableCount.fetch_sub(1, std::memory_order_acq_rel);
}

} // namespace coral
