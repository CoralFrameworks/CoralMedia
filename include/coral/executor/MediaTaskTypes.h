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

#ifndef CORAL_EXECUTOR_MEDIA_TASK_TYPES_H
#define CORAL_EXECUTOR_MEDIA_TASK_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace coral {

/**
 * The scheduling priority of a media task.
 *
 * A lane picks the highest priority that has a runnable task, and serves the tasks of that priority
 * round-robin across tenants. The values are ordered: `kCritical` is the highest.
 */
enum class MediaTaskPriority : uint8_t {
  //!< Prefetch and housekeeping: yields to every other task.
  kBackground = 0,
  //!< Below the default: background transcodes, cache warming.
  kLow = 1,
  //!< The default for user-initiated media work.
  kNormal = 2,
  //!< Above the default: the work a user is waiting for.
  kHigh = 3,
  //!< The work whose result is on screen right now: the first frame of a seek, a thumbnail for a
  //!< visible cell.
  kCritical = 4,
};

/** The number of `MediaTaskPriority` values, for per-priority bookkeeping. */
inline constexpr std::size_t kMediaTaskPriorityCount = 5;

/**
 * The execution lane a task runs in.
 *
 * The lanes exist because the work of the media framework does not have one shape. Transcoding and
 * software inference are CPU bound, uploads and callbacks block on IO, an ffmpeg child process
 * occupies a process slot, and a hardware encoder occupies a GPU device. A single thread pool sized
 * for the CPU-bound work starves the IO tasks, and one sized for the IO work oversubscribes the CPU.
 * Each lane therefore owns its threads, its bounded queue and its rejection policy, and the executor
 * keeps the external resources (GPU devices, process slots, memory and temp disk) in one quota that
 * spans all lanes.
 */
enum class MediaTaskLane : uint8_t {
  //!< CPU-bound work: software encode/decode, transcoding, thumbnail generation, analysis.
  kCompute = 0,
  //!< Blocking IO: network upload/download, storage reads/writes, completion callbacks.
  kIo = 1,
  //!< Hardware codec and GPU work, additionally limited by the GPU device quota.
  kGpu = 2,
  //!< Work that drives a child process (ffmpeg, a hardware encoder helper), limited by the process
  //!< slot quota.
  kProcess = 3,
};

/** The number of `MediaTaskLane` values. */
inline constexpr std::size_t kMediaTaskLaneCount = 4;

/**
 * The business type of a task.
 *
 * The type selects the default lane and is carried through metrics, logs, tracing and the dead
 * letter queue, so an operator can tell a failed transcode from a failed callback without reading
 * the payload. `kGeneric` is for a caller whose work has no better name.
 */
enum class MediaTaskType : uint8_t {
  kGeneric = 0,
  //!< Probe a container and report its tracks.
  kProbe = 1,
  //!< Demux packets out of a container.
  kDemux = 2,
  //!< Decode compressed samples into frames.
  kDecode = 3,
  //!< Encode frames into compressed samples.
  kEncode = 4,
  //!< Decode and encode in one job, the shape of a transcode.
  kTranscode = 5,
  //!< Copy the streams of a container into another without re-encoding.
  kRemux = 6,
  //!< Produce one still image from a video.
  kThumbnail = 7,
  //!< Resample, mix or normalize audio.
  kAudioProcess = 8,
  //!< Scale, convert or composite video.
  kVideoProcess = 9,
  //!< Upload an artifact to storage.
  kUpload = 10,
  //!< Download a source into the workspace.
  kDownload = 11,
  //!< Invoke the application's completion callback.
  kCallback = 12,
  //!< Sweep orphaned workspaces and other housekeeping.
  kMaintenance = 13,
};

/**
 * The lifecycle state of a task.
 *
 * ```
 *            +--> kDelayed ----------------------+
 *            |                                    v
 * kCreated --+--> kQueued --> kRunning --> kSucceeded
 *            |        |          |   +--> kFailed
 *            |        |          |   +--> kCancelled
 *            |        |          |   +--> kTimedOut
 *            |        |          +--> kRetrying --> (kDelayed)
 *            |        +--> kCancelled / kTimedOut (still queued)
 *            +--> kRejected
 * ```
 *
 * `kCreated`, `kSucceeded`, `kFailed`, `kCancelled`, `kTimedOut` and `kRejected` are terminal or
 * pre-submission; `isTerminal()` is the authoritative test.
 */
