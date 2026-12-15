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

#include "private/executor/MediaLatencyHistogram.h"

#include <algorithm>
#include <cmath>

namespace coral {
namespace {

constexpr std::array<double, 20> kUpperBoundsMs = {
  1.0,
  2.0,
  5.0,
  10.0,
  25.0,
  50.0,
  100.0,
  250.0,
  500.0,
  1000.0,
  2500.0,
  5000.0,
  10000.0,
  30000.0,
  60000.0,
  120000.0,
  300000.0,
  600000.0,
  1800000.0,
  3600000.0,
};

} // namespace anonymous

std::size_t MediaLatencyHistogram::bucketIndex(const double milliseconds) noexcept {
  for (std::size_t index = 0; index + 1 < kUpperBoundsMs.size(); ++index) {
    if (milliseconds <= kUpperBoundsMs[index]) {
      return index;
    }
  }
  return kUpperBoundsMs.size() - 1;
}

double MediaLatencyHistogram::bucketUpperBound(const std::size_t index) noexcept {
  return kUpperBoundsMs[std::min(index, kUpperBoundsMs.size() - 1)];
}

void MediaLatencyHistogram::record(const double milliseconds) noexcept {
  const double clamped = !(milliseconds > 0.0) ? 0.0 : milliseconds;
  mBuckets[bucketIndex(clamped)].fetch_add(1, std::memory_order_relaxed);
  mCount.fetch_add(1, std::memory_order_relaxed);

  const double bounded = std::min(clamped, 3600000.0);
  mSumMicros.fetch_add(static_cast<uint64_t>(std::llround(bounded * 1000.0)), std::memory_order_relaxed);
}

double MediaLatencyHistogram::averageMs() const noexcept {
  const uint64_t samples = mCount.load(std::memory_order_relaxed);
  if (samples == 0) {
    return 0.0;
  }
  return static_cast<double>(mSumMicros.load(std::memory_order_relaxed)) / static_cast<double>(samples) / 1000.0;
}

double MediaLatencyHistogram::percentileMs(const double percentile) const noexcept {
  const uint64_t samples = mCount.load(std::memory_order_relaxed);
  if (samples == 0) {
    return 0.0;
  }
  const double bounded = std::clamp(percentile, 0.0, 1.0);
  uint64_t target = static_cast<uint64_t>(std::ceil(static_cast<double>(samples) * bounded));
  if (target == 0) {
    target = 1;
  }

  uint64_t running = 0;
  for (std::size_t index = 0; index < kBucketCount; ++index) {
    running += mBuckets[index].load(std::memory_order_relaxed);
    if (running >= target) {
      return bucketUpperBound(index);
    }
  }
  return kUpperBoundsMs.back();
}

} // namespace coral
