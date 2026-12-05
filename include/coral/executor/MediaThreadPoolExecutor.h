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

#ifndef CORAL_EXECUTOR_MEDIA_THREAD_POOL_EXECUTOR_H
#define CORAL_EXECUTOR_MEDIA_THREAD_POOL_EXECUTOR_H

#include <coral/executor/MediaExecutorConfig.h>
#include <coral/executor/MediaExecutorMetrics.h>
#include <coral/executor/MediaResourcePool.h>
#include <coral/executor/MediaTask.h>
#include <coral/executor/MediaTaskHandle.h>
#include <coral/executor/MediaTaskJournal.h>
#include <coral/executor/MediaTaskTypes.h>
#include <coral/executor/MediaTempWorkspace.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace coral {

/**
 * The result of one submission attempt.
 *
 * `submit()` reports through the handle alone; this structure is what `trySubmit()` returns, because a
 * producer that is being backpressured needs more than a state: it needs to know whether the work was
 * merged into an existing task, run on its own thread, persisted, or refused, and how long to wait
 * before trying again. `retryAfter` is meaningful for `kRejected` and `kPersisted`.
 */
struct MediaSubmitResult {
  MediaSubmitOutcome outcome = MediaSubmitOutcome::kRejected;
  MediaTaskHandle handle;
  MediaTaskError error;
  std::chrono::milliseconds retryAfter{ 0 };
};

/**
 * The asynchronous media task executor.
 *
 * ## Why this is not a `ThreadPoolExecutor`
 *
 * A general-purpose pool models a task as "some CPU work of unknown but short duration". Media work
 * breaks every part of that model: a transcode runs for minutes, holds a GPU device and a child
 * process, writes gigabytes to temporary disk and must be cancellable halfway; an upload blocks on a
 * socket for seconds and must not occupy a core; a thumbnail must jump ahead of a background remux.
 * Sizing one pool for all of it either starves the IO or oversubscribes the CPU, and a thread count
 * cannot limit a GPU at all.
 *
 * `MediaThreadPoolExecutor` is therefore an execution *framework*:
 *
 *  - **Four lanes**, each with its own bounded queue, thread count and rejection policy: `kCompute`
 *    (transcode, software codec, analysis), `kIo` (upload, callback, storage), `kGpu` (hardware codec)
 *    and `kProcess` (driving ffmpeg or a hardware helper). A long compute task cannot delay a
 *    callback, and an IO stall cannot consume the cores.
 *  - **One resource quota across the lanes**: GPU devices, child-process slots, memory and temp disk
 *    are reserved up front and released by RAII. A thread count limits concurrency; the quota limits
 *    the devices and bytes. Both are needed.
 *  - **Task metadata that survives the call**: priority, queue/execution/total deadlines, retry with
 *    exponential backoff, idempotency key, tenant, trace id, resource estimates.
 *  - **Fair, bounded scheduling**: a priority queue with per-tenant round-robin, a delay queue for
 *    scheduled work and retry backoff, and a bounded queue per lane whose rejection policy is
 *    explicit (`kAbort`, `kCallerRuns`, `kDiscardOldest`, `kPersist`, `kRetryLater`).
 *  - **Media-specific lifetime**: the task's context owns its temp directory and its child processes,
 *    and its destructor deletes the directory and kills the process tree on success, failure,
 *    cancellation, timeout and an escaping exception alike.
 *  - **Observability and control**: counters, latencies, per-lane gauges, structured events with
 *    `taskId`/`traceId`/`tenantId`, a dead letter queue, a recovery journal, and a configuration that
 *    can be changed and rolled back at run time.
 *
 * ## Cancellation and timeouts
 *
 * The executor cannot kill a worker thread inside a decoder. Cancellation is cooperative by design:
 * the token is flagged, the child processes are killed, the framework-owned waits wake, and the task
 * leaves `run()` at its next checkpoint. A task that ignores its token is a bug the executor reports,
 * and the shutdown path has a hard deadline after which it stops waiting rather than hanging the
 * application. This is the same contract `Future.cancel(true)` gives in the JDK: the interrupt is a
 * request, and the blocking operations that know how to honour it do.
 *
 * ## Threading model
 *
 * Each lane owns its workers, its mutex and its condition variable. One scheduler thread per executor
 * moves delayed and retried work into the lanes, enforces queue and execution deadlines, evaluates
 * alerts and compacts the journal. One dispatcher thread delivers observer callbacks, so an observer
 * never runs on a worker and never while a lock is held. The submitting thread participates only in
 * the `kCallerRuns` rejection policy.
 *
 * ## Construction and destruction
 *
 * The constructor validates the configuration, creates the temp root under `tempRoot`, sweeps
 * orphaned workspaces and starts the scheduler and the core workers of every lane. Construction
 * throws `std::invalid_argument` for a configuration that `validate()` rejects and `std::runtime_error`
 * when the temp root cannot be created; there is no half-constructed executor.
 *
 * The destructor is a graceful shutdown with a bound: it stops admission, cancels pending work, waits
 * `shutdown.gracePeriod` for the running tasks, then cancels them and waits
 * `shutdown.forceKillTimeout`; a worker that still has not returned is detached and its state leaked
 * (reported at critical level) when `leakUnresponsiveWorkers` is set, so a single buggy task cannot
 * hang the process's exit. Every workspace the executor created is swept before it returns.
 */
