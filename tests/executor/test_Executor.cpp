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
#include <numeric>
#include <vector>

namespace coral::test {
namespace {

MediaLaneConfig& laneConfig(MediaExecutorConfig& config, const MediaTaskLane lane) { return config.lane(lane); }

void makeSingleThreaded(MediaExecutorConfig& config, const MediaTaskLane laneId, const uint32_t queueCapacity,
        const MediaRejectPolicy policy) {
  MediaLaneConfig& lane = laneConfig(config, laneId);
  lane.coreThreads = 1;
  lane.maxThreads = 1;
  lane.queueCapacity = queueCapacity;
  lane.rejectPolicy = policy;
}

TEST(MediaExecutorTest, ExecutesATaskAndReportsProgress) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 16, MediaRejectPolicy::kAbort);
  MediaThreadPoolExecutor executor(config);

  std::atomic<bool> ran{ false };
  auto spec = MediaTaskSpec::create(MediaTaskType::kTranscode, MediaTaskPriority::kHigh)
                      .withTenant("acme")
                      .withTraceId("trace-1")
                      .withExecutionTimeout(std::chrono::seconds(5));

  const MediaTaskHandle handle = executor.submit(spec, [&](MediaTaskContext& context) {
    ran.store(true);
    EXPECT_EQ(context.metadata().tenantId, "acme");
    EXPECT_EQ(context.attempt(), 1u);
    EXPECT_FALSE(context.isCancelled());
    EXPECT_TRUE(context.reportProgress(0.5, "half"));
    return MediaTaskResult::success(1.0);
  });

  ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(ran.load());
  EXPECT_TRUE(handle.result().ok());
  EXPECT_EQ(handle.state(), MediaTaskState::kSucceeded);
  EXPECT_DOUBLE_EQ(handle.progress(), 1.0);
  EXPECT_EQ(handle.spec().metadata.taskId, handle.id());

  const MediaExecutorMetricsSnapshot metrics = executor.metrics();
  EXPECT_GE(metrics.completed, 1u);
  EXPECT_EQ(metrics.running, 0u);
}

TEST(MediaExecutorTest, ServesHigherPriorityFirst) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 16, MediaRejectPolicy::kAbort);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));

  std::mutex orderMutex;
  std::vector<std::string> order;
  const auto record = [&](const std::string& name) {
    return [&, name](MediaTaskContext&) {
      std::lock_guard<std::mutex> lock(orderMutex);
      order.push_back(name);
      return MediaTaskResult::success();
    };
  };

  auto low = executor.submit(MediaTaskSpec::create(MediaTaskType::kGeneric, MediaTaskPriority::kLow), record("low"));
  auto normal =
          executor.submit(MediaTaskSpec::create(MediaTaskType::kGeneric, MediaTaskPriority::kNormal), record("normal"));
  auto high = executor.submit(MediaTaskSpec::create(MediaTaskType::kGeneric, MediaTaskPriority::kHigh), record("high"));

  gate->open();
  ASSERT_TRUE(blocker.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(low.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(normal.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(high.waitFor(std::chrono::seconds(10)));

  std::lock_guard<std::mutex> lock(orderMutex);
  ASSERT_EQ(order.size(), 3u);
  EXPECT_EQ(order[0], "high");
  EXPECT_EQ(order[1], "normal");
  EXPECT_EQ(order[2], "low");
}

TEST(MediaExecutorTest, MergesDuplicateSubmissions) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 16, MediaRejectPolicy::kAbort);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto spec = MediaTaskSpec::create(MediaTaskType::kTranscode).withIdempotencyKey("asset-42/720p").withTenant("acme");
  auto first = executor.trySubmit(gate, spec);
  ASSERT_EQ(first.outcome, MediaSubmitOutcome::kAccepted);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));

  auto second = executor.trySubmit(gate, spec);
  EXPECT_EQ(second.outcome, MediaSubmitOutcome::kMerged);
  EXPECT_EQ(second.handle.id(), first.handle.id());
  EXPECT_EQ(gate->started(), 1);

  gate->open();
  EXPECT_TRUE(first.handle.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(second.handle.waitFor(std::chrono::seconds(10)));
  EXPECT_EQ(executor.metrics().merged, 1u);
}

