/*
 * Copyright (C) 2022 The Coral Project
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

#ifndef CORAL_CODEC_ANDROID_MEDIACODEC_BUFFER_H
#define CORAL_CODEC_ANDROID_MEDIACODEC_BUFFER_H

#include <coral/media/PixelBuffer.h>
#include <coral/media/SurfaceFrameSource.h>

#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace coral {

/**
 * Releases MediaCodec output buffer indices without keeping the decoder alive.
 *
 * The release callable is installed by the decoder (which owns the codec) and cleared before the
 * decoder destroys its codec, so a frame that outlives the decoder turns the release into a no-op
 * instead of calling through a dangling pointer.
 */
class MediaCodecSurfaceOutputTarget final {
public:
  void setRelease(std::function<void(int, bool)> release) {
    const std::lock_guard<std::mutex> lock(mMutex);
    mRelease = std::move(release);
  }

  void clear() {
    const std::lock_guard<std::mutex> lock(mMutex);
    mRelease = nullptr;
  }

  bool release(const int index, const bool render) {
    const std::lock_guard<std::mutex> lock(mMutex);
    if (!mRelease) {
      return false;
    }
    mRelease(index, render);
    return true;
  }

private:
  std::mutex mMutex;
  std::function<void(int, bool)> mRelease;
};

/**
 * The PixelBuffer storage of a frame the decoder rendered into an Android output surface.
 *
 * The pixels live in the surface's producer/consumer queue (SurfaceFrameSource), not in this
 * object. The storage only owns the MediaCodec output-buffer index until the frame is consumed or
 * the last handle disappears, so the codec buffer is returned through RAII rather than a manual
 * release() call. It is not a CPU mapping storage: lock() reports false and the native handle is
 * exposed through the SurfaceFrameSource attached to the handle.
 */
class MediaCodecSurfaceBufferStorage final : public PixelBufferStorage {
public:
  MediaCodecSurfaceBufferStorage(std::shared_ptr<MediaCodecSurfaceOutputTarget> target,
      const int width, const int height)
    : mTarget(std::move(target)) {
    mInfo.width = width;
    mInfo.height = height;
    mInfo.format = PixelFormat::kFormatSurface;
    mInfo.storage = PixelBufferStorageType::NativeSurface;
    mInfo.capabilities = static_cast<PixelBufferStorageCapability>(0);
  }

  [[nodiscard]] const PixelBufferInfo& info() const override {
    return mInfo;
  }

  bool lock(PixelBufferLockMode, PixelBufferPlane*, uint32_t*) override {
    return false;
  }

  void unlock() override {
  }

  void release() override {
    releaseCodec(false);
  }

  int index() const {
    const std::lock_guard<std::mutex> lock(mMutex);
    return mIndex;
  }

  void setIndex(const int index) {
    const std::lock_guard<std::mutex> lock(mMutex);
    if (!mReleased) {
      mIndex = index;
    }
  }

  /** The decoder already released (and optionally rendered) this index itself. */
  void clearIndex() {
    const std::lock_guard<std::mutex> lock(mMutex);
    mIndex = -1;
    mReleased = true;
  }

  /** Returns the codec buffer; idempotent, and a no-op when the codec is already gone. */
  bool releaseCodec(const bool render) {
    int index = -1;
    std::shared_ptr<MediaCodecSurfaceOutputTarget> target;
    {
      const std::lock_guard<std::mutex> lock(mMutex);
      if (mReleased) {
        return false;
      }
      mReleased = true;
      index = mIndex;
      mIndex = -1;
      target = mTarget;
    }
    if (index < 0 || target == nullptr) {
      return false;
    }
    return target->release(index, render);
  }

private:
  std::shared_ptr<MediaCodecSurfaceOutputTarget> mTarget;
  PixelBufferInfo mInfo;
  mutable std::mutex mMutex;
  int mIndex = -1;
  bool mReleased = false;
};

/** The MediaCodec-surface storage of @p frame, or null for a CPU/other frame. */
inline std::shared_ptr<MediaCodecSurfaceBufferStorage> mediaCodecSurfaceStorage(
    const std::shared_ptr<PixelBuffer>& frame) {
  if (frame == nullptr || frame->format() != PixelFormat::kFormatSurface) {
    return nullptr;
  }
  return std::dynamic_pointer_cast<MediaCodecSurfaceBufferStorage>(frame->storage());
}

} // namespace coral

#endif // CORAL_CODEC_ANDROID_MEDIACODEC_BUFFER_H