enum class MediaTaskState : uint8_t {
  //!< Built but not yet handed to a queue: the state of a handle created by a rejected submission.
  kCreated = 0,
  //!< Waiting in a lane queue for a worker.
  kQueued = 1,
  //!< Waiting for a delay, a retry backoff or queue capacity (the persisted overflow).
  kDelayed = 2,
  //!< Executing on a worker thread.
  kRunning = 3,
  //!< Failed retryably and scheduled for another attempt.
  kRetrying = 4,
  //!< Finished successfully.
  kSucceeded = 5,
  //!< Finished with an error that is not retried.
  kFailed = 6,
  //!< Cancelled before completion.
  kCancelled = 7,
  //!< Exceeded its queue or execution deadline.
  kTimedOut = 8,
  //!< Refused admission and never queued.
  kRejected = 9,
};

/**
 * Why a task's cancellation was requested.
 *
 * The reason is recorded on the task and in its result; the first reason wins, so a user cancel that
 * races a shutdown keeps `kUserRequested`.
 */
enum class MediaCancelReason : uint8_t {
  kNone = 0,
  //!< The application called `cancel()`.
  kUserRequested = 1,
  //!< The execution or total deadline expired.
  kTimeout = 2,
  //!< The task waited in a queue longer than its queue timeout.
  kQueueTimeout = 3,
  //!< The executor is shutting down.
  kShutdown = 4,
  //!< The task was evicted by a rejection policy.
  kRejected = 5,
  //!< A dependency the task named is unavailable (circuit open).
  kDependencyFailed = 6,
  //!< A tenant or resource quota would not admit the task.
  kQuotaExceeded = 7,
};

/**
 * The machine-readable outcome of a rejected or failed task.
 *
 * `kCancelled` through `kRejectedCircuitOpen` are produced by the framework itself; the rest are
 * available to tasks that want a structured error rather than a string.
 */
enum class MediaTaskErrorCode : int32_t {
  kNone = 0,
  //!< The task was cancelled.
  kCancelled = 1,
  //!< The execution or total deadline expired.
  kTimedOut = 2,
  //!< The task waited in a queue past its queue timeout.
  kQueueTimedOut = 3,
  //!< The lane queue was full and the rejection policy refused the task.
  kRejectedQueueFull = 4,
  //!< The executor is shutting down.
  kRejectedShutdown = 5,
  //!< The tenant's queued or running quota is exhausted.
  kRejectedTenantQuota = 6,
  //!< The tenant's submission rate limit denied the task.
  kRejectedRateLimited = 7,
  //!< The circuit breaker for the task's dependency is open.
  kRejectedCircuitOpen = 8,
  //!< A resource (GPU, process slot, memory, temp disk) could not be reserved.
  kResourceExhausted = 9,
  //!< The caller passed an invalid task or specification.
  kInvalidArgument = 10,
  //!< The requested operation is not supported by the implementation.
  kUnsupported = 11,
  //!< The task threw an exception.
  kTaskException = 12,
  //!< A child process failed or could not be started.
  kSubprocessFailure = 13,
  //!< A file, stream or network operation failed.
  kIoFailure = 14,
  //!< The decoder rejected the input.
  kDecodeFailure = 15,
  //!< The encoder rejected the frame.
  kEncodeFailure = 16,
  //!< The framework failed internally (a bug or an exhausted platform resource).
  kInternal = 17,
  //!< An error without a more specific code.
  kUnknown = 18,
};

/**
 * What a lane does when its bounded queue is full.
 *
 * The policy is a property of the lane because the right answer depends on the work: a callback that
 * is safe to drop is not an encode that must survive.
 */
