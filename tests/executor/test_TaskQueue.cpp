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

#include <vector>

namespace coral::test {
namespace {

MediaQueuedTask makeItem(const MediaTaskHandle& handle, const std::chrono::steady_clock::time_point enqueuedAt,
        const std::optional<std::chrono::steady_clock::time_point> deadline = std::nullopt) {
  MediaQueuedTask item;
  item.handle = handle;
  item.task = makeMediaTask([](MediaTaskContext&) { return MediaTaskResult::success(); });
  item.enqueuedAt = enqueuedAt;
  item.deadline = deadline;
  return item;
}

} // namespace anonymous

TEST(MediaTaskQueueTest, PopsByPriority) {
  MediaTaskQueue queue(16);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("background", MediaTaskPriority::kBackground), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("normal", MediaTaskPriority::kNormal), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("critical", MediaTaskPriority::kCritical), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("low", MediaTaskPriority::kLow), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("high", MediaTaskPriority::kHigh), now)));

  std::vector<std::string> order;
  while (auto item = queue.pop()) {
    order.push_back(item->handle.id());
  }
  ASSERT_EQ(order.size(), 5u);
  EXPECT_EQ(order[0], "critical");
  EXPECT_EQ(order[1], "high");
  EXPECT_EQ(order[2], "normal");
  EXPECT_EQ(order[3], "low");
  EXPECT_EQ(order[4], "background");
}

TEST(MediaTaskQueueTest, RoundRobinsTenantsAtEqualPriority) {
  MediaTaskQueue queue(16);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a1", MediaTaskPriority::kNormal, "tenant-a"), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a2", MediaTaskPriority::kNormal, "tenant-a"), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("b1", MediaTaskPriority::kNormal, "tenant-b"), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("b2", MediaTaskPriority::kNormal, "tenant-b"), now)));

  std::vector<std::string> order;
  while (auto item = queue.pop()) {
    order.push_back(item->handle.id());
  }
  ASSERT_EQ(order.size(), 4u);
  // The two tenants alternate, so one tenant's backlog cannot delay the other's first task.
  EXPECT_EQ(order[0], "a1");
  EXPECT_EQ(order[1], "b1");
  EXPECT_EQ(order[2], "a2");
  EXPECT_EQ(order[3], "b2");
}

TEST(MediaTaskQueueTest, EnforcesCapacity) {
  MediaTaskQueue queue(2);
  const auto now = std::chrono::steady_clock::now();
  EXPECT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a", MediaTaskPriority::kNormal), now)));
  EXPECT_TRUE(queue.tryPush(makeItem(makeQueueHandle("b", MediaTaskPriority::kNormal), now)));
  EXPECT_FALSE(queue.tryPush(makeItem(makeQueueHandle("c", MediaTaskPriority::kNormal), now)));
  EXPECT_EQ(queue.size(), 2u);

  auto first = queue.pop();
  ASSERT_TRUE(first.has_value());
  EXPECT_TRUE(queue.tryPush(makeItem(makeQueueHandle("c", MediaTaskPriority::kNormal), now)));
}

TEST(MediaTaskQueueTest, RemovesById) {
  MediaTaskQueue queue(8);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a", MediaTaskPriority::kHigh), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("b", MediaTaskPriority::kNormal), now)));

  auto removed = queue.remove("a");
  ASSERT_TRUE(removed.has_value());
  EXPECT_EQ(removed->id(), "a");
  EXPECT_EQ(queue.size(), 1u);

  auto item = queue.pop();
  ASSERT_TRUE(item.has_value());
  EXPECT_EQ(item->handle.id(), "b");
  EXPECT_FALSE(queue.pop().has_value());
}

TEST(MediaTaskQueueTest, RemovesTheOldestRegardlessOfPriority) {
  MediaTaskQueue queue(8);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("old-low", MediaTaskPriority::kLow), now)));
  ASSERT_TRUE(queue.tryPush(
          makeItem(makeQueueHandle("new-critical", MediaTaskPriority::kCritical), now + std::chrono::seconds(1))));

  auto evicted = queue.removeOldest();
  ASSERT_TRUE(evicted.has_value());
  EXPECT_EQ(evicted->id(), "old-low");
  EXPECT_EQ(queue.size(), 1u);
}

TEST(MediaTaskQueueTest, RemovesExpiredDeadlines) {
  MediaTaskQueue queue(8);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(
          makeItem(makeQueueHandle("expired", MediaTaskPriority::kNormal), now, now - std::chrono::milliseconds(1))));
  ASSERT_TRUE(queue.tryPush(
          makeItem(makeQueueHandle("live", MediaTaskPriority::kNormal), now, now + std::chrono::seconds(10))));

  auto expired = queue.removeExpired(now);
  ASSERT_EQ(expired.size(), 1u);
  EXPECT_EQ(expired[0].id(), "expired");
  EXPECT_EQ(queue.size(), 1u);
}

TEST(MediaTaskQueueTest, RemovesTenant) {
  MediaTaskQueue queue(8);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a1", MediaTaskPriority::kNormal, "a"), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a2", MediaTaskPriority::kNormal, "a"), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("b1", MediaTaskPriority::kNormal, "b"), now)));

  std::vector<MediaTaskHandle> removed;
  EXPECT_EQ(queue.removeTenant("a", &removed), 2u);
  EXPECT_EQ(removed.size(), 2u);
  EXPECT_EQ(queue.size(), 1u);
}

TEST(MediaTaskQueueTest, ShrinksWithoutLosingTasks) {
  MediaTaskQueue queue(4);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a", MediaTaskPriority::kNormal), now)));
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("b", MediaTaskPriority::kNormal), now)));
  queue.setCapacity(1);
  EXPECT_FALSE(queue.tryPush(makeItem(makeQueueHandle("c", MediaTaskPriority::kNormal), now)));
  EXPECT_EQ(queue.size(), 2u);
  EXPECT_TRUE(queue.pop().has_value());
  EXPECT_TRUE(queue.pop().has_value());
}

TEST(MediaTaskQueueTest, ReportsOldestWait) {
  MediaTaskQueue queue(4);
  const auto now = std::chrono::steady_clock::now();
  ASSERT_TRUE(queue.tryPush(makeItem(makeQueueHandle("a", MediaTaskPriority::kNormal), now)));
  const auto wait = queue.oldestWait(now + std::chrono::milliseconds(250));
  EXPECT_GE(wait.count(), 250);
}

} // namespace coral::test
