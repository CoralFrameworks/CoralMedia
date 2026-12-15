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

#include <coral/executor/MediaTempWorkspace.h>

#include <gtest/gtest.h>

#include <fstream>

namespace coral::test {
namespace {

TEST(MediaPathPolicyTest, SanitizesComponents) {
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent("acme/corp"), "acme_corp");
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent(".."), "");
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent("."), "");
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent(""), "");
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent(std::string("a\0b", 3)), "a_b");
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent("0123456789", 4), "0123");
  EXPECT_EQ(MediaPathPolicy::sanitizeComponent("资产", 3), "___");
}

TEST(MediaPathPolicyTest, RejectsTraversal) {
  EXPECT_FALSE(MediaPathPolicy::isSafeRelativePath("../etc/passwd"));
  EXPECT_FALSE(MediaPathPolicy::isSafeRelativePath("a/../../b"));
  EXPECT_FALSE(MediaPathPolicy::isSafeRelativePath("/absolute"));
  EXPECT_FALSE(MediaPathPolicy::isSafeRelativePath("C:\\windows"));
  EXPECT_FALSE(MediaPathPolicy::isSafeRelativePath("a//b"));
  EXPECT_FALSE(MediaPathPolicy::isSafeRelativePath(""));
  EXPECT_TRUE(MediaPathPolicy::isSafeRelativePath("a/b/c.mp4"));
  EXPECT_TRUE(MediaPathPolicy::isSafeRelativePath("file.h264"));
}

TEST(MediaPathPolicyTest, ResolveWithinStaysInside) {
  TemporaryDirectory temp;
  EXPECT_EQ(MediaPathPolicy::resolveWithin(temp.path(), "a/b.txt"), (temp.path() / "a" / "b.txt").lexically_normal());
  EXPECT_THROW(MediaPathPolicy::resolveWithin(temp.path(), "../escape.txt"), MediaTaskException);
  EXPECT_THROW(MediaPathPolicy::resolveWithin(temp.path(), "/root.txt"), MediaTaskException);
}

TEST(MediaPathPolicyTest, AllowedRootsAreCaseInsensitiveOnWindows) {
  TemporaryDirectory temp;
  MediaPathPolicy policy({ temp.path() });
  EXPECT_TRUE(policy.isAllowed(temp.path() / "x" / "y.txt"));
  EXPECT_FALSE(policy.isAllowed(temp.path().parent_path() / "elsewhere.txt"));
}

TEST(MediaTempWorkspaceTest, CreatesAndCleansDirectories) {
  TemporaryDirectory temp;
  MediaTempWorkspaceOptions options;
  options.root = temp.path();
  options.tenantId = "tenant-a";
  options.taskId = "task-1";
  options.budgetBytes = 1024;

  MediaTaskError error;
  auto workspace = MediaTempWorkspace::create(options, &error);
  ASSERT_TRUE(workspace != nullptr) << error.toString();
  EXPECT_TRUE(std::filesystem::is_directory(workspace->root()));
  EXPECT_EQ(workspace->budgetBytes(), 1024u);

  const auto file = workspace->createFile("nested/output.bin", 128);
  ASSERT_TRUE(std::filesystem::exists(file));
  EXPECT_EQ(workspace->reservedBytes(), 128u);

  const auto usage = workspace->usage();
  EXPECT_EQ(usage.fileCount, 1u);
  EXPECT_EQ(usage.budgetBytes, 1024u);

  const auto root = workspace->root();
  workspace.reset();
  EXPECT_FALSE(std::filesystem::exists(root));
}

TEST(MediaTempWorkspaceTest, RejectsOversizedReservation) {
  TemporaryDirectory temp;
  MediaTempWorkspaceOptions options;
  options.root = temp.path();
  options.tenantId = "a";
  options.taskId = "b";
  options.budgetBytes = 16;
  auto workspace = MediaTempWorkspace::create(options, nullptr);
  ASSERT_TRUE(workspace != nullptr);
  EXPECT_THROW(workspace->createFile("big.bin", 64), MediaTaskException);
  EXPECT_EQ(workspace->reservedBytes(), 0u);
}

TEST(MediaTempWorkspaceTest, IsolatesTenants) {
  TemporaryDirectory temp;
  MediaTempWorkspaceOptions firstOptions;
  firstOptions.root = temp.path();
  firstOptions.tenantId = "tenant-a";
  firstOptions.taskId = "task";
  auto first = MediaTempWorkspace::create(firstOptions, nullptr);

  MediaTempWorkspaceOptions secondOptions = firstOptions;
  secondOptions.tenantId = "tenant-b";
  auto second = MediaTempWorkspace::create(secondOptions, nullptr);

  ASSERT_TRUE(first != nullptr);
  ASSERT_TRUE(second != nullptr);
  EXPECT_NE(first->root(), second->root());
  EXPECT_NE(first->root().parent_path(), second->root().parent_path());
}

TEST(MediaTempWorkspaceTest, SweepsOldDirectoriesOnly) {
  TemporaryDirectory temp;
  const auto oldDirectory = temp.path() / "old-workspace";
  const auto newDirectory = temp.path() / "new-workspace";
  std::filesystem::create_directories(oldDirectory);
  std::filesystem::create_directories(newDirectory);
  {
    std::ofstream stream(oldDirectory / "file.bin");
    stream << std::string(32, 'x');
  }

  const auto oldTime = std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
  std::filesystem::last_write_time(oldDirectory, oldTime);

  const auto result = MediaTempWorkspaceSweeper::sweep(temp.path(), std::chrono::hours(24));
  EXPECT_EQ(result.directoriesRemoved, 1u);
  EXPECT_FALSE(std::filesystem::exists(oldDirectory));
  EXPECT_TRUE(std::filesystem::exists(newDirectory));
}

TEST(MediaTempWorkspaceTest, DryRunMeasuresWithoutDeleting) {
  TemporaryDirectory temp;
  const auto oldDirectory = temp.path() / "old";
  std::filesystem::create_directories(oldDirectory);
  std::filesystem::last_write_time(oldDirectory,
          std::filesystem::file_time_type::clock::now() - std::chrono::hours(48));

  const auto result = MediaTempWorkspaceSweeper::sweep(temp.path(), std::chrono::hours(1), {}, true);
  EXPECT_TRUE(result.dryRun);
  EXPECT_EQ(result.directoriesRemoved, 1u);
  EXPECT_TRUE(std::filesystem::exists(oldDirectory));
}

} // namespace anonymous
} // namespace coral::test
