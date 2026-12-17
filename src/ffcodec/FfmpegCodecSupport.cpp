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

#include "private/ffcodec/FfmpegCodecSupport.h"

#include "private/ffcodec/FfmpegUtils.h"

#include <minilog/log.h>

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace coral::ffmpeg_detail {
namespace {

AVCodecID codecIdFor(const VideoCodecType codecType) {
  switch (codecType) {
    case VideoCodecType::kVideoCodecTypeH263:
      return AV_CODEC_ID_H263;
    case VideoCodecType::kVideoCodecTypeH264:
      return AV_CODEC_ID_H264;
    case VideoCodecType::kVideoCodecTypeHevc:
      return AV_CODEC_ID_HEVC;
    case VideoCodecType::kVideoCodecTypeAV1:
      return AV_CODEC_ID_AV1;
    case VideoCodecType::kVideoCodecTypeMpeg2Video:
      return AV_CODEC_ID_MPEG2VIDEO;
    case VideoCodecType::kVideoCodecTypeMpeg4Video:
      return AV_CODEC_ID_MPEG4;
    case VideoCodecType::kVideoCodecTypeVP8:
      return AV_CODEC_ID_VP8;
    case VideoCodecType::kVideoCodecTypeVP9:
      return AV_CODEC_ID_VP9;
    case VideoCodecType::kVideoCodecTypeProRes:
      return AV_CODEC_ID_PRORES;
    case VideoCodecType::kVideoCodecTypeDolbyVision:
      // FFmpeg has no Dolby Vision decoder and the HEVC base layer of a profile 5 stream is not
      // usable, so the FFmpeg path reports it unsupported exactly like the software factory does.
      return AV_CODEC_ID_NONE;
    case VideoCodecType::kVideoCodecTypeInvalid:
    default:
      return AV_CODEC_ID_NONE;
  }
}

std::string lowerCase(std::string text) {
  for (char& character: text) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return text;
}

/** The encoder name FFmpeg uses for @p id with the backend suffix ("vaapi", "qsv", "nvenc"). */
std::string encoderName(const AVCodecID id, const char* suffix) {
  std::string base = avcodec_get_name(id);
  // FFmpeg names the MPEG-2 encoder components mpeg2_vaapi/mpeg2_qsv, not mpeg2video_*.
  if (id == AV_CODEC_ID_MPEG2VIDEO) base = "mpeg2";
  return base + "_" + suffix;
}

bool encoderExists(const std::string& name) {
  return avcodec_find_encoder_by_name(name.c_str()) != nullptr;
}

bool hasHardwareConfig(const AVCodec* decoder, const AVHWDeviceType type) {
  if (decoder == nullptr) return false;
  for (int index = 0;; ++index) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(decoder, index);
    if (config == nullptr) return false;
    if (config->device_type == type &&
        (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0) {
      return true;
    }
  }
}

bool hasHardwareConfigFor(const AVCodecID id, const AVHWDeviceType type) {
  if (id == AV_CODEC_ID_NONE) return false;
  // Ask every decoder registered for the codec, not only avcodec_find_decoder(): FFmpeg's default
  // AV1 decoder is libdav1d (no hw configs) while the native "av1" decoder is the one that exposes
  // the CUDA/VAAPI configurations. Any decoder with a matching device config makes the hardware
  // path possible.
  void* iterator = nullptr;
  while (const AVCodec* codec = av_codec_iterate(&iterator)) {
    if (codec->id != id || !av_codec_is_decoder(codec)) continue;
    if (hasHardwareConfig(codec, type)) return true;
  }
  return false;
}

/**
 * Finds a decoder/encoder that runs on the CPU. Hardware wrappers are excluded by their capability
 * flags: a package may contain h264_nvenc/h264_vaapi/h264_qsv and a software encoder such as
 * libopenh264. Reporting a hardware wrapper as "software" is what made the launcher promise an
 * encoder that did not exist.
 */
const AVCodec* findSoftwareCodec(const AVCodecID id, const bool encoder) {
  if (id == AV_CODEC_ID_NONE) return nullptr;
  if (!encoder && id == AV_CODEC_ID_AV1) {
    // FFmpeg 9's native AV1 decoder drives a hardware device only; libdav1d is the software decoder
    // (and the one SimpleVideoDecoder switches to when no device opens).
    if (const AVCodec* dav1d = avcodec_find_decoder_by_name("libdav1d")) return dav1d;
  }
  void* iterator = nullptr;
  const AVCodec* fallback = nullptr;
  while (const AVCodec* codec = av_codec_iterate(&iterator)) {
    if (codec->id != id) continue;
    if (encoder ? !av_codec_is_encoder(codec) : !av_codec_is_decoder(codec)) continue;
    if ((codec->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)) != 0) continue;
    if (fallback == nullptr) fallback = codec;
  }
  return fallback;
}

bool openDevice(const AVHWDeviceType type, const char* deviceName) {
  AVBufferRef* context = nullptr;
  const int result = av_hwdevice_ctx_create(&context, type, deviceName, nullptr, 0);
  if (context != nullptr) av_buffer_unref(&context);
  if (result < 0) {
    MINILOG_DEBUG("FFmpeg platform codecs: {} device is unavailable: {}",
        av_hwdevice_get_type_name(type), ffErrorString(result));
    return false;
  }
  return true;
}

/**
 * NVENC is compiled in with the FFmpeg build, but the installed GPU generation may not implement a
 * codec (AV1 needs Ada or newer, for example). Opening a tiny software-frame session is the cheap
 * way to ask the driver; the buffer is released immediately.
 */
bool nvencCanOpen(const AVCodec* codec) {
  if (codec == nullptr) return false;
  AVCodecContext* context = avcodec_alloc_context3(codec);
  if (context == nullptr) return false;
  // NVENC rejects a frame smaller than its minimum supported size ("Frame dimensions are less than
  // the minimum supported value"), so the probe uses a small-but-valid resolution.
  context->width = 320;
  context->height = 240;
  context->pix_fmt = AV_PIX_FMT_YUV420P;
  context->time_base = AVRational{ 1, 30 };
  context->framerate = AVRational{ 30, 1 };
  const int result = avcodec_open2(context, codec, nullptr);
  avcodec_free_context(&context);
  return result >= 0;
}

struct HardwareSupport {
  bool vaapi = false;
  bool cuda = false;
  bool qsv = false;
  std::string name = "FFmpeg";
};

HardwareSupport detectHardwareSupport() {
  HardwareSupport support;

  // The explicit software preference and CORAL_HW_DECODE=off must win over the probe; otherwise the
  // settings panel's "software decoding" option would not describe what playback does.
  if (std::getenv("CORAL_FORCE_FFMPEG_VIDEO") != nullptr) return support;
  std::string mode = "auto";
  if (const char* requested = std::getenv("CORAL_HW_DECODE");
      requested != nullptr && *requested != '\0') {
    mode = lowerCase(requested);
  }
  if (mode == "off" || mode == "none" || mode == "software" || mode == "0" ||
      mode == "vulkan") {
    return support;
  }

  // Only probe a backend that this libavcodec was built with. A check_lib build of FFmpeg may not
  // contain the encoder names the next package does, and av_hwdevice_ctx_create on an unbuilt
  // backend would just log an error.
  const bool vaapiBuilt = hasHardwareConfigFor(AV_CODEC_ID_H264, AV_HWDEVICE_TYPE_VAAPI) ||
                          encoderExists("h264_vaapi");
  const bool cudaBuilt = hasHardwareConfigFor(AV_CODEC_ID_H264, AV_HWDEVICE_TYPE_CUDA) ||
                         encoderExists("h264_nvenc");
  const bool qsvBuilt = encoderExists("h264_qsv") ||
                        avcodec_find_decoder_by_name("h264_qsv") != nullptr;

  const bool wantAuto = mode == "auto";
  const bool wantVaapi = wantAuto || mode == "vaapi";
  const bool wantCuda = wantAuto || mode == "cuda" || mode == "nvdec" || mode == "nvenc";
  const bool wantQsv = wantAuto || mode == "qsv";

  const char* configuredDevice = std::getenv("CORAL_HW_DEVICE");
  const char* deviceName = (configuredDevice != nullptr && *configuredDevice != '\0')
                               ? configuredDevice
                               : nullptr;

  if (wantVaapi && vaapiBuilt) {
    support.vaapi = openDevice(AV_HWDEVICE_TYPE_VAAPI, deviceName);
  }
  if (wantCuda && cudaBuilt) {
    support.cuda = openDevice(AV_HWDEVICE_TYPE_CUDA, deviceName);
  }
  if (wantQsv && qsvBuilt) {
    support.qsv = openDevice(AV_HWDEVICE_TYPE_QSV, nullptr);
  }

  std::vector<std::string> names;
  if (support.vaapi) names.emplace_back("VAAPI");
  if (support.cuda) names.emplace_back("NVDEC/NVENC");
  if (support.qsv) names.emplace_back("QSV");
  if (!names.empty()) {
    support.name.clear();
    for (const std::string& name: names) {
      if (!support.name.empty()) support.name += " + ";
      support.name += name;
    }
  }
  MINILOG_INFO("FFmpeg platform codecs: {} (VAAPI={} CUDA={} QSV={})", support.name,
      support.vaapi ? 1 : 0, support.cuda ? 1 : 0, support.qsv ? 1 : 0);
  return support;
}

const HardwareSupport& hardwareSupport() {
  static const HardwareSupport support = detectHardwareSupport();
  return support;
}

} // namespace anonymous