enum class MediaRejectPolicy : uint8_t {
  //!< Refuse the task and report `kRejectedQueueFull`. The caller decides what to do.
  kAbort = 0,
  //!< Run the task on the submitting thread. This is a degradation: the caller is blocked, but the
  //!< work is not lost. The task still gets its context, cancellation and cleanup.
  kCallerRuns = 1,
  //!< Cancel the oldest queued task of the lane (it fails with `kRejected`/`kQueueTimeout` semantics)
  //!< and admit the new one. Only for lanes whose work is replaceable.
  kDiscardOldest = 2,
  //!< Persist the task to the journal or the overflow list and admit it when capacity frees. The
  //!< handle stays alive but its state is `kDelayed`.
  kPersist = 3,
  //!< Refuse the task with a `retryAfter` hint, which is the shape an HTTP-facing producer needs.
  kRetryLater = 4,
};

/**
 * How `shutdown()` treats the work that is still in flight.
 */
enum class MediaShutdownMode : uint8_t {
  //!< Stop accepting new work and run the queued tasks; wait for them up to the grace period.
  kDrain = 0,
  //!< Stop accepting, cancel everything that has not started, wait for the running tasks.
  kCancelPending = 1,
  //!< Stop accepting, cancel everything, including the running tasks.
  kAbort = 2,
};

/**
 * The result of a submission attempt.
 *
 * `submit()` reports through the returned handle; `trySubmit()` returns this structure so a producer
 * can distinguish "accepted" from "merged with an in-flight task" and can honour `retryAfter`.
 */
enum class MediaSubmitOutcome : uint8_t {
  //!< The task was queued for execution.
  kAccepted = 0,
  //!< An in-flight task with the same idempotency key was joined instead of submitting a duplicate.
  kMerged = 1,
  //!< The lane queue was full and the caller ran the task on its own thread.
  kCallerRuns = 2,
  //!< The task was persisted to the overflow and will run when capacity frees.
  kPersisted = 3,
  //!< The task was refused.
  kRejected = 4,
};

/**
 * A condition an observer should raise to the application.
 *
 * The executor raises the alerts it can prove from its own counters; `MediaExecutorObserver` decides
 * where they go (a log, a metrics backend, a page).
 */
enum class MediaAlert : uint8_t {
  //!< A lane's queue is above its high watermark for a sustained period.
  kQueueBacklog = 0,
  //!< The rejection rate over the last window exceeds the configured maximum.
  kRejectionRate = 1,
  //!< The timeout rate over the last window exceeds the configured maximum.
  kTimeoutRate = 2,
  //!< More child processes are alive than the process quota allows.
  kSubprocessCount = 3,
  //!< Temp disk usage is above its limit.
  kTempDiskUsage = 4,
  //!< A circuit breaker opened.
  kCircuitOpen = 5,
  //!< Every worker of a lane is blocked while its queue grows.
  kWorkerStarvation = 6,
};

/** The state of a per-dependency circuit breaker. */
enum class MediaCircuitState : uint8_t {
  //!< Failures are below the threshold; calls are allowed.
  kClosed = 0,
  //!< Calls are refused until the open duration elapses.
  kOpen = 1,
  //!< A trial call is allowed to decide whether the dependency recovered.
  kHalfOpen = 2,
};

/**
 * The operating-system priority a lane's worker threads run at.
 *
 * This is a scheduling hint, not a media task priority: it maps onto `ThreadUtils::Priority` and is
 * deliberately coarse. The executor uses it to keep the IO lane below the compute lane and the GPU
 * submission lane slightly above it.
 */
enum class MediaWorkerPriority : uint8_t {
  kBackground = 0,
  kNormal = 1,
  kDisplay = 2,
};

/**
 * The retry policy of a media task.
 *
 * A retry re-runs the same `MediaTask` instance, so a task must be re-runnable: its `run()` must not
 * depend on state that the previous attempt consumed, and any side effect must be guarded by the
 * task's idempotency key. The backoff is exponential with jitter, which keeps a fleet of failing
 * tasks from retrying in lockstep.
 */
