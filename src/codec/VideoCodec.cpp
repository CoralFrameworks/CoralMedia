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
#include <coral/codec/MediaCodecFactory.h>

#if defined(ANDROID) || defined(__ANDROID__)

#include "android/MediaCodecVideoDecoder.h"
#include "android/MediaCodecVideoEncoder.h"
#include "android/MediaCodecUtils.h"
#include "android/NativeVideoDecoder.h"
#include "android/NativeVideoEncoder.h"

#endif

#if defined(WINDOWS) || defined(WIN32)

#include "win/D3D11VAVideoDecoder.h"
#include "win/WmfHardwareVideoEncoder.h"
#include "win/WmfMediaUtils.h"
#include "win/WmfVideoDecoder.h"
#include "win/WmfVideoEncoder.h"

#endif

#if defined(__APPLE__)

#include "darwin/DarwinMediaUtils.h"
#include "darwin/DarwinVideoDecoder.h"
#include "darwin/DarwinVideoEncoder.h"

#endif

#if defined(__linux__) && !defined(__ANDROID__)

#include "linux/LinuxPlatformCodec.h"

#endif

#include <minilog/log.h>

namespace coral {

VideoDecoder::~VideoDecoder() = default;

VideoEncoder::~VideoEncoder() = default;

namespace {
/**
 * The default implementation of the VideoCodecFactory
 */
class VideoCodecFactoryImpl final : public VideoCodecFactory {
public:
  bool isSupportedCodec(VideoCodecType codecType, bool decoder) override;

  bool supportsAlphaEncoding(VideoCodecType formatType) override;

  std::unique_ptr<VideoDecoder>
  createVideoDecoder(VideoCodecType codecType, CodecManufacturer manufacturer,
      bool secure) override;