TEST(MediaExecutorTest, TimesOutACooperativeTask) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  auto spec = MediaTaskSpec::create(MediaTaskType::kDecode).withExecutionTimeout(std::chrono::milliseconds(120));
  std::atomic<bool> observedCancel{ false };
  const MediaTaskHandle handle = executor.submit(spec, [&](MediaTaskContext& context) {
    while (!context.isCancelled()) {
      context.sleepFor(std::chrono::milliseconds(10));
    }
    observedCancel.store(true);
    return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
  });

  ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));
  EXPECT_EQ(handle.state(), MediaTaskState::kTimedOut);
  EXPECT_EQ(handle.result().error.code, MediaTaskErrorCode::kTimedOut);
  EXPECT_TRUE(observedCancel.load());
}

TEST(MediaExecutorTest, RetriesARetryableFailure) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  std::atomic<int> attempts{ 0 };
  auto spec = MediaTaskSpec::create(MediaTaskType::kUpload)
                      .withRetry(MediaRetryPolicy{ 4, std::chrono::milliseconds(10), std::chrono::milliseconds(50), 2.0,
                          0.0, false });
  const MediaTaskHandle handle = executor.submit(spec, [&](MediaTaskContext& context) {
    const int attempt = attempts.fetch_add(1) + 1;
    if (attempt < 3) {
      return MediaTaskResult::failure(MediaTaskError::ioFailure("transient", 0, true), MediaTaskState::kFailed);
    }
    EXPECT_EQ(context.attempt(), 3u);
    return MediaTaskResult::success();
  });

  ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(handle.result().ok());
  EXPECT_EQ(handle.result().attempts, 3u);
  EXPECT_EQ(attempts.load(), 3);
  EXPECT_GE(executor.metrics().retried, 2u);
}

TEST(MediaExecutorTest, RejectsWhenTheQueueIsFull) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 1, MediaRejectPolicy::kAbort);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));

  auto queued =
          executor.submit(MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute), gate);
  auto rejected = executor.trySubmit(makeMediaTask([](MediaTaskContext&) { return MediaTaskResult::success(); }),
          MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute));

  EXPECT_EQ(rejected.outcome, MediaSubmitOutcome::kRejected);
  EXPECT_EQ(rejected.error.code, MediaTaskErrorCode::kRejectedQueueFull);
  EXPECT_EQ(rejected.handle.state(), MediaTaskState::kRejected);
  EXPECT_GE(executor.metrics().rejected, 1u);

  gate->open();
  EXPECT_TRUE(blocker.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(queued.waitFor(std::chrono::seconds(10)));
}

TEST(MediaExecutorTest, CallerRunsPolicyExecutesOnTheSubmittingThread) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 1, MediaRejectPolicy::kCallerRuns);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));
  auto queued =
          executor.submit(MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute), gate);

  std::atomic<std::thread::id> executedOn{};
  auto result = executor.trySubmit(makeMediaTask([&](MediaTaskContext&) {
    executedOn.store(std::this_thread::get_id());
    return MediaTaskResult::success();
  }),
          MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute));

  EXPECT_EQ(result.outcome, MediaSubmitOutcome::kCallerRuns);
  EXPECT_EQ(executedOn.load(), std::this_thread::get_id());
  EXPECT_TRUE(result.handle.isDone());
  EXPECT_TRUE(result.handle.result().ok());

  gate->open();
  EXPECT_TRUE(blocker.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(queued.waitFor(std::chrono::seconds(10)));
}

