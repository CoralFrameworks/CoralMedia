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

#include <coral/media/PixelBufferCpu.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace coral {

namespace {

/** The number of planes a CPU format has. Zero means the format is not a CPU format. */
int planeCountFor(const PixelFormat format) {
  switch (format) {
    case PixelFormat::kFormatBGRA:
    case PixelFormat::kFormatRGBA:
    case PixelFormat::kFormatGray:
    case PixelFormat::kFormatRGBA16F:
      return 1;
    case PixelFormat::kFormatNV12:
    case PixelFormat::kFormatP010:
      return 2;
    case PixelFormat::kFormatI420:
      return 3;
    case PixelFormat::kFormatInvalid:
    case PixelFormat::kFormatSurface:
      return 0;
  }
  return 0;
}

/** The tight planes of @p format; false for an unsupported format or a non-positive size. */
bool makeDefaultLayout(const PixelFormat format, const int width, const int height,
    std::vector<PixelBufferPlaneLayout>* layouts) {
  if (layouts == nullptr || width <= 0 || height <= 0 ||
      width > std::numeric_limits<int>::max() / 8) {
    return false;
  }
  const int planeCount = planeCountFor(format);
  if (planeCount == 0) {
    return false;
  }
  // Guard the bytes-per-row products before multiplying them by the row count.
  const auto rowBytesFor = [width](const int bytesPerPixel, const int numerator) -> int {
    const int64_t rowBytes = static_cast<int64_t>(width) * bytesPerPixel +
                             static_cast<int64_t>(numerator);
    if (rowBytes <= 0 || rowBytes > std::numeric_limits<int>::max()) {
      return 0;
    }
    return static_cast<int>(rowBytes);
  };
  const int chromaWidth = (width + 1) / 2;
  const int chromaHeight = (height + 1) / 2;
  layouts->clear();
  switch (format) {
    case PixelFormat::kFormatBGRA:
    case PixelFormat::kFormatRGBA:
      layouts->push_back({ width * 4, width, height });
      return true;
    case PixelFormat::kFormatRGBA16F:
      layouts->push_back({ width * 8, width, height });
      return true;
    case PixelFormat::kFormatGray:
      layouts->push_back({ width, width, height });
      return true;
    case PixelFormat::kFormatI420:
      layouts->push_back({ width, width, height });
      layouts->push_back({ chromaWidth, chromaWidth, chromaHeight });
      layouts->push_back({ chromaWidth, chromaWidth, chromaHeight });
      return true;
    case PixelFormat::kFormatNV12:
      layouts->push_back({ width, width, height });
      layouts->push_back({ chromaWidth * 2, chromaWidth, chromaHeight });
      return true;
    case PixelFormat::kFormatP010:
      layouts->push_back({ rowBytesFor(2, 0), width, height });
      layouts->push_back({ chromaWidth * 4, chromaWidth, chromaHeight });
      return true;
    case PixelFormat::kFormatInvalid:
    case PixelFormat::kFormatSurface:
      break;
  }
  return false;
}

/** Accumulates the plane offsets, returning false when the total size overflows size_t. */
bool computeOffsets(const std::vector<PixelBufferPlaneLayout>& layouts,
    std::vector<size_t>* offsets, size_t* total) {
  if (offsets == nullptr || total == nullptr) {
    return false;
  }
  offsets->clear();
  offsets->reserve(layouts.size());
  size_t size = 0;
  for (const auto& plane: layouts) {
    if (plane.width <= 0 || plane.height <= 0 || plane.rowBytes <= 0) {
      return false;
    }
    const size_t rowBytes = static_cast<size_t>(plane.rowBytes);
    const size_t rows = static_cast<size_t>(plane.height);
    if (rows > std::numeric_limits<size_t>::max() / rowBytes) {
      return false;
    }
    offsets->push_back(size);
    const size_t planeBytes = rowBytes * rows;
    if (planeBytes > std::numeric_limits<size_t>::max() - size) {
      return false;
    }
    size += planeBytes;
  }
  *total = size;
  return true;
}

} // namespace anonymous

bool CpuPixelBufferStorage::defaultLayout(const PixelFormat format, const int width,
    const int height, std::vector<PixelBufferPlaneLayout>* planes) {
  return makeDefaultLayout(format, width, height, planes);
}

bool CpuPixelBufferStorage::validateLayout(const PixelFormat format, const int width,
    const int height, const std::vector<PixelBufferPlaneLayout>& planes) {
  std::vector<PixelBufferPlaneLayout> expected;
  if (!makeDefaultLayout(format, width, height, &expected) || expected.size() != planes.size()) {
    return false;
  }
  for (size_t index = 0; index < planes.size(); ++index) {
    const auto& actual = planes[index];
    const auto& wanted = expected[index];
    if (actual.width != wanted.width || actual.height != wanted.height ||
        actual.rowBytes < wanted.rowBytes) {
      return false;
    }
  }
  std::vector<size_t> offsets;
  size_t total = 0;
  return computeOffsets(planes, &offsets, &total);
}

