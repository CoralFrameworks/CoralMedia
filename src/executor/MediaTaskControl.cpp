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

#include "private/executor/MediaTaskControl.h"

#include <coral/core/task/Mutex.h>

#include <minilog/log.h>

#include <algorithm>
#include <utility>

namespace coral {
namespace {

constexpr const char* kDefaultTenant = "_default";

[[nodiscard]] int64_t epochMillis(const std::chrono::system_clock::time_point point) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(point.time_since_epoch()).count();
}

[[nodiscard]] double clampProgress(const double fraction) {
  if (!(fraction > 0.0)) {
    return 0.0;
  }
  return fraction > 1.0 ? 1.0 : fraction;
}

} // namespace anonymous

MediaTaskControl::MediaTaskControl(MediaTaskSpec spec, MediaTaskRef task, std::string id, MediaCancelToken token)
        : mSpec(std::move(spec)),
          mTask(std::move(task)),
          mId(std::move(id)),
          mToken(std::move(token)) {
  mTimeline.submittedWall = std::chrono::system_clock::now();
  mTimeline.submitted = std::chrono::steady_clock::now();
  mQueueEntered = mTimeline.submitted;
  mCreatedEpochMs.store(epochMillis(mTimeline.submittedWall), std::memory_order_relaxed);
}

std::string MediaTaskControl::tenantKey() const {
  return mSpec.metadata.tenantId.empty() ? std::string(kDefaultTenant) : mSpec.metadata.tenantId;
}

bool MediaTaskControl::cancel(const MediaCancelReason reason) {
  if (isTerminal()) {
    return false;
  }

  CancelHook hook;
  {
    coral::Lock lock(mMutex);
    hook = mCancelHook;
  }
  if (!mToken.cancel(reason)) {
    return false;
  }
  if (hook) {
    try {
      hook(reason);
    } catch (const std::exception& exception) {
      MINILOG_ERROR("media task cancel hook threw: {}", exception.what());
    } catch (...) {
      MINILOG_ERROR("media task cancel hook threw an unknown exception");
    }
  }
  return true;
}

void MediaTaskControl::setCancelHook(CancelHook hook) {
  coral::Lock lock(mMutex);
  mCancelHook = std::move(hook);
}

void MediaTaskControl::markQueued(const std::chrono::steady_clock::time_point now) {
  coral::Lock lock(mMutex);
  mQueueEntered = now;
}

void MediaTaskControl::markAttemptStarted(const uint32_t attempt, const std::chrono::steady_clock::time_point now) {
  coral::Lock lock(mMutex);
  if (!mTimeline.hasStarted) {
    mTimeline.hasStarted = true;
    mTimeline.started = now;
  }
  mTimeline.attempt = attempt;
  if (mQueueEntered <= now) {
    mTimeline.queueWait += std::chrono::duration_cast<std::chrono::milliseconds>(now - mQueueEntered);
  }
  mQueueEntered = now;
  mAttemptStart = now;
}

void MediaTaskControl::markAttemptFinished(const std::chrono::steady_clock::time_point now) {
  coral::Lock lock(mMutex);
  if (mAttemptStart.has_value() && now >= *mAttemptStart) {
    mTimeline.execution += std::chrono::duration_cast<std::chrono::milliseconds>(now - *mAttemptStart);
  }
  mAttemptStart.reset();
}

void MediaTaskControl::setDeadline(const std::optional<std::chrono::steady_clock::time_point> deadline) {
  coral::Lock lock(mMutex);
  mDeadline = deadline;
}

std::optional<std::chrono::steady_clock::time_point> MediaTaskControl::deadline() const {
  coral::Lock lock(mMutex);
  return mDeadline;
}

void MediaTaskControl::setRunningThread(const std::thread::id id) {
  coral::Lock lock(mMutex);
  mRunningThread = id;
}

void MediaTaskControl::clearRunningThread() {
  coral::Lock lock(mMutex);
  mRunningThread = std::thread::id{};
}

bool MediaTaskControl::isRunningOnCurrentThread() const {
  coral::Lock lock(mMutex);
  return mRunningThread != std::thread::id{} && mRunningThread == std::this_thread::get_id();
}

void MediaTaskControl::setProgress(const double fraction, std::string message) {
  const double next = clampProgress(fraction);
  double current = mProgress.load(std::memory_order_relaxed);
  while (next > current) {
    if (mProgress.compare_exchange_weak(current, next, std::memory_order_relaxed)) {
      coral::Lock lock(mMutex);
      mTimeline.progress = next;
      mTimeline.lastProgress = std::chrono::steady_clock::now();
      mTimeline.progressMessage = std::move(message);
      return;
    }
  }
}