TEST(MediaExecutorTest, PersistPolicyParksTheTaskUntilCapacityFrees) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 1, MediaRejectPolicy::kPersist);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));
  auto queued =
          executor.submit(MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute), gate);

  std::atomic<bool> spilledRan{ false };
  auto spilled = executor.trySubmit(makeMediaTask([&](MediaTaskContext&) {
    spilledRan.store(true);
    return MediaTaskResult::success();
  }),
          MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute));

  EXPECT_EQ(spilled.outcome, MediaSubmitOutcome::kPersisted);
  EXPECT_EQ(spilled.handle.state(), MediaTaskState::kDelayed);

  gate->open();
  ASSERT_TRUE(blocker.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(queued.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(spilled.handle.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(spilledRan.load());
  EXPECT_TRUE(spilled.handle.result().ok());
}

TEST(MediaExecutorTest, DiscardOldestPolicyEvictsTheOldestQueuedTask) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 1, MediaRejectPolicy::kDiscardOldest);
  MediaThreadPoolExecutor executor(config);

  auto gate = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto blocker = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), gate);
  ASSERT_TRUE(waitUntil([&]() { return gate->started() > 0; }));

  std::atomic<bool> oldRan{ false };
  auto oldTask = executor.submit(makeMediaTask([&](MediaTaskContext&) {
    oldRan.store(true);
    return MediaTaskResult::success();
  }),
          MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute));

  std::atomic<bool> newRan{ false };
  auto newTask = executor.submit(makeMediaTask([&](MediaTaskContext&) {
    newRan.store(true);
    return MediaTaskResult::success();
  }),
          MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute));

  gate->open();
  ASSERT_TRUE(newTask.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(blocker.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(oldTask.waitFor(std::chrono::seconds(10)));
  EXPECT_FALSE(oldRan.load());
  EXPECT_EQ(oldTask.state(), MediaTaskState::kCancelled);
  EXPECT_TRUE(newRan.load());
  EXPECT_TRUE(newTask.result().ok());
}

TEST(MediaExecutorTest, EnforcesTheTenantQuota) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  config.defaultTenantQuota.maxQueued = 1;
  config.defaultTenantQuota.maxRunning = 1;
  laneConfig(config, MediaTaskLane::kCompute).coreThreads = 2;
  laneConfig(config, MediaTaskLane::kCompute).maxThreads = 2;
  MediaThreadPoolExecutor executor(config);

  auto gateA = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto a1 = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode).withTenant("tenant-a"), gateA);
  auto a2 = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode).withTenant("tenant-a"), gateA);
  auto rejected = executor.trySubmit(gateA, MediaTaskSpec::create(MediaTaskType::kTranscode).withTenant("tenant-a"));
  EXPECT_EQ(rejected.outcome, MediaSubmitOutcome::kRejected);
  EXPECT_EQ(rejected.error.code, MediaTaskErrorCode::kRejectedTenantQuota);

  auto gateB = std::make_shared<GateTask>(std::make_shared<std::atomic<bool>>(false));
  auto otherTenant = executor.trySubmit(gateB, MediaTaskSpec::create(MediaTaskType::kTranscode).withTenant("tenant-b"));
  EXPECT_EQ(otherTenant.outcome, MediaSubmitOutcome::kAccepted);

  gateA->open();
  gateB->open();
  EXPECT_TRUE(a1.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(a2.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(otherTenant.handle.waitFor(std::chrono::seconds(10)));
}

TEST(MediaExecutorTest, LimitsConcurrentGpuUse) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  config.resources.gpuDevices = 1;
  laneConfig(config, MediaTaskLane::kGpu).coreThreads = 2;
  laneConfig(config, MediaTaskLane::kGpu).maxThreads = 2;
  laneConfig(config, MediaTaskLane::kGpu).queueCapacity = 8;
  MediaThreadPoolExecutor executor(config);

  std::atomic<int> active{ 0 };
  std::atomic<int> peak{ 0 };
  const auto run = [&](MediaTaskContext&) {
    const int now = active.fetch_add(1) + 1;
    int observed = peak.load();
    while (now > observed && !peak.compare_exchange_weak(observed, now)) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    active.fetch_sub(1);
    return MediaTaskResult::success();
  };

  auto spec = MediaTaskSpec::create(MediaTaskType::kThumbnail, MediaTaskPriority::kHigh)
                      .withLane(MediaTaskLane::kGpu)
                      .withResources({ .gpuUnits = 1 });
  auto first = executor.submit(spec, run);
  auto second = executor.submit(spec, run);
  ASSERT_TRUE(first.waitFor(std::chrono::seconds(10)));
  ASSERT_TRUE(second.waitFor(std::chrono::seconds(10)));
  EXPECT_EQ(peak.load(), 1);
}

