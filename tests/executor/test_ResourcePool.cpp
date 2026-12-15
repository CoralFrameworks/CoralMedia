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

#include "TestSupport.h"

#include <coral/executor/MediaResourcePool.h>

#include <gtest/gtest.h>

#include <atomic>
#include <thread>

namespace coral::test {
namespace {

MediaResourceLimits testLimits() {
  MediaResourceLimits limits;
  limits.gpuDevices = 1;
  limits.processSlots = 2;
  limits.memoryBytes = 1024;
  limits.tempDiskBytes = 4096;
  return limits;
}

TEST(MediaResourcePoolTest, RejectsRequestsAboveTheLimits) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest request;
  request.gpuUnits = 2;
  EXPECT_FALSE(pool.fits(request));
  MediaResourceLease lease;
  EXPECT_FALSE(pool.tryAcquire(request, &lease));

  MediaTaskError error;
  EXPECT_FALSE(pool.acquire(request, std::chrono::steady_clock::now() + std::chrono::seconds(1), MediaCancelToken{},
          &lease, &error));
  EXPECT_EQ(error.code, MediaTaskErrorCode::kResourceExhausted);
}

TEST(MediaResourcePoolTest, LeaseReleasesOnDestruction) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest request;
  request.memoryBytes = 512;
  {
    MediaResourceLease lease;
    ASSERT_TRUE(pool.tryAcquire(request, &lease));
    EXPECT_EQ(pool.usage().memoryBytes, 512u);
  }
  EXPECT_EQ(pool.usage().memoryBytes, 0u);
}

TEST(MediaResourcePoolTest, WaitsForARelease) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest request;
  request.gpuUnits = 1;

  MediaResourceLease first;
  ASSERT_TRUE(pool.tryAcquire(request, &first));

  std::atomic<bool> acquired{ false };
  std::thread waiter([&]() {
    MediaResourceLease second;
    const bool ok = pool.acquire(request, std::chrono::steady_clock::now() + std::chrono::seconds(5),
            MediaCancelToken{}, &second, nullptr);
    acquired.store(ok);
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_FALSE(acquired.load());
  first.release();
  ASSERT_TRUE(waitUntil([&]() { return acquired.load(); }));
  waiter.join();
  EXPECT_EQ(pool.usage().gpuUnits, 0u);
}

TEST(MediaResourcePoolTest, CancellationWakesWaiter) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest request;
  request.gpuUnits = 1;
  MediaResourceLease first;
  ASSERT_TRUE(pool.tryAcquire(request, &first));

  MediaCancelToken token;
  std::atomic<bool> finished{ false };
  MediaTaskError error;
  std::thread waiter([&]() {
    MediaResourceLease second;
    const bool ok =
            pool.acquire(request, std::chrono::steady_clock::now() + std::chrono::seconds(5), token, &second, &error);
    EXPECT_FALSE(ok);
    finished.store(true);
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  token.cancel(MediaCancelReason::kUserRequested);
  ASSERT_TRUE(waitUntil([&]() { return finished.load(); }));
  waiter.join();
  EXPECT_EQ(error.code, MediaTaskErrorCode::kCancelled);
}

TEST(MediaResourcePoolTest, MultiResourceAcquisitionIsAllOrNothing) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest gpuOnly;
  gpuOnly.gpuUnits = 1;
  MediaResourceLease gpu;
  ASSERT_TRUE(pool.tryAcquire(gpuOnly, &gpu));

  MediaResourceRequest both;
  both.gpuUnits = 1;
  both.memoryBytes = 512;
  MediaResourceLease combined;
  EXPECT_FALSE(pool.tryAcquire(both, &combined));
  // The memory must not be reserved for a request that could not get its GPU.
  EXPECT_EQ(pool.usage().memoryBytes, 0u);
  EXPECT_EQ(pool.usage().gpuUnits, 1u);
}

TEST(MediaResourcePoolTest, GrowthWakesAWaiter) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest request;
  request.gpuUnits = 1;

  MediaResourceLease held;
  ASSERT_TRUE(pool.tryAcquire(request, &held));

  std::atomic<bool> acquired{ false };
  std::thread waiter([&]() {
    MediaResourceLease lease;
    acquired.store(pool.acquire(request, std::chrono::steady_clock::now() + std::chrono::seconds(5), MediaCancelToken{},
            &lease, nullptr));
    // The lease is released when this thread leaves the scope.
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_FALSE(acquired.load());
  MediaResourceLimits grown = testLimits();
  grown.gpuDevices = 2;
  pool.setLimits(grown);
  ASSERT_TRUE(waitUntil([&]() { return acquired.load(); }));
  waiter.join();
  held.release();
  EXPECT_EQ(pool.usage().gpuUnits, 0u);
}

TEST(MediaResourcePoolTest, ShutdownFailsWaiters) {
  MediaResourcePool pool(testLimits());
  MediaResourceRequest request;
  request.processSlots = 2;
  MediaResourceLease held;
  ASSERT_TRUE(pool.tryAcquire(request, &held));

  std::atomic<bool> finished{ false };
  MediaTaskError error;
  std::thread waiter([&]() {
    MediaResourceLease lease;
    EXPECT_FALSE(pool.acquire(request, std::chrono::steady_clock::now() + std::chrono::seconds(5), MediaCancelToken{},
            &lease, &error));
    finished.store(true);
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  pool.shutdown();
  ASSERT_TRUE(waitUntil([&]() { return finished.load(); }));
  waiter.join();
  EXPECT_EQ(error.code, MediaTaskErrorCode::kRejectedShutdown);
}

} // namespace anonymous
} // namespace coral::test
