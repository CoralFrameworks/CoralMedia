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

#include <coral/executor/MediaTask.h>

#include "private/executor/MediaTaskContextInternal.h"

#include <minilog/log.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <utility>
#include <vector>

namespace coral {

class MediaTaskContext::Impl final {
  public:
  explicit Impl(MediaTaskContextInit contextInit)
          : init(std::move(contextInit)) {}

  ~Impl() {
    tearingDown = true;
    // Cleanups run first: a task's files may still be open by a writer that must be flushed before
    // a child process is killed or a directory is removed.
    for (auto it = cleanups.rbegin(); it != cleanups.rend(); ++it) {
      try {
        if (it->cleanup) {
          it->cleanup();
        }
      } catch (const std::exception& exception) {
        MINILOG_WARN("media task cleanup '{}' threw: {}", it->name, exception.what());
      } catch (...) {
        MINILOG_WARN("media task cleanup '{}' threw an unknown exception", it->name);
      }
    }
    cleanups.clear();

    const auto processCount = static_cast<int32_t>(processes.size());
    processes.clear();
    if (processCount > 0 && init.onProcessCountChanged) {
      init.onProcessCountChanged(-processCount);
    }

    if (workspace) {
      const MediaTempWorkspaceUsage usage = workspace->usage();
      if (usage.budgetBytes > 0 && usage.actualBytes > usage.budgetBytes) {
        MINILOG_WARN("media task {} exceeded its temp disk budget: {} of {} bytes", init.control->id(),
                usage.actualBytes, usage.budgetBytes);
      }
      workspace->cleanup();
      workspace.reset();
    }
  }

  struct Cleanup {
    std::string name;
    std::function<void()> cleanup;
  };