TEST(MediaExecutorTest, CancelsRunningAndQueuedTasks) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  makeSingleThreaded(config, MediaTaskLane::kCompute, 8, MediaRejectPolicy::kAbort);
  MediaThreadPoolExecutor executor(config);

  std::atomic<bool> runningCancelled{ false };
  auto running = executor.submit(MediaTaskSpec::create(MediaTaskType::kTranscode), [&](MediaTaskContext& context) {
    while (!context.isCancelled()) {
      context.sleepFor(std::chrono::milliseconds(5));
    }
    runningCancelled.store(true);
    return MediaTaskResult::failure(MediaTaskError::cancelled(context.cancelReason()), MediaTaskState::kCancelled);
  });
  ASSERT_TRUE(waitUntil([&]() { return executor.runningTasks().size() == 1; }));

  std::atomic<bool> queuedRan{ false };
  auto queued = executor.submit(MediaTaskSpec::create(MediaTaskType::kThumbnail).withLane(MediaTaskLane::kCompute),
          [&](MediaTaskContext&) {
            queuedRan.store(true);
            return MediaTaskResult::success();
          });

  EXPECT_TRUE(queued.cancel());
  ASSERT_TRUE(queued.waitFor(std::chrono::seconds(5)));
  EXPECT_EQ(queued.state(), MediaTaskState::kCancelled);
  EXPECT_FALSE(queuedRan.load());

  EXPECT_TRUE(running.cancel());
  ASSERT_TRUE(running.waitFor(std::chrono::seconds(5)));
  EXPECT_EQ(running.state(), MediaTaskState::kCancelled);
  EXPECT_TRUE(runningCancelled.load());
}

TEST(MediaExecutorTest, NotifiesObservers) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  struct CountingObserver final : MediaExecutorObserver {
    std::atomic<int> submitted{ 0 };
    std::atomic<int> stateChanged{ 0 };
    std::atomic<int> progress{ 0 };
    std::atomic<int> rejected{ 0 };

    void onTaskSubmitted(const MediaTaskSnapshot&) override { submitted.fetch_add(1); }
    void onTaskStateChanged(const MediaTaskSnapshot&, MediaTaskState) override { stateChanged.fetch_add(1); }
    void onTaskProgress(const MediaTaskSnapshot&) override { progress.fetch_add(1); }
    void onTaskRejected(const MediaTaskSpec&, const MediaTaskError&) override { rejected.fetch_add(1); }
  };

  auto observer = std::make_shared<CountingObserver>();
  executor.addObserver(observer);

  auto handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [](MediaTaskContext& context) {
    context.reportProgress(0.5, "halfway");
    return MediaTaskResult::success();
  });
  ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));

  EXPECT_TRUE(waitUntil([&]() { return observer->submitted.load() >= 1 && observer->stateChanged.load() >= 2; }))
          << "submitted=" << observer->submitted.load() << " stateChanged=" << observer->stateChanged.load();
  EXPECT_GE(observer->progress.load(), 1);

  executor.removeObserver(observer);
  EXPECT_TRUE(
          executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode),
                          [](MediaTaskContext&) { return MediaTaskResult::success(); })
                  .waitFor(std::chrono::seconds(10)));
}

