# Coral media executor

The asynchronous task framework of CoralMedia. It runs media work that does not fit a plain thread
pool: transcodes that run for minutes, uploads that block on a socket, hardware encoders that need a
GPU, and child processes such as ffmpeg. It provides the task model, the bounded prioritised queues,
the four execution lanes, the resource quota, cancellation, timeouts, retries, temporary workspaces,
metrics and a configuration that can be changed while the executor is running.

The public entry point is one class:

```cpp
#include <coral/executor/MediaExecutor.h>

coral::MediaThreadPoolExecutor executor(coral::MediaExecutorConfig::defaults());
auto handle = executor.submit(coral::MediaTaskSpec::create(coral::MediaTaskType::kTranscode),
    [](coral::MediaTaskContext& context) {
      // ...
      return coral::MediaTaskResult::success();
    });
handle.wait();
```

## Why this is not a `ThreadPoolExecutor`

A general-purpose pool models a task as "some CPU work of unknown but short duration". Media work
breaks that model in every direction:

| Property | Plain thread pool | Media work |
| --- | --- | --- |
| Duration | milliseconds | minutes |
| Concurrency bound | thread count | devices, processes, bytes |
| Blocking | rare | sockets, pipes, decoders |
| Cancellation | optional | must kill a child process and delete partial output |
| Fairness | FIFO | priority per request, fairness per tenant |
| Lifecycle | queued/running/done | queued, delayed, retrying, timed out, dead-lettered |

A single pool sized for the CPU work starves the IO tasks; sized for the IO it oversubscribes the
cores; and no thread count can limit a GPU. `MediaThreadPoolExecutor` is therefore an execution
framework, not a pool with a queue:

- **Four lanes** with separate threads, queues and rejection policies: `kCompute`, `kIo`, `kGpu`,
  `kProcess`.
- **One resource quota** across the lanes: GPU units, process slots, memory bytes and temp disk are
  reserved before a task starts and released by RAII.
- **Task metadata that survives the call**: priority, deadlines, retry policy, idempotency key,
  tenant, trace id, resource estimate.
- **Media lifetime**: the task's context owns its temporary directory and child processes; its
  destructor releases them on success, failure, cancellation, timeout and an escaping exception.
- **Observability and control**: counters, latencies, observer events, a dead letter queue, a
  recovery journal, and a runtime-configurable policy with an audit trail and rollback.

## Relationship to CoralCore

The executor is built on the primitives in `coral/core/task/`:

| Primitive | Where it is used |
| --- | --- |
| `coral::Mutex`, `coral::Lock` | lane queues, scheduling maps, configuration, journal |
| `coral::ConditionVariable` | worker wake-ups, the scheduler tick, resource waits |
| `coral::EventCounter` / `AtomicWait` | `MediaTaskHandle::wait()` without a mutex |
| `coral::LockFreeMpscQueue` | worker-to-dispatcher event ring |
| `coral::ThreadUtils` | worker thread names and OS priorities |

## Architecture

```text
                      submit / trySubmit
                              |
                              v
                 +--------------------------+
                 |        admission         |
                 | quota, rate, breaker,    |
                 | dedupe, resource fitting |
                 +------------+-------------+
                              |
          +-------------------+-------------------+
          |                   |                   |
          v                   v                   v
   +-------------+     +-------------+     +-------------+
   | lane compute|     |  lane io    |     |  lane gpu   | ...
   | bounded PQ  |     | bounded PQ  |     | bounded PQ  |
   | tenant RR   |     | tenant RR   |     | tenant RR   |
   +------+------+     +------+------+     +------+------+
          |                   |                   |
          v                   v                   v
     worker threads      worker threads      worker threads
          \                   |                   /
           +---------+--------+---------+--------+
                     |                  |
                     v                  v
            +----------------+   +----------------+
            | resource lease |   | task context   |
            | gpu/mem/disk/  |   | temp workspace |
            | process slots  |   | child procs    |
            +----------------+   +----------------+
                     |                  |
                     +--------+---------+
                              v
                 +--------------------------+
                 | scheduler (one thread)   |
                 | delays, retries, timeouts|
                 | alerts, spill refill     |
                 +--------------------------+
                              |
                 +--------------------------+
                 | dispatcher (one thread)  |
                 | observers, no locks held |
                 +--------------------------+
```

