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

#include <coral/media/PixelBufferPool.h>

#include <coral/media/PixelBufferCpu.h>

#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace coral {
namespace {

constexpr size_t kMaxPooledBuffers = 8;

struct PoolState {
  PoolState(const int width, const int height, const PixelFormat format)
    : width(width), height(height), format(format) {
  }

  std::shared_ptr<CpuPixelBufferBacking> acquireBacking() {
    std::vector<PixelBufferPlaneLayout> layout;
    if (!CpuPixelBufferStorage::defaultLayout(format, width, height, &layout)) {
      return nullptr;
    }
    size_t total = 0;
    for (const auto& plane: layout) {
      total += static_cast<size_t>(plane.rowBytes) * static_cast<size_t>(plane.height);
    }
    const std::lock_guard<std::mutex> lock(mutex);
    while (!free.empty()) {
      auto backing = std::move(free.front());
      free.pop_front();
      if (backing != nullptr && backing->bytes.size() >= total) {
        return backing;
      }
    }
    auto backing = std::make_shared<CpuPixelBufferBacking>();
    backing->bytes.resize(total);
    return backing;
  }

  void recycle(const std::shared_ptr<CpuPixelBufferBacking>& backing) {
    if (backing == nullptr) {
      return;
    }
    const std::lock_guard<std::mutex> lock(mutex);
    if (free.size() < kMaxPooledBuffers) {
      free.push_back(backing);
    }
  }

  int width;
  int height;
  PixelFormat format;
  std::mutex mutex;
  std::deque<std::shared_ptr<CpuPixelBufferBacking>> free;
};

} // namespace anonymous

struct PixelBufferPool::Impl {
  std::shared_ptr<PoolState> state;
  int width = 0;
  int height = 0;
  PixelFormat format = PixelFormat::kFormatInvalid;
};

std::shared_ptr<PixelBufferPool>
PixelBufferPool::create(const int width, const int height, const PixelFormat format) {
  if (width <= 0 || height <= 0) {
    return nullptr;
  }
  std::vector<PixelBufferPlaneLayout> layout;
  if (!CpuPixelBufferStorage::defaultLayout(format, width, height, &layout)) {
    return nullptr;
  }
  auto impl = std::make_unique<Impl>();
  impl->state = std::make_shared<PoolState>(width, height, format);
  impl->width = width;
  impl->height = height;
  impl->format = format;
  return std::shared_ptr<PixelBufferPool>(new PixelBufferPool(std::move(impl)));
}

PixelBufferPool::PixelBufferPool(std::unique_ptr<Impl> impl) noexcept
  : mImpl(std::move(impl)) {
}

PixelBufferPool::~PixelBufferPool() = default;

std::shared_ptr<PixelBuffer> PixelBufferPool::createPixelBuffer() {
  if (mImpl == nullptr || mImpl->state == nullptr) {
    return nullptr;
  }
  auto backing = mImpl->state->acquireBacking();
  if (backing == nullptr) {
    return nullptr;
  }
  const std::weak_ptr<PoolState> weakState = mImpl->state;
  auto storage = std::make_shared<CpuPixelBufferStorage>(mImpl->format, mImpl->width,
    mImpl->height, std::move(backing),
    [weakState](std::shared_ptr<CpuPixelBufferBacking> released) {
      if (const auto state = weakState.lock(); state != nullptr) {
        state->recycle(released);
      }
    });
  if (storage->info().format != mImpl->format) {
    return nullptr;
  }
  auto buffer = PixelBuffer::create(storage);
  if (buffer != nullptr &&
      (mImpl->format == PixelFormat::kFormatBGRA || mImpl->format == PixelFormat::kFormatRGBA)) {
    ColorInfo color;
    color.colorSpace = ColorInfo::SpaceType::kSpaceBT709;
    color.colorRange = ColorInfo::RangeType::kRangeLimited;
    color.colorTransfer = ColorInfo::TransferType::kTransferSDR;
    buffer->setColorInfo(color);
  }
  return buffer;
}

int PixelBufferPool::getWidth() const {
  return mImpl != nullptr ? mImpl->width : 0;
}

int PixelBufferPool::getHeight() const {
  return mImpl != nullptr ? mImpl->height : 0;
}

PixelFormat PixelBufferPool::getPixelFormat() const {
  return mImpl != nullptr ? mImpl->format : PixelFormat::kFormatInvalid;
}

} // namespace coral
