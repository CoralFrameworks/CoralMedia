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

#ifndef CORAL_CODEC_FFMPEG_CODEC_SUPPORT_H
#define CORAL_CODEC_FFMPEG_CODEC_SUPPORT_H

#include <coral/media/Types.h>

#include <string>

namespace coral::ffmpeg_detail {

/**
 * What the FFmpeg build and the host can do for one codec.
 *
 * The software answers only inspect the codec list of the linked libavcodec. The hardware answers
 * additionally open the VAAPI/CUDA/QSV device once and, for NVENC, try a tiny encoder session,
 * because an encoder being compiled in does not mean the installed GPU generation implements it.
 * The device result is cached, so the first hardware query is the expensive one.
 */
[[nodiscard]] bool isSoftwareDecoderAvailable(VideoCodecType codecType);

[[nodiscard]] bool isSoftwareEncoderAvailable(VideoCodecType codecType);

/**
 * The software encoder FFmpeg should use for @p codecType, or an empty string when no software
 * encoder is available. H.264 and HEVC can be supplied by the BSD-licensed OpenH264/Kvazaar
 * libraries in the Linux package, or by libx264/libx265 in a replacement package.
 */
[[nodiscard]] std::string selectSoftwareEncoder(VideoCodecType codecType);

[[nodiscard]] bool isHardwareDecoderAvailable(VideoCodecType codecType);

[[nodiscard]] bool isHardwareEncoderAvailable(VideoCodecType codecType);

/**
 * The hardware encoder FFmpeg should use for @p codecType on this machine, or an empty string when
 * no accelerator can encode it. The name is the FFmpeg encoder (for example "h264_nvenc"); the
 * caller still opens it, so a device that disappears between the probe and the encode fails there.
 */
[[nodiscard]] std::string selectHardwareEncoder(VideoCodecType codecType);

/** "VAAPI", "NVDEC/NVENC", "QSV" joined by " + ", or "FFmpeg" when no device is usable. */
[[nodiscard]] std::string hardwareBackendName();

} // namespace coral::ffmpeg_detail

#endif // CORAL_CODEC_FFMPEG_CODEC_SUPPORT_H
