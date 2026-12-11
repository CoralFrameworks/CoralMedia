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

#ifndef CORAL_CODEC_FFMPEG_PLATFORM_VIDEO_CODEC_FACTORY_H
#define CORAL_CODEC_FFMPEG_PLATFORM_VIDEO_CODEC_FACTORY_H

#include <coral/codec/MediaCodecFactory.h>

#include <memory>
#include <string>

namespace coral {

/**
 * The FFmpeg-backed "platform codec" factory for Linux.
 *
 * Windows enumerates Media Foundation transforms and Apple enumerates VideoToolbox sessions; on
 * Linux the platform hardware path is FFmpeg's own VAAPI/NVDEC/NVENC/QSV support. This factory asks
 * the same question the capability probe asks the builtin factory on the other platforms: is the
 * codec available in hardware on this machine?
 *
 * The answer combines two checks. The linked libavcodec must contain the hardware codec (the FFmpeg
 * package enables VAAPI/QSV/NVENC encoders and the NVDEC/VAAPI decoders), and the corresponding
 * device must open. For NVENC a tiny encoder session is also initialized, because a GPU generation
 * that lacks AV1 encoding would otherwise be reported as capable.
 *
 * This factory exposes only the hardware codecs; the software fallback stays in
 * FfmpegVideoCodecFactory. It is the Linux counterpart of CreateBuiltinVideoCodecFactory(), and the
 * application's CapabilityProbe selects it there.
 */
class FfmpegPlatformVideoCodecFactory final : public VideoCodecFactory {
 public:
  FfmpegPlatformVideoCodecFactory();
  ~FfmpegPlatformVideoCodecFactory() override;

  bool isSupportedCodec(VideoCodecType codecType, bool decoder) override;

  std::unique_ptr<VideoDecoder>
  createVideoDecoder(VideoCodecType codecType, CodecManufacturer manufacturer,
      bool secure) override;

  std::unique_ptr<VideoEncoder>
  createVideoEncoder(VideoCodecType codecType, CodecManufacturer manufacturer,
      const std::shared_ptr<SurfaceHolder>& surfaceHolder) override;

  /** The accelerator names the host provides ("VAAPI", "NVDEC/NVENC", "QSV" or "FFmpeg"). */
  [[nodiscard]] static std::string backendName();
};

/** Creates the FFmpeg hardware platform factory (Linux). */
std::unique_ptr<VideoCodecFactory> CreateFfmpegPlatformVideoCodecFactory();

} // namespace coral

#endif // CORAL_CODEC_FFMPEG_PLATFORM_VIDEO_CODEC_FACTORY_H
