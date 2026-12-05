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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_CONTEXT_INTERNAL_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_CONTEXT_INTERNAL_H

#include <coral/executor/MediaTask.h>

#include "private/executor/MediaTaskControl.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

namespace coral {

/**
 * The state the executor hands to a context before an attempt.
 *
 * The context is built by `createMediaTaskContext()` so that its constructor stays private and an
 * application cannot fabricate an execution context. Every field is owned by the context from that
 * point: the lease is released, the workspace removed and the process count reported by its
 * destructor.
 */
struct MediaTaskContextInit {
  MediaTaskSpec spec;
  std::shared_ptr<MediaTaskControl> control;
  uint32_t attempt = 1;
  std::optional<std::chrono::steady_clock::time_point> deadline;
  MediaResourceLease lease;
  std::filesystem::path workspaceRoot;
  uint64_t workspaceBudgetBytes = 0;
  //!< Called after the progress of the control block has been updated; the executor posts the
  //!< observer event from here.
  std::function<void()> onProgress;
  //!< Called with `+1` when a process starts and with `-n` when the context is destroyed.
  std::function<void(int32_t)> onProcessCountChanged;
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_CONTEXT_INTERNAL_H
