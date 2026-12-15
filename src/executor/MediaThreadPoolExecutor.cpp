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

#include <coral/executor/MediaThreadPoolExecutor.h>

#include <coral/core/task/AtomicWait.h>
#include <coral/core/task/ConditionVariable.h>
#include <coral/core/task/Mutex.h>
#include <coral/core/task/ThreadUtils.h>

#include <minilog/log.h>

#include "private/executor/MediaCircuitBreaker.h"
#include "private/executor/MediaEventDispatcher.h"
#include "private/executor/MediaLatencyHistogram.h"
#include "private/executor/MediaRateLimiter.h"
#include "private/executor/MediaTaskContextInternal.h"
#include "private/executor/MediaTaskControl.h"
#include "private/executor/MediaTaskHandleAccess.h"
#include "private/executor/MediaTaskQueue.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace coral {
namespace {

thread_local bool tlsExecutorWorker = false;

constexpr const char* kDefaultTenant = "_default";
constexpr auto kInfinite = std::chrono::steady_clock::time_point::max();

[[nodiscard]] std::string tenantKeyOf(const MediaTaskSpec& spec) {
  return spec.metadata.tenantId.empty() ? std::string(kDefaultTenant) : spec.metadata.tenantId;
}

[[nodiscard]] std::string joinMessages(const std::vector<std::string>& messages, const std::string& separator) {
  std::string joined;
  for (const std::string& message: messages) {
    if (!joined.empty()) {
      joined.append(separator);
    }
    joined.append(message);
  }
  return joined;
}

[[nodiscard]] std::string generateTaskId(const uint64_t sequence) {
  char buffer[80] = {};
  const auto now = static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count());
  std::snprintf(buffer, sizeof(buffer), "mt-%llu-%llx-%llx", static_cast<unsigned long long>(currentProcessId()),
          static_cast<unsigned long long>(sequence), now & 0xffffffffffffull);
  return std::string(buffer);
}

[[nodiscard]] ThreadUtils::Priority toThreadPriority(const MediaWorkerPriority priority) {
  switch (priority) {
    case MediaWorkerPriority::kBackground:
      return ThreadUtils::Priority::kBackground;
    case MediaWorkerPriority::kNormal:
      return ThreadUtils::Priority::kNormal;
    case MediaWorkerPriority::kDisplay:
      return ThreadUtils::Priority::kDisplay;
  }
  return ThreadUtils::Priority::kNormal;
}

} // namespace anonymous

class MediaThreadPoolExecutor::Impl final {
  public:
  explicit Impl(MediaExecutorConfig config);
  ~Impl();

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  MediaSubmitResult submit(MediaTaskRef task, MediaTaskSpec spec);
  bool shutdown(MediaShutdownMode mode, std::chrono::milliseconds grace);
  bool waitForIdle(std::chrono::milliseconds timeout);
  bool isShuttingDown() const noexcept { return mShuttingDown.load(std::memory_order_acquire); }

  [[nodiscard]] const std::string& name() const noexcept { return mName; }

  [[nodiscard]] bool leakRequired() const noexcept { return mLeakRequired.load(std::memory_order_acquire); }

  MediaExecutorConfig config() const;
  MediaResourceUsage resourceUsage() const;
  MediaExecutorMetricsSnapshot metrics() const;
  std::optional<MediaTaskHandle> find(const std::string& taskId) const;
  bool cancel(const std::string& taskId, MediaCancelReason reason);
  uint32_t cancelTenant(const std::string& tenantId, MediaCancelReason reason);
  std::vector<MediaTaskSnapshot> queuedTasks(const std::optional<MediaTaskLane>& lane, std::size_t limit) const;
  std::vector<MediaTaskSnapshot> runningTasks(std::size_t limit) const;
  std::vector<MediaTaskSnapshot> deadLetterTasks() const;
  void addObserver(std::shared_ptr<MediaExecutorObserver> observer);
  void removeObserver(const std::shared_ptr<MediaExecutorObserver>& observer);
  MediaConfigUpdateResult applyConfig(const MediaExecutorConfig& config);
  bool rollbackConfig(uint32_t steps);
  std::vector<MediaConfigAuditEntry> configHistory() const;
  void setJournal(std::shared_ptr<MediaTaskJournal> journal);
  std::size_t recoverTasks(MediaTaskRecoveryHandler& handler);
  MediaTempWorkspaceSweepResult sweepOrphanWorkspaces();

  private:
  struct WorkerHandle {
    std::thread thread;
    std::atomic<bool> done{ false };
  };

  struct Lane {
    MediaLaneConfig config;
    std::unique_ptr<MediaTaskQueue> queue;
    mutable coral::Mutex mutex;
    coral::ConditionVariable cv;
    std::vector<std::shared_ptr<WorkerHandle>> workers;
    uint32_t threadCount = 0;
    uint32_t idleCount = 0;
    uint32_t activeCount = 0;

    std::atomic<uint64_t> submitted{ 0 };
    std::atomic<uint64_t> started{ 0 };
    std::atomic<uint64_t> completed{ 0 };
    std::atomic<uint64_t> failed{ 0 };
    std::atomic<uint64_t> cancelled{ 0 };
    std::atomic<uint64_t> timedOut{ 0 };
    std::atomic<uint64_t> retried{ 0 };
    std::atomic<uint64_t> rejected{ 0 };
    std::atomic<uint64_t> deduplicated{ 0 };
    MediaLatencyHistogram queueWaitHistogram;
    MediaLatencyHistogram executionHistogram;
  };

  struct RunningEntry {
    MediaTaskHandle handle;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    bool cancelRequested = false;
    MediaCancelReason cancelReason = MediaCancelReason::kNone;
    uint32_t attempt = 0;
  };

  struct DelayedEntry {
    MediaTaskHandle handle;
    MediaTaskRef task;
    uint32_t attempt = 0;
  };

  struct TenantState {
    uint32_t queued = 0;
    uint32_t running = 0;
  };

  static std::size_t laneIndex(const MediaTaskLane lane) noexcept { return static_cast<std::size_t>(lane); }

  [[nodiscard]] Lane& laneFor(const MediaTaskLane lane) noexcept { return mLanes[laneIndex(lane)]; }

  // Configuration and construction.
  void buildTempRoot();
  void startLanes();
  void startScheduler();
  void openJournal();

  // Submission.
  MediaSubmitResult rejectSubmission(const MediaTaskSpec& spec, const MediaTaskRef& task, MediaTaskError error);
  MediaSubmitResult rejectAdmitted(const MediaTaskHandle& handle, MediaTaskError error);
  void applySpecDefaults(MediaTaskSpec& spec, const MediaExecutorConfig& config) const;
  bool pushToLane(const MediaTaskHandle& handle, const MediaTaskRef& task, MediaTaskLane lane);
  void scheduleDelayed(const MediaTaskHandle& handle, const MediaTaskRef& task,
          std::chrono::steady_clock::time_point when, uint32_t attempt);
  void persistToSpill(const MediaTaskHandle& handle, const MediaTaskRef& task, uint32_t attempt);

  // Execution.
  void ensureWorker(Lane& lane);
  void workerLoop(Lane& lane, WorkerHandle& worker);
  void executeEntry(MediaQueuedTask item, Lane& lane);
  void runAttempt(const MediaTaskHandle& handle, const MediaTaskRef& task, Lane& lane);
  MediaTaskResult invokeTask(const MediaTaskRef& task, MediaTaskContext& context);
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> attemptDeadline(const MediaTaskSpec& spec,
          std::chrono::steady_clock::time_point submitted, std::chrono::steady_clock::time_point now) const;

  // Completion.
  void finishAttempt(const MediaTaskHandle& handle, const MediaTaskRef& task, Lane& lane, MediaTaskResult result,
          std::optional<MediaCancelReason> overrideReason);
  void completeTask(const MediaTaskHandle& handle, Lane& lane, MediaTaskResult result);
  void completeQueued(const MediaTaskHandle& handle, MediaTaskState state, MediaTaskError error);
  void retryLater(const MediaTaskHandle& handle, const MediaTaskRef& task, Lane& lane, MediaTaskResult result);
  void recordTerminalMetrics(Lane& lane, MediaTaskState state);
  void recordDeadLetter(const MediaTaskHandle& handle);

  // Cancellation.
  bool cancelHandle(const MediaTaskHandle& handle, MediaCancelReason reason);
  void handleControlCancelled(const MediaTaskHandle& handle, MediaCancelReason reason);
  void cancelPending(const MediaCancelReason reason);
  void cancelRunning(const MediaCancelReason reason);

  // Scheduler.
  void schedulerLoop();
  void schedulerTick(std::chrono::steady_clock::time_point now);
  void moveDueDelayed(std::chrono::steady_clock::time_point now);
  void expireQueued(std::chrono::steady_clock::time_point now);
  void expireRunning(std::chrono::steady_clock::time_point now);
  void refillSpill();
  void evaluateAlerts(std::chrono::steady_clock::time_point now);
  void raiseAlert(MediaAlert alert, const std::string& message, std::chrono::steady_clock::time_point now);
  void wakeScheduler();

  // Observability.
  void dispatch(const MediaExecutorEvent& event);
  void postSubmitted(const MediaTaskHandle& handle);
  void postStateChanged(const MediaTaskHandle& handle, MediaTaskState previous);
  void postProgress(const MediaTaskHandle& handle);
  void postRejected(const MediaTaskSpec& spec, const MediaTaskError& error);
  void postAlert(MediaAlert alert, const std::string& message);

  // Journal.
  void journalAppend(const MediaTaskHandle& handle, MediaTaskState state, uint32_t attempts);
  void journalRemove(const std::string& taskId);

  // Counters under mMutex.
  void markQueuedAdmitted(const std::string& tenant);
  void markQueuedToRunning(const std::string& tenant);
  void markRunningToQueued(const std::string& tenant);
  void markRunningFinished(const std::string& tenant);
  void markQueuedFinished(const std::string& tenant);

  [[nodiscard]] bool waitForIdleLocked(std::chrono::milliseconds timeout);
  [[nodiscard]] bool resourcePressureHigh(const MediaResourceRequest& request, double highWatermark) const;
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> queueDeadline(const MediaTaskSpec& spec,
          std::chrono::steady_clock::time_point submitted, std::chrono::steady_clock::time_point now) const;
  void spawnCoreWorkers(Lane& lane);
  void stopLanes();

  std::string mName;
  mutable coral::Mutex mMutex;
  MediaExecutorConfig mConfig;
  std::filesystem::path mInstanceRoot;
  std::filesystem::path mWorkspaceRoot;
  MediaPathPolicy mPathPolicy;

  std::array<Lane, kMediaTaskLaneCount> mLanes;
  std::atomic<int64_t> mSchedulerTickMs{ 20 };
  std::atomic<bool> mAccepting{ true };
  std::atomic<bool> mStopping{ false };
  std::atomic<bool> mShuttingDown{ false };
  std::atomic<bool> mShutdownComplete{ false };
  std::atomic<bool> mLeakRequired{ false };
  bool mShutdownSuccess = false;
  std::atomic<uint32_t> mActiveWorkerThreads{ 0 };

  std::atomic<uint64_t> mTaskSequence{ 0 };
  std::atomic<uint64_t> mQueuedCount{ 0 };
  std::atomic<uint64_t> mRunningCount{ 0 };
  std::atomic<int64_t> mSubprocessCount{ 0 };
  coral::ConditionVariable mIdleCv;

  std::unordered_map<std::string, MediaTaskHandle> mInFlight;
  std::unordered_map<std::string, std::weak_ptr<MediaTaskControl>> mDedupe;
  std::unordered_map<std::string, TenantState> mTenants;
  std::unordered_map<std::string, RunningEntry> mRunning;
  std::multimap<std::chrono::steady_clock::time_point, DelayedEntry> mDelayed;
  std::unordered_map<std::string, std::multimap<std::chrono::steady_clock::time_point, DelayedEntry>::iterator>
          mDelayedIndex;
  std::deque<DelayedEntry> mSpill;
  std::deque<MediaTaskSnapshot> mDeadLetters;
  std::vector<std::shared_ptr<MediaExecutorObserver>> mObservers;
  std::vector<MediaConfigAuditEntry> mHistory;
  std::deque<std::pair<uint64_t, MediaExecutorConfig>> mConfigVersions;
  uint64_t mRevision = 0;
  std::size_t mMaxParked = 1024;
  std::unordered_map<MediaAlert, std::chrono::steady_clock::time_point> mAlertCooldowns;