bool isSoftwareDecoderAvailable(const VideoCodecType codecType) {
  return findSoftwareCodec(codecIdFor(codecType), false) != nullptr;
}

bool isSoftwareEncoderAvailable(const VideoCodecType codecType) {
  return findSoftwareCodec(codecIdFor(codecType), true) != nullptr;
}

std::string selectSoftwareEncoder(const VideoCodecType codecType) {
  const AVCodecID id = codecIdFor(codecType);
  if (id == AV_CODEC_ID_NONE) return {};
  const auto exists = [](const char* name) {
    return avcodec_find_encoder_by_name(name) != nullptr;
  };
  // The permissive OpenH264/Kvazaar libraries are the encoders shipped in the Linux package; a
  // replacement package may carry libx264/libx265 instead. Prefer the x264/x265 names when both
  // are present, but never fall through to the hardware wrappers here: the software factory must
  // only select an encoder that runs on the CPU.
  if (id == AV_CODEC_ID_H264) {
    if (exists("libx264")) return "libx264";
    if (exists("libopenh264")) return "libopenh264";
  } else if (id == AV_CODEC_ID_HEVC) {
    if (exists("libx265")) return "libx265";
    if (exists("libkvazaar")) return "libkvazaar";
  } else if (id == AV_CODEC_ID_PRORES) {
    if (exists("prores_ks")) return "prores_ks";
    if (exists("prores")) return "prores";
  }
  const AVCodec* codec = findSoftwareCodec(id, true);
  return codec != nullptr ? codec->name : std::string{};
}

