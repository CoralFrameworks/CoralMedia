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

#ifndef CORAL_EXECUTOR_MEDIA_EXECUTOR_METRICS_H
#define CORAL_EXECUTOR_MEDIA_EXECUTOR_METRICS_H

#include <coral/executor/MediaTaskTypes.h>

#include <cstdint>
#include <string>
#include <vector>

namespace coral {

/**
 * The counters and gauges of one lane.
 *
 * The counters are monotonic for the life of the executor; a metrics backend turns them into rates.
 * The gauges are read at snapshot time and are therefore approximate under load, which is the right
 * trade for a report: a perfectly consistent gauge would need a global lock on the submit path.
 */
struct MediaLaneMetrics {
  //!< The number of worker threads that currently exist.
  uint32_t threadCount = 0;
  //!< The configuration's core and maximum thread counts.
  uint32_t coreThreads = 0;
  uint32_t maxThreads = 0;
  //!< Workers that are inside a task.
  uint32_t activeThreads = 0;
  //!< Workers that are parked waiting for work.
  uint32_t idleThreads = 0;
  //!< Queued tasks and the queue's capacity.
  uint64_t queueDepth = 0;
  uint64_t queueCapacity = 0;
  //!< The age of the oldest queued task in milliseconds, 0 when the queue is empty.
  int64_t oldestWaitMs = 0;
  //!< Lane-scoped counters.
  uint64_t submitted = 0;
  uint64_t started = 0;
  uint64_t completed = 0;
  uint64_t failed = 0;
  uint64_t cancelled = 0;
  uint64_t timedOut = 0;
  uint64_t retried = 0;
  uint64_t rejected = 0;
  uint64_t deduplicated = 0;
  //!< Lane-scoped latencies.
  double averageQueueWaitMs = 0.0;
  double p95QueueWaitMs = 0.0;
  double averageExecutionMs = 0.0;
  double p95ExecutionMs = 0.0;
};

/**
 * A consistent-enough snapshot of an executor's state.
 *
 * `toJson()` is the form an operator ships to a metrics backend or writes to a log line; the field
 * names are stable. The rates are computed over the executor's alert window, not over the lifetime,
 * so a spike is visible even if the totals are large.
 */
struct MediaExecutorMetricsSnapshot {
  std::string executorName;
  int64_t capturedEpochMs = 0;

  // Admission.
  uint64_t submitted = 0;
  uint64_t accepted = 0;
  uint64_t merged = 0;
  uint64_t callerRuns = 0;
  uint64_t persisted = 0;
  uint64_t rejected = 0;

  // Execution.
  uint64_t started = 0;
  uint64_t completed = 0;
  uint64_t failed = 0;
  uint64_t cancelled = 0;
  uint64_t timedOut = 0;
  uint64_t retried = 0;
  uint64_t deadLettered = 0;
  uint64_t recovered = 0;
  uint64_t spilled = 0;

  // Gauges.
  uint64_t queueDepth = 0;
  uint64_t queueCapacity = 0;
  uint64_t running = 0;
  uint64_t subprocesses = 0;
  int64_t oldestWaitMs = 0;

  // Latencies and rates.
  double averageQueueWaitMs = 0.0;
  double p95QueueWaitMs = 0.0;
  double averageExecutionMs = 0.0;
  double p95ExecutionMs = 0.0;
  double rejectionRate = 0.0;
  double timeoutRate = 0.0;

  // The resource quota and the per-lane detail.
  MediaResourceUsage resources;
  std::vector<MediaLaneMetrics> lanes;

  /** @return the snapshot as one JSON object. */
  [[nodiscard]] std::string toJson() const;

  /** @return a compact one-line summary, for a log message. */
  [[nodiscard]] std::string toString() const;
};

/**
 * The hook the application uses to observe an executor.
 *
 * Observers are called by the executor's dispatcher thread, never on a worker and never while an
 * executor lock is held, so an observer may call the executor's query methods and may log freely. The
 * opposite rule also holds: an observer must not block, because it delays every other observer and
 * the event queue behind it. A callback that needs to do real work posts it somewhere else.
 *
 * The snapshot passed to a callback is detached; the observer may keep it. Exceptions thrown by an
 * observer are caught and logged, so one broken observer does not break the executor.
 */
class MediaExecutorObserver {
  public:
  virtual ~MediaExecutorObserver() = default;

  /** Called after a task has been admitted to a lane. */
  virtual void onTaskSubmitted(const MediaTaskSnapshot& snapshot) { (void) snapshot; }

  /** Called on every state transition, with the state the task left. */
  virtual void onTaskStateChanged(const MediaTaskSnapshot& snapshot, MediaTaskState previous) {
    (void) snapshot;
    (void) previous;
  }

  /** Called when a task reports progress. */
  virtual void onTaskProgress(const MediaTaskSnapshot& snapshot) { (void) snapshot; }

  /** Called when a task is refused before it is queued. */
  virtual void onTaskRejected(const MediaTaskSpec& spec, const MediaTaskError& error) {
    (void) spec;
    (void) error;
  }

  /** Called when the executor proves a condition worth an operator's attention. */
  virtual void onAlert(MediaAlert alert, const std::string& message) {
    (void) alert;
    (void) message;
  }
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_EXECUTOR_METRICS_H