- **Lanes** are the isolation unit. A long `kCompute` transcode cannot delay an `kIo` callback, and a
  stalled upload cannot consume the cores.
- **Scheduler** is a single watchdog thread: it moves delayed/retried work into the lanes, expires
  queue and execution deadlines, refills the persisted overflow, evaluates alert thresholds and
  compacts the journal.
- **Dispatcher** is a single thread that delivers observer callbacks. Workers never call application
  code and never hold a lane or executor lock while doing so.
- **Resource pool** owns the counters that a thread count cannot express.

## Task model

### Specification

`MediaTaskSpec` is a value copied into the task's control block. It is built fluently:

```cpp
auto spec = coral::MediaTaskSpec::create(coral::MediaTaskType::kTranscode)
    .withPriority(coral::MediaTaskPriority::kHigh)
    .withTenant("acme")
    .withTraceId(request.traceId())
    .withIdempotencyKey("asset-42/h264-720p")
    .withExecutionTimeout(std::chrono::minutes(10))
    .withTotalTimeout(std::chrono::minutes(15))
    .withRetry(coral::MediaRetryPolicy{
        .maxAttempts = 3,
        .initialBackoff = std::chrono::seconds(1),
        .maxBackoff = std::chrono::seconds(20)})
    .withResources(coral::MediaResourceRequest{
        .memoryBytes = 512ull << 20,
        .tempDiskBytes = 2ull << 30,
        .processSlots = 1,
        .inputBytes = sourceSize});
```

The business type selects the default lane: upload/download/callback go to `kIo`, a thumbnail to
`kGpu`, everything else to `kCompute`. `withLane()` overrides it, which is how a hardware transcode
is routed to `kGpu` and an ffmpeg-driven remux to `kProcess`.

### Per-type defaults

`MediaExecutorConfig::typePolicies` holds one `MediaTypePolicy` per business type: a default
priority, queue/execution timeout and retry policy. The executor fills only the fields a submission
left unset, so a call site can still override one operation. `defaultQueueTimeout`,
`defaultExecutionTimeout` and `defaultRetry` are the fallback when no type policy exists.

```cpp
coral::MediaTypePolicy thumbnail;
thumbnail.type = coral::MediaTaskType::kThumbnail;
thumbnail.priority = coral::MediaTaskPriority::kHigh;
thumbnail.executionTimeout = std::chrono::seconds(10);
thumbnail.retry.maxAttempts = 2;
config.typePolicies.push_back(thumbnail);
```

### States

```text
           +--> kDelayed ----------------------------------+
           |                                             |
kCreated --+--> kQueued --> kRunning --> kSucceeded       |
           |      |          |   +--> kFailed            |
           |      |          |   +--> kCancelled         |
           |      |          |   +--> kTimedOut          |
           |      |          +--> kRetrying --> (kDelayed)
           |      +--> kCancelled / kTimedOut (while queued)
           +--> kRejected
```

`isTerminal(state)` is the authoritative test. A retry keeps the same handle, id and cancel token;
only the attempt number and `kRetrying` state change.

### Task interface

```cpp
class MediaTask {
public:
  virtual MediaTaskResult run(MediaTaskContext& context) = 0;
  virtual void onCancel(MediaCancelReason reason) {}
  virtual std::string describe() const;
};
```

- `run()` is called once per attempt, on a lane worker. It must be **re-runnable** (a retry calls it
  again) and **cancellable** (call `context.throwIfCancelled()` between media units).
- Report by returning `MediaTaskResult::failure(error)` with `error.retryable`, or by throwing
  `MediaTaskException`. Any other exception becomes a non-retryable `kTaskException`.
- `onCancel()` runs on the thread that requested the cancellation. It is for waking a task-specific
  condition; the framework's own waits are already woken by the token.

`makeMediaTask(handler)` and `makeMediaTaskAction(action)` adapt lambdas. `executor.submit(spec,
lambda)` is the usual form.

### Context and RAII

