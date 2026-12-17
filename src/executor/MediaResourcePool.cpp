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

#include <coral/executor/MediaResourcePool.h>

#include <coral/core/task/ConditionVariable.h>
#include <coral/core/task/Mutex.h>

#include <algorithm>
#include <utility>

namespace coral {

class MediaResourcePool::Impl {
  public:
  explicit Impl(const MediaResourceLimits& initialLimits)
          : limits(initialLimits) {}

  [[nodiscard]] bool fitsLocked(const MediaResourceRequest& request) const {
    return request.gpuUnits <= limits.gpuDevices && request.processSlots <= limits.processSlots &&
           request.memoryBytes <= limits.memoryBytes && request.tempDiskBytes <= limits.tempDiskBytes;
  }

  [[nodiscard]] bool availableLocked(const MediaResourceRequest& request) const {
    return gpuUsed + request.gpuUnits <= limits.gpuDevices &&
           processUsed + request.processSlots <= limits.processSlots &&
           memoryUsed + request.memoryBytes <= limits.memoryBytes &&
           diskUsed + request.tempDiskBytes <= limits.tempDiskBytes;
  }

  void takeLocked(const MediaResourceRequest& request) {
    gpuUsed += request.gpuUnits;
    processUsed += request.processSlots;
    memoryUsed += request.memoryBytes;
    diskUsed += request.tempDiskBytes;
  }

  void giveLocked(const MediaResourceRequest& request) {
    gpuUsed = request.gpuUnits > gpuUsed ? 0 : gpuUsed - request.gpuUnits;
    processUsed = request.processSlots > processUsed ? 0 : processUsed - request.processSlots;
    memoryUsed = request.memoryBytes > memoryUsed ? 0 : memoryUsed - request.memoryBytes;
    diskUsed = request.tempDiskBytes > diskUsed ? 0 : diskUsed - request.tempDiskBytes;
  }

  [[nodiscard]] MediaResourceUsage usageLocked() const {
    MediaResourceUsage usage;
    usage.memoryBytes = memoryUsed;
    usage.memoryLimit = limits.memoryBytes;
    usage.tempDiskBytes = diskUsed;
    usage.tempDiskLimit = limits.tempDiskBytes;
    usage.gpuUnits = gpuUsed;
    usage.gpuLimit = limits.gpuDevices;
    usage.processSlots = processUsed;
    usage.processLimit = limits.processSlots;
    return usage;
  }