class MediaThreadPoolExecutor final {
  public:
  /**
   * Creates an executor.
   *
   * @param config the lanes, quotas, limits and thresholds.
   * @throws std::invalid_argument when `config.validate()` reports a problem.
   * @throws std::runtime_error when the temp root cannot be created.
   */
  explicit MediaThreadPoolExecutor(MediaExecutorConfig config = MediaExecutorConfig::defaults());

  /** Shuts the executor down with `kCancelPending` and the configured grace period. */
  ~MediaThreadPoolExecutor();

  MediaThreadPoolExecutor(const MediaThreadPoolExecutor&) = delete;
  MediaThreadPoolExecutor& operator=(const MediaThreadPoolExecutor&) = delete;
  MediaThreadPoolExecutor(MediaThreadPoolExecutor&&) = delete;
  MediaThreadPoolExecutor& operator=(MediaThreadPoolExecutor&&) = delete;

  // ================================================================================================
  // Submission
  // ================================================================================================

  /**
   * Submits @p task for execution.
   *
   * The returned handle is valid even when the task was refused: it then reports `kRejected` and its
   * result carries the reason. A refused task never runs.
   *
   * @param task the work to run. Null is reported as an invalid-argument rejection.
   * @param spec the task's metadata, deadlines, resources and retry policy.
   * @return the handle of the submitted (or merged) task.
   */
  MediaTaskHandle submit(MediaTaskRef task, MediaTaskSpec spec = {});

  /**
   * Submits @p task and reports the admission decision in detail.
   *
   * Use this when the caller can honour backpressure: `kMerged` avoids a duplicate encode, and
   * `retryAfter` tells a producer when to come back instead of hammering a full queue.
   */
  MediaSubmitResult trySubmit(MediaTaskRef task, MediaTaskSpec spec = {});

  /** Submits a callable task. The callable runs once per attempt. */
  MediaTaskHandle submit(MediaTaskSpec spec, MediaFunctionTask::Handler handler);

  /**
   * Submits @p task with @p spec, in the order that reads naturally for a fluent spec.
   *
   * The same operation as the `(task, spec)` overload, kept so a call site can build the spec inline
   * and put the work last.
   */
  MediaTaskHandle submit(MediaTaskSpec spec, MediaTaskRef task);

  /** @return the admission decision of `submit(spec, task)`. */
  MediaSubmitResult trySubmit(MediaTaskSpec spec, MediaTaskRef task);

  /** Submits a fire-and-forget action. Same as the handler form but reports no progress. */
  MediaTaskHandle submitAction(MediaTaskSpec spec, std::function<void(MediaTaskContext&)> action);

  // ================================================================================================
  // Lifecycle
  // ================================================================================================

  /**
   * Stops the executor.
   *
   * The first call wins; later calls wait for the shutdown that is already in progress and return its
   * result. After the call, submissions are refused with `kRejectedShutdown`. It must not be called
   * from a task's `run()`: that task's own lane is part of what the call waits for.
   *
   * @param mode  how queued and running work is treated.
   * @param grace the grace period; 0 uses `config.shutdown.gracePeriod`.
   * @return true when every task settled, false when a task did not return within the hard deadline
   *         (and was detached when the configuration allows it).
   */
  bool shutdown(MediaShutdownMode mode = MediaShutdownMode::kDrain,
          std::chrono::milliseconds grace = std::chrono::milliseconds::zero());

  /** @return true once `shutdown()` has been called. */
  [[nodiscard]] bool isShuttingDown() const noexcept;

  /**
   * Waits until no task is queued or running, without shutting the executor down.
   *
   * @return true when the executor became idle, false on timeout.
   */
  bool waitForIdle(std::chrono::milliseconds timeout);

  // ================================================================================================
  // Queries and cancellation
  // ================================================================================================