`MediaTaskContext` is constructed on the worker stack for one attempt. It owns:

- the `MediaResourceLease` (GPU units, process slots, memory, temp disk),
- the `MediaTempWorkspace` (created lazily on first `workspace()`),
- every `MediaSubprocess` the task spawned,
- a cleanup stack (`addCleanup(name, fn)`).

Its destructor runs the cleanups in reverse order, kills and reaps the child processes, removes the
workspace and releases the lease. It runs on every exit path, which is what makes a cancelled
transcode free its GPU and delete its partial output without the task remembering to.

## Scheduling

### Priority and tenant fairness

Within a lane, tasks are ordered by `MediaTaskPriority` first, then round-robin across tenants. The
two levels are deliberate: a strict FIFO lets one tenant's background remuxes delay another tenant's
first-frame thumbnail, while a strict per-tenant share would let background work outrank a
`kCritical` seek. Priority is the operator's lever; tenant round-robin keeps one tenant's priority
from becoming everyone's latency.

`MediaTenantQuota::maxRunning` caps how many tasks of one tenant start at once. It is enforced when a
worker is about to start a task, not at submission: the task stays queued and the scheduler retries
it a few milliseconds later. Only `maxQueued` refuses a submission, so a tenant that is simply busy
does not turn its producer into an error path.

### Delay queue, retries and overflow

- `spec.delay` schedules the first attempt later.
- A retryable failure schedules the next attempt with exponential backoff and jitter.
- When a lane queue is full and the policy is `kPersist`, the task goes to a bounded in-memory
  overflow and, when `surviveRestart` is set, into the journal. The scheduler moves it back as soon as
  the lane has room.
- The delayed plus overflow population is bounded (`max(1024, 2 * sum(queueCapacity))`). An admitted
  task that cannot be parked is rescheduled with a short backoff rather than dropped.

### Rejection policies

Configured per lane (`MediaLaneConfig::rejectPolicy`). The policy applies only when the bounded lane
queue is full:

| Policy | Behaviour | Intended use |
| --- | --- | --- |
| `kAbort` | Refuse with `kRejectedQueueFull`. | Precious work whose producer can decide. |
| `kCallerRuns` | Run on the submitting thread (if `spec.allowCallerRuns`). | Degrade latency, never lose work. |
| `kDiscardOldest` | Evict the oldest queued task, then admit the new one. | Replaceable previews/thumbnails. |
| `kPersist` | Park in the bounded overflow/journal and admit later. | Batch transcodes. |
| `kRetryLater` | Refuse with a `retryAfter` hint. | HTTP-facing producers honouring 429. |

`trySubmit()` returns the full decision:

```cpp
auto result = executor.trySubmit(spec, work);
switch (result.outcome) {
  case coral::MediaSubmitOutcome::kAccepted:   break;
  case coral::MediaSubmitOutcome::kMerged:     /* same in-flight work */ break;
  case coral::MediaSubmitOutcome::kCallerRuns: /* already finished inline */ break;
  case coral::MediaSubmitOutcome::kPersisted:  break;
  case coral::MediaSubmitOutcome::kRejected:
    backOffFor(result.retryAfter);
    break;
}
```

### Backpressure

Before a submission reaches a lane it passes:

1. the executor accepting state (shutdown → `kRejectedShutdown`),
2. the request-vs-limits check (`kResourceExhausted` when it can never fit),
3. the tenant rate limiter (`kRejectedRateLimited` + `retryAfter`),
4. the dependency circuit breaker (`kRejectedCircuitOpen` + cooldown),
5. dedupe by idempotency key (`kMerged`),
6. the tenant queue quota (`kRejectedTenantQuota`; the running cap is enforced at start time),
7. the lane queue and its rejection policy.

The scheduler raises alerts for sustained queue backlog, worker starvation, rejection rate, timeout
rate, subprocess count and temp disk usage.

### Deduplication

Two submissions with the same non-empty `idempotencyKey` and `deduplicate == true` share one
in-flight task. The second call returns `kMerged` and the first handle. This is what keeps a retried
HTTP request from starting a second encode.

## Resources

`MediaResourcePool` reserves all requested units atomically under one lock:

