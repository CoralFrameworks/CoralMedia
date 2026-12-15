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

#include <coral/executor/MediaCancellation.h>

#include <coral/core/task/Mutex.h>

#include <minilog/log.h>

#include <unordered_map>
#include <utility>
#include <vector>

namespace coral {
namespace {

void invokeCancellationCallback(const MediaCancelToken::Callback& callback, const MediaCancelReason reason) {
  try {
    callback(reason);
  } catch (const std::exception& exception) {
    MINILOG_ERROR("media cancellation callback threw: {}", exception.what());
  } catch (...) {
    MINILOG_ERROR("media cancellation callback threw an unknown exception");
  }
}

} // namespace anonymous

struct MediaCancelToken::State {
  mutable coral::Mutex mutex;
  std::atomic<bool> cancelled{ false };
  std::atomic<MediaCancelReason> reason{ MediaCancelReason::kNone };
  uint64_t nextId = 1;
  std::unordered_map<uint64_t, Callback> callbacks;
};

const char* MediaCancelledException::what() const noexcept {
  switch (mReason) {
    case MediaCancelReason::kTimeout:
      return "media task cancelled: timeout";
    case MediaCancelReason::kQueueTimeout:
      return "media task cancelled: queue timeout";
    case MediaCancelReason::kShutdown:
      return "media task cancelled: shutdown";
    case MediaCancelReason::kRejected:
      return "media task cancelled: rejected";
    case MediaCancelReason::kDependencyFailed:
      return "media task cancelled: dependency failed";
    case MediaCancelReason::kQuotaExceeded:
      return "media task cancelled: quota exceeded";
    case MediaCancelReason::kUserRequested:
    case MediaCancelReason::kNone:
    default:
      return "media task cancelled";
  }
}

MediaCancelToken::MediaCancelToken()
        : mState(std::make_shared<State>()) {}

MediaCancelToken::MediaCancelToken(const MediaCancelReason reason)
        : MediaCancelToken() {
  if (reason != MediaCancelReason::kNone) {
    mState->cancelled.store(true, std::memory_order_release);
    mState->reason.store(reason, std::memory_order_release);
  }
}

MediaCancelToken::MediaCancelToken(std::shared_ptr<State> state)
        : mState(std::move(state)) {}

bool MediaCancelToken::isCancelled() const noexcept {
  return mState != nullptr && mState->cancelled.load(std::memory_order_acquire);
}

MediaCancelReason MediaCancelToken::reason() const noexcept {
  return mState != nullptr ? mState->reason.load(std::memory_order_acquire) : MediaCancelReason::kNone;
}

void MediaCancelToken::throwIfCancelled() const {
  if (isCancelled()) {
    throw MediaCancelledException(reason());
  }
}

MediaCancelToken::CallbackId MediaCancelToken::addCallback(Callback callback) const {
  if (!callback || mState == nullptr) {
    return 0;
  }

  Callback immediate;
  CallbackId id = 0;
  {
    coral::Lock lock(mState->mutex);
    if (mState->cancelled.load(std::memory_order_acquire)) {
      immediate = std::move(callback);
    } else {
      id = mState->nextId++;
      mState->callbacks.emplace(id, std::move(callback));
    }
  }

  if (immediate) {
    invokeCancellationCallback(immediate, mState->reason.load(std::memory_order_acquire));
  }
  return id;
}

void MediaCancelToken::removeCallback(const CallbackId id) const {
  if (mState == nullptr || id == 0) {
    return;
  }
  Callback removed;
  {
    coral::Lock lock(mState->mutex);
    auto it = mState->callbacks.find(id);
    if (it == mState->callbacks.end()) {
      return;
    }
    removed = std::move(it->second);
    mState->callbacks.erase(it);
  }
  // `removed` is destroyed here, outside the lock: its captures may own objects whose destructors
  // call back into the token.
}

bool MediaCancelToken::cancel(const MediaCancelReason cancelReason) {
  if (mState == nullptr) {
    return false;
  }

  std::vector<Callback> callbacks;
  {
    coral::Lock lock(mState->mutex);
    if (mState->cancelled.exchange(true, std::memory_order_acq_rel)) {
      return false;
    }
    mState->reason.store(cancelReason, std::memory_order_release);
    callbacks.reserve(mState->callbacks.size());
    for (auto& [id, callback]: mState->callbacks) {
      (void) id;
      callbacks.push_back(std::move(callback));
    }
    mState->callbacks.clear();
  }

  for (const Callback& callback: callbacks) {
    invokeCancellationCallback(callback, cancelReason);
  }
  return true;
}

} // namespace coral