struct MediaRetryPolicy {
  //!< The total number of attempts, including the first one. 1 disables retries.
  uint32_t maxAttempts = 1;
  //!< The delay before the second attempt.
  std::chrono::milliseconds initialBackoff{ 250 };
  //!< The cap the exponential backoff grows to.
  std::chrono::milliseconds maxBackoff{ 30000 };
  //!< The multiplier applied per attempt. Values below 1 are clamped to 1.
  double backoffMultiplier = 2.0;
  //!< The fraction of the backoff that is randomized, in `[0, 1]`.
  double jitterRatio = 0.2;
  //!< Whether a task that timed out is retried. A timeout often means a stuck child process, so the
  //!< default is conservative.
  bool retryOnTimeout = false;

  /** @return a policy that never retries. */
  static MediaRetryPolicy none();

  /**
   * @param attempt the failed attempt number, 1 based.
   * @return the delay before `attempt + 1`, capped at `maxBackoff` and jittered by `jitterRatio`.
   */
  [[nodiscard]] std::chrono::milliseconds backoffForAttempt(uint32_t attempt, uint64_t jitterSeed = 0) const;
};

/**
 * The resources a task needs while it runs.
 *
 * The executor acquires every unit before the task starts and releases it when the task's context is
 * destroyed, so a task never observes a partial reservation. The estimates are also the admission
 * signal: a task whose request cannot ever fit the limits is rejected instead of queued forever.
 *
 * The numbers are estimates, not enforcement. A process that allocates more than `memoryBytes` will
 * not be killed by the executor; `tempDiskBytes` is enforced by the task's workspace budget, and the
 * GPU/process counts are hard limits because the executor owns those slots.
 */
struct MediaResourceRequest {
  //!< A relative share of the CPU lane, recorded for metrics and for future weighted scheduling.
  uint32_t cpuWeight = 1;
  //!< Estimated resident memory in bytes.
  uint64_t memoryBytes = 0;
  //!< Estimated temp disk usage in bytes for the task's workspace.
  uint64_t tempDiskBytes = 0;
  //!< GPU device units. A hardware codec needs 1; a multi-device job may ask for more.
  uint32_t gpuUnits = 0;
  //!< Child-process slots that the task may hold at once.
  uint32_t processSlots = 0;
  //!< The size of the input, when known. Used for admission and for reporting throughput.
  uint64_t inputBytes = 0;

  /** @return true when the request asks for nothing, which only takes the lane thread. */
  [[nodiscard]] bool empty() const noexcept {
    return memoryBytes == 0 && tempDiskBytes == 0 && gpuUnits == 0 && processSlots == 0;
  }
};

/**
 * The descriptive metadata of a task.
 *
 * The metadata is copied into the handle, the metrics, the logs and the journal, so it must be cheap
 * to copy and safe to read from any thread. The identifiers are also the correlation keys: a log line
 * or a trace span carries `taskId`, `traceId` and `tenantId` together.
 */
struct MediaTaskMetadata {
  //!< The unique task identifier. Generated by the executor when empty.
  std::string taskId;
  //!< The tenant that owns the task and whose quota applies. Empty means the default tenant.
  std::string tenantId;
  //!< The end user on whose behalf the task runs, for auditing.
  std::string userId;
  //!< A trace identifier shared by every task of one logical operation.
  std::string traceId;
  //!< The key that deduplicates identical operations. Two submissions with the same non-empty key
  //!< are merged while the first is in flight.
  std::string idempotencyKey;
  //!< A named dependency (the path of the ffmpeg binary, a storage endpoint) whose circuit breaker
  //!< gates this task.
  std::string dependencyKey;
  //!< The key a recovery handler uses to rebuild the task after a restart. Required when
  //!< `MediaTaskSpec::surviveRestart` is set.
  std::string resumeKey;
  //!< A free-form business tag carried into logs and metrics.
  std::string businessTag;
  //!< Additional structured tags, kept small: they are copied per submission.
  std::vector<std::pair<std::string, std::string>> tags;
};

/**
 * The complete description of a submission.
 *
 * `MediaTaskSpec` is a value: it is copied into the task's control block and can be inspected from
 * the handle at any time. The fluent `with*` methods return the spec by reference so a call site can
 * build one inline:
 *
 * ```cpp
 * auto spec = coral::MediaTaskSpec::create(coral::MediaTaskType::kTranscode)
 *                 .withPriority(coral::MediaTaskPriority::kHigh)
 *                 .withTenant("acme")
 *                 .withIdempotencyKey("asset-42/720p")
 *                 .withExecutionTimeout(std::chrono::minutes(5))
 *                 .withResources({.memoryBytes = 512ull << 20, .tempDiskBytes = 2ull << 30});
 * ```
 */