| Resource | Limit | Enforcement |
| --- | --- | --- |
| GPU units | `resources.gpuDevices` | Hard: lease acquisition |
| Process slots | `resources.processSlots` | Hard: lease acquisition |
| Memory bytes | `resources.memoryBytes` | Estimated reservation |
| Temp disk | `resources.tempDiskBytes` | Estimated reservation + workspace budget |

A request that exceeds the limits is refused immediately instead of waiting forever. `setLimits()`
allows growing and shrinking; a shrink never revokes a running reservation, it only stops new ones
until usage falls below the new limit. This is the only safe answer, because taking a device away from
a running encoder corrupts its output.

Memory is an estimate, not a jail. Temp disk is enforced per task by `MediaTempWorkspace`: every
`createFile(path, expectedBytes)` and `reserveBytes()` counts against the task's budget, a workspace
also caps its entry count at 8192, and the context reports an overrun at completion. Admission refuses
a memory or temp-disk request that would push the reserved total across
`backpressure.resourceHighWatermark`, which is the early warning that keeps a burst of estimated-large
tasks from filling the disk before the hard quota does.

## Media-specific facilities

### Child processes (ffmpeg)

`MediaSubprocess` is a RAII child process with:

- **No shell.** `program` plus an argument vector go straight to `execve` / `CreateProcessW`, so a
  quote, `;`, `$` or `&` in a media path is data, not syntax.
- **A deadline.** `timeout` starts a watchdog; `terminate(grace)` sends SIGTERM on POSIX and kills on
  Windows, then escalates.
