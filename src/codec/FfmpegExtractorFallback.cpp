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

#include <coral/codec/AudioFileReader.h>
#include <coral/codec/MediaCodecFactory.h>
#include <coral/codec/MediaExtractor.h>
#include <coral/codec/MediaMuxer.h>

#include <memory>

namespace coral {

/**
 * The FFmpeg-backed factories of a build without the FFmpeg module.
 *
 * <p>`ProgressiveMediaSource` asks for the extractor factory when it sees an MPEG program stream,
 * because the platform path of a `.mpg` is FFmpeg's demuxer, and the Linux platform codec backend
 * asks for every FFmpeg factory. A build without `ffcodec` still has to link those calls: the
 * module's own extractors and the common codecs remain the fallback, so the factories simply
 * report that they are unavailable.
 */
std::unique_ptr<ExtractorFactory> CreateFfmpegExtractorFactory() { return nullptr; }

std::unique_ptr<AudioCodecFactory> CreateFfmpegAudioCodecFactory() { return nullptr; }

std::unique_ptr<VideoCodecFactory> CreateFfmpegVideoCodecFactory() { return nullptr; }

std::unique_ptr<VideoCodecFactory> CreateFfmpegPlatformVideoCodecFactory() { return nullptr; }

std::unique_ptr<MediaMuxerFactory> CreateFfmpegMuxerFactory() { return nullptr; }

std::unique_ptr<AudioFileReader> CreateFfmpegAudioFileReader(const std::string& inputUrl) {
  static_cast<void>(inputUrl);
  return nullptr;
}

} // namespace coral