  std::shared_ptr<MediaTaskJournal> mJournal;
  std::unique_ptr<MediaEventDispatcher> mDispatcher;
  std::unique_ptr<MediaResourcePool> mResources;
  std::unique_ptr<MediaRateLimiter> mRateLimiter;
  std::unique_ptr<MediaCircuitBreaker> mCircuitBreaker;

  std::thread mScheduler;
  coral::Mutex mSchedulerMutex;
  coral::ConditionVariable mSchedulerCv;
  bool mSchedulerWake = false;
  bool mSchedulerStop = false;

  std::atomic<uint64_t> mSubmitted{ 0 };
  std::atomic<uint64_t> mAccepted{ 0 };
  std::atomic<uint64_t> mCallerRuns{ 0 };
  std::atomic<uint64_t> mPersisted{ 0 };
  std::atomic<uint64_t> mRejected{ 0 };
  std::atomic<uint64_t> mRecovered{ 0 };
  std::atomic<uint64_t> mDeadLettered{ 0 };
  std::atomic<uint64_t> mSpilled{ 0 };
  std::atomic<double> mRejectionRate{ 0.0 };
  std::atomic<double> mTimeoutRate{ 0.0 };

  // Alert window bookkeeping, touched only by the scheduler thread.
  std::chrono::steady_clock::time_point mLastAlertEvaluation;
  std::chrono::steady_clock::time_point mRateWindowStart;
  uint64_t mWindowSubmitted = 0;
  uint64_t mWindowRejected = 0;
  uint64_t mWindowStarted = 0;
  uint64_t mWindowTimedOut = 0;
};

MediaThreadPoolExecutor::Impl::Impl(MediaExecutorConfig config) {
  const std::vector<std::string> problems = config.validate();
  if (!problems.empty()) {
    throw std::invalid_argument("invalid media executor configuration: " + joinMessages(problems, "; "));
  }

  mName = config.name;
  mConfig = std::move(config);
  mSchedulerTickMs.store(mConfig.schedulerTick.count(), std::memory_order_relaxed);
  mConfigVersions.emplace_back(0, mConfig);
  mHistory.push_back(
          MediaConfigAuditEntry{ 0, std::chrono::system_clock::now(), true, "initial configuration", mConfig });
  mMaxParked = 0;
  for (const MediaLaneConfig& lane: mConfig.lanes) {
    mMaxParked += lane.queueCapacity;
  }
  mMaxParked = std::max<std::size_t>(1024, mMaxParked * 2);

  buildTempRoot();

  mResources = std::make_unique<MediaResourcePool>(mConfig.resources);
  mRateLimiter = std::make_unique<MediaRateLimiter>(mConfig.defaultTenantQuota);
  mRateLimiter->setQuotas(mConfig.defaultTenantQuota, mConfig.tenantQuotas);
  mCircuitBreaker = std::make_unique<MediaCircuitBreaker>(mConfig.circuitBreaker);

  const auto now = std::chrono::steady_clock::now();
  mLastAlertEvaluation = now;
  mRateWindowStart = now;

  mDispatcher =
          std::make_unique<MediaEventDispatcher>([this](const MediaExecutorEvent& event) { dispatch(event); }, 2048);

  startLanes();
  startScheduler();
  openJournal();

  if (mConfig.sweepOrphansOnStart) {
    const MediaTempWorkspaceSweepResult sweep =
            MediaTempWorkspaceSweeper::sweep(mConfig.tempRoot, mConfig.orphanSweepAge, mInstanceRoot);
    if (sweep.directoriesRemoved > 0) {
      MINILOG_INFO("media executor '{}' swept {} orphan workspaces ({} bytes)", mName, sweep.directoriesRemoved,
              sweep.bytesReclaimed);
    }
  }

  MINILOG_INFO("media executor '{}' started: {}", mName, mConfig.summary());
}

MediaThreadPoolExecutor::Impl::~Impl() {
  if (!mShutdownComplete.load(std::memory_order_acquire)) {
    shutdown(MediaShutdownMode::kCancelPending, std::chrono::milliseconds(0));
  }
}

void MediaThreadPoolExecutor::Impl::buildTempRoot() {
  std::error_code error;
  std::filesystem::create_directories(mConfig.tempRoot, error);
  if (error) {
    throw std::runtime_error(
            "cannot create the media temp root '" + mConfig.tempRoot.string() + "': " + error.message());
  }

  const std::string suffix = generateTaskId(mTaskSequence.fetch_add(1) + 1);
  mInstanceRoot = mConfig.tempRoot / (MediaPathPolicy::sanitizeComponent(mName, 32) + "-" + suffix);
  mWorkspaceRoot = mInstanceRoot / "workspaces";
  std::filesystem::create_directories(mWorkspaceRoot, error);
  if (error) {
    throw std::runtime_error(
            "cannot create the media instance root '" + mInstanceRoot.string() + "': " + error.message());
  }
  mPathPolicy = MediaPathPolicy({ mInstanceRoot });
}

void MediaThreadPoolExecutor::Impl::startLanes() {
  for (std::size_t index = 0; index < kMediaTaskLaneCount; ++index) {
    Lane& lane = mLanes[index];
    lane.config = mConfig.lanes[index];
    lane.queue = std::make_unique<MediaTaskQueue>(lane.config.queueCapacity);
    coral::Lock lock(lane.mutex);
    spawnCoreWorkers(lane);
  }
}

void MediaThreadPoolExecutor::Impl::spawnCoreWorkers(Lane& lane) {
  // The lane mutex is held by the caller.
  while (lane.threadCount < lane.config.coreThreads) {
    auto worker = std::make_shared<WorkerHandle>();
    std::shared_ptr<WorkerHandle> keepAlive = worker;
    lane.threadCount++;
    worker->thread = std::thread([this, &lane, keepAlive]() { workerLoop(lane, *keepAlive); });
    lane.workers.push_back(std::move(worker));
  }
}

void MediaThreadPoolExecutor::Impl::startScheduler() {
  mScheduler = std::thread([this]() { schedulerLoop(); });
}

void MediaThreadPoolExecutor::Impl::openJournal() {
  if (mConfig.journalPath.empty()) {
    return;
  }
  MediaTaskError error;
  auto journal = FileMediaTaskJournal::open(mConfig.journalPath, &error);
  if (!journal) {
    MINILOG_WARN("media executor '{}' cannot open its journal: {}", mName, error.message);
    return;
  }
  mJournal = std::move(journal);
}

MediaSubmitResult MediaThreadPoolExecutor::Impl::submit(MediaTaskRef task, MediaTaskSpec spec) {
  const auto now = std::chrono::steady_clock::now();
  mSubmitted.fetch_add(1, std::memory_order_relaxed);

  if (!task) {
    return rejectSubmission(spec, task, MediaTaskError::invalidArgument("task is null"));
  }

  std::string reason;
  if (!spec.validate(&reason)) {
    return rejectSubmission(spec, task, MediaTaskError::invalidArgument(std::move(reason)));
  }

  MediaExecutorConfig defaults;
  {
    coral::Lock lock(mMutex);
    defaults = mConfig;
  }
  applySpecDefaults(spec, defaults);
  if (!spec.validate(&reason)) {
    return rejectSubmission(spec, task, MediaTaskError::invalidArgument(std::move(reason)));
  }

  if (!mAccepting.load(std::memory_order_acquire)) {
    return rejectSubmission(spec, task,
            MediaTaskError::rejected(MediaTaskErrorCode::kRejectedShutdown, "executor is shutting down"));
  }

  if (!mResources->fits(spec.resources)) {
    return rejectSubmission(spec, task,
            MediaTaskError::resourceExhausted("the task requests more resources than the executor allows"));
  }

  if (resourcePressureHigh(spec.resources, defaults.backpressure.resourceHighWatermark)) {
    MediaTaskError error =
            MediaTaskError::resourceExhausted("resource utilization is above the backpressure watermark");
    error.retryable = true;
    MediaSubmitResult result = rejectSubmission(spec, task, std::move(error));
    result.retryAfter = std::chrono::milliseconds(100);
    return result;
  }

  const std::string tenant = tenantKeyOf(spec);
  std::chrono::milliseconds retryAfter(0);
  if (!mRateLimiter->tryAcquire(tenant, now, &retryAfter)) {
    MediaTaskError error = MediaTaskError::rejected(MediaTaskErrorCode::kRejectedRateLimited,
            "tenant '" + tenant + "' exceeded its submission rate");
    error.retryable = true;
    MediaSubmitResult result = rejectSubmission(spec, task, std::move(error));
    result.retryAfter = retryAfter;
    return result;
  }

  if (!mCircuitBreaker->allow(spec.metadata.dependencyKey, now, &retryAfter)) {
    MediaTaskError error = MediaTaskError::rejected(MediaTaskErrorCode::kRejectedCircuitOpen,
            "the circuit for dependency '" + spec.metadata.dependencyKey + "' is open");
    error.retryable = true;
    MediaSubmitResult result = rejectSubmission(spec, task, std::move(error));
    result.retryAfter = retryAfter;
    return result;
  }

  std::string id = spec.metadata.taskId;
  if (id.empty()) {
    id = generateTaskId(mTaskSequence.fetch_add(1, std::memory_order_relaxed) + 1);
    spec.metadata.taskId = id;
  }

  const MediaTaskLane laneId = spec.resolveLane();
  Lane& lane = laneFor(laneId);
  const std::string dedupeKey =
          (spec.deduplicate && !spec.metadata.idempotencyKey.empty()) ? spec.metadata.idempotencyKey : std::string{};

  MediaTaskHandle handle;
  {
    coral::Lock lock(mMutex);

    if (!mAccepting.load(std::memory_order_acquire)) {
      return rejectSubmission(spec, task,
              MediaTaskError::rejected(MediaTaskErrorCode::kRejectedShutdown, "executor is shutting down"));
    }

    if (!dedupeKey.empty()) {
      auto dedupeIt = mDedupe.find(dedupeKey);
      if (dedupeIt != mDedupe.end()) {
        if (auto existing = dedupeIt->second.lock()) {
          if (!existing->isTerminal()) {
            lane.deduplicated.fetch_add(1, std::memory_order_relaxed);
            MediaSubmitResult result;
            result.outcome = MediaSubmitOutcome::kMerged;
            result.handle = MediaTaskHandleAccess::make(std::move(existing));
            return result;
          }
        }
        mDedupe.erase(dedupeIt);
      }
    }

    if (mInFlight.find(id) != mInFlight.end()) {
      return rejectSubmission(spec, task,
              MediaTaskError::invalidArgument("a task with id '" + id + "' is already in flight"));
    }

    const MediaTenantQuota quota = mConfig.quotaFor(tenant);
    TenantState& tenantState = mTenants[tenant];
    if (tenantState.queued >= quota.maxQueued) {
      MediaSubmitResult result = rejectSubmission(spec, task,
              MediaTaskError::rejected(MediaTaskErrorCode::kRejectedTenantQuota,
                      "tenant '" + tenant + "' has too many queued tasks"));
      result.retryAfter = std::chrono::milliseconds(100);
      return result;
    }
    MediaCancelToken token;
    auto control = std::make_shared<MediaTaskControl>(spec, task, id, std::move(token));
    control->setState(MediaTaskState::kQueued);
    control->markQueued(now);
    handle = MediaTaskHandleAccess::make(control);
    std::weak_ptr<MediaTaskControl> weakControl = control;
    control->setCancelHook([this, weakControl](const MediaCancelReason reason) {
      if (auto locked = weakControl.lock()) {
        handleControlCancelled(MediaTaskHandleAccess::make(std::move(locked)), reason);
      }
    });
    mInFlight.emplace(id, handle);
    if (!dedupeKey.empty()) {
      mDedupe[dedupeKey] = control;
    }
    markQueuedAdmitted(tenant);
  }

  if (spec.delay.count() > 0) {
    {
      coral::Lock lock(mMutex);
      if (mDelayed.size() + mSpill.size() >= mMaxParked) {
        MediaTaskError error =
                MediaTaskError::rejected(MediaTaskErrorCode::kRejectedQueueFull, "the delayed queue is full");
        error.retryable = true;
        MediaSubmitResult result = rejectAdmitted(handle, std::move(error));
        result.retryAfter = std::chrono::milliseconds(100);
        return result;
      }
    }
    scheduleDelayed(handle, task, now + spec.delay, 0);
    mAccepted.fetch_add(1, std::memory_order_relaxed);
    lane.submitted.fetch_add(1, std::memory_order_relaxed);
    postSubmitted(handle);
    journalAppend(handle, MediaTaskState::kDelayed, 0);
    return MediaSubmitResult{ MediaSubmitOutcome::kAccepted, handle, MediaTaskError{}, {} };
  }

  for (int attempt = 0; attempt < 2; ++attempt) {
    if (pushToLane(handle, task, laneId)) {
      mAccepted.fetch_add(1, std::memory_order_relaxed);
      lane.submitted.fetch_add(1, std::memory_order_relaxed);
      postSubmitted(handle);
      journalAppend(handle, MediaTaskState::kQueued, 0);
      return MediaSubmitResult{ MediaSubmitOutcome::kAccepted, handle, MediaTaskError{}, {} };
    }

    MediaRejectPolicy policy = MediaRejectPolicy::kAbort;
    {
      coral::Lock lock(lane.mutex);
      policy = lane.config.rejectPolicy;
    }

    if (policy == MediaRejectPolicy::kCallerRuns && spec.allowCallerRuns) {
      bool tenantAtCapacity = false;
      {
        coral::Lock lock(mMutex);
        tenantAtCapacity = mTenants[tenant].running >= mConfig.quotaFor(tenant).maxRunning;
      }
      if (tenantAtCapacity) {
        MediaSubmitResult result =
                rejectAdmitted(handle, MediaTaskError::rejected(MediaTaskErrorCode::kRejectedTenantQuota,
                                               "tenant '" + tenant + "' has too many running tasks"));
        result.retryAfter = std::chrono::milliseconds(100);
        return result;
      }
      mCallerRuns.fetch_add(1, std::memory_order_relaxed);
      mAccepted.fetch_add(1, std::memory_order_relaxed);
      lane.submitted.fetch_add(1, std::memory_order_relaxed);
      {
        coral::Lock lock(mMutex);
        markQueuedToRunning(tenant);
        lane.started.fetch_add(1, std::memory_order_relaxed);
      }
      postSubmitted(handle);
      runAttempt(handle, task, lane);
      return MediaSubmitResult{ MediaSubmitOutcome::kCallerRuns, handle, MediaTaskError{}, {} };
    }

    if (policy == MediaRejectPolicy::kPersist) {
      mAccepted.fetch_add(1, std::memory_order_relaxed);
      lane.submitted.fetch_add(1, std::memory_order_relaxed);
      persistToSpill(handle, task, 0);
      postSubmitted(handle);
      journalAppend(handle, MediaTaskState::kDelayed, 0);
      return MediaSubmitResult{ MediaSubmitOutcome::kPersisted, handle, MediaTaskError{}, {} };
    }

    if (policy == MediaRejectPolicy::kDiscardOldest && attempt == 0) {
      std::optional<MediaTaskHandle> evicted;
      {
        coral::Lock lock(lane.mutex);
        evicted = lane.queue->removeOldest();
      }
      if (evicted.has_value()) {
        completeQueued(*evicted, MediaTaskState::kCancelled,
                MediaTaskError::rejected(MediaTaskErrorCode::kRejectedQueueFull,
                        "evicted by the discard-oldest policy of lane " + std::string(convertToText(laneId))));
        continue;
      }
    }

    MediaTaskError error = MediaTaskError::rejected(MediaTaskErrorCode::kRejectedQueueFull,
            std::string("lane ") + convertToText(laneId) + " is full");
    error.retryable = policy == MediaRejectPolicy::kRetryLater;
    MediaSubmitResult result = rejectAdmitted(handle, std::move(error));
    if (policy == MediaRejectPolicy::kRetryLater) {
      result.retryAfter = std::chrono::milliseconds(50);
    }
    return result;
  }

  return rejectAdmitted(handle, MediaTaskError::rejected(MediaTaskErrorCode::kRejectedQueueFull,
                                        std::string("lane ") + convertToText(laneId) + " is full"));
}

