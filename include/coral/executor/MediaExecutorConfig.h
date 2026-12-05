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

#ifndef CORAL_EXECUTOR_MEDIA_EXECUTOR_CONFIG_H
#define CORAL_EXECUTOR_MEDIA_EXECUTOR_CONFIG_H

#include <coral/executor/MediaTaskTypes.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace coral {

/**
 * The threading and admission settings of one lane.
 *
 * `coreThreads` is the number of threads that stay alive while the lane is idle; `maxThreads` is the
 * ceiling the lane grows to under load. The growth rule is the standard one and worth stating because
 * media work makes it matter: a lane starts a thread when a task is queued and every existing worker
 * is busy, and retires a thread that has been idle for `keepAlive` while the lane is above its core
 * size. A transcode burst therefore reaches the ceiling, and the quiet period afterwards gives the
 * threads back without the operator sizing for the peak permanently.
 *
 * The queue is bounded and the rejection policy decides what happens at the bound. There is no
 * unbounded queue, because a media backlog is measured in gigabytes of frames: an unbounded queue
 * turns a slow decoder into an out-of-memory kill instead of a refusal a producer can handle.
 */
struct MediaLaneConfig {
  //!< Threads that stay alive while the lane is idle. At least 1.
  uint32_t coreThreads = 1;
  //!< The maximum threads the lane grows to. At least `coreThreads`.
  uint32_t maxThreads = 1;
  //!< The bounded queue depth. At least 1.
  uint32_t queueCapacity = 256;
  //!< How long an above-core worker may stay idle before it exits.
  std::chrono::milliseconds keepAlive{ 30000 };
  //!< What the lane does when its queue is full.
  MediaRejectPolicy rejectPolicy = MediaRejectPolicy::kAbort;
  //!< The operating-system priority of the lane's workers.
  MediaWorkerPriority workerPriority = MediaWorkerPriority::kNormal;
  //!< A per-lane high watermark override in `(0, 1]`; 0 uses the executor's backpressure value.
  double queueHighWatermark = 0.0;

  /** @return the effective high watermark for this lane, given the executor default. */
  [[nodiscard]] double effectiveHighWatermark(double fallback) const noexcept {
    return queueHighWatermark > 0.0 ? queueHighWatermark : fallback;
  }
};

/**
 * The default policy of one business type.
 *
 * A media tree has a handful of task types whose defaults differ: a thumbnail should be `kHigh` and
 * time out in seconds, a batch remux is `kBackground` and may run for an hour, an upload is retried
 * three times. Repeating that in every call site invites drift, so a type policy fills the fields a
 * submission left unset.
 *
 * The executor applies a policy only to fields the caller did not choose:
 *
 *  - `priority` applies when the submission left `kNormal`;
 *  - `queueTimeout` / `executionTimeout` apply when the submission left them at 0;
 *  - `retry` applies when the submission left `maxAttempts` at 1 (the "no retry" default).
 *
 * An explicit value always wins, which is why a call site can still override one type's default for
 * one operation.
 */
struct MediaTypePolicy {
  //!< The business type the policy configures.
  MediaTaskType type = MediaTaskType::kGeneric;
  //!< The priority used when the submission did not choose one.
  MediaTaskPriority priority = MediaTaskPriority::kNormal;
  //!< The queue timeout used when the submission did not choose one. 0 means none.
  std::chrono::milliseconds queueTimeout{ 0 };
  //!< The execution timeout used when the submission did not choose one. 0 means none.
  std::chrono::milliseconds executionTimeout{ 0 };
  //!< The retry policy used when the submission did not choose one.
  MediaRetryPolicy retry;
};

/**
 * The admission quota of one tenant.
 *
 * The quota is what keeps one tenant's backlog from consuming the executor: it caps what the tenant
 * may hold queued and running, and it may rate-limit its submissions. The executor keeps a separate
 * quota per tenant, created from `MediaExecutorConfig::defaultTenantQuota` on first use, so a
 * misbehaving tenant is refused rather than allowed to starve every other.
 */