  std::unique_ptr<VideoEncoder>
  createVideoEncoder(VideoCodecType codecType,
      CodecManufacturer manufacturer,
      const std::shared_ptr<SurfaceHolder> &surfaceHolder) override;
};

bool VideoCodecFactoryImpl::isSupportedCodec(const VideoCodecType codecType, bool decoder) {
#if defined(WINDOWS) || defined(WIN32)
  // the media foundation platform must be started before the transforms can be enumerated.
  const WmfMediaScope mediaScope;
#endif
  if (decoder) {
#if defined(__APPLE__)
    // VideoToolbox provides the decoders of the platform.
    if (darwin::isVideoDecoderSupported(codecType)) {
      return true;
    }
#endif
#if defined(ANDROID) || defined(__ANDROID__)
    // android platform decoding supported
    if (MediaCodecUtils::supportVideoDecoding(codecType)) {
      return true;
    }
#endif
#if defined(WINDOWS) || defined(WIN32)
    // windows platform decoding supported. Asynchronous hardware decoders count as well, so the
    // probe sees the GPU codecs (NVDEC/AMF/Quick Sync) and not only the synchronous MFTs.
    GUID subType{};
    if (WmfMediaUtils::videoCodecTypeToSubtype(codecType, subType) &&
        WmfMediaUtils::isTransformAvailable(true, subType, true, true)) {
      return true;
    }
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    if (linux_platform::isVideoCodecSupported(codecType, true)) {
      return true;
    }
#endif
  } else {
#if defined(__APPLE__)
    // VideoToolbox provides the encoders of the platform.
    if (darwin::isVideoEncoderSupported(codecType)) {
      return true;
    }
#endif
#if defined(ANDROID) || defined(__ANDROID__)
    // android platform encoding supported
    if (MediaCodecUtils::supportVideoDecoding(codecType)) {
      return true;
    }
#endif
#if defined(WINDOWS) || defined(WIN32)
    // windows platform encoding supported. The GPU encoders (NVENC/AMF/Quick Sync) are asynchronous
    // hardware MFTs, so the probe has to include them: on a machine whose only AV1 encoder is the
    // GPU, a synchronous-only check reports AV1 as unsupported.
    GUID subType{};
    if (WmfMediaUtils::videoCodecTypeToSubtype(codecType, subType) &&
        WmfMediaUtils::isTransformAvailable(true, subType, false, true)) {
      return true;
    }
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    if (linux_platform::isVideoCodecSupported(codecType, false)) {
      return true;
    }
#endif
  }

  return false;
}

bool VideoCodecFactoryImpl::supportsAlphaEncoding(const VideoCodecType codecType) {
#if defined(__APPLE__)
  // VideoToolbox can encode the alpha channel of HEVC frames on Apple platforms.
  return codecType == VideoCodecType::kVideoCodecTypeHevc &&
         darwin::isVideoEncoderSupported(codecType);
#else
  static_cast<void>(codecType);
  return false;
#endif
}

std::unique_ptr<VideoDecoder>
VideoCodecFactoryImpl::createVideoDecoder(const VideoCodecType codecType,
    const CodecManufacturer manufacturer, const bool secure) {
  // checks if we don't support VideoCodecType
  if (!isSupportedCodec(codecType, true)) {
    return nullptr;
  }

#if defined(ANDROID) || defined(__ANDROID__)
  // android platform video decoder
  if (manufacturer == CodecManufacturer::kHardware) {
    if (MediaCodecUtils::supportVideoDecoding(codecType)) {
#if defined(CORAL_SUPPORTS_NDK_MEDIACODEC)
      return std::make_unique<NativeVideoDecoder>();
#endif // CORAL_SUPPORTS_NDK_MEDIACODEC
      return std::make_unique<MediaCodecVideoDecoder>();
    }
  }
#endif

#if defined(__APPLE__)
  // VideoToolbox is the video decoder of the platform. Its hardware accelerated decoder is
  // requested for both manufacturers: the software path is the fallback of the same session
  // when the platform cannot decode the stream in hardware.
  static_cast<void>(manufacturer);
  return std::make_unique<DarwinVideoDecoder>();
#endif

#if defined(WINDOWS) || defined(WIN32)
  // The D3D11VA decoder owns the decode pipeline and therefore the completion of its output
  // textures, which the Media Foundation transform cannot signal. It is the decoder the zero-copy
  // hardware surface path wants, and it falls back to the Media Foundation decoder internally when
  // the device or the stream is not supported, so the caller always gets a usable decoder.
  static_cast<void>(manufacturer);
  if (secure) {
    GUID subType{};
    if (WmfMediaUtils::videoCodecTypeToSubtype(codecType, subType) &&
        WmfMediaUtils::isTransformAvailable(true, subType, true)) {
      return std::make_unique<WmfVideoDecoder>();
    }
    return nullptr;
  }
  if (D3D11VAVideoDecoder::isSupported(codecType)) {
    return std::make_unique<D3D11VAVideoDecoder>();
  }
  return std::make_unique<WmfVideoDecoder>();
#endif

#if defined(__linux__) && !defined(__ANDROID__)
  return linux_platform::createVideoDecoder(codecType, manufacturer, secure);
#endif

  return nullptr;
}

std::unique_ptr<VideoEncoder>
VideoCodecFactoryImpl::createVideoEncoder(const VideoCodecType codecType, const CodecManufacturer manufacturer,
    const std::shared_ptr<SurfaceHolder> &surfaceHolder) {
  // checks if we don't support VideoCodecType
  if (!isSupportedCodec(codecType, false)) {
    return nullptr;
  }

#if defined(ANDROID) || defined(__ANDROID__)
  // android platform video encoder
  if (manufacturer == CodecManufacturer::kHardware) {
    if (MediaCodecUtils::supportVideoEncoding(codecType)) {
      // AMediaCodec can't create an input surface object, only ANativeWindow available.
      // A null holder is the input buffer path, where the encoder takes the frames itself.
      if (surfaceHolder == nullptr || surfaceHolder->surfaceType() == SurfaceHolder::kNativeWindow) {
#if defined(CORAL_SUPPORTS_NDK_MEDIACODEC)
        return std::make_unique<NativeVideoEncoder>(surfaceHolder);
#endif
      }
      return std::make_unique<MediaCodecVideoEncoder>(surfaceHolder);
    }
  }
#endif

#if defined(__APPLE__)
  // VideoToolbox takes its frames through queueInputBuffer, including zero-copy frames whose
  // pixel buffer a D3D11-backed PixelBuffer carries, so the Android style input SurfaceHolder is not
  // used: the encoder is created the same way for both manufacturers.
  static_cast<void>(surfaceHolder);
  static_cast<void>(manufacturer);
  return std::make_unique<DarwinVideoEncoder>(codecType);
#endif

#if defined(WINDOWS) || defined(WIN32)
  // SurfaceHolder describes an encoder that creates an input Surface (Android MediaCodec). The
  // Windows hardware MFT does not: its GPU device is supplied to configure() as a
  // HardwareVideoSurface, so the holder is legitimately empty here.
  static_cast<void>(surfaceHolder);
  if (manufacturer == CodecManufacturer::kHardware) {
    if (WmfHardwareVideoEncoder::isSupported(codecType)) {
      return std::make_unique<WmfHardwareVideoEncoder>(codecType);
    }
    return nullptr;
  }
  return std::make_unique<WmfVideoEncoder>(codecType);
#endif

#if defined(__linux__) && !defined(__ANDROID__)
  return linux_platform::createVideoEncoder(codecType, manufacturer, surfaceHolder);
#endif

  return nullptr;
}

} // namespace anonymous

std::unique_ptr<VideoCodecFactory> CreateBuiltinVideoCodecFactory() {
  return std::make_unique<VideoCodecFactoryImpl>();
}

} // namespace coral
