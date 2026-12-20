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

#ifndef CORAL_MEDIA_PIXEL_BUFFER_H
#define CORAL_MEDIA_PIXEL_BUFFER_H

#include <coral/core/PixelBufferTypes.h>
#include <coral/media/ColorInfo.h>
#include <coral/media/Types.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace coral {

class PixelBuffer;
class SurfaceFrameSource;
using PixelBufferRef = std::shared_ptr<PixelBuffer>;

/**
 * Handle-level flags of a PixelBuffer.
 *
 * These mirror AVBuffer::Flags so that a decoded frame can carry the stream decisions (discard,
 * end of stream, key frame) without a separate sentinel pixel buffer. Values are bit-compatible
 * with the legacy flags on purpose; new code should always use PixelBufferFlags.
 */
enum class PixelBufferFlags : uint32_t {
  None = 0,
  KeyFrame = 1u << 0,
  CodecConfig = 1u << 1,
  EndOfStream = 1u << 2,
  FirstSample = 1u << 27,
  HasSupplementalData = 1u << 28,
  LastSample = 1u << 29,
  Discard = 1u << 30,
};

constexpr PixelBufferFlags operator|(const PixelBufferFlags a, const PixelBufferFlags b) {
  return static_cast<PixelBufferFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

constexpr PixelBufferFlags operator&(const PixelBufferFlags a, const PixelBufferFlags b) {
  return static_cast<PixelBufferFlags>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

constexpr bool hasPixelBufferFlag(const PixelBufferFlags value, const PixelBufferFlags wanted) {
  return (static_cast<uint32_t>(value) & static_cast<uint32_t>(wanted)) ==
         static_cast<uint32_t>(wanted);
}

/** Backend-neutral metadata of one PixelBuffer. */
struct PixelBufferInfo {
  int width = 0;
  int height = 0;
  PixelFormat format = PixelFormat::kFormatInvalid;
  PixelBufferStorageType storage = PixelBufferStorageType::Cpu;
  PixelBufferStorageCapability capabilities = PixelBufferStorageCapability::CpuRead;
  ColorInfo color;
  int rotationDegrees = 0;
  int64_t timeUs = 0;
  int64_t durationUs = 0;
  PixelBufferFlags flags = PixelBufferFlags::None;
  /** Number of decoded output buffers skipped immediately before this frame. */
  int skippedOutputBufferCount = 0;
};

/** A CPU mapping of one plane while a PixelBuffer is locked. */
struct PixelBufferPlane {
  uint8_t* data = nullptr;
  int rowBytes = 0;
  int width = 0;
  int height = 0;
};

/** The layout of one plane passed to the parameterised CPU storage. */
struct PixelBufferPlaneLayout {
  int rowBytes = 0;
  int width = 0;
  int height = 0;
};

enum class PixelBufferLockMode : uint8_t {
  Read,
  Write,
  ReadWrite,
};

/**
 * The storage of a PixelBuffer.
 *
 * A CPU storage locks its planes; a platform storage imports a native texture/buffer into the effect
 * backend and reports the operation through a SyncToken in a later phase. The handle never exposes a
 * platform type in this interface.
 */
class PixelBufferStorage {
public:
  virtual ~PixelBufferStorage() = default;

  [[nodiscard]] virtual const PixelBufferInfo& info() const = 0;

  /** Locks CPU-readable/writeable planes. A texture storage returns false. */
  virtual bool lock(PixelBufferLockMode mode, PixelBufferPlane* planes, uint32_t* planeCount) = 0;
  virtual void unlock() = 0;

  /**
   * Returns an opaque native handle. `kind` is a platform-defined value owned by the platform layer;
   * the generic media layer only forwards it.
   */
  virtual bool nativeHandle(PixelBufferNativeHandleKind kind, void** handle,
    uint32_t* subresource) const {
    static_cast<void>(kind);
    static_cast<void>(handle);
    static_cast<void>(subresource);
    return false;
  }

  /** Gives the storage back to its producer, if the producer has a recycle callback. */
  virtual void release() {
  }

  /** Acquires the backend's cross-API keyed mutex, if the storage has one. */
  virtual bool acquireKeyedMutex(uint64_t key, uint32_t timeoutMilliseconds) {
    static_cast<void>(key);
    static_cast<void>(timeoutMilliseconds);
    return false;
  }

  virtual void releaseKeyedMutex(uint64_t key) {
    static_cast<void>(key);
  }
};

/**
 * A reference-counted pixel buffer handle.
 *
 * This is the CVPixelBuffer-shaped object: callers pass the handle, not a concrete I420/NV12/texture
 * class. The storage behind it may be CPU memory, a D3D11/Metal/GL texture or a native surface buffer.
 */
class PixelBuffer final : public std::enable_shared_from_this<PixelBuffer> {
public:
  static PixelBufferRef create(std::shared_ptr<PixelBufferStorage> storage);

  /**
   * Allocates CPU storage with the tight row layout of @p format.
   *
   * Returns null for a non-CPU format (Surface) or for non-positive dimensions.
   */
  static PixelBufferRef createCpu(PixelFormat format, int width, int height);

  /** Allocates CPU storage with an explicit layout of one entry per plane. */
  static PixelBufferRef
  createCpu(PixelFormat format, int width, int height, const std::vector<PixelBufferPlaneLayout>& planes);

  /**
   * Creates a zero-size handle which carries only handle-level state, such as the end-of-stream
   * flag. Its storage exposes no pixels and no capabilities.
   */
  static PixelBufferRef createFlagsOnly();

  ~PixelBuffer();

  PixelBuffer(const PixelBuffer&) = delete;
  PixelBuffer& operator=(const PixelBuffer&) = delete;

  [[nodiscard]] const PixelBufferInfo& info() const;
  [[nodiscard]] const std::shared_ptr<PixelBufferStorage>& storage() const;

  /**
   * Creates another handle over the same storage with a copy of this handle's metadata.
   *
   * The pixels are shared without a copy; a consumer that needs a different time, color or flag
   * set (for example a writer shifting the timeline) modifies its own handle.
   */
  [[nodiscard]] PixelBufferRef cloneHandle() const;
  /** A shared owner of this handle; used by adapters that must keep the frame alive. */
  [[nodiscard]] PixelBufferRef sharedFromThis() const {
    return std::const_pointer_cast<PixelBuffer>(shared_from_this());
  }

  [[nodiscard]] int width() const;
  [[nodiscard]] int height() const;
  [[nodiscard]] PixelFormat format() const;
  [[nodiscard]] int64_t timeUs() const;
  [[nodiscard]] int64_t durationUs() const;

  /**
   * Handle-level metadata setters.
   *
   * A frame is published to its consumers before they read it; the metadata of a published handle
   * is not mutated concurrently with those readers. To change it for a new consumer, clone the
   * handle first (the storage is shared, the metadata is not).
   */
  void setTimeUs(int64_t timeUs);
  void setDurationUs(int64_t durationUs);
  void setColorInfo(const ColorInfo& color);
  void setRotationDegrees(int rotationDegrees);
  void setFlags(PixelBufferFlags flags);
  void addFlag(PixelBufferFlags flag);
  void setSkippedOutputBufferCount(int count);

  [[nodiscard]] PixelBufferFlags flags() const;
  [[nodiscard]] bool hasFlag(PixelBufferFlags flag) const;
  [[nodiscard]] bool isEndOfStream() const;
  [[nodiscard]] bool isDiscard() const;
  [[nodiscard]] bool isKeyFrame() const;
  [[nodiscard]] bool isFirstSample() const;
  [[nodiscard]] bool isLastSample() const;
  [[nodiscard]] bool isCodecConfig() const;
  [[nodiscard]] bool hasSupplementalData() const;
  [[nodiscard]] int skippedOutputBufferCount() const;

  /**
   * An opaque ownership token kept alive for as long as this handle is alive.
   *
   * A decoder hands its frames a token that owns the decoder: a frame that outlives a decoder reset
   * keeps the decoder and its buffer pool alive until the frame is released. This is the frame-side
   * half of the decoder lease; it does not affect the pixels or the storage type.
   */
  void setKeepAlive(std::shared_ptr<void> keepAlive);
  [[nodiscard]] const std::shared_ptr<void>& keepAlive() const;

  /**
   * Attaches the surface queue a decoder-rendered frame must be taken from, for the Android
   * surface-output path. The pixels stay in the surface queue; this handle carries the link to it.
   */
  void setSurfaceFrameSource(std::shared_ptr<SurfaceFrameSource> source);
  [[nodiscard]] const std::shared_ptr<SurfaceFrameSource>& surfaceFrameSource() const;

  bool lock(PixelBufferLockMode mode, PixelBufferPlane* planes, uint32_t* planeCount);
  void unlock();
  bool nativeHandle(PixelBufferNativeHandleKind kind, void** handle, uint32_t* subresource) const;
  bool acquireKeyedMutex(uint64_t key, uint32_t timeoutMilliseconds);
  void releaseKeyedMutex(uint64_t key);

private:
  /**
   * Calls the storage's release hook once, when the last PixelBuffer handle that shares it is gone.
   *
   * The storage itself may still outlive that moment when a caller holds another shared_ptr to it,
   * which is why the hook is tied to the handles rather than to the storage object.
   */
  struct StorageRelease final {
    explicit StorageRelease(std::shared_ptr<PixelBufferStorage> value)
      : storage(std::move(value)) {
    }

    ~StorageRelease();
    /** Calls the storage hook once, when the last handle sharing it ends. */
    void release();
    std::shared_ptr<PixelBufferStorage> storage;
    std::atomic_bool released{ false };
  };

  explicit PixelBuffer(std::shared_ptr<PixelBufferStorage> storage,
    std::shared_ptr<StorageRelease> release = nullptr);

  std::shared_ptr<PixelBufferStorage> mStorage;
  /** The layout snapshot from create() plus this handle's own metadata. */
  PixelBufferInfo mInfo;
  std::shared_ptr<void> mKeepAlive;
  std::shared_ptr<SurfaceFrameSource> mSurfaceFrameSource;
  /** Destroyed before mStorage, so the release hook still sees a live storage object. */
  std::shared_ptr<StorageRelease> mReleaseGuard;
};

} // namespace coral

#endif // CORAL_MEDIA_PIXEL_BUFFER_H
