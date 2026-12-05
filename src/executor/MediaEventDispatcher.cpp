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

#include "private/executor/MediaEventDispatcher.h"

#include <chrono>
#include <utility>

namespace coral {

MediaEventDispatcher::MediaEventDispatcher(Handler handler, const std::size_t capacity)
        : mQueue(capacity == 0 ? 1 : capacity),
          mHandler(std::move(handler)) {
  mThread = std::thread([this]() { run(); });
}

MediaEventDispatcher::~MediaEventDispatcher() { stop(); }

void MediaEventDispatcher::post(MediaExecutorEvent event) {
  auto shared = std::make_shared<MediaExecutorEvent>(std::move(event));
  if (!mQueue.tryPush(shared)) {
    mDropped.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  mSignal.signal();
}

void MediaEventDispatcher::stop() {
  if (mStopping.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  mSignal.signalAll();
  if (mThread.joinable()) {
    mThread.join();
  }
}

void MediaEventDispatcher::run() {
  for (;;) {
    std::shared_ptr<MediaExecutorEvent> event;
    bool delivered = false;
    while (mQueue.tryPop(event)) {
      delivered = true;
      if (mHandler && event) {
        try {
          mHandler(*event);
        } catch (...) {
          // An observer's exception is the observer's problem; the dispatcher must survive it.
        }
      }
      event.reset();
    }

    if (mStopping.load(std::memory_order_acquire)) {
      // One more drain catches an event posted between the loop above and this check.
      while (mQueue.tryPop(event)) {
        if (mHandler && event) {
          try {
            mHandler(*event);
          } catch (...) {
          }
        }
        event.reset();
      }
      break;
    }

    if (!delivered) {
      mSignal.waitForChange(mSignal.sequence(), 50'000'000);
    }
  }
}

} // namespace coral