  /** @return the name from the configuration. */
  [[nodiscard]] const std::string& name() const noexcept;

  /** @return a copy of the live configuration. */
  [[nodiscard]] MediaExecutorConfig config() const;

  /** @return the current resource reservation and limits. */
  [[nodiscard]] MediaResourceUsage resourceUsage() const;

  /** @return a snapshot of every counter, gauge and latency. */
  [[nodiscard]] MediaExecutorMetricsSnapshot metrics() const;

  /** @return an in-flight task by id, if it is still tracked. */
  [[nodiscard]] std::optional<MediaTaskHandle> find(const std::string& taskId) const;

  /** Cancels one task. @return false when it was not found or had already finished. */
  bool cancel(const std::string& taskId, MediaCancelReason reason = MediaCancelReason::kUserRequested);

  /** Cancels every in-flight task of @p tenantId. @return how many were cancelled. */
  uint32_t cancelTenant(const std::string& tenantId, MediaCancelReason reason = MediaCancelReason::kUserRequested);

  /**
   * @param lane  restricts the result to one lane; empty means every lane.
   * @param limit the maximum number of snapshots to return.
   * @return a snapshot of the queued tasks, oldest first.
   */
  [[nodiscard]] std::vector<MediaTaskSnapshot> queuedTasks(std::optional<MediaTaskLane> lane = std::nullopt,
          std::size_t limit = 256) const;

  /** @return a snapshot of the running tasks. */
  [[nodiscard]] std::vector<MediaTaskSnapshot> runningTasks(std::size_t limit = 256) const;

  /** @return the most recent failures that exhausted their retries or were not retried. */
  [[nodiscard]] std::vector<MediaTaskSnapshot> deadLetterTasks() const;

  // ================================================================================================
  // Observability
  // ================================================================================================

  /**
   * Registers an observer.
   *
   * Idempotent for the same pointer. Observers are invoked on the dispatcher thread.
   */
  void addObserver(std::shared_ptr<MediaExecutorObserver> observer);

  /** Unregisters @p observer. A callback already queued may still arrive once. */
  void removeObserver(const std::shared_ptr<MediaExecutorObserver>& observer);

  // ================================================================================================
  // Configuration
  // ================================================================================================

  /**
   * Applies @p config to the live executor.
   *
   * Thread counts, queue capacities, quotas, resource limits, thresholds and the scheduler tick are
   * applied immediately. `name`, `tempRoot` and the lane set are immutable and make the call fail
   * with an explanatory error. Every attempt, applied or not, is recorded in the audit history so a
   * change can be traced and rolled back.
   */
  MediaConfigUpdateResult applyConfig(const MediaExecutorConfig& config);

  /**
   * Restores the configuration from @p steps revisions ago.
   *
   * @return false when the history does not go back that far or the old configuration no longer
   *         validates.
   */
  bool rollbackConfig(uint32_t steps = 1);

  /** @return the audit history, oldest first. */
  [[nodiscard]] std::vector<MediaConfigAuditEntry> configHistory() const;

  // ================================================================================================
  // Recovery and maintenance
  // ================================================================================================

  /**
   * Installs the journal used for tasks whose spec sets `surviveRestart`.
   *
   * Call it before submitting those tasks; installing it later affects only later submissions. The
   * executor keeps the shared pointer alive, and the caller may keep using the same journal to
   * inspect it.
   */
  void setJournal(std::shared_ptr<MediaTaskJournal> journal);

  /**
   * Re-enqueues the tasks found in the journal.
   *
   * For each record, @p handler rebuilds the task; the executor restores the record's specification
   * (id, tenant, priority, deadlines, retry policy, resources) around it. A record the handler
   * refuses is dropped from the journal and reported through the handler.
   *
   * @return the number of tasks that were re-enqueued.
   */
  std::size_t recoverTasks(MediaTaskRecoveryHandler& handler);

  /**
   * Removes workspace directories that were orphaned by a crashed or killed process.
   *
   * @return what the sweep removed. The current executor's instance root is never touched.
   */
  MediaTempWorkspaceSweepResult sweepOrphanWorkspaces();

  // ================================================================================================
  // Worker identity
  // ================================================================================================

  /**
   * @return true when the calling thread is a worker of any executor.
   *
   * A task that is about to block on another task uses this to decide whether it may: blocking a
   * worker of a saturated lane is how a pool deadlocks.
   */
  [[nodiscard]] static bool isExecutorWorkerThread() noexcept;

  private:
  class Impl;

  std::unique_ptr<Impl> mImpl;
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_THREAD_POOL_EXECUTOR_H