- **A process tree.** On Windows the child is assigned to a Job Object with
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`; on POSIX it calls `setpgid(0, 0)` and the kill targets the
  process group. An ffmpeg helper that spawned its own children is killed too.
- **No pipe deadlock.** Two pump threads read stdout/stderr continuously; `onStdout` receives chunks,
  which is how `-progress pipe:1` is parsed without buffering the whole output.
- **No zombies.** `waitFor()` and the destructor reap; the captured output is the tail, bounded by
  `maxCapturedBytes`.
- **Cancellation.** A callback on the task token kills the tree, so `MediaTaskContext`'s cancellation
  reaches ffmpeg without the task polling.

```cpp
auto* ffmpeg = context.spawnProcess({
    .program = ffmpegPath,
    .arguments = {"-nostdin", "-y", "-i", input, "-progress", "pipe:1", output},
    .maxCapturedBytes = 64 * 1024,
    .label = "ffmpeg transcode",
    .onStdout = [&](std::string_view chunk) { parseProgress(chunk, context); },
});
if (ffmpeg == nullptr) {
  return coral::MediaTaskResult::failure(spawnError, coral::MediaTaskState::kFailed);
}
// The context kills and reaps ffmpeg when run() returns, whatever the reason.
```

### Temporary workspaces and path safety

`MediaTempWorkspace` creates `<executor root>/<tenant>/<task>-<random>/`, so two tenants never share a
directory, a retry starts clean, and a task cannot address another task's files. Cleanup is
automatic; a file the platform still holds open is left to `MediaTempWorkspaceSweeper`, which removes
only directories older than `orphanSweepAge` (a day by default) and never the current executor's
instance root.

`MediaPathPolicy` is the input validation for every untrusted identifier:

- `sanitizeComponent()` reduces a tenant or file name to `[A-Za-z0-9._-]`, rejects `.`/`..`, and
  truncates to a byte budget;
- `isSafeRelativePath()` rejects absolute paths, drive letters, empty components and `..`;
- `resolveWithin()` normalizes the result and proves it is still inside the workspace.

### Streaming large media

The framework does not read a file into memory. A task streams with `std::ifstream`/`ofstream` or the
codec interfaces, writes into the workspace, and calls `context.throwIfCancelled()` between chunks.
The workspace budget and `resources.tempDiskBytes` are the guard rails; `inputBytes` feeds admission
and throughput accounting.

### Sharding and resumability

The executor schedules *operations*, not byte ranges: a sharded job submits one task per chunk with a
per-chunk idempotency key, and a resumable job writes its checkpoint to durable storage and reports it
as `payload`/progress. The framework gives that design the pieces it needs:

- a retry re-runs `run()` on the same task object with the same idempotency key, so a chunk that was
  already produced is deduplicated or skipped by the task;
- every attempt gets a fresh workspace, so a resumed attempt cannot inherit a partial file from the
  failed one;
- `surviveRestart` plus the journal preserves the scheduling metadata across a process restart, and
  `recoverTasks()` asks the application to rebuild the task from `resumeKey` and `payload`;
- progress is visible on the handle, in metrics and through observers while the chunk runs.

### Progress and cancellation

```cpp
context.reportProgress(0.42, "muxing");
context.throwIfCancelled();        // atomic load on the fast path
if (!context.sleepFor(50ms)) {     // wakes early on cancellation
  return coral::MediaTaskResult::failure(
      coral::MediaTaskError::cancelled(context.cancelReason()), coral::MediaTaskState::kCancelled);
}
```

Progress is monotonic and reaches the handle, metrics and observers. `MediaCancelledException` from a
checkpoint is what the executor expects; it maps to `kCancelled`.

### Completion callbacks

A handle is a future, but a producer may prefer a callback. `onComplete()` registers one that runs
once on the thread that completes the task (a worker, the scheduler, or the cancelling thread):

```cpp
handle.onComplete([](const coral::MediaTaskResult& result) {
  if (!result.ok()) {
    report(result.error);
  }
});
```

`MediaExecutorObserver` is the global form and the one a metrics backend uses; `onComplete()` is the
per-task form.

## Timeouts, retries, dead letters and circuit breaking

- **Queue timeout** (`spec.queueTimeout`) and **total timeout** (`spec.totalTimeout`) start at
  submission. An expired queued or delayed task is removed and finished as `kTimedOut`.
- **Execution timeout** (`spec.executionTimeout`) starts at the attempt. The scheduler requests
  cancellation; the task reports `kTimedOut` when it returns. The timeout is cooperative by design:
  C++ cannot safely kill a thread that is inside a decoder. Framework-owned blocking operations (child
  process wait, resource acquisition, `sleepFor`) abort promptly.
- **Retry policy**: `maxAttempts`, exponential backoff, jitter, cap, and `retryOnTimeout`. Only
  failures whose error sets `retryable` are retried. The task is re-run, so idempotency is the task's
  responsibility.
- **Dead letter queue**: the most recent failures that exhausted their retries (bounded by
  `deadLetterCapacity`), readable with `deadLetterTasks()`.
- **Circuit breaker**: keyed by `spec.metadata.dependencyKey`. After `failureThreshold` consecutive
  failures, submissions for that dependency are refused with `kRejectedCircuitOpen` and a cooldown.
  One half-open trial closes or reopens the breaker.

## Observability

`metrics()` returns a snapshot with:

- admission: submitted, accepted, merged, caller-runs, persisted, rejected;
- execution: started, completed, failed, cancelled, timed out, retried, dead-lettered, recovered,
  spilled;
- gauges: queue depth/capacity, running, subprocesses, oldest wait;
- latencies: average and p95 queue wait and execution time;
- rates: rolling rejection and timeout rates over `alertWindow`;
- resources: reserved vs limit for GPU, processes, memory and temp disk;
- per lane: threads (configured/current/active/idle), queue, counters, latencies.

`toJson()` is the stable form for a metrics backend. `MediaExecutorObserver` receives detached
snapshots for submissions, state changes, progress, rejections and alerts. Observers run on the
dispatcher thread, never on a worker and never under an executor lock; an observer that blocks delays
only other observers, and an event ring overflow drops events rather than blocking media work.

Logs carry the task id, tenant, trace id, lane and state. Every state change is logged at debug,
failures/rejections/timeouts at warn, and configuration changes, shutdown and alerts at info/warn.

## Configuration, audit and rollback

```cpp
coral::MediaExecutorConfig config = coral::MediaExecutorConfig::defaults();
config.lane(coral::MediaTaskLane::kCompute).maxThreads = 12;
config.resources.tempDiskBytes = 50ull << 30;