struct MediaTenantQuota {
  //!< The tenant the quota applies to. The reserved value `"*"` is the default entry.
  std::string tenantId;
  //!< The maximum queued tasks for the tenant.
  uint32_t maxQueued = 256;
  //!< The maximum concurrent starts for the tenant. A task beyond the cap stays queued and the
  //!< scheduler retries it shortly, so the cap isolates a tenant without turning its burst into
  //!< producer errors. `0` is invalid.
  uint32_t maxRunning = 16;
  //!< A sustained submission rate in tasks per second. 0 disables the rate limit.
  double submissionsPerSecond = 0.0;
  //!< The token bucket size for the rate limit; at least 1 when the rate is enabled.
  uint32_t burst = 64;
  //!< The maximum total bytes of the tenant's tasks that may wait in a queue. 0 disables the check.
  uint64_t maxQueuedBytes = 0;
};

/**
 * The thresholds that turn a full queue into a backpressure signal.
 *
 * Backpressure is not the same thing as rejection. A lane's queue bound is the last line; these
 * thresholds let the executor answer "come back later" while there is still room, so a well-behaved
 * producer slows down before it has to handle a failure. The watermark is the level at which the
 * executor starts refusing *new* work from a tenant that already has its share, and the low
 * watermark is where it resumes.
 */
struct MediaBackpressureConfig {
  //!< The queue fullness at which admission starts throttling. In `(0, 1]`.
  double queueHighWatermark = 0.9;
  //!< The queue fullness below which throttling stops. In `[0, queueHighWatermark)`.
  double queueLowWatermark = 0.7;
  //!< The oldest queue wait after which new submissions are told to retry later.
  std::chrono::milliseconds maxQueueWait{ 30000 };
  //!< The rejection rate over `alertWindow` that raises `kRejectionRate`.
  double maxRejectionRate = 0.25;
  //!< The timeout rate over `alertWindow` that raises `kTimeoutRate`.
  double maxTimeoutRate = 0.2;
  //!< The window the rate alerts are computed over.
  std::chrono::milliseconds alertWindow{ 10000 };
  //!< The resource utilization above which a task that requests memory or disk is told to retry.
  double resourceHighWatermark = 0.85;
};

/** The phases of a graceful shutdown. */
struct MediaShutdownConfig {
  //!< How long `shutdown()` waits for the running tasks before it cancels them.
  std::chrono::milliseconds gracePeriod{ 5000 };
  //!< How long the forced cancellation may take before the executor stops waiting.
  std::chrono::milliseconds forceKillTimeout{ 2000 };
  //!< Whether an unresponsive worker is detached and its executor state leaked at destruction, so a
  //!< buggy task cannot hang the whole application's exit. The event is reported at critical level.
  bool leakUnresponsiveWorkers = true;
};

/** The per-dependency circuit breaker settings. */
struct MediaCircuitBreakerConfig {
  //!< Whether circuit breaking is enabled at all.
  bool enabled = true;
  //!< Consecutive failures that open a dependency's breaker.
  uint32_t failureThreshold = 5;
  //!< How long a breaker stays open before a trial call is allowed.
  std::chrono::milliseconds openDuration{ 30000 };
  //!< The trial calls that must succeed while half open to close the breaker.
  uint32_t halfOpenTrials = 1;
};

/**
 * The complete configuration of a `MediaThreadPoolExecutor`.
 *
 * The structure is a value: `applyConfig()` takes a new one, computes the difference, applies what can
 * be applied safely and records an audit entry. Fields that cannot change while tasks run (`name`,
 * `tempRoot`, the lane set) are rejected by `applyConfig()`; everything else (thread counts, queue
 * capacities, quotas, limits, thresholds) is applied without restarting the executor.
 */