struct MediaTaskSpec {
  //!< The identifier and correlation metadata.
  MediaTaskMetadata metadata;
  //!< The business type; also selects the default lane.
  MediaTaskType type = MediaTaskType::kGeneric;
  //!< The scheduling priority.
  MediaTaskPriority priority = MediaTaskPriority::kNormal;
  //!< An explicit lane, overriding the type's default.
  std::optional<MediaTaskLane> lane;
  //!< How long the task may wait in a queue before it is cancelled. 0 means no queue timeout.
  std::chrono::milliseconds queueTimeout{ 0 };
  //!< How long one attempt may run before cancellation is requested. 0 means no execution timeout.
  //!< The timeout is enforced cooperatively: the executor cancels the task, its child processes and
  //!< its framework-owned waits, and the task observes the cancellation at its next checkpoint.
  std::chrono::milliseconds executionTimeout{ 0 };
  //!< The deadline from submission that includes queueing plus every attempt. 0 means none.
  std::chrono::milliseconds totalTimeout{ 0 };
  //!< A delay before the first attempt, for scheduled media work.
  std::chrono::milliseconds delay{ 0 };
  //!< The retry policy applied when an attempt fails retryably.
  MediaRetryPolicy retry;
  //!< The resources to reserve for the task.
  MediaResourceRequest resources;
  //!< Whether a submission with the same `idempotencyKey` joins the in-flight task.
  bool deduplicate = true;
  //!< Whether the task is written to the recovery journal and restored after a restart.
  bool surviveRestart = false;
  //!< Whether this task may run on the submitting thread when its lane is full and the lane policy is
  //!< `kCallerRuns`. A task that must not block its producer sets this to false.
  bool allowCallerRuns = true;
  //!< An opaque payload stored with the recovery journal record and handed to the recovery handler.
  std::string payload;

  /** @return a spec of @p type with the default lane, priority and retry policy. */
  static MediaTaskSpec create(MediaTaskType type);

  /** @return a spec of @p type at @p priority. */
  static MediaTaskSpec create(MediaTaskType type, MediaTaskPriority priority);

  MediaTaskSpec& withTaskId(std::string id);
  MediaTaskSpec& withTenant(std::string tenantId);
  MediaTaskSpec& withUser(std::string userId);
  MediaTaskSpec& withTraceId(std::string traceId);
  MediaTaskSpec& withIdempotencyKey(std::string key);
  MediaTaskSpec& withDependencyKey(std::string key);
  MediaTaskSpec& withResumeKey(std::string key);
  MediaTaskSpec& withBusinessTag(std::string tag);
  MediaTaskSpec& withTag(std::string key, std::string value);
  MediaTaskSpec& withType(MediaTaskType type);
  MediaTaskSpec& withPriority(MediaTaskPriority priority);
  MediaTaskSpec& withLane(MediaTaskLane lane);
  MediaTaskSpec& withQueueTimeout(std::chrono::milliseconds timeout);
  MediaTaskSpec& withExecutionTimeout(std::chrono::milliseconds timeout);
  MediaTaskSpec& withTotalTimeout(std::chrono::milliseconds timeout);
  MediaTaskSpec& withDelay(std::chrono::milliseconds delay);
  MediaTaskSpec& withRetry(MediaRetryPolicy policy);
  MediaTaskSpec& withResources(MediaResourceRequest request);
  MediaTaskSpec& withDeduplication(bool enabled);
  MediaTaskSpec& withSurviveRestart(bool enabled);

  /**
   * @return the lane the task runs in: the explicit override when set, otherwise the default of the
   *         business type.
   */
  [[nodiscard]] MediaTaskLane resolveLane() const noexcept;

  /**
   * Checks the fields that the executor cannot repair.
   *
   * @param reason receives the first problem, when the spec is invalid.
   * @return true when the spec can be submitted.
   */
  [[nodiscard]] bool validate(std::string* reason = nullptr) const;
};

