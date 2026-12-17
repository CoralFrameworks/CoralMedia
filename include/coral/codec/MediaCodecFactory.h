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

#ifndef CORAL_CODEC_MEDIA_CODEC_FACTORY_H
#define CORAL_CODEC_MEDIA_CODEC_FACTORY_H

#include <coral/codec/MediaCodec.h>
#include <coral/codec/CodecTypes.h>

#include <memory>

namespace coral {

/**
 * The factory for creating AudioDecoder/AudioEncoder
 */
class AudioCodecFactory {
public:
  virtual ~AudioCodecFactory() = default;

  /**
   * Whether supports the AudioFormatType
   */
  virtual bool isSupportedCodec(AudioFormatType formatType, bool decoder) = 0;

  /**
   * Creates an AudioDecoder with the mimeType
   *
   * @param mimeType the mimeType
   * @param outputFloat Whether the AudioDecoder is output float PCM data.
   *
   * @return a newly AudioDecoder
   */
  virtual std::unique_ptr<AudioDecoder>
  createDecoder(const std::string& mimeType, bool outputFloat) = 0;

  /**
   * Creates an AudioEncoder
   *
   * @param formatType  The audio format type
   * @param manufacturer The codec manufacturer
   * @return a newly AudioEncoder, nullptr if failure.
   */
  virtual std::unique_ptr<AudioEncoder>
  createEncoder(AudioFormatType formatType, CodecManufacturer manufacturer) = 0;
};

/**
 * Creates a new factory that can create the built-in types of audio decoders.
 */
std::unique_ptr<AudioCodecFactory> CreateBuiltinAudioCodecFactory();

/**
 * Creates the factory of the FFmpeg-backed audio codecs, or null when the build has no FFmpeg.
 *
 * <p>On Linux the FFmpeg codecs are the platform backend: the built-in factory delegates to this
 * factory when the framework is configured with FFmpeg. The factory only creates software codecs;
 * a hardware request is the caller's way of selecting the platform factory, which for audio is the
 * same software encoder on a platform without a hardware audio codec API.
 */
std::unique_ptr<AudioCodecFactory> CreateFfmpegAudioCodecFactory();

//----------------------------------------------------------------------------------------------------------------------

/**
 * The factory for creating VideoCodec
 */
class VideoCodecFactory {
public:
  virtual ~VideoCodecFactory() = default;

  /**
   * Whether supports the VideoCodecType
   */
  virtual bool isSupportedCodec(VideoCodecType formatType, bool decoder) = 0;

  /**
   * Whether an encoder for @p formatType can preserve an alpha channel.
   *
   * The platform video encoders that cannot carry alpha return false, so an export can reject an
   * HEVC-with-alpha preset before it opens an output file.
   */
  virtual bool supportsAlphaEncoding(VideoCodecType formatType) {
    static_cast<void>(formatType);
    return false;
  }

  /**
   * Creates a new VideoDecoder.
   *
   * @param secure True when the decoder must consume a platform CryptoConfig. A factory that has no
   *               protected decoder returns null instead of a decoder that would read ciphertext as
   *               clear samples.
   */
  virtual std::unique_ptr<VideoDecoder>
  createVideoDecoder(VideoCodecType formatType, CodecManufacturer manufacturer,
      bool secure = false) = 0;

  /**
   * Creates a new VideoEncoder
   */
  virtual std::unique_ptr<VideoEncoder>
  createVideoEncoder(VideoCodecType formatType,
      CodecManufacturer manufacturer,
      const std::shared_ptr<SurfaceHolder> &surfaceHolder) = 0;
};

/**
 * Creates a new factory that can create the built-in types of VideoCodec
 */
std::unique_ptr<VideoCodecFactory> CreateBuiltinVideoCodecFactory();

/**
 * Creates the factory of the FFmpeg-backed software video codecs, or null when the build has no
 * FFmpeg.
 */
std::unique_ptr<VideoCodecFactory> CreateFfmpegVideoCodecFactory();

/**
 * Creates the factory of the FFmpeg-backed hardware video codecs (VAAPI/QSV/NVENC on Linux), or
 * null when the build has no FFmpeg. It is the Linux counterpart of the platform video codec
 * factories of the other platforms.
 */
std::unique_ptr<VideoCodecFactory> CreateFfmpegPlatformVideoCodecFactory();

} // namespace coral

#endif //CORAL_CODEC_MEDIA_CODEC_FACTORY_H
