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

#include <atomic>
#include <thread>

namespace coral::test {
namespace {

TEST(MediaCancellationTest, FirstCancelWinsAndNotifiesEveryCopy) {
  MediaCancelToken token;
  MediaCancelToken copy = token;
  std::atomic<int> callbacks{ 0 };
  std::atomic<MediaCancelReason> observed{ MediaCancelReason::kNone };

  token.addCallback([&](MediaCancelReason reason) {
    observed.store(reason);
    callbacks.fetch_add(1);
  });

  EXPECT_FALSE(token.isCancelled());
  EXPECT_TRUE(copy.cancel(MediaCancelReason::kUserRequested));
  EXPECT_FALSE(token.cancel(MediaCancelReason::kShutdown));
  EXPECT_TRUE(copy.isCancelled());
  EXPECT_EQ(token.reason(), MediaCancelReason::kUserRequested);
  EXPECT_EQ(observed.load(), MediaCancelReason::kUserRequested);
  EXPECT_EQ(callbacks.load(), 1);
}

TEST(MediaCancellationTest, LateCallbackRunsImmediately) {
  MediaCancelToken token;
  ASSERT_TRUE(token.cancel(MediaCancelReason::kTimeout));
  std::atomic<int> calls{ 0 };
  const auto id = token.addCallback([&](MediaCancelReason reason) {
    EXPECT_EQ(reason, MediaCancelReason::kTimeout);
    calls.fetch_add(1);
  });
  EXPECT_EQ(id, 0u);
  EXPECT_EQ(calls.load(), 1);
}

TEST(MediaCancellationTest, RemovedCallbackDoesNotRun) {
  MediaCancelToken token;
  std::atomic<int> calls{ 0 };
  const auto id = token.addCallback([&](MediaCancelReason) { calls.fetch_add(1); });
  token.removeCallback(id);
  EXPECT_TRUE(token.cancel(MediaCancelReason::kUserRequested));
  EXPECT_EQ(calls.load(), 0);
  token.removeCallback(id);
}

TEST(MediaCancellationTest, ThrowingCallbackDoesNotPreventTheOthers) {
  MediaCancelToken token;
  std::atomic<int> calls{ 0 };
  token.addCallback([](MediaCancelReason) { throw std::runtime_error("boom"); });
  token.addCallback([&](MediaCancelReason) { calls.fetch_add(1); });
  EXPECT_TRUE(token.cancel(MediaCancelReason::kShutdown));
  EXPECT_EQ(calls.load(), 1);
}

TEST(MediaCancellationTest, ThrowIfCancelledReportsTheReason) {
  MediaCancelToken token;
  EXPECT_NO_THROW(token.throwIfCancelled());
  ASSERT_TRUE(token.cancel(MediaCancelReason::kQueueTimeout));
  try {
    token.throwIfCancelled();
    FAIL() << "expected MediaCancelledException";
  } catch (const MediaCancelledException& exception) {
    EXPECT_EQ(exception.reason(), MediaCancelReason::kQueueTimeout);
  }
}

TEST(MediaCancellationTest, ConcurrentCancellationNotifiesOnce) {
  MediaCancelToken token;
  std::atomic<int> calls{ 0 };
  token.addCallback([&](MediaCancelReason) { calls.fetch_add(1); });

  std::vector<std::thread> threads;
  for (int index = 0; index < 8; ++index) {
    threads.emplace_back([&token]() { token.cancel(MediaCancelReason::kUserRequested); });
  }
  for (std::thread& thread: threads) {
    thread.join();
  }
  EXPECT_EQ(calls.load(), 1);
}

} // namespace anonymous
} // namespace coral::test