bool isHardwareDecoderAvailable(const VideoCodecType codecType) {
  const AVCodecID id = codecIdFor(codecType);
  if (id == AV_CODEC_ID_NONE) return false;
  const HardwareSupport& support = hardwareSupport();
  if (support.vaapi && hasHardwareConfigFor(id, AV_HWDEVICE_TYPE_VAAPI)) return true;
  if (support.cuda && hasHardwareConfigFor(id, AV_HWDEVICE_TYPE_CUDA)) return true;
  // QSV decoding uses the separate *_qsv decoders rather than a hw config on the native decoder.
  // The decoder path in CoralMedia does not select them yet, so they are not reported here.
  return false;
}

bool isHardwareEncoderAvailable(const VideoCodecType codecType) {
  return !selectHardwareEncoder(codecType).empty();
}

std::string selectHardwareEncoder(const VideoCodecType codecType) {
  const AVCodecID id = codecIdFor(codecType);
  if (id == AV_CODEC_ID_NONE) return {};
  const HardwareSupport& support = hardwareSupport();
  if (support.vaapi) {
    const std::string name = encoderName(id, "vaapi");
    // A VAAPI encoder cannot be opened without a hardware frames context, so the device check in
    // hardwareSupport() is the availability probe; the encoder being compiled in is the other half.
    if (encoderExists(name)) return name;
  }
  if (support.cuda) {
    const std::string name = encoderName(id, "nvenc");
    const AVCodec* encoder = avcodec_find_encoder_by_name(name.c_str());
    // NVENC opens with software frames, so a tiny session is the authoritative GPU-generation check
    // (AV1 NVENC exists in the build but not on every GPU).
    if (encoder != nullptr && nvencCanOpen(encoder)) return name;
  }
  if (support.qsv) {
    const std::string name = encoderName(id, "qsv");
    // Like VAAPI, a QSV session needs a device; the device check above is the availability probe.
    if (encoderExists(name)) return name;
  }
  return {};
}

std::string hardwareBackendName() {
  return hardwareSupport().name;
}

} // namespace coral::ffmpeg_detail