struct MediaExecutorConfig {
  //!< The executor's name. It appears in thread names, log lines and metrics. Immutable.
  std::string name = "coral-media";
  //!< The root under which task workspaces are created. Immutable after construction.
  std::filesystem::path tempRoot;
  //!< The four lane configurations, indexed by `MediaTaskLane`.
  std::vector<MediaLaneConfig> lanes;
  //!< The executor-wide resource ceilings.
  MediaResourceLimits resources;
  //!< The admission and alert thresholds.
  MediaBackpressureConfig backpressure;
  //!< The shutdown phases.
  MediaShutdownConfig shutdown;
  //!< The circuit breaker settings.
  MediaCircuitBreakerConfig circuitBreaker;
  //!< The default queue timeout for a submission that leaves it at 0.
  std::chrono::milliseconds defaultQueueTimeout{ 0 };
  //!< The default execution timeout for a submission that leaves it at 0.
  std::chrono::milliseconds defaultExecutionTimeout{ 0 };
  //!< The default retry policy for a submission that leaves `maxAttempts` at 1.
  MediaRetryPolicy defaultRetry;
  //!< Per-business-type overrides of the defaults above.
  std::vector<MediaTypePolicy> typePolicies;
  //!< The quota a tenant gets when it has no explicit entry.
  MediaTenantQuota defaultTenantQuota;
  //!< Explicit per-tenant overrides.
  std::vector<MediaTenantQuota> tenantQuotas;
  //!< The watchdog's period: deadline checks, delay expiry and alert evaluation.
  std::chrono::milliseconds schedulerTick{ 20 };
  //!< How old an orphaned workspace must be before the sweeper removes it.
  std::chrono::milliseconds orphanSweepAge{ 24 * 60 * 60 * 1000 };
  //!< The temp disk a task gets when its request does not state one.
  uint64_t defaultTaskTempDiskBytes = 512ull * 1024 * 1024;
  //!< Whether the executor sweeps orphaned workspaces at construction.
  bool sweepOrphansOnStart = true;
  //!< The recovery journal file. Empty disables persistence.
  std::filesystem::path journalPath;
  //!< The number of failures kept in the dead letter queue.
  uint32_t deadLetterCapacity = 256;
  //!< The number of configuration revisions kept for rollback.
  uint32_t auditHistoryCapacity = 32;
  //!< Whether observers are called at all. Metrics are always collected.
  bool enableObservability = true;

  /**
   * @param hardwareConcurrency the CPU count, or 0 to ask the platform.
   * @return a configuration balanced for a workstation: CPU-bound lanes sized to the cores, IO lanes
   *         three times as wide, one GPU device and two process slots, and bounded queues sized for a
   *         few seconds of work at that concurrency.
   */
  static MediaExecutorConfig defaults(uint32_t hardwareConcurrency = 0);

  /**
   * @return the problems that make the configuration unusable. Empty when it is valid.
   */
  [[nodiscard]] std::vector<std::string> validate() const;

  /** @return the lane configuration of @p lane. The lane set always has four entries. */
  [[nodiscard]] MediaLaneConfig& lane(MediaTaskLane lane);
  [[nodiscard]] const MediaLaneConfig& lane(MediaTaskLane lane) const;

  /** @return the quota of @p tenantId, falling back to the default entry. */
  [[nodiscard]] MediaTenantQuota quotaFor(const std::string& tenantId) const;

  /** @return a human-readable list of the fields that differ from @p previous. */
  [[nodiscard]] std::vector<std::string> describeDifference(const MediaExecutorConfig& previous) const;

  /** @return the configuration as a one-line summary, for a log line. */
  [[nodiscard]] std::string summary() const;

  /** @return the configuration as JSON, for an audit trail or a metrics backend. */
  [[nodiscard]] std::string toJson() const;
};

/** The result of `MediaThreadPoolExecutor::applyConfig()`. */
struct MediaConfigUpdateResult {
  //!< True when the configuration was applied. `revision` is then the new revision number.
  bool applied = false;
  //!< The reason the configuration was refused.
  std::string error;
  //!< The revision of the live configuration after the call.
  uint64_t revision = 0;
  //!< Non-fatal notes: fields that were clamped or that take effect only for new tasks.
  std::vector<std::string> warnings;
};

/**
 * One entry of the configuration audit trail.
 *
 * The executor keeps a bounded history of every applied configuration, which is what makes a change
 * auditable and reversible: `rollbackConfig()` re-applies the previous entry, and the entry itself
 * carries the full configuration that was live before it.
 */
struct MediaConfigAuditEntry {
  uint64_t revision = 0;
  std::chrono::system_clock::time_point timestamp;
  bool applied = false;
  std::string description;
  MediaExecutorConfig config;
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_EXECUTOR_CONFIG_H