coral::MediaConfigUpdateResult result = executor.applyConfig(config);
if (!result.applied) {
  log(result.error);            // invalid or immutable field
}
executor.rollbackConfig(1);     // previous revision
auto history = executor.configHistory();
```

Mutable at run time: thread counts (spawn/retire), queue capacities (grow; a shrink keeps existing
tasks and refuses new ones until drained), tenant quotas, resource limits, backpressure and alert
thresholds, circuit breaker settings, scheduler tick, dead letter capacity, journal path, and the
default/type policies applied to new submissions.

Immutable: `name`, `tempRoot`, the lane set. Every attempt, applied or refused, is written to the
bounded audit history with its revision and difference; `rollbackConfig(steps)` re-applies a previous
revision.

## Persistence and recovery

`MediaTaskJournal` is the durable form of a task. `FileMediaTaskJournal` is an append-only JSON-lines
file; a later line supersedes an earlier one and a tombstone removes it, so `load()` is a replay.
`InMemoryMediaTaskJournal` is for tests.

Only specs with `surviveRestart` and a `resumeKey` are journaled. Recovery is explicit because a task
object cannot be serialized:

```cpp
struct MyRecovery final : coral::MediaTaskRecoveryHandler {
  coral::MediaTaskRef restoreTask(const coral::MediaTaskJournalRecord& record) override {
    return rebuildTask(record.resumeKey, record.payload);
  }
};

executor.setJournal(coral::FileMediaTaskJournal::open("/var/lib/app/media.journal"));
executor.recoverTasks(recovery);
```

The executor restores the scheduling metadata (id, tenant, priority, deadlines, retry policy,
resources) around the task the handler returns and re-enqueues it.

## Lifecycle and shutdown

```cpp
executor.shutdown(coral::MediaShutdownMode::kDrain, std::chrono::seconds(30));
```

| Mode | Queued work | Running work |
| --- | --- | --- |
| `kDrain` | Runs to completion | Waits for it |
| `kCancelPending` | Cancelled | Waits for it |
| `kAbort` | Cancelled | Cancelled |

Admission stops immediately. The call waits for the grace period, then cancels everything and waits
the forced timeout. A worker that still has not returned is detached and the implementation is
leaked (reported at critical level) when `shutdown.leakUnresponsiveWorkers` is set, so one buggy task
cannot hang the application's exit. The destructor performs the same sequence with `kCancelPending`.
Workspaces are removed; an orphaned tree is left to the sweeper.

## Threading contract and limitations

- **Cooperative cancellation.** The framework cannot preempt arbitrary code. It flags the token, kills
  child processes, wakes framework waits, and the task leaves at its next checkpoint. A task that
  ignores its token is a bug; the shutdown bound and the leak policy keep it from hanging the process.
- **Estimates are estimates.** Memory and temp disk are reserved from the task's declaration. A task
  that underestimates is detected at completion (workspace overrun) or by the OS, not prevented.
- **Waiting from a worker.** `handle.wait()` from the task's own thread returns false immediately. A
  worker that waits for a task queued behind it can deadlock a saturated lane; use
  `MediaThreadPoolExecutor::isExecutorWorkerThread()` and prefer chaining submissions.
- **No virtual threads.** C++20 has no virtual-thread runtime. The `kIo` lane is the elastic
  substitute: a wide `maxThreads`, a below-normal OS priority, and a bounded queue, so blocking IO
  scales without touching the compute lane. CPU-bound and external-process work remain capped by
  threads and by the resource quota.
- **Observers must not block.** They run on one dispatcher thread; a slow observer delays only other
  observers, and a full event ring drops events (counted) rather than blocking a worker.

## Files

| File | Responsibility |
| --- | --- |
| `MediaTaskTypes.h` | priorities, lanes, types, states, errors, spec, result, snapshot |
| `MediaCancellation.h` | shared cancellation token and exception |
| `MediaTask.h` | task interface, context, lambda adapters |
| `MediaTaskHandle.h` | shared handle: state, progress, wait, cancel |
| `MediaThreadPoolExecutor.h` | the executor facade |
| `MediaExecutorConfig.h` | lanes, quotas, limits, backpressure, audit |
| `MediaExecutorMetrics.h` | snapshots and observer interface |
| `MediaResourcePool.h` | atomic multi-resource reservation |
| `MediaSubprocess.h` | RAII child process with tree kill |
| `MediaTempWorkspace.h` | task workspace, path policy, orphan sweeper |
| `MediaTaskJournal.h` | durable journal and recovery handler |
| `private/executor/MediaTaskQueue.h` | bounded priority/tenant queue |
| `private/executor/MediaTaskControl.h` | shared task state behind the handle |
| `private/executor/MediaRateLimiter.h` | per-tenant token bucket |
| `private/executor/MediaCircuitBreaker.h` | per-dependency breaker |
| `private/executor/MediaEventDispatcher.h` | observer event ring and thread |

## Building and testing

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCORAL_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The suite is `tests/executor` (72 tests): queue ordering and fairness, cancellation, resource
allocation, path policy and workspaces, subprocess capture/timeout/cancellation/environment, executor
admission and rejection policies, retries, timeouts, deduplication, GPU concurrency and an unavailable
GPU quota, per-type defaults, completion callbacks, observers, metrics, configuration and rollback,
journal recovery, lifecycle modes and stress (hundreds of concurrent tasks, concurrent submitters, a
cancellation storm, lane isolation).

> **Build clean when headers change.** On a localized MSVC toolchain the compiler's include-tracking
> line is translated, which breaks Ninja's dependency scan; an incremental build can then mix object
> files compiled against different header revisions and crash at run time. Delete the build directory
> (or use `cmake --build <dir> --clean-first`) after changing a public or private header.

## Integration example

A transcode task that uses the linked FFmpeg codec path for the decode/encode stages and the
subprocess path for a filter the linked build does not have:

```cpp
coral::MediaThreadPoolExecutor executor(coral::MediaExecutorConfig::defaults());