void MediaThreadPoolExecutor::Impl::applySpecDefaults(MediaTaskSpec& spec, const MediaExecutorConfig& config) const {
  const MediaTypePolicy* policy = nullptr;
  for (const MediaTypePolicy& candidate: config.typePolicies) {
    if (candidate.type == spec.type) {
      policy = &candidate;
      break;
    }
  }

  if (spec.priority == MediaTaskPriority::kNormal && policy != nullptr) {
    spec.priority = policy->priority;
  }
  if (spec.queueTimeout.count() == 0) {
    spec.queueTimeout = policy != nullptr ? policy->queueTimeout : config.defaultQueueTimeout;
  }
  if (spec.executionTimeout.count() == 0) {
    spec.executionTimeout = policy != nullptr ? policy->executionTimeout : config.defaultExecutionTimeout;
  }
  if (spec.retry.maxAttempts == 1) {
    if (policy != nullptr && policy->retry.maxAttempts > 1) {
      spec.retry = policy->retry;
    } else {
      spec.retry = config.defaultRetry;
    }
  }
}

bool MediaThreadPoolExecutor::Impl::resourcePressureHigh(const MediaResourceRequest& request,
        const double highWatermark) const {
  if (!(highWatermark > 0.0 && highWatermark < 1.0)) {
    return false;
  }
  const MediaResourceUsage usage = mResources->usage();
  const auto above = [highWatermark](const uint64_t used, const uint64_t requested, const uint64_t limit) {
    return limit > 0 && requested > 0 &&
           static_cast<double>(used + requested) > static_cast<double>(limit) * highWatermark;
  };
  // GPU units and process slots have hard limits and a queue that waits for them, so refusing a
  // request at the watermark would reject work that would run shortly. Memory and temp disk are
  // estimates: admitting more than the watermark risks the OOM or the full disk the quota exists to
  // avoid, so those two are throttled early.
  return above(usage.memoryBytes, request.memoryBytes, usage.memoryLimit) ||
         above(usage.tempDiskBytes, request.tempDiskBytes, usage.tempDiskLimit);
}

MediaSubmitResult MediaThreadPoolExecutor::Impl::rejectAdmitted(const MediaTaskHandle& handle, MediaTaskError error) {
  auto control = MediaTaskHandleAccess::control(handle);
  const MediaTaskSpec& spec = control->spec();
  const std::string tenant = control->tenantKey();
  control->cancel(MediaCancelReason::kRejected);
  MediaTaskResult result = MediaTaskResult::failure(error, MediaTaskState::kRejected);
  control->complete(result);

  {
    coral::Lock lock(mMutex);
    mInFlight.erase(handle.id());
    if (!spec.metadata.idempotencyKey.empty()) {
      auto it = mDedupe.find(spec.metadata.idempotencyKey);
      if (it != mDedupe.end()) {
        if (auto existing = it->second.lock(); !existing || existing->id() == handle.id()) {
          mDedupe.erase(it);
        }
      }
    }
    markQueuedFinished(tenant);
    mIdleCv.notifyAll();
  }

  mRejected.fetch_add(1, std::memory_order_relaxed);
  laneFor(spec.resolveLane()).rejected.fetch_add(1, std::memory_order_relaxed);
  postRejected(spec, error);
  MINILOG_WARN("media task {} tenant={} trace={} rejected: {}", handle.id(), spec.metadata.tenantId,
          spec.metadata.traceId, error.toString());
  return MediaSubmitResult{ MediaSubmitOutcome::kRejected, handle, std::move(error), {} };
}

