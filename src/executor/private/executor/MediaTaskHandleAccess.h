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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_HANDLE_ACCESS_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_HANDLE_ACCESS_H

#include <coral/executor/MediaTaskHandle.h>

#include "private/executor/MediaTaskControl.h"

#include <memory>

namespace coral {

/**
 * The one bridge from the executor's internals to the handle's control block.
 *
 * `MediaTaskHandle` keeps its control block private so an application cannot fabricate a task or
 * reach into its state machine. The executor needs the block to run the task, so the handle befriends
 * this structure and the accessor exists only in the module's private headers.
 */
struct MediaTaskHandleAccess final {
  MediaTaskHandleAccess() = delete;

  [[nodiscard]] static std::shared_ptr<MediaTaskControl> control(const MediaTaskHandle& handle);

  [[nodiscard]] static MediaTaskHandle make(std::shared_ptr<MediaTaskControl> control);
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_TASK_HANDLE_ACCESS_H