CpuPixelBufferStorage::CpuPixelBufferStorage(const PixelFormat format, const int width,
    const int height) {
  std::vector<PixelBufferPlaneLayout> layouts;
  if (!makeDefaultLayout(format, width, height, &layouts)) {
    return;
  }
  if (!validateLayout(format, width, height, layouts)) {
    return;
  }
  size_t total = 0;
  if (!computeOffsets(layouts, &mOffsets, &total)) {
    return;
  }
  mBacking = std::make_shared<CpuPixelBufferBacking>();
  mBacking->bytes.resize(total);
  mLayout = std::move(layouts);
  mInfo.width = width;
  mInfo.height = height;
  mInfo.format = format;
  mInfo.storage = PixelBufferStorageType::Cpu;
  mInfo.capabilities = PixelBufferStorageCapability::CpuRead |
                       PixelBufferStorageCapability::CpuWrite;
}

CpuPixelBufferStorage::CpuPixelBufferStorage(const PixelFormat format, const int width,
    const int height, const std::vector<PixelBufferPlaneLayout>& planes) {
  if (!validateLayout(format, width, height, planes)) {
    return;
  }
  size_t total = 0;
  if (!computeOffsets(planes, &mOffsets, &total)) {
    return;
  }
  mBacking = std::make_shared<CpuPixelBufferBacking>();
  mBacking->bytes.resize(total);
  mLayout = planes;
  mInfo.width = width;
  mInfo.height = height;
  mInfo.format = format;
  mInfo.storage = PixelBufferStorageType::Cpu;
  mInfo.capabilities = PixelBufferStorageCapability::CpuRead |
                       PixelBufferStorageCapability::CpuWrite;
}

CpuPixelBufferStorage::CpuPixelBufferStorage(const PixelFormat format, const int width,
    const int height, std::shared_ptr<CpuPixelBufferBacking> backing,
    CpuPixelBufferRecycle recycle)
  : mBacking(std::move(backing)),
    mRecycle(std::move(recycle)) {
  std::vector<PixelBufferPlaneLayout> layouts;
  if (mBacking == nullptr || !makeDefaultLayout(format, width, height, &layouts)) {
    mBacking.reset();
    return;
  }
  size_t total = 0;
  if (!computeOffsets(layouts, &mOffsets, &total) || mBacking->bytes.size() < total) {
    mBacking.reset();
    return;
  }
  mLayout = std::move(layouts);
  mInfo.width = width;
  mInfo.height = height;
  mInfo.format = format;
  mInfo.storage = PixelBufferStorageType::Cpu;
  mInfo.capabilities = PixelBufferStorageCapability::CpuRead |
                       PixelBufferStorageCapability::CpuWrite;
}

CpuPixelBufferStorage::~CpuPixelBufferStorage() {
  release();
}

std::shared_ptr<CpuPixelBufferStorage> CpuPixelBufferStorage::create(const PixelFormat format,
    const int width, const int height) {
  std::vector<PixelBufferPlaneLayout> layouts;
  if (!makeDefaultLayout(format, width, height, &layouts)) {
    return nullptr;
  }
  auto storage = std::make_shared<CpuPixelBufferStorage>(format, width, height, layouts);
  return storage->info().format == format ? storage : nullptr;
}

std::shared_ptr<CpuPixelBufferStorage> CpuPixelBufferStorage::create(const PixelFormat format,
    const int width, const int height, const std::vector<PixelBufferPlaneLayout>& planes) {
  if (!validateLayout(format, width, height, planes)) {
    return nullptr;
  }
  auto storage = std::make_shared<CpuPixelBufferStorage>(format, width, height, planes);
  return storage->info().format == format ? storage : nullptr;
}

const PixelBufferInfo& CpuPixelBufferStorage::info() const {
  return mInfo;
}

bool CpuPixelBufferStorage::lock(const PixelBufferLockMode mode, PixelBufferPlane* planes,
    uint32_t* planeCount) {
  if (planes == nullptr || planeCount == nullptr || mBacking == nullptr || mLayout.empty()) {
    return false;
  }
  switch (mode) {
    case PixelBufferLockMode::Read:
    case PixelBufferLockMode::Write:
    case PixelBufferLockMode::ReadWrite:
      break;
    default:
      return false;
  }
  bool expected = false;
  if (!mLocked.compare_exchange_strong(expected, true, std::memory_order_acquire,
        std::memory_order_relaxed)) {
    return false;
  }
  if (mBacking == nullptr) {
    mLocked.store(false, std::memory_order_release);
    return false;
  }
  *planeCount = static_cast<uint32_t>(mLayout.size());
  for (size_t index = 0; index < mLayout.size(); ++index) {
    planes[index] = { mBacking->bytes.data() + mOffsets[index], mLayout[index].rowBytes,
      mLayout[index].width, mLayout[index].height };
  }
  return true;
}

void CpuPixelBufferStorage::unlock() {
  mLocked.store(false, std::memory_order_release);
}

void CpuPixelBufferStorage::setReleaseCallback(std::function<void()> callback) {
  mReleaseCallback = std::move(callback);
}

void CpuPixelBufferStorage::release() {
  auto backing = std::move(mBacking);
  auto recycle = std::move(mRecycle);
  auto callback = std::move(mReleaseCallback);
  // The handle's memory is gone after this call; a later lock reports false rather than touching
  // memory a pool may already have handed to another frame.
  if (backing != nullptr && recycle) {
    recycle(std::move(backing));
  }
  if (callback) {
    callback();
  }
}

} // namespace coral
