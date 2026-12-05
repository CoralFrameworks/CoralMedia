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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_LATENCY_HISTOGRAM_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_LATENCY_HISTOGRAM_H

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace coral {

/**
 * A lock-free latency histogram with a fixed set of millisecond buckets.
 *
 * A media path needs a p95 to answer "is the queue slow?" and an average is not enough, but a full
 * reservoir costs a lock or an allocation per sample. This histogram records into one of twenty
 * atomic counters, so `record()` is a single fetch_add, and reports a percentile as the upper bound
 * of the bucket that contains it. The error is the bucket width (at most 2x at the top of the range),
 * which is the right trade for an alerting metric.
 *
 * The bucket edges are roughly geometric from 1 ms to 30 minutes: sub-millisecond scheduling noise is
 * one bucket, and a ten-minute transcode is distinguishable from a twenty-minute one.
 */
class MediaLatencyHistogram final {
  public:
  MediaLatencyHistogram() = default;

  MediaLatencyHistogram(const MediaLatencyHistogram&) = delete;
  MediaLatencyHistogram& operator=(const MediaLatencyHistogram&) = delete;

  /** Records one sample in milliseconds. Negative values are clamped to zero. */
  void record(double milliseconds) noexcept;

  /** @return the number of samples recorded. */
  [[nodiscard]] uint64_t count() const noexcept { return mCount.load(std::memory_order_relaxed); }

  /** @return the arithmetic mean in milliseconds. */
  [[nodiscard]] double averageMs() const noexcept;

  /**
   * @param percentile the percentile in `[0, 1]`, for example 0.95.
   * @return the upper bound of the bucket that contains @p percentile, or 0 when there are no samples.
   */
  [[nodiscard]] double percentileMs(double percentile) const noexcept;

  private:
  static constexpr std::size_t kBucketCount = 20;

  [[nodiscard]] static std::size_t bucketIndex(double milliseconds) noexcept;
  [[nodiscard]] static double bucketUpperBound(std::size_t index) noexcept;

  std::array<std::atomic<uint64_t>, kBucketCount> mBuckets{};
  std::atomic<uint64_t> mCount{ 0 };
  std::atomic<uint64_t> mSumMicros{ 0 };
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_LATENCY_HISTOGRAM_H
