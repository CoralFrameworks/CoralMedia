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

#ifndef CORAL_CODEC_LINUX_PLATFORM_CODEC_H
#define CORAL_CODEC_LINUX_PLATFORM_CODEC_H

#include <coral/codec/MediaCodecFactory.h>
#include <coral/codec/MediaExtractor.h>
#include <coral/codec/MediaMuxer.h>
#include <coral/codec/AudioFileReader.h>

#include <memory>
#include <string>

namespace coral::linux_platform {

/**
 * The Linux platform codec backend.
 *
 * Linux has no operating-system media codec API comparable to Media Foundation or VideoToolbox.
 * FFmpeg is the platform backend there: libavcodec provides the codecs, libavformat the containers,
 * and its VAAPI/QSV/NVENC wrappers the hardware paths. The FFmpeg implementations live in the
 * optional `ffcodec` module, so this layer only asks the FFmpeg factories for the objects and keeps
 * the built-in factory contract. A build without FFmpeg has no platform codecs and these helpers
 * return nullptr, which leaves the common software and container code as the only path.
 */

[[nodiscard]] bool isAudioCodecSupported(AudioFormatType formatType, bool decoder);

std::unique_ptr<AudioDecoder> createAudioDecoder(const std::string& mimeType, bool outputFloat);

std::unique_ptr<AudioEncoder> createAudioEncoder(AudioFormatType formatType,
    CodecManufacturer manufacturer);

[[nodiscard]] bool isVideoCodecSupported(VideoCodecType formatType, bool decoder);

std::unique_ptr<VideoDecoder> createVideoDecoder(VideoCodecType formatType,
    CodecManufacturer manufacturer, bool secure);

std::unique_ptr<VideoEncoder> createVideoEncoder(VideoCodecType formatType,
    CodecManufacturer manufacturer, const std::shared_ptr<SurfaceHolder>& surfaceHolder);

std::shared_ptr<AVMediaExtractor> createExtractor(const std::string& url, bool platform);

std::shared_ptr<AVMediaExtractor> createInputExtractor(const std::string& url);

std::unique_ptr<MediaMuxerFactory> createMuxerFactory();

std::unique_ptr<AudioFileReader> createAudioFileReader(const std::string& url);

} // namespace coral::linux_platform

#endif // CORAL_CODEC_LINUX_PLATFORM_CODEC_H