/**
 * The recorded timing of one task.
 *
 * The timeline is updated by the executor and read by the handle, so every accessor copies a snapshot
 * under the control block's lock. The steady-clock points measure durations; `submittedWall` is the
 * only wall-clock field and exists so a log line can say when the work was requested.
 */
struct MediaTaskTimeline {
  std::chrono::system_clock::time_point submittedWall;
  std::chrono::steady_clock::time_point submitted;
  std::chrono::steady_clock::time_point started;
  std::chrono::steady_clock::time_point finished;
  std::chrono::steady_clock::time_point lastProgress;
  //!< Whether `started` has been written by an attempt.
  bool hasStarted = false;
  //!< Whether `finished` has been written.
  bool hasFinished = false;
  //!< The attempt whose start is recorded, 1 based.
  uint32_t attempt = 0;
  //!< The latest progress in `[0, 1]`.
  double progress = 0.0;
  //!< The message that came with the latest progress update.
  std::string progressMessage;
  //!< The time between submission and the current attempt's start.
  std::chrono::milliseconds queueWait{ 0 };
  //!< The time the current (or last) attempt ran.
  std::chrono::milliseconds execution{ 0 };
};

/**
 * A structured error from a task or from the framework.
 *
 * The code is the stable, machine-readable part; the message is for humans and is not parsed. A task
 * reports a retryable failure by setting `retryable`, which is what lets the retry policy distinguish
 * a transient network error from an unsupported codec.
 */
struct MediaTaskError {
  MediaTaskErrorCode code = MediaTaskErrorCode::kNone;
  //!< The subsystem that produced the error, for example "ffmpeg", "codec" or "storage".
  std::string domain;
  //!< The human-readable explanation.
  std::string message;
  //!< The platform error: an errno, an `AVERROR` or an `HRESULT`, when there is one.
  int32_t nativeCode = 0;
  //!< Whether a retry can plausibly succeed.
  bool retryable = false;

  /** @return true when no error is set. */
  [[nodiscard]] bool ok() const noexcept { return code == MediaTaskErrorCode::kNone; }

  /** @return a one-line rendering for logs and metrics. */
  [[nodiscard]] std::string toString() const;

  static MediaTaskError cancelled(MediaCancelReason reason = MediaCancelReason::kUserRequested);
  static MediaTaskError timedOut(std::chrono::milliseconds limit);
  static MediaTaskError queueTimedOut(std::chrono::milliseconds limit);
  static MediaTaskError rejected(MediaTaskErrorCode code, std::string message);
  static MediaTaskError resourceExhausted(std::string message);
  static MediaTaskError invalidArgument(std::string message);
  static MediaTaskError subprocessFailed(std::string message, int32_t nativeCode = 0);
  static MediaTaskError ioFailure(std::string message, int32_t nativeCode = 0, bool retryable = true);
  static MediaTaskError internal(std::string message);
};

/**
 * What a task attempt returned.
 *
 * A successful result carries the state `kSucceeded`; anything else carries an error whose `retryable`
 * flag the retry policy consults. The framework fills `attempts`, `queueWait` and `executionTime`; a
 * task only needs to choose between `success()` and `failure()`.
 */
struct MediaTaskResult {
  MediaTaskState state = MediaTaskState::kSucceeded;
  MediaTaskError error;
  //!< The number of attempts that were made.
  uint32_t attempts = 1;
  //!< The total time the task spent waiting in a queue.
  std::chrono::milliseconds queueWait{ 0 };
  //!< The total time the task spent running.
  std::chrono::milliseconds executionTime{ 0 };
  //!< The progress the task reached, in `[0, 1]`.
  double progress = 0.0;

  /** @return true when the task finished successfully. */
  [[nodiscard]] bool ok() const noexcept { return state == MediaTaskState::kSucceeded && error.ok(); }

  static MediaTaskResult success(double progress = 1.0);
  static MediaTaskResult failure(MediaTaskError error, MediaTaskState state = MediaTaskState::kFailed);
};

