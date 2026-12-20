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

#ifndef CORAL_CODEC_HARDWARE_VIDEO_H
#define CORAL_CODEC_HARDWARE_VIDEO_H

#include <coral/codec/MediaCodec.h>
#include <coral/media/PixelBuffer.h>

#include <cstdint>

namespace coral {

/**
 * A decode target that is a GPU instead of a window.
 *
 * The Windows decoder takes a `VideoSurface` to keep the API it shares with Android, where the surface is
 * the `SurfaceView` the decoder renders into. A GPU is the same idea one level lower: the decoder is asked
 * to allocate its output textures on {@link getNativeDevice} and hand them back, so the frames never pass
 * through a CPU buffer.
 *
 * A decoder that cannot honour it -- an old driver, a codec without a hardware path -- falls back to CPU
 * frames, which is why using this surface is a request rather than a promise.
 */
class HardwareVideoSurface : public VideoSurface {
public:
  /**
   * The device the decoder creates its output textures on, as an opaque platform handle.
   *
   * Windows: an `ID3D11Device*`. The decoder opens a Media Foundation device manager on it and asks the
   * MFT to draw into textures from that device's pool.
   *
   * macOS/iOS: an optional `id<MTLDevice>` (or null). VideoToolbox does not need a device to allocate its
   * `CVPixelBuffer`s -- they are `IOSurface` backed and any Metal device can wrap them -- so the device is
   * only a hint, and a surface whose `getNativeDevice()` is null still requests the zero-copy output.
   */
  [[nodiscard]] virtual void* getNativeDevice() const = 0;
};

} // namespace coral

#endif // CORAL_CODEC_HARDWARE_VIDEO_H
