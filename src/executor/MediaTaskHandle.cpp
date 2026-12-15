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

#include <coral/executor/MediaTaskHandle.h>

#include "private/executor/MediaTaskControl.h"
#include "private/executor/MediaTaskHandleAccess.h"

#include <utility>

namespace coral {
namespace {

const MediaTaskSpec& emptySpec() {
  static const MediaTaskSpec kEmpty;
  return kEmpty;
}

MediaTaskResult invalidResult() {
  return MediaTaskResult::failure(MediaTaskError::invalidArgument("empty task handle"), MediaTaskState::kRejected);
}

} // namespace anonymous

MediaTaskHandle::MediaTaskHandle(std::shared_ptr<MediaTaskControl> control)
        : mControl(std::move(control)) {}

bool MediaTaskHandle::valid() const noexcept { return static_cast<bool>(mControl); }

std::string MediaTaskHandle::id() const { return mControl ? mControl->id() : std::string{}; }

const MediaTaskSpec& MediaTaskHandle::spec() const { return mControl ? mControl->spec() : emptySpec(); }

MediaTaskState MediaTaskHandle::state() const { return mControl ? mControl->state() : MediaTaskState::kCreated; }

MediaTaskLane MediaTaskHandle::lane() const { return mControl ? mControl->lane() : MediaTaskLane::kCompute; }

double MediaTaskHandle::progress() const { return mControl ? mControl->progress() : 0.0; }

MediaTaskTimeline MediaTaskHandle::timeline() const { return mControl ? mControl->timeline() : MediaTaskTimeline{}; }

MediaTaskSnapshot MediaTaskHandle::snapshot() const { return mControl ? mControl->snapshot() : MediaTaskSnapshot{}; }

bool MediaTaskHandle::isDone() const { return mControl ? mControl->isTerminal() : true; }

bool MediaTaskHandle::cancel(const MediaCancelReason reason) {
  if (!mControl || mControl->isTerminal()) {
    return false;
  }
  return mControl->cancel(reason);
}

void MediaTaskHandle::onComplete(CompletionCallback callback) const {
  if (mControl) {
    mControl->addCompletionCallback(std::move(callback));
  } else if (callback) {
    callback(invalidResult());
  }
}

bool MediaTaskHandle::wait() const { return mControl ? mControl->wait() : true; }

bool MediaTaskHandle::waitFor(const std::chrono::milliseconds timeout) const {
  return mControl ? mControl->waitFor(timeout) : true;
}

MediaTaskResult MediaTaskHandle::result() const { return mControl ? mControl->result() : invalidResult(); }

std::optional<MediaTaskResult> MediaTaskHandle::tryResult() const {
  if (!mControl || !mControl->isTerminal()) {
    return std::nullopt;
  }
  return mControl->result();
}

std::shared_ptr<MediaTaskControl> MediaTaskHandleAccess::control(const MediaTaskHandle& handle) {
  return handle.mControl;
}

MediaTaskHandle MediaTaskHandleAccess::make(std::shared_ptr<MediaTaskControl> control) {
  return MediaTaskHandle(std::move(control));
}

} // namespace coral
