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

#ifndef CORAL_MEDIA_PIXEL_BUFFER_CPU_H
#define CORAL_MEDIA_PIXEL_BUFFER_CPU_H

#include <coral/media/PixelBuffer.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace coral {

/**
 * A block of CPU pixel memory which a pool may hand to successive storages.
 *
 * The storage holds the backing while a handle is alive. Its destructor calls the recycle callback
 * with the backing, so a pool can reuse the allocation without knowing the plane layout.
 */
struct CpuPixelBufferBacking {
  std::vector<uint8_t> bytes;
};

/** Called with the backing memory when the last storage using it is destroyed. */
using CpuPixelBufferRecycle = std::function<void(std::shared_ptr<CpuPixelBufferBacking>)>;

/**
 * The parameterised CPU storage of a PixelBuffer.
 *
 * The storage describes only the pixel layout (format, size, per-plane rowBytes/extent) and owns
 * its memory. Color, rotation, timestamps and flags are handle-level metadata and never live here.
 */
class CpuPixelBufferStorage final : public PixelBufferStorage {
public:
  CpuPixelBufferStorage(PixelFormat format, int width, int height);
  CpuPixelBufferStorage(PixelFormat format, int width, int height,
    const std::vector<PixelBufferPlaneLayout>& planes);
  CpuPixelBufferStorage(PixelFormat format, int width, int height,
    std::shared_ptr<CpuPixelBufferBacking> backing, CpuPixelBufferRecycle recycle = {});

  ~CpuPixelBufferStorage() override;

  /** Creates a storage with the tight layout of @p format, or null for an invalid request. */
  static std::shared_ptr<CpuPixelBufferStorage> create(PixelFormat format, int width, int height);

  /** Creates a storage with an explicit plane layout, or null for an invalid layout. */
  static std::shared_ptr<CpuPixelBufferStorage> create(PixelFormat format, int width, int height,
    const std::vector<PixelBufferPlaneLayout>& planes);

  [[nodiscard]] const PixelBufferInfo& info() const override;

  bool lock(PixelBufferLockMode mode, PixelBufferPlane* planes, uint32_t* planeCount) override;
  void unlock() override;

  /** Frees the memory early; the destructor calls it. Safe to call more than once. */
  void release() override;

  /**
   * Installs a callback which runs once when the last PixelBuffer handle using this storage dies.
   *
   * A decoder uses it to decrement its count of outstanding output frames, so its end-of-stream
   * ordering is driven by RAII handle lifetime rather than by an explicit release() call.
   */
  void setReleaseCallback(std::function<void()> callback);

  [[nodiscard]] const std::vector<PixelBufferPlaneLayout>& planeLayout() const {
    return mLayout;
  }

  [[nodiscard]] size_t byteSize() const {
    return mBacking != nullptr ? mBacking->bytes.size() : 0;
  }

  /** The tight plane layout for @p format, or false for an unsupported format or size. */
  static bool defaultLayout(PixelFormat format, int width, int height,
    std::vector<PixelBufferPlaneLayout>* planes);

  /** Whether @p planes matches @p format and @p width/@p height and has valid row strides. */
  static bool validateLayout(PixelFormat format, int width, int height,
    const std::vector<PixelBufferPlaneLayout>& planes);

private:
  PixelBufferInfo mInfo;
  std::vector<PixelBufferPlaneLayout> mLayout;
  std::vector<size_t> mOffsets;
  std::shared_ptr<CpuPixelBufferBacking> mBacking;
  CpuPixelBufferRecycle mRecycle;
  std::function<void()> mReleaseCallback;
  std::atomic_bool mLocked{ false };
};

} // namespace coral

#endif // CORAL_MEDIA_PIXEL_BUFFER_CPU_H
