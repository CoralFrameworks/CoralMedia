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

#include <gtest/gtest.h>

#include <mutex>
#include <thread>
#include <vector>

namespace coral::test {
namespace {

TEST(MediaExecutorStressTest, CompletesManySubmittedTasks) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  configureLane(config, MediaTaskLane::kCompute, 4, 4, 1024);
  MediaThreadPoolExecutor executor(config);

  constexpr int kTaskCount = 400;
  std::atomic<int> completed{ 0 };
  std::vector<MediaTaskHandle> handles;
  handles.reserve(kTaskCount);
  for (int index = 0; index < kTaskCount; ++index) {
    handles.push_back(executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [&](MediaTaskContext&) {
      completed.fetch_add(1);
      return MediaTaskResult::success();
    }));
  }

  EXPECT_TRUE(executor.waitForIdle(std::chrono::seconds(30)));
  EXPECT_EQ(completed.load(), kTaskCount);
  for (const MediaTaskHandle& handle: handles) {
    EXPECT_TRUE(handle.isDone()) << handle.id();
    EXPECT_TRUE(handle.result().ok()) << handle.id();
  }
  EXPECT_GE(executor.metrics().completed, static_cast<uint64_t>(kTaskCount));
}

TEST(MediaExecutorStressTest, AcceptsConcurrentSubmitters) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  configureLane(config, MediaTaskLane::kCompute, 4, 4, 2048);
  config.defaultTenantQuota.maxQueued = 4096;
  config.defaultTenantQuota.maxRunning = 4096;
  MediaThreadPoolExecutor executor(config);

  std::atomic<int> completed{ 0 };
  std::atomic<int> rejected{ 0 };
  std::vector<std::thread> submitters;
  for (int thread = 0; thread < 4; ++thread) {
    submitters.emplace_back([&, thread]() {
      for (int index = 0; index < 100; ++index) {
        auto result = executor.trySubmit(makeMediaTask([&](MediaTaskContext&) {
          completed.fetch_add(1);
          return MediaTaskResult::success();
        }),
                MediaTaskSpec::create(MediaTaskType::kDecode).withTenant("tenant-" + std::to_string(thread)));
        if (result.outcome == MediaSubmitOutcome::kRejected) {
          rejected.fetch_add(1);
        }
        result.handle.waitFor(std::chrono::seconds(30));
      }
    });
  }
  for (std::thread& thread: submitters) {
    thread.join();
  }

  EXPECT_EQ(rejected.load(), 0);
  EXPECT_EQ(completed.load(), 400);
  EXPECT_TRUE(executor.waitForIdle(std::chrono::seconds(30)));
}

TEST(MediaExecutorStressTest, SurvivesACancellationStorm) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  configureLane(config, MediaTaskLane::kCompute, 4, 4, 512);
  config.defaultTenantQuota.maxQueued = 1024;
  config.defaultTenantQuota.maxRunning = 1024;
  MediaThreadPoolExecutor executor(config);

  constexpr int kTaskCount = 200;
  std::vector<MediaTaskHandle> handles;
  handles.reserve(kTaskCount);
  for (int index = 0; index < kTaskCount; ++index) {
    handles.push_back(executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [](MediaTaskContext& context) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
      while (!context.isCancelled() && std::chrono::steady_clock::now() < deadline) {
        context.sleepFor(std::chrono::milliseconds(1));
      }
      if (context.isCancelled()) {
        return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
      }
      return MediaTaskResult::success();
    }));
  }

  for (int index = 0; index < kTaskCount; index += 2) {
    handles[static_cast<std::size_t>(index)].cancel();
  }

  EXPECT_TRUE(executor.waitForIdle(std::chrono::seconds(30)));
  std::size_t cancelled = 0;
  std::size_t succeeded = 0;
  for (const MediaTaskHandle& handle: handles) {
    EXPECT_TRUE(handle.isDone());
    if (handle.state() == MediaTaskState::kCancelled) {
      ++cancelled;
    } else if (handle.state() == MediaTaskState::kSucceeded) {
      ++succeeded;
    }
  }
  EXPECT_EQ(cancelled + succeeded, static_cast<std::size_t>(kTaskCount));
  EXPECT_GE(cancelled, static_cast<std::size_t>(kTaskCount / 2));
}

TEST(MediaExecutorStressTest, ALongComputeTaskDoesNotDelayTheIoCallback) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  configureLane(config, MediaTaskLane::kCompute, 1, 1, 8);
  configureLane(config, MediaTaskLane::kIo, 1, 1, 8);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));

  std::atomic<bool> callbackRan{ false };
  auto callback = executor.submit(MediaTaskSpec::create(MediaTaskType::kCallback).withLane(MediaTaskLane::kIo),
          [&](MediaTaskContext&) {
            callbackRan.store(true);
            return MediaTaskResult::success();
          });

  EXPECT_TRUE(callback.waitFor(std::chrono::milliseconds(500)));
  EXPECT_TRUE(callbackRan.load());

  gate->open();
  EXPECT_TRUE(blocker.waitFor(std::chrono::seconds(10)));
}

} // namespace anonymous
} // namespace coral::test