TEST(MediaExecutorTest, ReportsMetricsAndDeadLetters) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  for (int index = 0; index < 3; ++index) {
    auto handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode),
            [](MediaTaskContext&) { return MediaTaskResult::success(); });
    ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));
  }

  auto failed = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode), [](MediaTaskContext&) {
    return MediaTaskResult::failure(MediaTaskError::internal("synthetic failure"), MediaTaskState::kFailed);
  });
  ASSERT_TRUE(failed.waitFor(std::chrono::seconds(10)));

  EXPECT_TRUE(executor.waitForIdle(std::chrono::seconds(5)));
  const MediaExecutorMetricsSnapshot metrics = executor.metrics();
  EXPECT_GE(metrics.completed, 3u);
  EXPECT_GE(metrics.failed, 1u);
  EXPECT_EQ(metrics.running, 0u);
  EXPECT_EQ(metrics.queueDepth, 0u);
  EXPECT_EQ(metrics.lanes.size(), kMediaTaskLaneCount);
  EXPECT_FALSE(metrics.toJson().empty());

  const auto deadLetters = executor.deadLetterTasks();
  ASSERT_FALSE(deadLetters.empty());
  EXPECT_EQ(deadLetters.back().taskId, failed.id());
}

TEST(MediaExecutorTest, AppliesAndRollsBackConfiguration) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  MediaExecutorConfig updated = executor.config();
  laneConfig(updated, MediaTaskLane::kCompute).maxThreads = 6;
  updated.defaultTenantQuota.maxRunning = 32;
  const MediaConfigUpdateResult applied = executor.applyConfig(updated);
  EXPECT_TRUE(applied.applied) << applied.error;
  EXPECT_GT(applied.revision, 0u);
  EXPECT_EQ(executor.config().lane(MediaTaskLane::kCompute).maxThreads, 6u);

  EXPECT_TRUE(executor.rollbackConfig(1));
  EXPECT_EQ(executor.config().lane(MediaTaskLane::kCompute).maxThreads,
          config.lane(MediaTaskLane::kCompute).maxThreads);

  MediaExecutorConfig renamed = executor.config();
  renamed.name = "another-name";
  const MediaConfigUpdateResult rejected = executor.applyConfig(renamed);
  EXPECT_FALSE(rejected.applied);
  EXPECT_NE(rejected.error.find("immutable"), std::string::npos);

  EXPECT_GE(executor.configHistory().size(), 3u);
}

TEST(MediaExecutorTest, RecoversTasksFromTheJournal) {
  TemporaryDirectory temp;
  auto journal = std::make_shared<InMemoryMediaTaskJournal>();

  MediaTaskJournalRecord record;
  record.taskId = "recovered-task";
  record.tenantId = "recovery";
  record.resumeKey = "test-resume";
  record.type = MediaTaskType::kDecode;
  record.lane = MediaTaskLane::kCompute;
  record.priority = MediaTaskPriority::kHigh;
  record.state = MediaTaskState::kRunning;
  record.attempts = 1;
  record.createdAtEpochMs = 1;
  ASSERT_TRUE(journal->append(record));

  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);
  executor.setJournal(journal);

  struct Handler final : MediaTaskRecoveryHandler {
    std::atomic<bool> ran{ false };

    MediaTaskRef restoreTask(const MediaTaskJournalRecord& restored) override {
      EXPECT_EQ(restored.taskId, "recovered-task");
      EXPECT_EQ(restored.tenantId, "recovery");
      return makeMediaTask([this](MediaTaskContext&) {
        ran.store(true);
        return MediaTaskResult::success();
      });
    }
  };

  Handler handler;
  EXPECT_EQ(executor.recoverTasks(handler), 1u);
  EXPECT_TRUE(executor.waitForIdle(std::chrono::seconds(10)));
  EXPECT_TRUE(handler.ran.load());
  EXPECT_GE(executor.metrics().recovered, 1u);
}

