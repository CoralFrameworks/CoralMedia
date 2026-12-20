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

#ifndef CORAL_MEDIA_PIXEL_BUFFER_POOL_H
#define CORAL_MEDIA_PIXEL_BUFFER_POOL_H

#include <coral/media/PixelBuffer.h>
#include <coral/media/Types.h>

#include <memory>

namespace coral {

/**
 * A pool of CPU pixel buffers with one fixed size and format.
 *
 * A buffer's memory returns to the pool when the last PixelBuffer handle using its storage is
 * destroyed: the CPU storage's release hook recycles the backing block, so no consumer calls a
 * manual release(). The pool is the counterpart of CVPixelBufferPool for the CPU buffers
 * CoralMedia and CoralCompose allocate themselves.
 */
class PixelBufferPool {
public:
  static std::shared_ptr<PixelBufferPool> create(int width, int height, PixelFormat format);

  ~PixelBufferPool();

  PixelBufferPool(const PixelBufferPool&) = delete;
  PixelBufferPool& operator=(const PixelBufferPool&) = delete;

  /** Acquires one buffer of the pool's size and format, or null when the pool cannot allocate. */
  [[nodiscard]] std::shared_ptr<PixelBuffer> createPixelBuffer();

  /** Backwards-compatible spelling of createPixelBuffer(); the handle is a shared_ptr alias. */
  [[nodiscard]] PixelBufferRef createPixelBufferHandle() {
    return createPixelBuffer();
  }

  [[nodiscard]] int getWidth() const;
  [[nodiscard]] int getHeight() const;
  [[nodiscard]] PixelFormat getPixelFormat() const;

private:
  struct Impl;
  explicit PixelBufferPool(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> mImpl;
};

} // namespace coral

#endif // CORAL_MEDIA_PIXEL_BUFFER_POOL_H
