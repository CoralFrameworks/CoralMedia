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

#include <coral/ffcodec/FfmpegVideoCodecFactory.h>

#include <coral/ffcodec/FfmpegVideoDecoder.h>
#include <coral/ffcodec/FfmpegVideoEncoder.h>

#include "private/ffcodec/FfmpegCodecSupport.h"

namespace coral {

FfmpegVideoCodecFactory::FfmpegVideoCodecFactory() = default;

FfmpegVideoCodecFactory::~FfmpegVideoCodecFactory() = default;

bool FfmpegVideoCodecFactory::isSupportedCodec(const VideoCodecType codecType, bool decoder) {
  // This factory is the software path. A package may contain H.264/HEVC hardware encoders without
  // a CPU encoder; reporting those hardware wrappers as software would let the launcher promise an
  // encoder that the software factory cannot create. The Linux package adds OpenH264/Kvazaar (or a
  // replacement package may add libx264/libx265), which this probe only reports when a CPU encoder
  // is actually registered. The hardware codecs are reported by FfmpegPlatformVideoCodecFactory.
  //
  // FFmpeg has no Dolby Vision decoder. Mapping the mime type to HEVC would decode only a base
  // layer, and a profile 5 file has none (the result would be a green/purple picture). Reporting
  // the codec unsupported keeps the platform decoder as the only path instead of creating a
  // fallback decoder that fails in init with "codec id is none".
  return decoder ? ffmpeg_detail::isSoftwareDecoderAvailable(codecType)
                 : ffmpeg_detail::isSoftwareEncoderAvailable(codecType);
}

std::unique_ptr<VideoDecoder>
FfmpegVideoCodecFactory::createVideoDecoder(const VideoCodecType codecType,
    const CodecManufacturer manufacturer, const bool secure) {
  if (secure) {
    auto platform = CreateBuiltinVideoCodecFactory();
    return platform != nullptr
        ? platform->createVideoDecoder(codecType, manufacturer, true)
        : nullptr;
  }
  if (!isSupportedCodec(codecType, true)) {
    return {};
  }
  // Linux has no Coral platform decoder, so FFmpeg is also the hardware decoder there: hand it the
  // hardware request when the caller asked for one and let the decoder probe the accelerator. It
  // falls back to software internally when the device cannot be opened.
  bool preferHardware = false;
#if defined(__linux__)
  preferHardware = manufacturer == CodecManufacturer::kHardware;
#else
  static_cast<void>(manufacturer);
#endif
  return std::make_unique<FfmpegVideoDecoder>(preferHardware);
}

std::unique_ptr<VideoEncoder>
FfmpegVideoCodecFactory::createVideoEncoder(const VideoCodecType codecType, const CodecManufacturer manufacturer,
    std::shared_ptr<SurfaceHolder> const &surfaceHolder) {
  if (!isSupportedCodec(codecType, false) || manufacturer != CodecManufacturer::kSoftware) {
    return {};
  }
  return std::make_unique<FfmpegVideoEncoder>();
}

std::unique_ptr<VideoCodecFactory> CreateFfmpegVideoCodecFactory() {
  return std::make_unique<FfmpegVideoCodecFactory>();
}

} // namespace coral
