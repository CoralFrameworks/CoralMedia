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

#ifndef CORAL_EXECUTOR_PRIVATE_MEDIA_EVENT_DISPATCHER_H
#define CORAL_EXECUTOR_PRIVATE_MEDIA_EVENT_DISPATCHER_H

#include <coral/executor/MediaExecutorMetrics.h>
#include <coral/executor/MediaTaskTypes.h>

#include <coral/core/task/AtomicWait.h>
#include <coral/core/task/LockFreeMpscQueue.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace coral {

/** The kind of a dispatcher event, one per observer callback. */
enum class MediaExecutorEventKind : uint8_t {
  kSubmitted = 0,
  kStateChanged = 1,
  kProgress = 2,
  kRejected = 3,
  kAlert = 4,
};

/** One observer notification, detached from the task that produced it. */
struct MediaExecutorEvent {
  MediaExecutorEventKind kind = MediaExecutorEventKind::kSubmitted;
  MediaTaskSnapshot snapshot;
  MediaTaskState previous = MediaTaskState::kCreated;
  MediaTaskSpec spec;
  MediaTaskError error;
  MediaAlert alert = MediaAlert::kQueueBacklog;
  std::string message;
};

/**
 * The single thread that delivers observer callbacks.
 *
 * A worker that called an observer directly would run arbitrary application code inside its lane,
 * where a slow callback delays media work and a callback that calls back into the executor can
 * deadlock on a lock the worker holds. The dispatcher is the separation: workers post a small event
 * to a bounded lock-free MPSC ring (one producer per worker, one consumer) and return; the
 * dispatcher delivers to the observers in order on its own thread, outside every executor lock.
 *
 * The ring is bounded and drops on overflow, counting the drops: an observer that cannot keep up
 * loses events, but the executor keeps running. That is the correct trade for observability, whose
 * failure mode must never become a media task's failure mode.
 */
class MediaEventDispatcher final {
  public:
  using Handler = std::function<void(const MediaExecutorEvent&)>;

  MediaEventDispatcher(Handler handler, std::size_t capacity);
  ~MediaEventDispatcher();

  MediaEventDispatcher(const MediaEventDispatcher&) = delete;
  MediaEventDispatcher& operator=(const MediaEventDispatcher&) = delete;

  /** Queues @p event. Non-blocking; drops and counts when the ring is full. */
  void post(MediaExecutorEvent event);

  /** Stops the thread after draining the ring. */
  void stop();

  /** @return how many events were dropped because the ring was full. */
  [[nodiscard]] uint64_t droppedEvents() const noexcept { return mDropped.load(std::memory_order_relaxed); }

  private:
  void run();

  coral::LockFreeMpscQueue<std::shared_ptr<MediaExecutorEvent>> mQueue;
  coral::EventCounter mSignal;
  std::atomic<bool> mStopping{ false };
  std::atomic<uint64_t> mDropped{ 0 };
  Handler mHandler;
  std::thread mThread;
};

} // namespace coral

#endif // CORAL_EXECUTOR_PRIVATE_MEDIA_EVENT_DISPATCHER_H