TEST(MediaExecutorTest, SweepsOrphanedWorkspaces) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  config.tempRoot = temp.path();
  config.orphanSweepAge = std::chrono::hours(1);
  MediaThreadPoolExecutor executor(config);

  const auto orphan = temp.path() / "orphan-workspace";
  std::filesystem::create_directories(orphan / "tenant");
  std::filesystem::last_write_time(orphan, std::filesystem::file_time_type::clock::now() - std::chrono::hours(48));

  const auto result = executor.sweepOrphanWorkspaces();
  EXPECT_EQ(result.directoriesRemoved, 1u);
  EXPECT_FALSE(std::filesystem::exists(orphan));
}

TEST(MediaExecutorTest, RejectsWhenTheGpuQuotaIsUnavailable) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  config.resources.gpuDevices = 0;
  MediaThreadPoolExecutor executor(config);

  auto result = executor.trySubmit(makeMediaTask([](MediaTaskContext&) { return MediaTaskResult::success(); }),
          MediaTaskSpec::create(MediaTaskType::kThumbnail)
                  .withLane(MediaTaskLane::kGpu)
                  .withResources({ .gpuUnits = 1 }));
  EXPECT_EQ(result.outcome, MediaSubmitOutcome::kRejected);
  EXPECT_EQ(result.error.code, MediaTaskErrorCode::kResourceExhausted);
}

TEST(MediaExecutorTest, AppliesPerTypeDefaultPolicies) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaTypePolicy policy;
  policy.type = MediaTaskType::kDecode;
  policy.priority = MediaTaskPriority::kHigh;
  policy.queueTimeout = std::chrono::milliseconds(2000);
  policy.executionTimeout = std::chrono::milliseconds(1234);
  policy.retry.maxAttempts = 3;
  config.typePolicies.push_back(policy);
  config.defaultExecutionTimeout = std::chrono::milliseconds(99);
  MediaThreadPoolExecutor executor(config);

  const MediaTaskHandle handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode),
          [](MediaTaskContext&) { return MediaTaskResult::success(); });
  EXPECT_EQ(handle.spec().priority, MediaTaskPriority::kHigh);
  EXPECT_EQ(handle.spec().queueTimeout.count(), 2000);
  EXPECT_EQ(handle.spec().executionTimeout.count(), 1234);
  EXPECT_EQ(handle.spec().retry.maxAttempts, 3u);
  ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));

  // An explicit value always wins over the type policy.
  const MediaTaskHandle explicitHandle =
          executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode, MediaTaskPriority::kLow)
                                  .withExecutionTimeout(std::chrono::milliseconds(4321)),
                  [](MediaTaskContext&) { return MediaTaskResult::success(); });
  EXPECT_EQ(explicitHandle.spec().priority, MediaTaskPriority::kLow);
  EXPECT_EQ(explicitHandle.spec().executionTimeout.count(), 4321);
  ASSERT_TRUE(explicitHandle.waitFor(std::chrono::seconds(10)));
}

TEST(MediaExecutorTest, InvokesTheCompletionCallbackOnce) {
  TemporaryDirectory temp;
  auto config = testConfig(temp.path());
  MediaThreadPoolExecutor executor(config);

  std::atomic<int> calls{ 0 };
  std::atomic<bool> succeeded{ false };
  const MediaTaskHandle handle = executor.submit(MediaTaskSpec::create(MediaTaskType::kDecode),
          [](MediaTaskContext&) { return MediaTaskResult::success(); });
  handle.onComplete([&](const MediaTaskResult& result) {
    calls.fetch_add(1);
    succeeded.store(result.ok());
  });
  ASSERT_TRUE(handle.waitFor(std::chrono::seconds(10)));
  EXPECT_TRUE(waitUntil([&]() { return calls.load() == 1; }));
  EXPECT_TRUE(succeeded.load());

  // A listener registered after completion runs immediately on this thread.
  std::atomic<int> lateCalls{ 0 };
  handle.onComplete([&](const MediaTaskResult& result) {
    lateCalls.fetch_add(1);
    EXPECT_TRUE(result.ok());
  });
  EXPECT_EQ(lateCalls.load(), 1);
}

} // namespace anonymous
} // namespace coral::test