void MediaTaskControl::complete(MediaTaskResult result) {
  MediaTaskResult completed;
  std::vector<CompletionCallback> callbacks;
  {
    coral::Lock lock(mMutex);
    const auto now = std::chrono::steady_clock::now();
    if (mAttemptStart.has_value() && now >= *mAttemptStart) {
      mTimeline.execution += std::chrono::duration_cast<std::chrono::milliseconds>(now - *mAttemptStart);
    }
    mAttemptStart.reset();
    if (!mTimeline.hasStarted && mQueueEntered <= now) {
      mTimeline.queueWait += std::chrono::duration_cast<std::chrono::milliseconds>(now - mQueueEntered);
    }
    mTimeline.hasFinished = true;
    mTimeline.finished = now;
    mTimeline.progress = result.progress;
    mResult = std::move(result);
    mResultReady = true;
    mState.store(mResult.state, std::memory_order_release);
    completed = mResult;
    callbacks.swap(mCompletionCallbacks);
  }
  mCompleted.signalAll();

  for (const CompletionCallback& callback: callbacks) {
    try {
      callback(completed);
    } catch (const std::exception& exception) {
      MINILOG_ERROR("media completion callback threw: {}", exception.what());
    } catch (...) {
      MINILOG_ERROR("media completion callback threw an unknown exception");
    }
  }
}

void MediaTaskControl::addCompletionCallback(CompletionCallback callback) {
  if (!callback) {
    return;
  }
  MediaTaskResult completed;
  bool invokeNow = false;
  {
    coral::Lock lock(mMutex);
    if (mResultReady) {
      completed = mResult;
      invokeNow = true;
    } else {
      mCompletionCallbacks.push_back(std::move(callback));
    }
  }
  if (invokeNow) {
    try {
      callback(completed);
    } catch (const std::exception& exception) {
      MINILOG_ERROR("media completion callback threw: {}", exception.what());
    } catch (...) {
      MINILOG_ERROR("media completion callback threw an unknown exception");
    }
  }
}

MediaTaskResult MediaTaskControl::result() const {
  coral::Lock lock(mMutex);
  if (mResultReady) {
    return mResult;
  }
  MediaTaskResult partial;
  partial.state = state();
  partial.attempts = attempts();
  partial.progress = progressLocked();
  partial.queueWait = mTimeline.queueWait;
  partial.executionTime = mTimeline.execution;
  return partial;
}

MediaTaskTimeline MediaTaskControl::timeline() const {
  coral::Lock lock(mMutex);
  return timelineLocked(std::chrono::steady_clock::now());
}

MediaTaskTimeline MediaTaskControl::timelineLocked(const std::chrono::steady_clock::time_point now) const {
  MediaTaskTimeline timeline = mTimeline;
  if (mAttemptStart.has_value() && now >= *mAttemptStart) {
    timeline.execution += std::chrono::duration_cast<std::chrono::milliseconds>(now - *mAttemptStart);
  }
  const MediaTaskState current = mState.load(std::memory_order_acquire);
  if (!timeline.hasFinished && mQueueEntered <= now &&
          (current == MediaTaskState::kQueued || current == MediaTaskState::kDelayed ||
                  current == MediaTaskState::kRetrying || current == MediaTaskState::kCreated)) {
    timeline.queueWait += std::chrono::duration_cast<std::chrono::milliseconds>(now - mQueueEntered);
  }
  return timeline;
}

double MediaTaskControl::progressLocked() const { return mProgress.load(std::memory_order_relaxed); }

MediaTaskSnapshot MediaTaskControl::snapshot() const {
  MediaTaskSnapshot snapshot;
  const MediaTaskSpec& spec = mSpec;
  snapshot.taskId = mId;
  snapshot.tenantId = spec.metadata.tenantId;
  snapshot.userId = spec.metadata.userId;
  snapshot.traceId = spec.metadata.traceId;
  snapshot.idempotencyKey = spec.metadata.idempotencyKey;
  snapshot.dependencyKey = spec.metadata.dependencyKey;
  snapshot.businessTag = spec.metadata.businessTag;
  snapshot.type = spec.type;
  snapshot.lane = spec.resolveLane();
  snapshot.priority = spec.priority;
  snapshot.createdEpochMs = createdEpochMs();
  snapshot.attempts = attempts();
  snapshot.progress = progressLocked();

  coral::Lock lock(mMutex);
  const MediaTaskTimeline timeline = timelineLocked(std::chrono::steady_clock::now());
  snapshot.state = mState.load(std::memory_order_acquire);
  snapshot.progress = timeline.progress;
  snapshot.progressMessage = timeline.progressMessage;
  snapshot.queueWaitMs = timeline.queueWait.count();
  snapshot.executionMs = timeline.execution.count();
  if (mResultReady) {
    snapshot.errorCode = mResult.error.code;
    snapshot.errorMessage = mResult.error.message;
  }
  return snapshot;
}

bool MediaTaskControl::waitFor(const std::chrono::milliseconds timeout) const {
  if (timeout.count() < 0) {
    return wait();
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    if (isTerminal()) {
      return true;
    }
    if (isRunningOnCurrentThread()) {
      return false;
    }
    const uint32_t observed = mCompleted.sequence();
    if (isTerminal()) {
      return true;
    }

    int64_t nanos = 0;
    const auto now = std::chrono::steady_clock::now();
    if (deadline > now) {
      nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
    }
    if (nanos <= 0) {
      return isTerminal();
    }
    mCompleted.waitForChange(observed, nanos);
  }
}

bool MediaTaskControl::wait() const {
  for (;;) {
    if (isTerminal()) {
      return true;
    }
    if (isRunningOnCurrentThread()) {
      return false;
    }
    const uint32_t observed = mCompleted.sequence();
    if (isTerminal()) {
      return true;
    }
    mCompleted.waitForChange(observed, coral::AtomicWait::kWaitForever);
  }
}

} // namespace coral