/**
 * Thrown by a task that wants to report a structured failure.
 *
 * A task may return `MediaTaskResult::failure(...)` instead; throwing is for the code paths where the
 * error is discovered deep inside a decoder call and unwinding is the natural control flow. The
 * executor catches this exception, so the error's `retryable` flag and domain survive; an arbitrary
 * exception becomes a non-retryable `kTaskException`.
 */
class MediaTaskException final : public std::exception {
  public:
  explicit MediaTaskException(MediaTaskError error)
          : mError(std::move(error)) {}

  [[nodiscard]] const MediaTaskError& error() const noexcept { return mError; }

  [[nodiscard]] const char* what() const noexcept override { return mError.message.c_str(); }

  private:
  MediaTaskError mError;
};

/**
 * A detached, copyable description of a task at one instant.
 *
 * Observers and metrics receive snapshots rather than handles so a slow observer neither keeps a task
 * alive nor can observe it changing while it renders a report.
 */
struct MediaTaskSnapshot {
  std::string taskId;
  std::string tenantId;
  std::string userId;
  std::string traceId;
  std::string idempotencyKey;
  std::string dependencyKey;
  std::string businessTag;
  MediaTaskType type = MediaTaskType::kGeneric;
  MediaTaskLane lane = MediaTaskLane::kCompute;
  MediaTaskPriority priority = MediaTaskPriority::kNormal;
  MediaTaskState state = MediaTaskState::kCreated;
  uint32_t attempts = 0;
  double progress = 0.0;
  std::string progressMessage;
  int64_t createdEpochMs = 0;
  int64_t queueWaitMs = 0;
  int64_t executionMs = 0;
  MediaTaskErrorCode errorCode = MediaTaskErrorCode::kNone;
  std::string errorMessage;
};

/**
 * The hard ceilings an executor enforces across every lane.
 *
 * A lane limits how many tasks *run concurrently*; this structure limits what they may *hold*. Both
 * are needed: a hundred IO tasks are harmless, a hundred GPU encoders are not, and the thread count
 * of a lane is not a statement about devices, child processes or bytes.
 *
 * The values are the total for the executor. A request that asks for more than a limit can never be
 * admitted, which the executor reports as `kResourceExhausted` instead of queueing it forever.
 */
struct MediaResourceLimits {
  //!< The number of concurrent hardware codec / GPU jobs.
  uint32_t gpuDevices = 1;
  //!< The number of child processes that may run at once.
  uint32_t processSlots = 2;
  //!< The resident memory that tasks may reserve in total, in bytes.
  uint64_t memoryBytes = 4ull * 1024 * 1024 * 1024;
  //!< The temp disk that task workspaces may reserve in total, in bytes.
  uint64_t tempDiskBytes = 20ull * 1024 * 1024 * 1024;
};

/** A snapshot of the resource quota of an executor. */
struct MediaResourceUsage {
  uint64_t memoryBytes = 0;
  uint64_t memoryLimit = 0;
  uint64_t tempDiskBytes = 0;
  uint64_t tempDiskLimit = 0;
  uint32_t gpuUnits = 0;
  uint32_t gpuLimit = 0;
  uint32_t processSlots = 0;
  uint32_t processLimit = 0;
};

/** @return true when @p state is terminal, i.e. the task will never run again. */
[[nodiscard]] bool isTerminal(MediaTaskState state) noexcept;

/** @return the name of @p priority, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaTaskPriority priority) noexcept;
/** @return the name of @p lane, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaTaskLane lane) noexcept;
/** @return the name of @p type, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaTaskType type) noexcept;
/** @return the name of @p state, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaTaskState state) noexcept;
/** @return the name of @p reason, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaCancelReason reason) noexcept;
/** @return the name of @p code, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaTaskErrorCode code) noexcept;
/** @return the name of @p policy, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaRejectPolicy policy) noexcept;
/** @return the name of @p mode, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaShutdownMode mode) noexcept;
/** @return the name of @p outcome, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaSubmitOutcome outcome) noexcept;
/** @return the name of @p alert, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaAlert alert) noexcept;
/** @return the name of @p state, for logs and reports. */
[[nodiscard]] const char* convertToText(MediaCircuitState state) noexcept;

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_TASK_TYPES_H