auto spec = coral::MediaTaskSpec::create(coral::MediaTaskType::kTranscode)
    .withTenant(job.tenant)
    .withIdempotencyKey(job.id + "/720p")
    .withPriority(coral::MediaTaskPriority::kHigh)
    .withLane(coral::MediaTaskLane::kProcess)
    .withExecutionTimeout(std::chrono::minutes(20))
    .withRetry({.maxAttempts = 2})
    .withResources({.memoryBytes = 1ull << 30, .tempDiskBytes = 4ull << 30, .processSlots = 1});

auto handle = executor.submit(spec, [job](coral::MediaTaskContext& context) {
  auto& workspace = context.workspace();
  const auto staged = workspace.createFile("source.mp4", job.sourceBytes);

  // 1. Download into the workspace (kIo work would be chained as its own task in production).
  if (!downloadTo(job.sourceUrl, staged, context)) {
    return coral::MediaTaskResult::failure(
        coral::MediaTaskError::ioFailure("download failed"), coral::MediaTaskState::kFailed);
  }

  // 2. Filter with ffmpeg; progress comes from -progress pipe:1.
  const auto output = workspace.createFile("out.mp4", job.outputBytes);
  auto* ffmpeg = context.spawnProcess({
      .program = job.ffmpegPath,
      .arguments = {"-nostdin", "-y", "-i", staged.string(), "-vf", job.filter,
                    "-progress", "pipe:1", output.string()},
      .maxCapturedBytes = 64 * 1024,
      .label = "ffmpeg filter",
      .onStdout = [&](std::string_view) { context.reportProgress(0.5, "filtering"); }});
  if (ffmpeg == nullptr || !ffmpeg->waitFor(std::chrono::minutes(19)) || !ffmpeg->result().ok()) {
    return coral::MediaTaskResult::failure(
        coral::MediaTaskError::subprocessFailed("ffmpeg failed"), coral::MediaTaskState::kFailed);
  }

  // 3. Upload the artifact (another chained kIo task in production).
  context.reportProgress(0.95, "uploading");
  return upload(job.destination, output, context)
      ? coral::MediaTaskResult::success()
      : coral::MediaTaskResult::failure(coral::MediaTaskError::ioFailure("upload failed"));
});
```

## License

Apache License 2.0, like the rest of CoralMedia.
