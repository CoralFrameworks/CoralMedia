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

MediaProcessOptions shellOptions(const std::string& script) {
#if defined(_WIN32)
  MediaProcessOptions options;
  options.program = "cmd.exe";
  options.arguments = { "/c", script };
  return options;
#else
  MediaProcessOptions options;
  options.program = "/bin/sh";
  options.arguments = { "-c", script };
  return options;
#endif
}

TEST(MediaSubprocessTest, RejectsInvalidOptions) {
  MediaProcessOptions options;
  MediaTaskError error;
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, &error);
  EXPECT_FALSE(process);
  EXPECT_EQ(error.code, MediaTaskErrorCode::kInvalidArgument);

  options.program = "definitely-not-a-real-program-xyz";
  error = MediaTaskError{};
  process = MediaSubprocess::spawn(options, MediaCancelToken{}, &error);
  EXPECT_FALSE(process);
  EXPECT_FALSE(error.ok());
}

TEST(MediaSubprocessTest, CapturesOutputAndExitCode) {
  auto options = shellOptions("echo coral-executor");
  options.maxCapturedBytes = 4096;
  MediaTaskError error;
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, &error);
  ASSERT_TRUE(process != nullptr) << error.toString();
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  const MediaProcessResult result = process->result();
  EXPECT_TRUE(result.ok());
  EXPECT_EQ(result.exitCode, 0);
  EXPECT_NE(result.output.find("coral-executor"), std::string::npos);
}

TEST(MediaSubprocessTest, ReportsNonZeroExit) {
  auto options = shellOptions("exit 7");
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, nullptr);
  ASSERT_TRUE(process != nullptr);
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  const MediaProcessResult result = process->result();
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.exitCode, 7);
  EXPECT_EQ(result.error.code, MediaTaskErrorCode::kSubprocessFailure);
}

TEST(MediaSubprocessTest, HitsTheTimeoutAndKillsTheProcess) {
  auto options = shellOptions(
#if defined(_WIN32)
          "ping -n 10 127.0.0.1 > nul"
#else
          "sleep 5"
#endif
  );
  options.timeout = std::chrono::milliseconds(250);
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, nullptr);
  ASSERT_TRUE(process != nullptr);
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  const MediaProcessResult result = process->result();
  EXPECT_TRUE(result.timedOut);
  EXPECT_FALSE(result.ok());
  EXPECT_FALSE(process->isRunning());
}

TEST(MediaSubprocessTest, CancellationKillsTheProcess) {
  MediaCancelToken token;
  auto options = shellOptions(
#if defined(_WIN32)
          "ping -n 10 127.0.0.1 > nul"
#else
          "sleep 5"
#endif
  );
  auto process = MediaSubprocess::spawn(options, token, nullptr);
  ASSERT_TRUE(process != nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_TRUE(process->isRunning());
  token.cancel(MediaCancelReason::kUserRequested);
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  const MediaProcessResult result = process->result();
  EXPECT_TRUE(result.cancelled);
  EXPECT_FALSE(result.ok());
}

TEST(MediaSubprocessTest, TerminateAndKillAreIdempotent) {
  auto options = shellOptions("echo done");
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, nullptr);
  ASSERT_TRUE(process != nullptr);
  EXPECT_TRUE(process->terminate(std::chrono::seconds(5)));
  // Idempotent: the process is already gone, and kill still reports that it is not running.
  EXPECT_TRUE(process->kill());
  EXPECT_FALSE(process->isRunning());
}

TEST(MediaSubprocessTest, ReadsALargeStreamWithoutBlocking) {
  auto options = shellOptions(
#if defined(_WIN32)
          "dir /s /b %WINDIR%\\System32"
#else
          "ls -R /usr/lib 2>/dev/null | head -c 200000"
#endif
  );
  options.maxCapturedBytes = 1 << 20;
  options.timeout = std::chrono::seconds(20);
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, nullptr);
  ASSERT_TRUE(process != nullptr);
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(30)));
  const MediaProcessResult result = process->result();
  EXPECT_TRUE(result.exited);
  EXPECT_GT(result.capturedBytes, 1000u);
  EXPECT_LE(result.output.size(), options.maxCapturedBytes);
}

TEST(MediaSubprocessTest, InheritsTheWorkingDirectory) {
  TemporaryDirectory temp;
  auto options = shellOptions(
#if defined(_WIN32)
          "cd"
#else
          "pwd"
#endif
  );
  options.workingDirectory = temp.path();
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, nullptr);
  ASSERT_TRUE(process != nullptr);
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  const std::string output = process->result().output;
  EXPECT_NE(output.find(temp.path().filename().string()), std::string::npos) << output;
}

TEST(MediaSubprocessTest, AppliesEnvironmentAdditions) {
  auto options = shellOptions(
#if defined(_WIN32)
          "echo %CORAL_EXECUTOR_TEST_VALUE%"
#else
          "printf $CORAL_EXECUTOR_TEST_VALUE"
#endif
  );
  options.environment.emplace_back("CORAL_EXECUTOR_TEST_VALUE", "coral-value");
  MediaTaskError error;
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, &error);
  ASSERT_TRUE(process != nullptr) << error.toString();
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  EXPECT_NE(process->result().output.find("coral-value"), std::string::npos);
}

TEST(MediaSubprocessTest, ForwardsStdoutChunks) {
  std::atomic<int> chunks{ 0 };
  std::string collected;
  std::mutex collectedMutex;
  auto options = shellOptions("echo chunked-output");
  options.onStdout = [&](std::string_view chunk) {
    chunks.fetch_add(1);
    std::lock_guard<std::mutex> lock(collectedMutex);
    collected.append(chunk);
  };
  auto process = MediaSubprocess::spawn(options, MediaCancelToken{}, nullptr);
  ASSERT_TRUE(process != nullptr);
  EXPECT_TRUE(process->waitFor(std::chrono::seconds(10)));
  EXPECT_GT(chunks.load(), 0);
  std::lock_guard<std::mutex> lock(collectedMutex);
  EXPECT_NE(collected.find("chunked-output"), std::string::npos);
}

} // namespace anonymous
} // namespace coral::test
