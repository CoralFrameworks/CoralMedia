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

#include <coral/ffcodec/FfmpegPlatformVideoCodecFactory.h>

#include <coral/ffcodec/FfmpegVideoDecoder.h>
#include <coral/ffcodec/FfmpegVideoEncoder.h>

#include "private/ffcodec/FfmpegCodecSupport.h"

#include <minilog/log.h>

namespace coral {

FfmpegPlatformVideoCodecFactory::FfmpegPlatformVideoCodecFactory() = default;

FfmpegPlatformVideoCodecFactory::~FfmpegPlatformVideoCodecFactory() = default;

bool FfmpegPlatformVideoCodecFactory::isSupportedCodec(const VideoCodecType codecType,
    const bool decoder) {
  return decoder ? ffmpeg_detail::isHardwareDecoderAvailable(codecType)
                 : ffmpeg_detail::isHardwareEncoderAvailable(codecType);
}

std::unique_ptr<VideoDecoder> FfmpegPlatformVideoCodecFactory::createVideoDecoder(
    const VideoCodecType codecType, const CodecManufacturer manufacturer, const bool secure) {
  if (secure) {
    // The Linux FFmpeg path has no protected decoder; keep the builtin factory's answer (null on
    // this platform) instead of returning a decoder that would treat ciphertext as clear samples.
    auto platform = CreateBuiltinVideoCodecFactory();
    return platform != nullptr ? platform->createVideoDecoder(codecType, manufacturer, true)
                               : nullptr;
  }
  if (!ffmpeg_detail::isHardwareDecoderAvailable(codecType)) {
    return nullptr;
  }
  // The decoder probes VAAPI/CUDA itself and copies the frame back to system memory; it still
  // falls back to the software decoder if the stream's profile is not implemented by the device.
  return std::make_unique<FfmpegVideoDecoder>(true);
}

std::unique_ptr<VideoEncoder> FfmpegPlatformVideoCodecFactory::createVideoEncoder(
    const VideoCodecType codecType, const CodecManufacturer manufacturer,
    const std::shared_ptr<SurfaceHolder>& surfaceHolder) {
  static_cast<void>(surfaceHolder);
  if (manufacturer != CodecManufacturer::kHardware) {
    // A software request belongs to FfmpegVideoCodecFactory; this factory only owns the platform
    // (hardware) path, matching the builtin factories on the other platforms.
    return nullptr;
  }
  if (!ffmpeg_detail::isHardwareEncoderAvailable(codecType)) {
    MINILOG_WARN("FFmpeg platform video encoder for codec {} is unavailable on this machine",
        static_cast<int>(codecType));
    return nullptr;
  }
  // The encoder selects NVENC/VAAPI/QSV again when it configures; that keeps the device and the
  // encoder name on the same code path as the capability probe.
  return std::make_unique<FfmpegVideoEncoder>(true);
}

std::string FfmpegPlatformVideoCodecFactory::backendName() {
  return ffmpeg_detail::hardwareBackendName();
}

std::unique_ptr<VideoCodecFactory> CreateFfmpegPlatformVideoCodecFactory() {
  return std::make_unique<FfmpegPlatformVideoCodecFactory>();
}

} // namespace coral
