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

namespace coral::test {
namespace {

TEST(MediaExecutorLifecycleTest, DrainWaitsForRunningWork) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  std::atomic<bool> done{ false };
  auto handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [&](MediaTaskContext&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    done.store(true);
    return MediaTaskResult::success();
  });

  EXPECT_TRUE(executor.shutdown(MediaShutdownMode::kDrain, std::chrono::seconds(5)));
  EXPECT_TRUE(done.load());
  EXPECT_TRUE(handle.isDone());
  EXPECT_EQ(handle.state(), MediaTaskState::kSucceeded);
}

TEST(MediaExecutorLifecycleTest, CancelPendingCancelsQueuedAndRunningWork) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  configureLane(config, MediaTaskLane::kCompute, 1, 1, 8, MediaRejectPolicy::kAbort);
  MediaThreadPoolExecutor executor(config);

  std::atomic<bool> runningSawCancel{ false };
  auto running = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), [&](MediaTaskContext& context) {
    while (!context.isCancelled()) {
      context.sleepFor(std::chrono::milliseconds(5));
    }
    runningSawCancel.store(true);
    return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
  });
  ASSERT_TRUE(waitUntil([&]() { return executor.runningTasks().size() == 1; }));

  std::atomic<bool> queuedRan{ false };
  auto queued = executor.submit(MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute),
          [&](MediaTaskContext&) {
            queuedRan.store(true);
            return MediaTaskResult::success();
          });

  EXPECT_TRUE(executor.shutdown(MediaShutdownMode::kCancelPending, std::chrono::seconds(5)));
  EXPECT_TRUE(running.waitFor(std::chrono::seconds(5)));
  EXPECT_TRUE(queued.waitFor(std::chrono::seconds(5)));
  EXPECT_EQ(queued.state(), MediaTaskState::kCancelled);
  EXPECT_EQ(running.state(), MediaTaskState::kCancelled);
  EXPECT_TRUE(runningSawCancel.load());
  EXPECT_FALSE(queuedRan.load());
}

TEST(MediaExecutorLifecycleTest, AbortCancelsRunningWork) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  std::atomic<bool> started{ false };
  auto handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [&](MediaTaskContext& context) {
    started.store(true);
    while (!context.isCancelled()) {
      context.sleepFor(std::chrono::milliseconds(5));
    }
    return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
  });
  ASSERT_TRUE(waitUntil([&]() { return started.load(); }));

  EXPECT_TRUE(executor.shutdown(MediaShutdownMode::kAbort, std::chrono::seconds(5)));
  EXPECT_TRUE(handle.waitFor(std::chrono::seconds(5)));
  EXPECT_EQ(handle.state(), MediaTaskState::kCancelled);
}

TEST(MediaExecutorLifecycleTest, RejectsSubmissionsAfterShutdown) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);
  EXPECT_TRUE(executor.shutdown(MediaShutdownMode::kDrain, std::chrono::seconds(2)));
  EXPECT_TRUE(executor.isShuttingDown());

  auto result = executor.trySubmit(makeMediaTask([](MediaTaskContext&) { return MediaTaskResult::success(); }),
          MediaTaskSpec::create(MediaTaskType::kDecode));
  EXPECT_EQ(result.outcome, MediaSubmitOutcome::kRejected);
  EXPECT_EQ(result.error.code, MediaTaskErrorCode::kRejectedShutdown);
}

TEST(MediaExecutorLifecycleTest, ShutdownIsIdempotent) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);
  EXPECT_TRUE(executor.shutdown(MediaShutdownMode::kDrain, std::chrono::seconds(1)));
  EXPECT_TRUE(executor.shutdown(MediaShutdownMode::kAbort, std::chrono::seconds(1)));
}

TEST(MediaExecutorLifecycleTest, WaitForIdleHonoursItsTimeout) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));

  EXPECT_FALSE(executor.waitForIdle(std::chrono::milliseconds(50)));
  gate->open();
  EXPECT_TRUE(blocker.waitFor(std::chrono::seconds(5)));
  EXPECT_TRUE(executor.waitForIdle(std::chrono::seconds(5)));
}

TEST(MediaExecutorLifecycleTest, DestructorIsBoundedForACooperativeTask) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  config.shutdown.gracePeriod = std::chrono::milliseconds(300);
  const auto start = std::chrono::steady_clock::now();
  {
    MediaThreadPoolExecutor executor(config);
    auto handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [](MediaTaskContext& context) {
      while (!context.isCancelled()) {
        context.sleepFor(std::chrono::milliseconds(5));
      }
      return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
    });
    ASSERT_TRUE(waitUntil([&]() { return executor.runningTasks().size() == 1; }));
    (void) handle;
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_LT(elapsed, std::chrono::seconds(10));
}

} // namespace anonymous
} // namespace coral::test