  MediaTaskContextInit init;
  std::unique_ptr<MediaTempWorkspace> workspace;
  std::vector<std::unique_ptr<MediaSubprocess>> processes;
  std::vector<Cleanup> cleanups;
  bool tearingDown = false;
  std::atomic<std::size_t> processCount{ 0 };
};

MediaTaskContext::MediaTaskContext(std::unique_ptr<Impl> impl)
        : mImpl(std::move(impl)) {}

MediaTaskContext::~MediaTaskContext() = default;

const MediaTaskMetadata& MediaTaskContext::metadata() const noexcept { return mImpl->init.spec.metadata; }

const MediaTaskSpec& MediaTaskContext::spec() const noexcept { return mImpl->init.spec; }

MediaTaskLane MediaTaskContext::lane() const noexcept { return mImpl->init.spec.resolveLane(); }

uint32_t MediaTaskContext::attempt() const noexcept { return mImpl->init.attempt; }

bool MediaTaskContext::isCancelled() const noexcept { return mImpl->init.control->token().isCancelled(); }

MediaCancelReason MediaTaskContext::cancelReason() const noexcept { return mImpl->init.control->token().reason(); }

const MediaCancelToken& MediaTaskContext::cancelToken() const noexcept { return mImpl->init.control->token(); }

void MediaTaskContext::throwIfCancelled() const { mImpl->init.control->token().throwIfCancelled(); }

std::optional<std::chrono::steady_clock::time_point> MediaTaskContext::deadline() const noexcept {
  return mImpl->init.deadline;
}

std::chrono::milliseconds MediaTaskContext::remainingTime() const noexcept {
  if (!mImpl->init.deadline.has_value()) {
    return std::chrono::milliseconds::max();
  }
  const auto now = std::chrono::steady_clock::now();
  if (now >= *mImpl->init.deadline) {
    return std::chrono::milliseconds(0);
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(*mImpl->init.deadline - now);
}

bool MediaTaskContext::sleepFor(const std::chrono::milliseconds duration) {
  if (duration.count() <= 0) {
    return !isCancelled();
  }
  const auto deadlineTime = std::chrono::steady_clock::now() + duration;
  for (;;) {
    if (isCancelled()) {
      return false;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadlineTime) {
      return true;
    }
    // Small slices keep cancellation latency low without registering a callback whose lifetime would
    // have to outlive this stack frame.
    const auto slice = std::min<std::chrono::steady_clock::duration>(deadlineTime - now, std::chrono::milliseconds(10));
    std::this_thread::sleep_for(slice);
  }
}

bool MediaTaskContext::reportProgress(const double fraction, std::string message) {
  if (isCancelled()) {
    return false;
  }
  mImpl->init.control->setProgress(fraction, std::move(message));
  if (mImpl->init.onProgress) {
    mImpl->init.onProgress();
  }
  return !isCancelled();
}

MediaTempWorkspace& MediaTaskContext::workspace() {
  if (mImpl->workspace) {
    return *mImpl->workspace;
  }

  MediaTempWorkspaceOptions options;
  options.root = mImpl->init.workspaceRoot;
  options.tenantId = mImpl->init.spec.metadata.tenantId;
  options.taskId = mImpl->init.control->id();
  options.budgetBytes = mImpl->init.workspaceBudgetBytes;

  MediaTaskError error;
  auto workspace = MediaTempWorkspace::create(options, &error);
  if (!workspace) {
    throw MediaTaskException(error);
  }
  mImpl->workspace = std::move(workspace);
  return *mImpl->workspace;
}

MediaSubprocess* MediaTaskContext::spawnProcess(const MediaProcessOptions& options, MediaTaskError* error) {
  if (isCancelled()) {
    if (error != nullptr) {
      *error = MediaTaskError::cancelled(cancelReason());
    }
    return nullptr;
  }

  MediaProcessOptions effective = options;
  if (effective.timeout.count() == 0 && mImpl->init.deadline.has_value()) {
    // A process that outlives its task's deadline is a leak even when the caller forgot to set a
    // timeout: give it the time the task has left.
    effective.timeout = std::max(std::chrono::milliseconds(1), remainingTime());
  }
  // The subprocess log line is the only place a child process is reported, so it carries the task id
  // the rest of the logs and metrics use.
  effective.label =
          effective.label.empty() ? mImpl->init.control->id() : mImpl->init.control->id() + " " + effective.label;

  MediaTaskError spawnError;
  auto process = MediaSubprocess::spawn(effective, cancelToken(), &spawnError);
  if (!process) {
    if (error != nullptr) {
      *error = spawnError;
    }
    return nullptr;
  }

  MediaSubprocess* raw = process.get();
  mImpl->processes.push_back(std::move(process));
  mImpl->processCount.fetch_add(1, std::memory_order_relaxed);
  if (mImpl->init.onProcessCountChanged) {
    mImpl->init.onProcessCountChanged(1);
  }
  return raw;
}

void MediaTaskContext::addCleanup(std::string name, std::function<void()> cleanup) {
  if (mImpl->tearingDown || !cleanup) {
    return;
  }
  mImpl->cleanups.push_back(Impl::Cleanup{ std::move(name), std::move(cleanup) });
}

std::size_t MediaTaskContext::processCount() const noexcept {
  return mImpl->processCount.load(std::memory_order_relaxed);
}

std::unique_ptr<MediaTaskContext> createMediaTaskContext(MediaTaskContextInit init) {
  return std::unique_ptr<MediaTaskContext>(
          new MediaTaskContext(std::make_unique<MediaTaskContext::Impl>(std::move(init))));
}

MediaFunctionTask::MediaFunctionTask(Handler handler, std::string description)
        : mHandler(std::move(handler)),
          mDescription(std::move(description)) {}

MediaTaskResult MediaFunctionTask::run(MediaTaskContext& context) {
  if (!mHandler) {
    return MediaTaskResult::failure(MediaTaskError::internal("media task has no handler"), MediaTaskState::kFailed);
  }
  return mHandler(context);
}

std::string MediaFunctionTask::describe() const { return mDescription; }

MediaTaskRef makeMediaTask(MediaFunctionTask::Handler handler, std::string description) {
  return std::make_shared<MediaFunctionTask>(std::move(handler), std::move(description));
}

MediaTaskRef makeMediaTaskAction(std::function<void(MediaTaskContext&)> action, std::string description) {
  if (!action) {
    return makeMediaTask({}, std::move(description));
  }
  return makeMediaTask(
          [action = std::move(action)](MediaTaskContext& context) {
            action(context);
            return MediaTaskResult::success();
          },
          std::move(description));
}

} // namespace coral
