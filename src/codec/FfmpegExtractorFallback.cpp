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

#include <coral/codec/MediaExtractor.h>

#include <memory>

namespace coral {

/**
 * The FFmpeg extractor factory of a build without the FFmpeg module.
 *
 * <p>`ProgressiveMediaSource` asks for the factory when it sees an MPEG program stream, because the
 * platform path of a `.mpg` is FFmpeg's demuxer. A build without `ffcodec` (for example the macOS
 * build before its FFmpeg package exists) still has to link that call, and the module's own
 * `MpegPsExtractor` remains the fallback, so the factory simply reports that it is unavailable.
 */
std::unique_ptr<ExtractorFactory> CreateFfmpegExtractorFactory() {
  return nullptr;
}

} // namespace coral
