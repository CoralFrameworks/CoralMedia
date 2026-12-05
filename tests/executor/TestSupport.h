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

#ifndef CORAL_EXECUTOR_TEST_SUPPORT_H
#define CORAL_EXECUTOR_TEST_SUPPORT_H

#include <coral/executor/MediaExecutor.h>

#include "private/executor/MediaTaskControl.h"
#include "private/executor/MediaTaskHandleAccess.h"
#include "private/executor/MediaTaskQueue.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

namespace coral::test {

/**
 * A temporary directory that removes itself, so a failing assertion does not leave a workspace tree
 * behind in the developer's temp directory.
 */
class TemporaryDirectory final {
  public:
  explicit TemporaryDirectory(const std::string& prefix = "coral-executor-test") {
    static std::atomic<uint64_t> counter{ 0 };
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    mPath = std::filesystem::temp_directory_path() /
            (prefix + "-" + std::to_string(currentProcessId()) + "-" + std::to_string(stamp) + "-" +
                    std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(mPath);
  }

  ~TemporaryDirectory() {
    std::error_code error;
    std::filesystem::remove_all(mPath, error);
  }

  TemporaryDirectory(const TemporaryDirectory&) = delete;
  TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return mPath; }

  private:
  std::filesystem::path mPath;
};

/** Waits until @p predicate is true or the timeout expires. */
template<typename Predicate>
bool waitUntil(Predicate predicate, const std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return predicate();
}

/** A configuration with small, fast lanes and a per-test temp root. */
inline MediaExecutorConfig testConfig(const std::filesystem::path& tempRoot,
        const std::string& name = "test-executor") {
  MediaExecutorConfig config = MediaExecutorConfig::defaults(4);
  config.name = name;
  config.tempRoot = tempRoot;
  config.sweepOrphansOnStart = false;
  config.schedulerTick = std::chrono::milliseconds(5);
  config.shutdown.gracePeriod = std::chrono::seconds(2);
  config.shutdown.forceKillTimeout = std::chrono::seconds(1);
  config.backpressure.alertWindow = std::chrono::seconds(1);
  for (MediaLaneConfig& lane: config.lanes) {
    lane.coreThreads = 1;
    lane.maxThreads = 2;
    lane.queueCapacity = 64;
    lane.keepAlive = std::chrono::seconds(1);
  }
  return config;
}

/** Configures one lane explicitly. */
inline void configureLane(MediaExecutorConfig& config, const MediaTaskLane lane, const uint32_t coreThreads,
        const uint32_t maxThreads, const uint32_t queueCapacity,
        const MediaRejectPolicy policy = MediaRejectPolicy::kAbort) {
  MediaLaneConfig& laneConfig = config.lane(lane);
  laneConfig.coreThreads = coreThreads;
  laneConfig.maxThreads = maxThreads;
  laneConfig.queueCapacity = queueCapacity;
  laneConfig.rejectPolicy = policy;
}

/** Builds a handle around a control block, for the white-box queue tests. */
inline MediaTaskHandle makeHandle(const std::string& id, const MediaTaskPriority priority = MediaTaskPriority::kNormal,
        const std::string& tenant = "tenant", MediaTaskType type = MediaTaskType::kGeneric) {
  MediaTaskSpec spec = MediaTaskSpec::create(type, priority);
  spec.metadata.taskId = id;
  spec.metadata.tenantId = tenant;
  auto task = makeMediaTask([](MediaTaskContext&) { return MediaTaskResult::success(); });
  auto control = std::make_shared<MediaTaskControl>(spec, task, id, MediaCancelToken{});
  return MediaTaskHandleAccess::make(std::move(control));
}

inline MediaTaskHandle makeQueueHandle(const std::string& id, const MediaTaskPriority priority,
        const std::string& tenant = "tenant") {
  return makeHandle(id, priority, tenant);
}

/** A task that blocks until the gate opens, then reports whether it ran. */
class GateTask final : public MediaTask {
  public:
  explicit GateTask(std::shared_ptr<std::atomic<bool>> ran)
          : mRan(std::move(ran)) {}

  MediaTaskResult run(MediaTaskContext& context) override {
    ++mStarted;
    while (!context.isCancelled()) {
      if (mGate.load(std::memory_order_acquire)) {
        mRan->store(true, std::memory_order_release);
        return MediaTaskResult::success();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
  }

  void open() { mGate.store(true, std::memory_order_release); }

  [[nodiscard]] int started() const noexcept { return mStarted.load(std::memory_order_relaxed); }

  private:
  std::shared_ptr<std::atomic<bool>> mRan;
  std::atomic<bool> mGate{ false };
  std::atomic<int> mStarted{ 0 };
};

} // namespace coral::test

#endif // CORAL_EXECUTOR_TEST_SUPPORT_H
