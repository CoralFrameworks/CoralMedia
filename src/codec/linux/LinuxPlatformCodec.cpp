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

#include "LinuxPlatformCodec.h"

namespace coral::linux_platform {

bool isAudioCodecSupported(const AudioFormatType formatType, const bool decoder) {
  if (auto factory = CreateFfmpegAudioCodecFactory()) {
    return factory->isSupportedCodec(formatType, decoder);
  }
  return false;
}

std::unique_ptr<AudioDecoder> createAudioDecoder(const std::string& mimeType,
    const bool outputFloat) {
  if (auto factory = CreateFfmpegAudioCodecFactory()) {
    return factory->createDecoder(mimeType, outputFloat);
  }
  return nullptr;
}

std::unique_ptr<AudioEncoder> createAudioEncoder(const AudioFormatType formatType,
    const CodecManufacturer manufacturer) {
  if (auto factory = CreateFfmpegAudioCodecFactory()) {
    if (!factory->isSupportedCodec(formatType, false)) {
      return nullptr;
    }
    // Audio encoding on Linux is the FFmpeg software encoder. A hardware request (the AAC codec is
    // classified as hardware by the shared codec utilities) is served by the same software codec
    // instead of failing, like the platform audio encoders of the other platforms ignore the
    // manufacturer.
    static_cast<void>(manufacturer);
    return factory->createEncoder(formatType, CodecManufacturer::kSoftware);
  }
  return nullptr;
}

bool isVideoCodecSupported(const VideoCodecType formatType, const bool decoder) {
  if (auto platformFactory = CreateFfmpegPlatformVideoCodecFactory()) {
    if (platformFactory->isSupportedCodec(formatType, decoder)) {
      return true;
    }
  }
  if (auto softwareFactory = CreateFfmpegVideoCodecFactory()) {
    return softwareFactory->isSupportedCodec(formatType, decoder);
  }
  return false;
}

std::unique_ptr<VideoDecoder> createVideoDecoder(const VideoCodecType formatType,
    const CodecManufacturer manufacturer, const bool secure) {
  if (secure) {
    // FFmpeg has no protected decoder on Linux; returning null keeps the caller from treating
    // ciphertext as clear samples.
    return nullptr;
  }
  if (manufacturer == CodecManufacturer::kHardware) {
    if (auto platformFactory = CreateFfmpegPlatformVideoCodecFactory()) {
      if (platformFactory->isSupportedCodec(formatType, true)) {
        if (auto decoder = platformFactory->createVideoDecoder(formatType, manufacturer, false)) {
          return decoder;
        }
      }
    }
  }
  if (auto softwareFactory = CreateFfmpegVideoCodecFactory()) {
    if (softwareFactory->isSupportedCodec(formatType, true)) {
      return softwareFactory->createVideoDecoder(formatType, manufacturer, false);
    }
  }
  return nullptr;
}

std::unique_ptr<VideoEncoder> createVideoEncoder(const VideoCodecType formatType,
    const CodecManufacturer manufacturer, const std::shared_ptr<SurfaceHolder>& surfaceHolder) {
  if (manufacturer == CodecManufacturer::kHardware) {
    if (auto platformFactory = CreateFfmpegPlatformVideoCodecFactory()) {
      if (platformFactory->isSupportedCodec(formatType, false)) {
        if (auto encoder = platformFactory->createVideoEncoder(formatType, manufacturer,
                surfaceHolder)) {
          return encoder;
        }
      }
    }
  }
  if (auto softwareFactory = CreateFfmpegVideoCodecFactory()) {
    if (softwareFactory->isSupportedCodec(formatType, false)) {
      // The software factory never creates the hardware wrappers. A hardware request that the
      // platform factory could not serve falls back to the software encoder, as on Windows.
      return softwareFactory->createVideoEncoder(formatType, CodecManufacturer::kSoftware,
          surfaceHolder);
    }
  }
  return nullptr;
}

std::shared_ptr<AVMediaExtractor> createExtractor(const std::string& url, const bool platform) {
  if (auto factory = CreateFfmpegExtractorFactory()) {
    return factory->createExtractor(url, platform);
  }
  return nullptr;
}

std::shared_ptr<AVMediaExtractor> createInputExtractor(const std::string& url) {
  if (auto factory = CreateFfmpegExtractorFactory()) {
    return factory->createInputExtractor(url);
  }
  return nullptr;
}

std::unique_ptr<MediaMuxerFactory> createMuxerFactory() {
  return CreateFfmpegMuxerFactory();
}

std::unique_ptr<AudioFileReader> createAudioFileReader(const std::string& url) {
  return CreateFfmpegAudioFileReader(url);
}

} // namespace coral::linux_platform
