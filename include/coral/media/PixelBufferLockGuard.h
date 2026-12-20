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

#ifndef CORAL_MEDIA_PIXEL_BUFFER_LOCK_GUARD_H
#define CORAL_MEDIA_PIXEL_BUFFER_LOCK_GUARD_H

#include <coral/media/PixelBuffer.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace coral {

/**
 * Locks the planes of a PixelBuffer for as long as the guard is alive.
 *
 * A plane lock is a resource like a mutex: every early return between lock() and unlock() has to
 * release it, including the ones an allocation in the middle introduces. The guard makes that
 * unconditional and also keeps the handle alive for the lifetime of the mapping.
 */
class PixelBufferLockGuard final {
public:
  explicit PixelBufferLockGuard(std::shared_ptr<PixelBuffer> frame) noexcept
    : mFrame(std::move(frame)) {
  }

  ~PixelBufferLockGuard() {
    unlock();
  }

  PixelBufferLockGuard(const PixelBufferLockGuard&) = delete;
  PixelBufferLockGuard& operator=(const PixelBufferLockGuard&) = delete;
  PixelBufferLockGuard(PixelBufferLockGuard&& other) noexcept
    : mFrame(std::move(other.mFrame)), mLocked(other.mLocked) {
    other.mLocked = false;
  }
  PixelBufferLockGuard& operator=(PixelBufferLockGuard&&) = delete;

  bool lock(const PixelBufferLockMode mode, PixelBufferPlane* planes, uint32_t* planeCount) {
    if (mFrame == nullptr || mLocked) {
      return false;
    }
    mLocked = mFrame->lock(mode, planes, planeCount);
    return mLocked;
  }

  void unlock() {
    if (mLocked && mFrame != nullptr) {
      mFrame->unlock();
    }
    mLocked = false;
  }

  [[nodiscard]] const std::shared_ptr<PixelBuffer>& buffer() const noexcept {
    return mFrame;
  }

private:
  std::shared_ptr<PixelBuffer> mFrame;
  bool mLocked = false;
};

} // namespace coral

#endif // CORAL_MEDIA_PIXEL_BUFFER_LOCK_GUARD_H
