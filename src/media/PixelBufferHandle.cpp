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

#include <coral/media/PixelBuffer.h>

#include <coral/media/PixelBufferCpu.h>

#include <algorithm>
#include <utility>

namespace coral {

namespace {

/** A pixel-less storage for the flags of a stream event (end of stream, discard). */
class FlagsOnlyPixelBufferStorage final : public PixelBufferStorage {
public:
  FlagsOnlyPixelBufferStorage() {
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

private:
  PixelBufferInfo mInfo;
};

} // namespace anonymous

PixelBufferRef PixelBuffer::createFlagsOnly() {
  return create(std::make_shared<FlagsOnlyPixelBufferStorage>());
}

PixelBufferRef PixelBuffer::create(std::shared_ptr<PixelBufferStorage> storage) {
  if (storage == nullptr) {
    return nullptr;
  }
  return PixelBufferRef(new PixelBuffer(std::move(storage)));
}

PixelBufferRef PixelBuffer::createCpu(const PixelFormat format, const int width,
    const int height) {
  auto storage = CpuPixelBufferStorage::create(format, width, height);
  if (storage == nullptr) {
    return nullptr;
  }
  auto buffer = create(storage);
  if (buffer != nullptr && (format == PixelFormat::kFormatBGRA ||
                            format == PixelFormat::kFormatRGBA)) {
    ColorInfo color;
    color.colorSpace = ColorInfo::SpaceType::kSpaceBT709;
    color.colorRange = ColorInfo::RangeType::kRangeLimited;
    color.colorTransfer = ColorInfo::TransferType::kTransferSDR;
    buffer->setColorInfo(color);
  }
  return buffer;
}

PixelBufferRef PixelBuffer::createCpu(const PixelFormat format, const int width,
    const int height, const std::vector<PixelBufferPlaneLayout>& planes) {
  auto storage = CpuPixelBufferStorage::create(format, width, height, planes);
  if (storage == nullptr) {
    return nullptr;
  }
  auto buffer = create(storage);
  if (buffer != nullptr && (format == PixelFormat::kFormatBGRA ||
                            format == PixelFormat::kFormatRGBA)) {
    ColorInfo color;
    color.colorSpace = ColorInfo::SpaceType::kSpaceBT709;
    color.colorRange = ColorInfo::RangeType::kRangeLimited;
    color.colorTransfer = ColorInfo::TransferType::kTransferSDR;
    buffer->setColorInfo(color);
  }
  return buffer;
}

PixelBuffer::StorageRelease::~StorageRelease() {
  release();
}

void PixelBuffer::StorageRelease::release() {
  if (storage != nullptr && !released.exchange(true, std::memory_order_acq_rel)) {
    storage->release();
  }
}

PixelBuffer::PixelBuffer(std::shared_ptr<PixelBufferStorage> storage,
    std::shared_ptr<StorageRelease> release)
  : mStorage(std::move(storage)),
    mInfo(mStorage->info()),
    mReleaseGuard(release != nullptr
                    ? std::move(release)
                    : std::make_shared<StorageRelease>(mStorage)) {
}

PixelBuffer::~PixelBuffer() = default;

const PixelBufferInfo& PixelBuffer::info() const {
  return mInfo;
}

const std::shared_ptr<PixelBufferStorage>& PixelBuffer::storage() const {
  return mStorage;
}

PixelBufferRef PixelBuffer::cloneHandle() const {
  auto clone = PixelBufferRef(new PixelBuffer(mStorage, mReleaseGuard));
  clone->mInfo = mInfo;
  clone->mKeepAlive = mKeepAlive;
  clone->mSurfaceFrameSource = mSurfaceFrameSource;
  return clone;
}

void PixelBuffer::setKeepAlive(std::shared_ptr<void> keepAlive) {
  mKeepAlive = std::move(keepAlive);
}

const std::shared_ptr<void>& PixelBuffer::keepAlive() const {
  return mKeepAlive;
}

void PixelBuffer::setSurfaceFrameSource(std::shared_ptr<SurfaceFrameSource> source) {
  mSurfaceFrameSource = std::move(source);
}

const std::shared_ptr<SurfaceFrameSource>& PixelBuffer::surfaceFrameSource() const {
  return mSurfaceFrameSource;
}

int PixelBuffer::width() const {
  return mInfo.width;
}

int PixelBuffer::height() const {
  return mInfo.height;
}

PixelFormat PixelBuffer::format() const {
  return mInfo.format;
}

int64_t PixelBuffer::timeUs() const {
  return mInfo.timeUs;
}

int64_t PixelBuffer::durationUs() const {
  return mInfo.durationUs;
}

void PixelBuffer::setTimeUs(const int64_t timeUs) {
  mInfo.timeUs = timeUs;
}

void PixelBuffer::setDurationUs(const int64_t durationUs) {
  mInfo.durationUs = durationUs;
}

void PixelBuffer::setColorInfo(const ColorInfo& color) {
  mInfo.color = color;
}

void PixelBuffer::setRotationDegrees(const int rotationDegrees) {
  mInfo.rotationDegrees = ((rotationDegrees % 360) + 360) % 360;
}

void PixelBuffer::setFlags(const PixelBufferFlags flags) {
  mInfo.flags = flags;
}

void PixelBuffer::addFlag(const PixelBufferFlags flag) {
  mInfo.flags = mInfo.flags | flag;
}

void PixelBuffer::setSkippedOutputBufferCount(const int count) {
  mInfo.skippedOutputBufferCount = count;
}

PixelBufferFlags PixelBuffer::flags() const {
  return mInfo.flags;
}

bool PixelBuffer::hasFlag(const PixelBufferFlags flag) const {
  return hasPixelBufferFlag(mInfo.flags, flag);
}

bool PixelBuffer::isEndOfStream() const {
  return hasFlag(PixelBufferFlags::EndOfStream);
}

bool PixelBuffer::isDiscard() const {
  return hasFlag(PixelBufferFlags::Discard);
}

bool PixelBuffer::isKeyFrame() const {
  return hasFlag(PixelBufferFlags::KeyFrame);
}

bool PixelBuffer::isFirstSample() const {
  return hasFlag(PixelBufferFlags::FirstSample);
}

bool PixelBuffer::isLastSample() const {
  return hasFlag(PixelBufferFlags::LastSample);
}

bool PixelBuffer::isCodecConfig() const {
  return hasFlag(PixelBufferFlags::CodecConfig);
}

bool PixelBuffer::hasSupplementalData() const {
  return hasFlag(PixelBufferFlags::HasSupplementalData);
}

int PixelBuffer::skippedOutputBufferCount() const {
  return mInfo.skippedOutputBufferCount;
}

bool PixelBuffer::lock(const PixelBufferLockMode mode, PixelBufferPlane* planes,
    uint32_t* planeCount) {
  return mStorage->lock(mode, planes, planeCount);
}

void PixelBuffer::unlock() {
  mStorage->unlock();
}

bool PixelBuffer::nativeHandle(const PixelBufferNativeHandleKind kind, void** handle,
    uint32_t* subresource) const {
  return mStorage->nativeHandle(kind, handle, subresource);
}

bool PixelBuffer::acquireKeyedMutex(const uint64_t key, const uint32_t timeoutMilliseconds) {
  return mStorage->acquireKeyedMutex(key, timeoutMilliseconds);
}

void PixelBuffer::releaseKeyedMutex(const uint64_t key) {
  mStorage->releaseKeyedMutex(key);
}

} // namespace coral