  mutable coral::Mutex mutex;
  coral::ConditionVariable cv;
  MediaResourceLimits limits;
  uint64_t memoryUsed = 0;
  uint64_t diskUsed = 0;
  uint32_t gpuUsed = 0;
  uint32_t processUsed = 0;
  bool shutdown = false;
};

MediaResourceLease::MediaResourceLease(MediaResourceRequest request,
        std::function<void(const MediaResourceRequest&)> releaser)
        : mRequest(std::move(request)),
          mReleaser(std::move(releaser)) {}

MediaResourceLease::~MediaResourceLease() { release(); }

MediaResourceLease::MediaResourceLease(MediaResourceLease&& other) noexcept
        : mRequest(other.mRequest),
          mReleaser(std::move(other.mReleaser)) {
  other.mRequest = MediaResourceRequest{};
  // libc++ keeps a moved-from std::function callable. Clear it explicitly so destroying the
  // moved-from lease cannot release the same resource a second time.
  other.mReleaser = nullptr;
}

MediaResourceLease& MediaResourceLease::operator=(MediaResourceLease&& other) noexcept {
  if (this != &other) {
    release();
    mRequest = other.mRequest;
    mReleaser = std::move(other.mReleaser);
    other.mRequest = MediaResourceRequest{};
    other.mReleaser = nullptr;
  }
  return *this;
}

void MediaResourceLease::release() noexcept {
  if (!mReleaser) {
    return;
  }
  std::function<void(const MediaResourceRequest&)> releaser = std::move(mReleaser);
  mReleaser = nullptr;
  const MediaResourceRequest request = mRequest;
  mRequest = MediaResourceRequest{};
  try {
    releaser(request);
  } catch (...) {
    // The releaser only touches the pool's counters under its lock; a throw here would mean the
    // process is already out of memory. Swallowing it keeps the destructor noexcept.
  }
}

MediaResourcePool::MediaResourcePool(const MediaResourceLimits& limits)
        : mImpl(std::make_shared<Impl>(limits)) {}

MediaResourcePool::~MediaResourcePool() { shutdown(); }

bool MediaResourcePool::tryAcquire(const MediaResourceRequest& request, MediaResourceLease* lease) const {
  if (lease == nullptr) {
    return false;
  }
  *lease = MediaResourceLease{};

  std::shared_ptr<Impl> impl = mImpl;
  coral::Lock lock(impl->mutex);
  if (impl->shutdown || !impl->fitsLocked(request) || !impl->availableLocked(request)) {
    return false;
  }
  impl->takeLocked(request);
  *lease = MediaResourceLease(request, [impl](const MediaResourceRequest& released) {
    coral::Lock poolLock(impl->mutex);
    impl->giveLocked(released);
    impl->cv.notifyAll();
  });
  return true;
}

bool MediaResourcePool::acquire(const MediaResourceRequest& request,
        const std::chrono::steady_clock::time_point deadline, const MediaCancelToken& token, MediaResourceLease* lease,
        MediaTaskError* error) const {
  if (lease == nullptr) {
    if (error != nullptr) {
      *error = MediaTaskError::invalidArgument("resource lease destination is null");
    }
    return false;
  }
  *lease = MediaResourceLease{};

  std::shared_ptr<Impl> impl = mImpl;
  {
    coral::Lock lock(impl->mutex);
    if (!impl->fitsLocked(request)) {
      if (error != nullptr) {
        *error = MediaTaskError::resourceExhausted(
                "resource request exceeds the configured limits (gpu=" + std::to_string(request.gpuUnits) +
                ", process=" + std::to_string(request.processSlots) + ", memory=" +
                std::to_string(request.memoryBytes) + ", tempDisk=" + std::to_string(request.tempDiskBytes) + ")");
      }
      return false;
    }
  }

  const MediaCancelToken::CallbackId callbackId = token.addCallback([impl](MediaCancelReason) {
    coral::Lock lock(impl->mutex);
    impl->cv.notifyAll();
  });

  const auto releaseCallback = [&token, callbackId]() { token.removeCallback(callbackId); };

  bool acquired = false;
  {
    coral::Lock lock(impl->mutex);
    for (;;) {
      if (impl->shutdown) {
        if (error != nullptr) {
          *error = MediaTaskError::rejected(MediaTaskErrorCode::kRejectedShutdown, "resource pool is shut down");
        }
        break;
      }
      if (impl->availableLocked(request)) {
        impl->takeLocked(request);
        *lease = MediaResourceLease(request, [impl](const MediaResourceRequest& released) {
          coral::Lock poolLock(impl->mutex);
          impl->giveLocked(released);
          impl->cv.notifyAll();
        });
        acquired = true;
        break;
      }
      if (token.isCancelled()) {
        if (error != nullptr) {
          *error = MediaTaskError::cancelled(token.reason());
        }
        break;
      }

      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        if (error != nullptr) {
          *error = MediaTaskError::resourceExhausted("timed out waiting for media resources");
        }
        break;
      }

      auto slice = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::min<std::chrono::steady_clock::duration>(deadline - now, std::chrono::milliseconds(100)));
      if (slice.count() < 1) {
        slice = std::chrono::milliseconds(1);
      }
      impl->cv.waitFor(impl->mutex, slice, [&impl, &request, &token]() {
        return impl->shutdown || impl->availableLocked(request) || token.isCancelled();
      });
    }
  }

  releaseCallback();
  return acquired;
}

MediaResourceUsage MediaResourcePool::usage() const {
  std::shared_ptr<Impl> impl = mImpl;
  coral::Lock lock(impl->mutex);
  return impl->usageLocked();
}

void MediaResourcePool::setLimits(const MediaResourceLimits& limits) {
  std::shared_ptr<Impl> impl = mImpl;
  coral::Lock lock(impl->mutex);
  impl->limits = limits;
  impl->cv.notifyAll();
}

bool MediaResourcePool::fits(const MediaResourceRequest& request) const {
  std::shared_ptr<Impl> impl = mImpl;
  coral::Lock lock(impl->mutex);
  return impl->fitsLocked(request);
}

void MediaResourcePool::shutdown() {
  std::shared_ptr<Impl> impl = mImpl;
  coral::Lock lock(impl->mutex);
  impl->shutdown = true;
  impl->cv.notifyAll();
}

} // namespace coral