MediaSubmitResult MediaThreadPoolExecutor::Impl::rejectSubmission(const MediaTaskSpec& spec, const MediaTaskRef& task,
        MediaTaskError error) {
  MediaTaskSpec effective = spec;
  if (effective.metadata.taskId.empty()) {
    effective.metadata.taskId = generateTaskId(mTaskSequence.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  MediaCancelToken token(MediaCancelReason::kRejected);
  auto control = std::make_shared<MediaTaskControl>(effective, task, effective.metadata.taskId, std::move(token));
  MediaTaskResult result = MediaTaskResult::failure(error, MediaTaskState::kRejected);
  control->complete(result);
  MediaTaskHandle handle = MediaTaskHandleAccess::make(control);

  mRejected.fetch_add(1, std::memory_order_relaxed);
  laneFor(effective.resolveLane()).rejected.fetch_add(1, std::memory_order_relaxed);
  postRejected(effective, error);
  MINILOG_WARN("media task {} tenant={} trace={} rejected: {}", effective.metadata.taskId, effective.metadata.tenantId,
          effective.metadata.traceId, error.toString());

  return MediaSubmitResult{ MediaSubmitOutcome::kRejected, handle, std::move(error), {} };
}

bool MediaThreadPoolExecutor::Impl::pushToLane(const MediaTaskHandle& handle, const MediaTaskRef& task,
        const MediaTaskLane laneId) {
  Lane& lane = laneFor(laneId);
  const auto now = std::chrono::steady_clock::now();
  MediaQueuedTask item;
  item.handle = handle;
  item.task = task;
  item.enqueuedAt = now;
  const auto control = MediaTaskHandleAccess::control(handle);
  item.deadline = queueDeadline(handle.spec(), control->timeline().submitted, now);

  bool pushed = false;
  {
    coral::Lock lock(lane.mutex);
    pushed = lane.queue->tryPush(std::move(item));
    if (pushed) {
      lane.cv.notifyOne();
    }
  }
  if (pushed) {
    ensureWorker(lane);
  }
  return pushed;
}

void MediaThreadPoolExecutor::Impl::scheduleDelayed(const MediaTaskHandle& handle, const MediaTaskRef& task,
        const std::chrono::steady_clock::time_point when, const uint32_t attempt) {
  {
    coral::Lock lock(mMutex);
    auto existing = mDelayedIndex.find(handle.id());
    if (existing != mDelayedIndex.end()) {
      mDelayed.erase(existing->second);
      mDelayedIndex.erase(existing);
    }
    auto it = mDelayed.emplace(when, DelayedEntry{ handle, task, attempt });
    mDelayedIndex[handle.id()] = it;
    auto control = MediaTaskHandleAccess::control(handle);
    control->setState(MediaTaskState::kDelayed);
    control->markQueued(std::chrono::steady_clock::now());
  }
  wakeScheduler();
}

void MediaThreadPoolExecutor::Impl::persistToSpill(const MediaTaskHandle& handle, const MediaTaskRef& task,
        const uint32_t attempt) {
  bool spilled = false;
  {
    coral::Lock lock(mMutex);
    if (mDelayed.size() + mSpill.size() >= mMaxParked) {
      // Already admitted, so the task cannot be refused; park it in the delay queue with a short
      // backoff instead. The scheduler retries the move when capacity frees.
      const auto retryAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
      auto it = mDelayed.emplace(retryAt, DelayedEntry{ handle, task, attempt });
      mDelayedIndex[handle.id()] = it;
      auto control = MediaTaskHandleAccess::control(handle);
      control->setState(MediaTaskState::kDelayed);
    } else {
      mSpill.push_back(DelayedEntry{ handle, task, attempt });
      auto control = MediaTaskHandleAccess::control(handle);
      control->setState(MediaTaskState::kDelayed);
      spilled = true;
    }
  }
  mPersisted.fetch_add(1, std::memory_order_relaxed);
  if (spilled) {
    mSpilled.fetch_add(1, std::memory_order_relaxed);
  }
  wakeScheduler();
}

void MediaThreadPoolExecutor::Impl::ensureWorker(Lane& lane) {
  auto worker = std::make_shared<WorkerHandle>();
  {
    coral::Lock lock(lane.mutex);
    if (mStopping.load(std::memory_order_acquire)) {
      return;
    }
    if (lane.queue->empty() || lane.threadCount >= lane.config.maxThreads) {
      return;
    }
    if (lane.idleCount > 0) {
      lane.cv.notifyOne();
      return;
    }
    lane.threadCount++;
    std::shared_ptr<WorkerHandle> keepAlive = worker;
    worker->thread = std::thread([this, &lane, keepAlive]() { workerLoop(lane, *keepAlive); });
    lane.workers.push_back(std::move(worker));
  }
}

void MediaThreadPoolExecutor::Impl::workerLoop(Lane& lane, WorkerHandle& worker) {
  tlsExecutorWorker = true;
  mActiveWorkerThreads.fetch_add(1, std::memory_order_relaxed);
  const auto laneIndexValue = static_cast<std::size_t>(&lane - mLanes.data());
  const std::string threadName = mName + "-" + convertToText(static_cast<MediaTaskLane>(laneIndexValue));
  ThreadUtils::setThreadName(threadName.c_str());
  ThreadUtils::setThreadPriority(toThreadPriority(lane.config.workerPriority));

  for (;;) {
    std::optional<MediaQueuedTask> item;
    {
      coral::Lock lock(lane.mutex);
      for (;;) {
        if (mStopping.load(std::memory_order_acquire)) {
          --lane.threadCount;
          lane.cv.notifyAll();
          worker.done.store(true, std::memory_order_release);
          mActiveWorkerThreads.fetch_sub(1, std::memory_order_relaxed);
          return;
        }

        item = lane.queue->pop();
        if (item.has_value()) {
          ++lane.activeCount;
          break;
        }

        const bool aboveCore = lane.threadCount > lane.config.coreThreads;
        ++lane.idleCount;
        bool woken = false;
        if (aboveCore) {
          woken = lane.cv.waitFor(lane.mutex, lane.config.keepAlive,
                  [this, &lane]() { return mStopping.load(std::memory_order_acquire) || !lane.queue->empty(); });
        } else {
          lane.cv.waitFor(lane.mutex, std::chrono::milliseconds(1000),
                  [this, &lane]() { return mStopping.load(std::memory_order_acquire) || !lane.queue->empty(); });
        }
        --lane.idleCount;

        if (aboveCore && !woken && lane.queue->empty()) {
          --lane.threadCount;
          lane.cv.notifyAll();
          worker.done.store(true, std::memory_order_release);
          mActiveWorkerThreads.fetch_sub(1, std::memory_order_relaxed);
          return;
        }
      }
    }

    executeEntry(std::move(*item), lane);

    {
      coral::Lock lock(lane.mutex);
      if (lane.activeCount > 0) {
        --lane.activeCount;
      }
    }
    ensureWorker(lane);
  }
}

void MediaThreadPoolExecutor::Impl::executeEntry(MediaQueuedTask item, Lane& lane) {
  auto control = MediaTaskHandleAccess::control(item.handle);
  const std::string tenant = control->tenantKey();

  bool tenantAtCapacity = false;
  {
    coral::Lock lock(mMutex);
    tenantAtCapacity = mTenants[tenant].running >= mConfig.quotaFor(tenant).maxRunning;
  }
  if (tenantAtCapacity) {
    // The tenant already runs its maximum. Leave the task queued (the accounting is unchanged) and
    // let the scheduler bring it back in a few milliseconds, so one tenant cannot occupy every lane
    // worker while other tenants' tasks wait behind it.
    scheduleDelayed(item.handle, item.task, std::chrono::steady_clock::now() + std::chrono::milliseconds(5),
            control->attempts());
    return;
  }

  {
    coral::Lock lock(mMutex);
    markQueuedToRunning(tenant);
    lane.started.fetch_add(1, std::memory_order_relaxed);
  }

  runAttempt(item.handle, item.task, lane);
}

MediaTaskResult MediaThreadPoolExecutor::Impl::invokeTask(const MediaTaskRef& task, MediaTaskContext& context) {
  try {
    return task->run(context);
  } catch (const MediaCancelledException& exception) {
    return MediaTaskResult::failure(MediaTaskError::cancelled(exception.reason()), MediaTaskState::kCancelled);
  } catch (const MediaTaskException& exception) {
    return MediaTaskResult::failure(exception.error(), exception.error().code == MediaTaskErrorCode::kCancelled
                                                               ? MediaTaskState::kCancelled
                                                               : MediaTaskState::kFailed);
  } catch (const std::bad_alloc&) {
    MediaTaskError error = MediaTaskError::internal("the task ran out of memory");
    error.retryable = true;
    return MediaTaskResult::failure(std::move(error), MediaTaskState::kFailed);
  } catch (const std::exception& exception) {
    return MediaTaskResult::failure(
            MediaTaskError{ MediaTaskErrorCode::kTaskException, "task", exception.what(), 0, false },
            MediaTaskState::kFailed);
  } catch (...) {
    return MediaTaskResult::failure(MediaTaskError{ MediaTaskErrorCode::kTaskException, "task",
                                        "the task threw an unknown exception", 0, false },
            MediaTaskState::kFailed);
  }
}

std::optional<std::chrono::steady_clock::time_point> MediaThreadPoolExecutor::Impl::attemptDeadline(
        const MediaTaskSpec& spec, const std::chrono::steady_clock::time_point submitted,
        const std::chrono::steady_clock::time_point now) const {
  std::optional<std::chrono::steady_clock::time_point> deadline;
  if (spec.executionTimeout.count() > 0) {
    deadline = now + spec.executionTimeout;
  }
  if (spec.totalTimeout.count() > 0) {
    const auto total = submitted + spec.totalTimeout;
    if (!deadline.has_value() || total < *deadline) {
      deadline = total;
    }
  }
  return deadline;
}

std::optional<std::chrono::steady_clock::time_point> MediaThreadPoolExecutor::Impl::queueDeadline(
        const MediaTaskSpec& spec, const std::chrono::steady_clock::time_point submitted,
        const std::chrono::steady_clock::time_point now) const {
  std::optional<std::chrono::steady_clock::time_point> deadline;
  if (spec.queueTimeout.count() > 0) {
    deadline = now + spec.queueTimeout;
  }
  if (spec.totalTimeout.count() > 0) {
    const auto total = submitted + spec.totalTimeout;
    if (!deadline.has_value() || total < *deadline) {
      deadline = total;
    }
  }
  return deadline;
}

void MediaThreadPoolExecutor::Impl::runAttempt(const MediaTaskHandle& handle, const MediaTaskRef& task, Lane& lane) {
  auto control = MediaTaskHandleAccess::control(handle);
  if (control->token().isCancelled()) {
    finishAttempt(handle, task, lane,
            MediaTaskResult::failure(MediaTaskError::cancelled(control->token().reason()), MediaTaskState::kCancelled),
            control->token().reason());
    return;
  }
  const MediaTaskSpec& spec = control->spec();
  const uint32_t attempt = control->attempts() + 1;
  control->setAttempts(attempt);

  const auto startNow = std::chrono::steady_clock::now();
  const MediaTaskTimeline timeline = control->timeline();
  const auto deadline = attemptDeadline(spec, timeline.submitted, startNow);

  control->setState(MediaTaskState::kRunning);
  control->setRunningThread(std::this_thread::get_id());
  control->setDeadline(deadline);
  control->markAttemptStarted(attempt, startNow);

  {
    coral::Lock lock(mMutex);
    mRunning[handle.id()] = RunningEntry{ handle, deadline, false, MediaCancelReason::kNone, attempt };
  }
  postStateChanged(handle, MediaTaskState::kQueued);
  MINILOG_DEBUG("media task {} tenant={} trace={} started attempt {} on lane {}", handle.id(), spec.metadata.tenantId,
          spec.metadata.traceId, attempt, convertToText(spec.resolveLane()));

  const MediaCancelToken token = control->token();
  const MediaCancelToken::CallbackId cancelCallback = token.addCallback([task](const MediaCancelReason reason) {
    if (task) {
      try {
        task->onCancel(reason);
      } catch (...) {
        MINILOG_WARN("media task onCancel threw");
      }
    }
  });

  MediaResourceLease lease;
  MediaTaskError resourceError;
  const auto acquireDeadline = deadline.has_value() ? *deadline : kInfinite;
  if (!mResources->acquire(spec.resources, acquireDeadline, token, &lease, &resourceError)) {
    token.removeCallback(cancelCallback);
    control->setDeadline(std::nullopt);
    control->clearRunningThread();
    control->markAttemptFinished(std::chrono::steady_clock::now());
    control->setState(MediaTaskState::kRunning);

    MediaTaskState state = MediaTaskState::kFailed;
    if (resourceError.code == MediaTaskErrorCode::kCancelled) {
      state = MediaTaskState::kCancelled;
    } else if (resourceError.code == MediaTaskErrorCode::kRejectedShutdown) {
      state = MediaTaskState::kCancelled;
    } else if (resourceError.code == MediaTaskErrorCode::kResourceExhausted) {
      state = MediaTaskState::kTimedOut;
    }
    MediaTaskResult result = MediaTaskResult::failure(resourceError, state);
    finishAttempt(handle, task, lane, std::move(result), std::nullopt);
    return;
  }

  MediaTaskContextInit init;
  init.spec = spec;
  init.control = control;
  init.attempt = attempt;
  init.deadline = deadline;
  init.lease = std::move(lease);
  init.workspaceRoot = mWorkspaceRoot;
  {
    coral::Lock lock(mMutex);
    init.workspaceBudgetBytes =
            spec.resources.tempDiskBytes > 0 ? spec.resources.tempDiskBytes : mConfig.defaultTaskTempDiskBytes;
  }
  init.onProgress = [this, handle]() { postProgress(handle); };
  init.onProcessCountChanged = [this](const int32_t delta) {
    mSubprocessCount.fetch_add(delta, std::memory_order_relaxed);
  };

  std::optional<MediaCancelReason> overrideReason;
  MediaTaskResult result;
  {
    auto context = createMediaTaskContext(std::move(init));
    result = invokeTask(task, *context);
  }

  token.removeCallback(cancelCallback);
  control->setDeadline(std::nullopt);
  control->clearRunningThread();
  control->markAttemptFinished(std::chrono::steady_clock::now());

  {
    coral::Lock lock(mMutex);
    auto runningIt = mRunning.find(handle.id());
    if (runningIt != mRunning.end()) {
      if (runningIt->second.cancelRequested) {
        overrideReason = runningIt->second.cancelReason;
      }
      mRunning.erase(runningIt);
    }
  }

  finishAttempt(handle, task, lane, std::move(result), overrideReason);
}

void MediaThreadPoolExecutor::Impl::finishAttempt(const MediaTaskHandle& handle, const MediaTaskRef& task, Lane& lane,
        MediaTaskResult result, const std::optional<MediaCancelReason> overrideReason) {
  auto control = MediaTaskHandleAccess::control(handle);
  const MediaTaskSpec& spec = control->spec();
  const std::string tenant = control->tenantKey();

  if (overrideReason.has_value()) {
    if (*overrideReason == MediaCancelReason::kTimeout) {
      result = MediaTaskResult::failure(MediaTaskError::timedOut(spec.executionTimeout), MediaTaskState::kTimedOut);
    } else if (*overrideReason != MediaCancelReason::kNone) {
      result = MediaTaskResult::failure(MediaTaskError::cancelled(*overrideReason), MediaTaskState::kCancelled);
    }
  }

  const uint32_t attempts = control->attempts();
  const bool retryable = result.state == MediaTaskState::kFailed && result.error.retryable;
  const bool withinRetryBudget = attempts < spec.retry.maxAttempts;
  const bool timeoutRetryable = result.state != MediaTaskState::kTimedOut || spec.retry.retryOnTimeout;
  const bool cancelled = result.state == MediaTaskState::kCancelled || overrideReason.has_value();

  if (retryable && withinRetryBudget && timeoutRetryable && !cancelled) {
    retryLater(handle, task, lane, std::move(result));
    return;
  }

  completeTask(handle, lane, std::move(result));
}

void MediaThreadPoolExecutor::Impl::retryLater(const MediaTaskHandle& handle, const MediaTaskRef& task, Lane& lane,
        MediaTaskResult result) {
  auto control = MediaTaskHandleAccess::control(handle);
  const MediaTaskSpec& spec = control->spec();
  const std::string tenant = control->tenantKey();
  const uint32_t attempt = control->attempts();
  const auto now = std::chrono::steady_clock::now();

  result.state = MediaTaskState::kRetrying;
  control->setState(MediaTaskState::kRetrying);

  {
    coral::Lock lock(mMutex);
    markRunningToQueued(tenant);
  }
  lane.retried.fetch_add(1, std::memory_order_relaxed);

  const auto backoff = spec.retry.backoffForAttempt(attempt, mTaskSequence.load(std::memory_order_relaxed));
  scheduleDelayed(handle, task, now + backoff, attempt);
  journalAppend(handle, MediaTaskState::kRetrying, attempt);
  postStateChanged(handle, MediaTaskState::kRunning);
  MINILOG_DEBUG("media task {} tenant={} trace={} attempt {} failed, retrying in {}ms: {}", handle.id(),
          spec.metadata.tenantId, spec.metadata.traceId, attempt, backoff.count(), result.error.toString());
  wakeScheduler();
}

void MediaThreadPoolExecutor::Impl::completeTask(const MediaTaskHandle& handle, Lane& lane, MediaTaskResult result) {
  auto control = MediaTaskHandleAccess::control(handle);
  if (control->isTerminal()) {
    return;
  }
  const std::string tenant = control->tenantKey();
  const MediaTaskSpec& spec = control->spec();
  const MediaTaskState previous = control->state();

  result.attempts = control->attempts();
  result.progress = std::max(result.progress, control->progress());
  if (result.progress > control->progress()) {
    control->setProgress(result.progress, {});
  }
  const MediaTaskTimeline timeline = control->timeline();
  result.queueWait = timeline.queueWait;
  result.executionTime = timeline.execution;
  control->complete(result);

  const MediaTaskState finalState = result.state;
  {
    coral::Lock lock(mMutex);
    mRunning.erase(handle.id());
    mInFlight.erase(handle.id());
    if (!spec.metadata.idempotencyKey.empty()) {
      auto it = mDedupe.find(spec.metadata.idempotencyKey);
      if (it != mDedupe.end()) {
        if (auto existing = it->second.lock(); !existing || existing->id() == handle.id()) {
          mDedupe.erase(it);
        }
      }
    }
    markRunningFinished(tenant);
    mIdleCv.notifyAll();
  }

  recordTerminalMetrics(lane, finalState);
  lane.queueWaitHistogram.record(static_cast<double>(result.queueWait.count()));
  lane.executionHistogram.record(static_cast<double>(result.executionTime.count()));

  const bool succeeded = finalState == MediaTaskState::kSucceeded;
  if (!spec.metadata.dependencyKey.empty()) {
    if (succeeded) {
      if (mCircuitBreaker->recordSuccess(spec.metadata.dependencyKey)) {
        MINILOG_INFO("media circuit closed for dependency '{}'", spec.metadata.dependencyKey);
      }
    } else if (mCircuitBreaker->recordFailure(spec.metadata.dependencyKey, std::chrono::steady_clock::now())) {
      raiseAlert(MediaAlert::kCircuitOpen, "circuit opened for dependency '" + spec.metadata.dependencyKey + "'",
              std::chrono::steady_clock::now());
    }
  }

  if (!succeeded) {
    recordDeadLetter(handle);
  }
  journalRemove(handle.id());
  postStateChanged(handle, previous);

  if (succeeded) {
    MINILOG_DEBUG("media task {} tenant={} trace={} succeeded in {}ms", handle.id(), spec.metadata.tenantId,
            spec.metadata.traceId, result.executionTime.count());
  } else {
    MINILOG_WARN("media task {} tenant={} trace={} finished as {}: {}", handle.id(), spec.metadata.tenantId,
            spec.metadata.traceId, convertToText(finalState), result.error.toString());
  }
}

void MediaThreadPoolExecutor::Impl::completeQueued(const MediaTaskHandle& handle, const MediaTaskState state,
        MediaTaskError error) {
  auto control = MediaTaskHandleAccess::control(handle);
  if (control->isTerminal()) {
    return;
  }
  const std::string tenant = control->tenantKey();
  const MediaTaskSpec& spec = control->spec();
  const MediaTaskState previous = control->state();

  MediaTaskResult result = MediaTaskResult::failure(std::move(error), state);
  result.attempts = control->attempts();
  result.progress = control->progress();
  const MediaTaskTimeline timeline = control->timeline();
  result.queueWait = timeline.queueWait;
  control->complete(result);

  {
    coral::Lock lock(mMutex);
    mInFlight.erase(handle.id());
    if (!spec.metadata.idempotencyKey.empty()) {
      auto it = mDedupe.find(spec.metadata.idempotencyKey);
      if (it != mDedupe.end()) {
        if (auto existing = it->second.lock(); !existing || existing->id() == handle.id()) {
          mDedupe.erase(it);
        }
      }
    }
    markQueuedFinished(tenant);
    mIdleCv.notifyAll();
  }

  recordTerminalMetrics(laneFor(spec.resolveLane()), state);
  journalRemove(handle.id());
  if (state == MediaTaskState::kTimedOut || state == MediaTaskState::kFailed) {
    recordDeadLetter(handle);
  }
  postStateChanged(handle, previous);
  MINILOG_WARN("media task {} ended as {} before running: {}", handle.id(), convertToText(state),
          result.error.toString());
}

void MediaThreadPoolExecutor::Impl::recordTerminalMetrics(Lane& lane, const MediaTaskState state) {
  switch (state) {
    case MediaTaskState::kSucceeded:
      lane.completed.fetch_add(1, std::memory_order_relaxed);
      break;
    case MediaTaskState::kCancelled:
      lane.cancelled.fetch_add(1, std::memory_order_relaxed);
      break;
    case MediaTaskState::kTimedOut:
      lane.timedOut.fetch_add(1, std::memory_order_relaxed);
      break;
    case MediaTaskState::kFailed:
    case MediaTaskState::kRejected:
      lane.failed.fetch_add(1, std::memory_order_relaxed);
      break;
    default:
      break;
  }
}

void MediaThreadPoolExecutor::Impl::recordDeadLetter(const MediaTaskHandle& handle) {
  const MediaTaskSnapshot snapshot = handle.snapshot();
  coral::Lock lock(mMutex);
  mDeadLetters.push_back(snapshot);
  while (mDeadLetters.size() > mConfig.deadLetterCapacity) {
    mDeadLetters.pop_front();
  }
  mDeadLettered.fetch_add(1, std::memory_order_relaxed);
}

bool MediaThreadPoolExecutor::Impl::cancelHandle(const MediaTaskHandle& handle, const MediaCancelReason reason) {
  if (!handle.valid()) {
    return false;
  }
  auto control = MediaTaskHandleAccess::control(handle);
  if (control->isTerminal()) {
    return false;
  }
  // The control block owns the routing of a cancellation: it flips the token, then calls the hook
  // this executor installed at admission. That is what makes `handle.cancel()` remove a queued task
  // instead of leaving it for a worker to pop and discard.
  return control->cancel(reason);
}

void MediaThreadPoolExecutor::Impl::handleControlCancelled(const MediaTaskHandle& handle,
        const MediaCancelReason reason) {
  auto control = MediaTaskHandleAccess::control(handle);
  if (control->isTerminal()) {
    return;
  }

  const MediaTaskState state = control->state();
  if (state == MediaTaskState::kRunning) {
    coral::Lock lock(mMutex);
    auto it = mRunning.find(handle.id());
    if (it != mRunning.end() && !it->second.cancelRequested) {
      it->second.cancelRequested = true;
      it->second.cancelReason = reason;
    }
    return;
  }

  // Queued, delayed or spilled: take it out of whichever structure holds it and finish it now.
  bool removed = false;
  if (state == MediaTaskState::kQueued) {
    Lane& lane = laneFor(control->lane());
    coral::Lock lock(lane.mutex);
    removed = lane.queue->remove(handle.id()).has_value();
  }

  if (!removed) {
    coral::Lock lock(mMutex);
    auto delayedIt = mDelayedIndex.find(handle.id());
    if (delayedIt != mDelayedIndex.end()) {
      mDelayed.erase(delayedIt->second);
      mDelayedIndex.erase(delayedIt);
      removed = true;
    } else {
      auto spillIt = std::find_if(mSpill.begin(), mSpill.end(),
              [&handle](const DelayedEntry& entry) { return entry.handle.id() == handle.id(); });
      if (spillIt != mSpill.end()) {
        mSpill.erase(spillIt);
        removed = true;
      }
    }
  }

  if (!removed) {
    // The worker popped the task between the state read and the removal, so it is running now and
    // the token it already observed is its cancellation.
    coral::Lock lock(mMutex);
    auto it = mRunning.find(handle.id());
    if (it != mRunning.end() && !it->second.cancelRequested) {
      it->second.cancelRequested = true;
      it->second.cancelReason = reason;
    }
    return;
  }

  completeQueued(handle, MediaTaskState::kCancelled, MediaTaskError::cancelled(reason));
}

void MediaThreadPoolExecutor::Impl::cancelPending(const MediaCancelReason reason) {
  std::vector<MediaTaskHandle> pending;
  for (Lane& lane: mLanes) {
    coral::Lock lock(lane.mutex);
    std::vector<MediaTaskHandle> removed = lane.queue->removeAll();
    pending.insert(pending.end(), removed.begin(), removed.end());
  }

  {
    coral::Lock lock(mMutex);
    for (auto& [when, entry]: mDelayed) {
      (void) when;
      pending.push_back(entry.handle);
    }
    mDelayed.clear();
    mDelayedIndex.clear();
    for (const DelayedEntry& entry: mSpill) {
      pending.push_back(entry.handle);
    }
    mSpill.clear();
  }

  for (const MediaTaskHandle& handle: pending) {
    if (!handle.isDone()) {
      completeQueued(handle, MediaTaskState::kCancelled, MediaTaskError::cancelled(reason));
    }
  }
}

void MediaThreadPoolExecutor::Impl::cancelRunning(const MediaCancelReason reason) {
  std::vector<MediaTaskHandle> running;
  {
    coral::Lock lock(mMutex);
    for (auto& [id, entry]: mRunning) {
      (void) id;
      if (!entry.cancelRequested) {
        entry.cancelRequested = true;
        entry.cancelReason = reason;
        running.push_back(entry.handle);
      }
    }
  }
  for (const MediaTaskHandle& handle: running) {
    auto control = MediaTaskHandleAccess::control(handle);
    control->cancel(reason);
  }
}

void MediaThreadPoolExecutor::Impl::schedulerLoop() {
  for (;;) {
    bool stop = false;
    {
      coral::Lock lock(mSchedulerMutex);
      if (mSchedulerStop) {
        stop = true;
      } else {
        mSchedulerWake = false;
        const auto tick = std::chrono::milliseconds(mSchedulerTickMs.load(std::memory_order_relaxed));
        mSchedulerCv.waitFor(mSchedulerMutex, tick, [this]() { return mSchedulerStop || mSchedulerWake; });
        stop = mSchedulerStop;
      }
    }
    if (stop) {
      break;
    }
    schedulerTick(std::chrono::steady_clock::now());
  }
}

void MediaThreadPoolExecutor::Impl::schedulerTick(const std::chrono::steady_clock::time_point now) {
  moveDueDelayed(now);
  expireQueued(now);
  expireRunning(now);
  refillSpill();
  evaluateAlerts(now);
}

void MediaThreadPoolExecutor::Impl::moveDueDelayed(const std::chrono::steady_clock::time_point now) {
  std::vector<DelayedEntry> due;
  {
    coral::Lock lock(mMutex);
    while (!mDelayed.empty() && mDelayed.begin()->first <= now) {
      DelayedEntry entry = std::move(mDelayed.begin()->second);
      mDelayedIndex.erase(entry.handle.id());
      mDelayed.erase(mDelayed.begin());
      due.push_back(std::move(entry));
    }
  }

  for (DelayedEntry& entry: due) {
    const MediaTaskLane laneId = entry.handle.spec().resolveLane();
    auto control = MediaTaskHandleAccess::control(entry.handle);
    if (control->token().isCancelled()) {
      completeQueued(entry.handle, MediaTaskState::kCancelled, MediaTaskError::cancelled(control->token().reason()));
      continue;
    }
    control->setState(MediaTaskState::kQueued);
    if (pushToLane(entry.handle, entry.task, laneId)) {
      journalAppend(entry.handle, MediaTaskState::kQueued, control->attempts());
    } else {
      persistToSpill(entry.handle, entry.task, entry.attempt);
    }
  }
}

void MediaThreadPoolExecutor::Impl::expireQueued(const std::chrono::steady_clock::time_point now) {
  for (Lane& lane: mLanes) {
    std::vector<MediaTaskHandle> expired;
    {
      coral::Lock lock(lane.mutex);
      expired = lane.queue->removeExpired(now);
    }
    for (const MediaTaskHandle& handle: expired) {
      const auto control = MediaTaskHandleAccess::control(handle);
      const MediaTaskSpec& spec = control->spec();
      const bool queueTimeout = spec.queueTimeout.count() > 0;
      completeQueued(handle, MediaTaskState::kTimedOut,
              queueTimeout ? MediaTaskError::queueTimedOut(spec.queueTimeout)
                           : MediaTaskError::timedOut(spec.totalTimeout));
    }
  }
}

void MediaThreadPoolExecutor::Impl::expireRunning(const std::chrono::steady_clock::time_point now) {
  std::vector<MediaTaskHandle> toCancel;
  {
    coral::Lock lock(mMutex);
    for (auto& [id, entry]: mRunning) {
      (void) id;
      if (entry.cancelRequested || !entry.deadline.has_value()) {
        continue;
      }
      if (now >= *entry.deadline) {
        entry.cancelRequested = true;
        entry.cancelReason = MediaCancelReason::kTimeout;
        toCancel.push_back(entry.handle);
      }
    }
  }
  for (const MediaTaskHandle& handle: toCancel) {
    auto control = MediaTaskHandleAccess::control(handle);
    control->cancel(MediaCancelReason::kTimeout);
    postStateChanged(handle, MediaTaskState::kRunning);
    MINILOG_WARN("media task {} exceeded its deadline; cancellation requested", handle.id());
  }
}

void MediaThreadPoolExecutor::Impl::refillSpill() {
  for (;;) {
    DelayedEntry entry;
    {
      coral::Lock lock(mMutex);
      if (mSpill.empty()) {
        return;
      }
      entry = std::move(mSpill.front());
      mSpill.pop_front();
    }

    const MediaTaskLane laneId = entry.handle.spec().resolveLane();
    auto control = MediaTaskHandleAccess::control(entry.handle);
    if (control->token().isCancelled()) {
      completeQueued(entry.handle, MediaTaskState::kCancelled, MediaTaskError::cancelled(control->token().reason()));
      continue;
    }
    control->setState(MediaTaskState::kQueued);
    if (pushToLane(entry.handle, entry.task, laneId)) {
      journalAppend(entry.handle, MediaTaskState::kQueued, control->attempts());
      continue;
    }

    control->setState(MediaTaskState::kDelayed);
    coral::Lock lock(mMutex);
    mSpill.push_front(std::move(entry));
    return;
  }
}

void MediaThreadPoolExecutor::Impl::evaluateAlerts(const std::chrono::steady_clock::time_point now) {
  if (now - mLastAlertEvaluation < std::chrono::seconds(1)) {
    return;
  }
  mLastAlertEvaluation = now;

  MediaExecutorConfig config;
  {
    coral::Lock lock(mMutex);
    config = mConfig;
  }

  const auto window = config.backpressure.alertWindow;
  if (now - mRateWindowStart < window) {
    return;
  }
  mRateWindowStart = now;

  const uint64_t submitted = mSubmitted.load(std::memory_order_relaxed);
  const uint64_t rejected = mRejected.load(std::memory_order_relaxed);

  const uint64_t submittedDelta = submitted - mWindowSubmitted;
  const uint64_t rejectedDelta = rejected - mWindowRejected;
  double rejectionRate = 0.0;
  if (submittedDelta > 0) {
    rejectionRate = static_cast<double>(rejectedDelta) / static_cast<double>(submittedDelta);
  }
  mRejectionRate.store(rejectionRate, std::memory_order_relaxed);

  uint64_t timedOutTotal = 0;
  uint64_t startedTotal = 0;
  for (const Lane& lane: mLanes) {
    timedOutTotal += lane.timedOut.load(std::memory_order_relaxed);
    startedTotal += lane.started.load(std::memory_order_relaxed);
  }
  const uint64_t timedOutDelta = timedOutTotal - mWindowTimedOut;
  const uint64_t startedDelta = startedTotal - mWindowStarted;
  double timeoutRate = 0.0;
  if (startedDelta > 0) {
    timeoutRate = static_cast<double>(timedOutDelta) / static_cast<double>(startedDelta);
  }
  mTimeoutRate.store(timeoutRate, std::memory_order_relaxed);

  mWindowSubmitted = submitted;
  mWindowRejected = rejected;
  mWindowStarted = startedTotal;
  mWindowTimedOut = timedOutTotal;

  if (submittedDelta >= 10 && rejectionRate > config.backpressure.maxRejectionRate) {
    std::ostringstream message;
    message << "rejection rate " << rejectionRate << " over " << submittedDelta << " submissions";
    raiseAlert(MediaAlert::kRejectionRate, message.str(), now);
  }
  if (startedDelta >= 10 && timeoutRate > config.backpressure.maxTimeoutRate) {
    std::ostringstream message;
    message << "timeout rate " << timeoutRate << " over " << startedDelta << " attempts";
    raiseAlert(MediaAlert::kTimeoutRate, message.str(), now);
  }

  for (std::size_t index = 0; index < kMediaTaskLaneCount; ++index) {
    const Lane& lane = mLanes[index];
    std::size_t depth = 0;
    std::size_t capacity = 1;
    uint32_t active = 0;
    uint32_t threads = 0;
    uint32_t maxThreads = 0;
    double highWatermark = config.backpressure.queueHighWatermark;
    {
      coral::Lock lock(lane.mutex);
      depth = lane.queue->size();
      capacity = lane.queue->capacity();
      active = lane.activeCount;
      threads = lane.threadCount;
      maxThreads = lane.config.maxThreads;
      highWatermark = lane.config.effectiveHighWatermark(config.backpressure.queueHighWatermark);
    }
    if (capacity == 0) {
      continue;
    }
    const double ratio = static_cast<double>(depth) / static_cast<double>(capacity);
    if (ratio >= highWatermark) {
      std::ostringstream message;
      message << convertToText(static_cast<MediaTaskLane>(index)) << " queue at " << depth << "/" << capacity
              << " with " << active << " of " << threads << " workers busy";
      raiseAlert(MediaAlert::kQueueBacklog, message.str(), now);
      if (depth > 0 && active >= threads && threads < maxThreads) {
        raiseAlert(MediaAlert::kWorkerStarvation, message.str(), now);
      }
    }
  }

  const MediaResourceUsage usage = mResources->usage();
  const int64_t liveProcesses = mSubprocessCount.load(std::memory_order_relaxed);
  if (usage.processLimit > 0 && liveProcesses > static_cast<int64_t>(usage.processLimit)) {
    raiseAlert(MediaAlert::kSubprocessCount,
            "live subprocesses " + std::to_string(liveProcesses) + " exceed the process quota " +
                    std::to_string(usage.processLimit),
            now);
  }

  if (usage.tempDiskLimit > 0) {
    const double ratio = static_cast<double>(usage.tempDiskBytes) / static_cast<double>(usage.tempDiskLimit);
    if (ratio >= config.backpressure.resourceHighWatermark) {
      raiseAlert(MediaAlert::kTempDiskUsage,
              "temp disk at " + std::to_string(usage.tempDiskBytes) + " of " + std::to_string(usage.tempDiskLimit) +
                      " bytes",
              now);
    }
  }
}

void MediaThreadPoolExecutor::Impl::raiseAlert(const MediaAlert alert, const std::string& message,
        const std::chrono::steady_clock::time_point now) {
  {
    coral::Lock lock(mMutex);
    auto it = mAlertCooldowns.find(alert);
    const auto cooldown = std::max(mConfig.backpressure.alertWindow, std::chrono::milliseconds(5000));
    if (it != mAlertCooldowns.end() && now - it->second < cooldown) {
      return;
    }
    mAlertCooldowns[alert] = now;
  }
  MINILOG_WARN("media executor '{}' alert {}: {}", mName, convertToText(alert), message);
  postAlert(alert, message);
}

void MediaThreadPoolExecutor::Impl::wakeScheduler() {
  coral::Lock lock(mSchedulerMutex);
  mSchedulerWake = true;
  mSchedulerCv.notifyAll();
}

void MediaThreadPoolExecutor::Impl::dispatch(const MediaExecutorEvent& event) {
  std::vector<std::shared_ptr<MediaExecutorObserver>> observers;
  {
    coral::Lock lock(mMutex);
    observers = mObservers;
  }
  if (observers.empty()) {
    return;
  }

  for (const auto& observer: observers) {
    if (!observer) {
      continue;
    }
    try {
      switch (event.kind) {
        case MediaExecutorEventKind::kSubmitted:
          observer->onTaskSubmitted(event.snapshot);
          break;
        case MediaExecutorEventKind::kStateChanged:
          observer->onTaskStateChanged(event.snapshot, event.previous);
          break;
        case MediaExecutorEventKind::kProgress:
          observer->onTaskProgress(event.snapshot);
          break;
        case MediaExecutorEventKind::kRejected:
          observer->onTaskRejected(event.spec, event.error);
          break;
        case MediaExecutorEventKind::kAlert:
          observer->onAlert(event.alert, event.message);
          break;
      }
    } catch (const std::exception& exception) {
      MINILOG_WARN("media observer threw: {}", exception.what());
    } catch (...) {
      MINILOG_WARN("media observer threw an unknown exception");
    }
  }
}

void MediaThreadPoolExecutor::Impl::postSubmitted(const MediaTaskHandle& handle) {
  if (!mDispatcher) {
    return;
  }
  MediaExecutorEvent event;
  event.kind = MediaExecutorEventKind::kSubmitted;
  event.snapshot = handle.snapshot();
  mDispatcher->post(std::move(event));
}

void MediaThreadPoolExecutor::Impl::postStateChanged(const MediaTaskHandle& handle, const MediaTaskState previous) {
  if (!mDispatcher) {
    return;
  }
  MediaExecutorEvent event;
  event.kind = MediaExecutorEventKind::kStateChanged;
  event.previous = previous;
  event.snapshot = handle.snapshot();
  mDispatcher->post(std::move(event));
}

void MediaThreadPoolExecutor::Impl::postProgress(const MediaTaskHandle& handle) {
  if (!mDispatcher) {
    return;
  }
  MediaExecutorEvent event;
  event.kind = MediaExecutorEventKind::kProgress;
  event.snapshot = handle.snapshot();
  mDispatcher->post(std::move(event));
}

void MediaThreadPoolExecutor::Impl::postRejected(const MediaTaskSpec& spec, const MediaTaskError& error) {
  if (!mDispatcher) {
    return;
  }
  MediaExecutorEvent event;
  event.kind = MediaExecutorEventKind::kRejected;
  event.spec = spec;
  event.error = error;
  mDispatcher->post(std::move(event));
}

void MediaThreadPoolExecutor::Impl::postAlert(const MediaAlert alert, const std::string& message) {
  if (!mDispatcher) {
    return;
  }
  MediaExecutorEvent event;
  event.kind = MediaExecutorEventKind::kAlert;
  event.alert = alert;
  event.message = message;
  mDispatcher->post(std::move(event));
}

void MediaThreadPoolExecutor::Impl::journalAppend(const MediaTaskHandle& handle, const MediaTaskState state,
        const uint32_t attempts) {
  std::shared_ptr<MediaTaskJournal> journal;
  {
    coral::Lock lock(mMutex);
    journal = mJournal;
  }
  if (!journal || !handle.spec().surviveRestart) {
    return;
  }
  journal->append(MediaTaskJournalRecord::fromSpec(handle.spec(), state, attempts));
}

void MediaThreadPoolExecutor::Impl::journalRemove(const std::string& taskId) {
  std::shared_ptr<MediaTaskJournal> journal;
  {
    coral::Lock lock(mMutex);
    journal = mJournal;
  }
  if (journal) {
    journal->remove(taskId);
  }
}

void MediaThreadPoolExecutor::Impl::markQueuedAdmitted(const std::string& tenant) {
  mTenants[tenant].queued++;
  mQueuedCount.fetch_add(1, std::memory_order_relaxed);
}

void MediaThreadPoolExecutor::Impl::markQueuedToRunning(const std::string& tenant) {
  TenantState& state = mTenants[tenant];
  if (state.queued > 0) {
    --state.queued;
    mQueuedCount.fetch_sub(1, std::memory_order_relaxed);
  }
  ++state.running;
  mRunningCount.fetch_add(1, std::memory_order_relaxed);
}

void MediaThreadPoolExecutor::Impl::markRunningToQueued(const std::string& tenant) {
  TenantState& state = mTenants[tenant];
  if (state.running > 0) {
    --state.running;
    mRunningCount.fetch_sub(1, std::memory_order_relaxed);
  }
  ++state.queued;
  mQueuedCount.fetch_add(1, std::memory_order_relaxed);
}

void MediaThreadPoolExecutor::Impl::markRunningFinished(const std::string& tenant) {
  TenantState& state = mTenants[tenant];
  if (state.running > 0) {
    --state.running;
    mRunningCount.fetch_sub(1, std::memory_order_relaxed);
  }
  if (state.queued == 0 && state.running == 0) {
    mTenants.erase(tenant);
  }
}

void MediaThreadPoolExecutor::Impl::markQueuedFinished(const std::string& tenant) {
  TenantState& state = mTenants[tenant];
  if (state.queued > 0) {
    --state.queued;
    mQueuedCount.fetch_sub(1, std::memory_order_relaxed);
  }
  if (state.queued == 0 && state.running == 0) {
    mTenants.erase(tenant);
  }
}

bool MediaThreadPoolExecutor::Impl::waitForIdleLocked(const std::chrono::milliseconds timeout) {
  if (mQueuedCount.load(std::memory_order_relaxed) == 0 && mRunningCount.load(std::memory_order_relaxed) == 0) {
    return true;
  }
  if (timeout.count() <= 0) {
    return false;
  }
  return mIdleCv.waitFor(mMutex, timeout, [this]() {
    return mQueuedCount.load(std::memory_order_relaxed) == 0 && mRunningCount.load(std::memory_order_relaxed) == 0;
  });
}

bool MediaThreadPoolExecutor::Impl::shutdown(const MediaShutdownMode mode, std::chrono::milliseconds grace) {
  {
    coral::Lock lock(mMutex);
    if (mShutdownComplete.load(std::memory_order_acquire)) {
      return mShutdownSuccess;
    }
    if (mShuttingDown.load(std::memory_order_acquire)) {
      while (!mShutdownComplete.load(std::memory_order_acquire)) {
        mIdleCv.wait(mMutex, [this]() { return mShutdownComplete.load(std::memory_order_acquire); });
      }
      return mShutdownSuccess;
    }
    mShuttingDown.store(true, std::memory_order_release);
  }
  mAccepting.store(false, std::memory_order_release);

  if (grace.count() <= 0) {
    grace = mConfig.shutdown.gracePeriod;
  }

  MINILOG_INFO("media executor '{}' shutting down (mode {}, grace {}ms)", mName, convertToText(mode), grace.count());

  if (mode != MediaShutdownMode::kDrain) {
    cancelPending(MediaCancelReason::kShutdown);
  }
  if (mode == MediaShutdownMode::kAbort) {
    cancelRunning(MediaCancelReason::kShutdown);
  }

  bool idle = false;
  {
    coral::Lock lock(mMutex);
    idle = waitForIdleLocked(grace);
  }

  if (!idle) {
    cancelPending(MediaCancelReason::kShutdown);
    cancelRunning(MediaCancelReason::kShutdown);
    coral::Lock lock(mMutex);
    idle = waitForIdleLocked(mConfig.shutdown.forceKillTimeout);
  }

  // Stop the scheduler before the lanes so that nothing new is scheduled while they drain.
  {
    coral::Lock lock(mSchedulerMutex);
    mSchedulerStop = true;
    mSchedulerCv.notifyAll();
  }
  if (mScheduler.joinable()) {
    mScheduler.join();
  }

  stopLanes();

  if (mDispatcher) {
    mDispatcher->stop();
  }
  mResources->shutdown();

  if (!mLeakRequired.load(std::memory_order_acquire)) {
    std::error_code error;
    std::filesystem::remove_all(mInstanceRoot, error);
    if (error) {
      MINILOG_WARN("media executor '{}' could not remove {}: {}", mName, mInstanceRoot.string(), error.message());
    }
  }

  bool success = idle && !mLeakRequired.load(std::memory_order_acquire);
  {
    coral::Lock lock(mMutex);
    mShutdownSuccess = success;
    mShutdownComplete.store(true, std::memory_order_release);
    mIdleCv.notifyAll();
  }

  if (success) {
    MINILOG_INFO("media executor '{}' stopped", mName);
  } else {
    MINILOG_CRITICAL("media executor '{}' stopped with unresponsive workers; state leaked", mName);
  }
  return success;
}

void MediaThreadPoolExecutor::Impl::stopLanes() {
  mStopping.store(true, std::memory_order_release);
  for (Lane& lane: mLanes) {
    coral::Lock lock(lane.mutex);
    lane.cv.notifyAll();
  }

  const auto deadline =
          std::chrono::steady_clock::now() + mConfig.shutdown.forceKillTimeout + std::chrono::milliseconds(500);
  while (mActiveWorkerThreads.load(std::memory_order_acquire) > 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  for (Lane& lane: mLanes) {
    std::vector<std::shared_ptr<WorkerHandle>> workers;
    {
      coral::Lock lock(lane.mutex);
      workers.swap(lane.workers);
    }
    for (const std::shared_ptr<WorkerHandle>& worker: workers) {
      if (!worker) {
        continue;
      }
      if (worker->done.load(std::memory_order_acquire)) {
        if (worker->thread.joinable()) {
          worker->thread.join();
        }
      } else if (worker->thread.joinable()) {
        worker->thread.detach();
        mLeakRequired.store(true, std::memory_order_release);
        MINILOG_CRITICAL("media executor '{}' detached a worker that did not stop", mName);
      }
    }
  }
}

MediaExecutorConfig MediaThreadPoolExecutor::Impl::config() const {
  coral::Lock lock(mMutex);
  return mConfig;
}

MediaResourceUsage MediaThreadPoolExecutor::Impl::resourceUsage() const { return mResources->usage(); }

MediaExecutorMetricsSnapshot MediaThreadPoolExecutor::Impl::metrics() const {
  MediaExecutorMetricsSnapshot snapshot;
  snapshot.executorName = mName;
  snapshot.capturedEpochMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                  .count();
  snapshot.submitted = mSubmitted.load(std::memory_order_relaxed);
  snapshot.accepted = mAccepted.load(std::memory_order_relaxed);
  snapshot.callerRuns = mCallerRuns.load(std::memory_order_relaxed);
  snapshot.persisted = mPersisted.load(std::memory_order_relaxed);
  snapshot.rejected = mRejected.load(std::memory_order_relaxed);
  snapshot.recovered = mRecovered.load(std::memory_order_relaxed);
  snapshot.deadLettered = mDeadLettered.load(std::memory_order_relaxed);
  snapshot.spilled = mSpilled.load(std::memory_order_relaxed);
  snapshot.queueDepth = mQueuedCount.load(std::memory_order_relaxed);
  snapshot.running = mRunningCount.load(std::memory_order_relaxed);
  snapshot.subprocesses = static_cast<uint64_t>(std::max<int64_t>(0, mSubprocessCount.load(std::memory_order_relaxed)));
  snapshot.rejectionRate = mRejectionRate.load(std::memory_order_relaxed);
  snapshot.timeoutRate = mTimeoutRate.load(std::memory_order_relaxed);

  const auto now = std::chrono::steady_clock::now();
  uint64_t totalStarted = 0;
  uint64_t totalCompleted = 0;
  uint64_t totalFailed = 0;
  uint64_t totalCancelled = 0;
  uint64_t totalTimedOut = 0;
  uint64_t totalRetried = 0;
  uint64_t totalDeduplicated = 0;
  uint64_t queueCapacity = 0;
  int64_t oldestWait = 0;
  double queueWaitSum = 0.0;
  uint64_t queueWaitCount = 0;
  double executionSum = 0.0;
  uint64_t executionCount = 0;

  for (std::size_t index = 0; index < kMediaTaskLaneCount; ++index) {
    const Lane& lane = mLanes[index];
    MediaLaneMetrics laneMetrics;
    {
      coral::Lock lock(lane.mutex);
      laneMetrics.threadCount = lane.threadCount;
      laneMetrics.idleThreads = lane.idleCount;
      laneMetrics.activeThreads = lane.activeCount;
      laneMetrics.queueDepth = lane.queue->size();
      laneMetrics.queueCapacity = lane.queue->capacity();
      laneMetrics.oldestWaitMs = lane.queue->oldestWait(now).count();
      laneMetrics.coreThreads = lane.config.coreThreads;
      laneMetrics.maxThreads = lane.config.maxThreads;
      queueCapacity += laneMetrics.queueCapacity;
    }
    laneMetrics.submitted = lane.submitted.load(std::memory_order_relaxed);
    laneMetrics.started = lane.started.load(std::memory_order_relaxed);
    laneMetrics.completed = lane.completed.load(std::memory_order_relaxed);
    laneMetrics.failed = lane.failed.load(std::memory_order_relaxed);
    laneMetrics.cancelled = lane.cancelled.load(std::memory_order_relaxed);
    laneMetrics.timedOut = lane.timedOut.load(std::memory_order_relaxed);
    laneMetrics.retried = lane.retried.load(std::memory_order_relaxed);
    laneMetrics.rejected = lane.rejected.load(std::memory_order_relaxed);
    laneMetrics.deduplicated = lane.deduplicated.load(std::memory_order_relaxed);
    laneMetrics.averageQueueWaitMs = lane.queueWaitHistogram.averageMs();
    laneMetrics.p95QueueWaitMs = lane.queueWaitHistogram.percentileMs(0.95);
    laneMetrics.averageExecutionMs = lane.executionHistogram.averageMs();
    laneMetrics.p95ExecutionMs = lane.executionHistogram.percentileMs(0.95);

    totalStarted += laneMetrics.started;
    totalCompleted += laneMetrics.completed;
    totalFailed += laneMetrics.failed;
    totalCancelled += laneMetrics.cancelled;
    totalTimedOut += laneMetrics.timedOut;
    totalRetried += laneMetrics.retried;
    totalDeduplicated += laneMetrics.deduplicated;
    oldestWait = std::max(oldestWait, laneMetrics.oldestWaitMs);
    const uint64_t laneCount = lane.queueWaitHistogram.count();
    if (laneCount > 0) {
      queueWaitSum += laneMetrics.averageQueueWaitMs * static_cast<double>(laneCount);
      queueWaitCount += laneCount;
    }
    const uint64_t executionLaneCount = lane.executionHistogram.count();
    if (executionLaneCount > 0) {
      executionSum += laneMetrics.averageExecutionMs * static_cast<double>(executionLaneCount);
      executionCount += executionLaneCount;
    }
    snapshot.lanes.push_back(laneMetrics);
  }

  snapshot.started = totalStarted;
  snapshot.completed = totalCompleted;
  snapshot.failed = totalFailed;
  snapshot.cancelled = totalCancelled;
  snapshot.timedOut = totalTimedOut;
  snapshot.retried = totalRetried;
  snapshot.queueCapacity = queueCapacity;
  snapshot.oldestWaitMs = oldestWait;
  snapshot.merged = totalDeduplicated;
  snapshot.averageQueueWaitMs = queueWaitCount > 0 ? queueWaitSum / static_cast<double>(queueWaitCount) : 0.0;
  snapshot.averageExecutionMs = executionCount > 0 ? executionSum / static_cast<double>(executionCount) : 0.0;
  snapshot.resources = mResources->usage();
  return snapshot;
}

std::optional<MediaTaskHandle> MediaThreadPoolExecutor::Impl::find(const std::string& taskId) const {
  coral::Lock lock(mMutex);
  auto it = mInFlight.find(taskId);
  if (it == mInFlight.end()) {
    return std::nullopt;
  }
  return it->second;
}

bool MediaThreadPoolExecutor::Impl::cancel(const std::string& taskId, const MediaCancelReason reason) {
  std::optional<MediaTaskHandle> handle;
  {
    coral::Lock lock(mMutex);
    auto it = mInFlight.find(taskId);
    if (it == mInFlight.end()) {
      return false;
    }
    handle = it->second;
  }
  return cancelHandle(*handle, reason);
}

uint32_t MediaThreadPoolExecutor::Impl::cancelTenant(const std::string& tenantId, const MediaCancelReason reason) {
  std::vector<MediaTaskHandle> handles;
  {
    coral::Lock lock(mMutex);
    for (const auto& [id, handle]: mInFlight) {
      (void) id;
      const auto control = MediaTaskHandleAccess::control(handle);
      if (control->tenantKey() == (tenantId.empty() ? std::string(kDefaultTenant) : tenantId)) {
        handles.push_back(handle);
      }
    }
  }
  uint32_t cancelled = 0;
  for (const MediaTaskHandle& handle: handles) {
    if (cancelHandle(handle, reason)) {
      ++cancelled;
    }
  }
  return cancelled;
}

std::vector<MediaTaskSnapshot> MediaThreadPoolExecutor::Impl::queuedTasks(
        const std::optional<MediaTaskLane>& laneFilter, const std::size_t limit) const {
  std::vector<MediaTaskSnapshot> snapshots;
  for (std::size_t index = 0; index < kMediaTaskLaneCount; ++index) {
    if (laneFilter.has_value() && laneIndex(*laneFilter) != index) {
      continue;
    }
    const Lane& lane = mLanes[index];
    coral::Lock lock(lane.mutex);
    lane.queue->collectSnapshots(snapshots, limit);
    if (snapshots.size() >= limit) {
      break;
    }
  }
  return snapshots;
}

std::vector<MediaTaskSnapshot> MediaThreadPoolExecutor::Impl::runningTasks(const std::size_t limit) const {
  std::vector<MediaTaskSnapshot> snapshots;
  coral::Lock lock(mMutex);
  for (const auto& [id, entry]: mRunning) {
    (void) id;
    if (snapshots.size() >= limit) {
      break;
    }
    snapshots.push_back(entry.handle.snapshot());
  }
  return snapshots;
}

std::vector<MediaTaskSnapshot> MediaThreadPoolExecutor::Impl::deadLetterTasks() const {
  coral::Lock lock(mMutex);
  return { mDeadLetters.begin(), mDeadLetters.end() };
}

void MediaThreadPoolExecutor::Impl::addObserver(std::shared_ptr<MediaExecutorObserver> observer) {
  if (!observer) {
    return;
  }
  coral::Lock lock(mMutex);
  for (const auto& existing: mObservers) {
    if (existing == observer) {
      return;
    }
  }
  mObservers.push_back(std::move(observer));
}

void MediaThreadPoolExecutor::Impl::removeObserver(const std::shared_ptr<MediaExecutorObserver>& observer) {
  coral::Lock lock(mMutex);
  mObservers.erase(std::remove(mObservers.begin(), mObservers.end(), observer), mObservers.end());
}

MediaConfigUpdateResult MediaThreadPoolExecutor::Impl::applyConfig(const MediaExecutorConfig& config) {
  MediaConfigUpdateResult result;
  const std::vector<std::string> problems = config.validate();
  if (!problems.empty()) {
    result.error = joinMessages(problems, "; ");
    coral::Lock lock(mMutex);
    mHistory.push_back(
            MediaConfigAuditEntry{ mRevision, std::chrono::system_clock::now(), false, result.error, mConfig });
    if (mHistory.size() > mConfig.auditHistoryCapacity) {
      mHistory.erase(mHistory.begin());
    }
    return result;
  }

  {
    coral::Lock lock(mMutex);
    if (config.name != mName) {
      result.error = "name is immutable";
    } else if (config.tempRoot != mConfig.tempRoot) {
      result.error = "tempRoot is immutable";
    } else if (config.lanes.size() != kMediaTaskLaneCount) {
      result.error = "the lane set is immutable";
    }
    if (!result.error.empty()) {
      mHistory.push_back(
              MediaConfigAuditEntry{ mRevision, std::chrono::system_clock::now(), false, result.error, mConfig });
      return result;
    }

    std::vector<std::string> changes = config.describeDifference(mConfig);
    mConfig = config;
    ++mRevision;
    mConfigVersions.emplace_back(mRevision, mConfig);
    mSchedulerTickMs.store(mConfig.schedulerTick.count(), std::memory_order_relaxed);
    mHistory.push_back(MediaConfigAuditEntry{ mRevision, std::chrono::system_clock::now(), true,
        joinMessages(changes, "; "), mConfig });
    while (mHistory.size() > mConfig.auditHistoryCapacity) {
      mHistory.erase(mHistory.begin());
    }
    while (mConfigVersions.size() > mConfig.auditHistoryCapacity + 1) {
      mConfigVersions.pop_front();
    }
    mMaxParked = 0;
    for (const MediaLaneConfig& laneConfig: mConfig.lanes) {
      mMaxParked += laneConfig.queueCapacity;
    }
    mMaxParked = std::max<std::size_t>(1024, mMaxParked * 2);
    result.applied = true;
    result.revision = mRevision;
  }

  mResources->setLimits(config.resources);
  mRateLimiter->setQuotas(config.defaultTenantQuota, config.tenantQuotas);
  mCircuitBreaker->setConfig(config.circuitBreaker);

  for (std::size_t index = 0; index < kMediaTaskLaneCount; ++index) {
    Lane& lane = mLanes[index];
    {
      coral::Lock lock(lane.mutex);
      lane.config = config.lanes[index];
      lane.queue->setCapacity(lane.config.queueCapacity);
      spawnCoreWorkers(lane);
      lane.cv.notifyAll();
    }
    ensureWorker(lane);
  }
  wakeScheduler();
  MINILOG_INFO("media executor '{}' configuration applied as revision {}", mName, result.revision);
  return result;
}

bool MediaThreadPoolExecutor::Impl::rollbackConfig(const uint32_t steps) {
  MediaExecutorConfig target;
  {
    coral::Lock lock(mMutex);
    if (steps == 0 || steps > mRevision) {
      return false;
    }
    const uint64_t wanted = mRevision - steps;
    const auto it = std::find_if(mConfigVersions.begin(), mConfigVersions.end(),
            [wanted](const auto& entry) { return entry.first == wanted; });
    if (it == mConfigVersions.end()) {
      return false;
    }
    target = it->second;
  }
  return applyConfig(target).applied;
}

std::vector<MediaConfigAuditEntry> MediaThreadPoolExecutor::Impl::configHistory() const {
  coral::Lock lock(mMutex);
  return mHistory;
}

void MediaThreadPoolExecutor::Impl::setJournal(std::shared_ptr<MediaTaskJournal> journal) {
  coral::Lock lock(mMutex);
  mJournal = std::move(journal);
}

std::size_t MediaThreadPoolExecutor::Impl::recoverTasks(MediaTaskRecoveryHandler& handler) {
  std::shared_ptr<MediaTaskJournal> journal;
  {
    coral::Lock lock(mMutex);
    journal = mJournal;
  }
  if (!journal) {
    return 0;
  }

  std::size_t recovered = 0;
  for (const MediaTaskJournalRecord& record: journal->load()) {
    MediaTaskRef task;
    try {
      task = handler.restoreTask(record);
    } catch (const std::exception& exception) {
      handler.onUnrecoverable(record, exception.what());
      journal->remove(record.taskId);
      continue;
    }
    if (!task) {
      handler.onUnrecoverable(record, "the recovery handler returned no task");
      journal->remove(record.taskId);
      continue;
    }

    MediaTaskSpec spec = record.toSpec();
    spec.metadata.taskId = record.taskId;
    const MediaSubmitResult result = submit(task, spec);
    if (result.outcome == MediaSubmitOutcome::kRejected) {
      handler.onUnrecoverable(record, result.error.message);
      journal->remove(record.taskId);
      continue;
    }
    ++recovered;
    mRecovered.fetch_add(1, std::memory_order_relaxed);
    MINILOG_INFO("media task {} recovered from the journal", record.taskId);
  }
  return recovered;
}

MediaTempWorkspaceSweepResult MediaThreadPoolExecutor::Impl::sweepOrphanWorkspaces() {
  const MediaExecutorConfig current = config();
  return MediaTempWorkspaceSweeper::sweep(current.tempRoot, current.orphanSweepAge, mInstanceRoot);
}

bool MediaThreadPoolExecutor::Impl::waitForIdle(const std::chrono::milliseconds timeout) {
  coral::Lock lock(mMutex);
  return waitForIdleLocked(timeout);
}

// ==================================================================================================
// The public facade
// ==================================================================================================

MediaThreadPoolExecutor::MediaThreadPoolExecutor(MediaExecutorConfig config)
        : mImpl(new Impl(std::move(config))) {}

MediaThreadPoolExecutor::~MediaThreadPoolExecutor() {
  if (!mImpl) {
    return;
  }
  const bool stopped = mImpl->shutdown(MediaShutdownMode::kCancelPending, std::chrono::milliseconds(0));
  if (!stopped && mImpl->leakRequired()) {
    // A worker is still inside a task that ignored cancellation. Detaching it is the only bounded
    // answer; leaking the implementation keeps the worker's `this` valid.
    (void) mImpl.release();
  }
}

MediaTaskHandle MediaThreadPoolExecutor::submit(MediaTaskRef task, MediaTaskSpec spec) {
  return trySubmit(std::move(task), std::move(spec)).handle;
}

MediaSubmitResult MediaThreadPoolExecutor::trySubmit(MediaTaskRef task, MediaTaskSpec spec) {
  return mImpl->submit(std::move(task), std::move(spec));
}

MediaTaskHandle MediaThreadPoolExecutor::submit(MediaTaskSpec spec, MediaFunctionTask::Handler handler) {
  return submit(makeMediaTask(std::move(handler)), std::move(spec));
}

MediaTaskHandle MediaThreadPoolExecutor::submit(MediaTaskSpec spec, MediaTaskRef task) {
  return submit(std::move(task), std::move(spec));
}

MediaSubmitResult MediaThreadPoolExecutor::trySubmit(MediaTaskSpec spec, MediaTaskRef task) {
  return mImpl->submit(std::move(task), std::move(spec));
}

MediaTaskHandle MediaThreadPoolExecutor::submitAction(MediaTaskSpec spec,
        std::function<void(MediaTaskContext&)> action) {
  return submit(makeMediaTaskAction(std::move(action)), std::move(spec));
}

bool MediaThreadPoolExecutor::shutdown(const MediaShutdownMode mode, const std::chrono::milliseconds grace) {
  return mImpl->shutdown(mode, grace);
}

bool MediaThreadPoolExecutor::isShuttingDown() const noexcept { return mImpl->isShuttingDown(); }

bool MediaThreadPoolExecutor::waitForIdle(const std::chrono::milliseconds timeout) {
  return mImpl->waitForIdle(timeout);
}

const std::string& MediaThreadPoolExecutor::name() const noexcept {
  static const std::string kEmpty;
  return mImpl ? mImpl->name() : kEmpty;
}

MediaExecutorConfig MediaThreadPoolExecutor::config() const { return mImpl->config(); }

MediaResourceUsage MediaThreadPoolExecutor::resourceUsage() const { return mImpl->resourceUsage(); }

MediaExecutorMetricsSnapshot MediaThreadPoolExecutor::metrics() const { return mImpl->metrics(); }

std::optional<MediaTaskHandle> MediaThreadPoolExecutor::find(const std::string& taskId) const {
  return mImpl->find(taskId);
}

bool MediaThreadPoolExecutor::cancel(const std::string& taskId, const MediaCancelReason reason) {
  return mImpl->cancel(taskId, reason);
}

uint32_t MediaThreadPoolExecutor::cancelTenant(const std::string& tenantId, const MediaCancelReason reason) {
  return mImpl->cancelTenant(tenantId, reason);
}

std::vector<MediaTaskSnapshot> MediaThreadPoolExecutor::queuedTasks(const std::optional<MediaTaskLane> lane,
        const std::size_t limit) const {
  return mImpl->queuedTasks(lane, limit);
}

std::vector<MediaTaskSnapshot> MediaThreadPoolExecutor::runningTasks(const std::size_t limit) const {
  return mImpl->runningTasks(limit);
}

std::vector<MediaTaskSnapshot> MediaThreadPoolExecutor::deadLetterTasks() const { return mImpl->deadLetterTasks(); }

void MediaThreadPoolExecutor::addObserver(std::shared_ptr<MediaExecutorObserver> observer) {
  mImpl->addObserver(std::move(observer));
}

void MediaThreadPoolExecutor::removeObserver(const std::shared_ptr<MediaExecutorObserver>& observer) {
  mImpl->removeObserver(observer);
}

MediaConfigUpdateResult MediaThreadPoolExecutor::applyConfig(const MediaExecutorConfig& config) {
  return mImpl->applyConfig(config);
}

bool MediaThreadPoolExecutor::rollbackConfig(const uint32_t steps) { return mImpl->rollbackConfig(steps); }

std::vector<MediaConfigAuditEntry> MediaThreadPoolExecutor::configHistory() const { return mImpl->configHistory(); }

void MediaThreadPoolExecutor::setJournal(std::shared_ptr<MediaTaskJournal> journal) {
  mImpl->setJournal(std::move(journal));
}

std::size_t MediaThreadPoolExecutor::recoverTasks(MediaTaskRecoveryHandler& handler) {
  return mImpl->recoverTasks(handler);
}

MediaTempWorkspaceSweepResult MediaThreadPoolExecutor::sweepOrphanWorkspaces() {
  return mImpl->sweepOrphanWorkspaces();
}

bool MediaThreadPoolExecutor::isExecutorWorkerThread() noexcept { return tlsExecutorWorker; }

} // namespace coral
