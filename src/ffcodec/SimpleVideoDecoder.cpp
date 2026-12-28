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

#include "private/ffcodec/SimpleVideoDecoder.h"

#include <coral/media/PixelBuffer.h>
#include <coral/media/PixelBufferCpu.h>
#include <coral/media/PixelBufferLockGuard.h>
#include <coral/media/Utilities.h>

#include <minilog/log.h>

#include <libyuv.h>

#include <libavutil/hwcontext.h>

#include <cctype>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace coral {
namespace {

/** A hardware device type the FFmpeg decoder is probed with. */
struct HardwareCandidate {
  AVHWDeviceType type;
};

std::string lowerCase(std::string text) {
  for (char& character: text) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return text;
}

/**
 * The order the accelerators are probed in.
 *
 * VAAPI first because it is the common Linux accelerator (Intel, AMD), CUDA second because the
 * NVDEC path of the proprietary NVIDIA driver is exposed through CUDA. The probe only asks the
 * decoder for a device type it implements and then tries to open the device, so a machine without
 * one simply keeps the software decoder.
 */
std::vector<HardwareCandidate> hardwareCandidates(const std::string& mode) {
  if (mode == "vaapi") return { { AV_HWDEVICE_TYPE_VAAPI } };
  if (mode == "cuda" || mode == "nvdec") return { { AV_HWDEVICE_TYPE_CUDA } };
  if (mode == "vdpau") return { { AV_HWDEVICE_TYPE_VDPAU } };
  if (mode == "vulkan") return { { AV_HWDEVICE_TYPE_VULKAN } };
  return { { AV_HWDEVICE_TYPE_VAAPI }, { AV_HWDEVICE_TYPE_CUDA } };
}

/**
 * Finds the hardware frame format @p codec supports for @p type.
 *
 * Only a device-context configuration is accepted: this decoder owns the device and wants the
 * frames for itself, which is what `AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX` describes.
 */
bool findHardwarePixelFormat(const AVCodec* codec, const AVHWDeviceType type,
    AVPixelFormat* pixelFormat) {
  for (int index = 0;; ++index) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(codec, index);
    if (config == nullptr) {
      return false;
    }
    if (config->device_type == type &&
        (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0) {
      *pixelFormat = config->pix_fmt;
      return true;
    }
  }
}

/** Picks the hardware format the decoder was configured with; falls back to what FFmpeg offered. */
AVPixelFormat selectHardwareFormat(AVCodecContext* context, const AVPixelFormat* formats) {
  const auto* decoder = static_cast<const SimpleVideoDecoder*>(context->opaque);
  if (decoder != nullptr) {
    const AVPixelFormat wanted = decoder->hardwarePixelFormat();
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
      if (*format == wanted) {
        return *format;
      }
    }
  }
  return formats[0];
}

/**
 * The format the decoder hands to the reader for @p format.
 *
 * HDR video keeps its ten-bit samples: the decoder lets FFmpeg choose the source's native decoded
 * format and the decode path repacks it as P010 for the compositor. A format that already declares
 * P010 keeps that format for the same reason.
 */
PixelFormat outputPixelFormatFor(const MediaFormat& format) {
  const PixelFormat input = format.getPixelFormat();
  if (input != PixelFormat::kFormatI420 && input != PixelFormat::kFormatNV12 &&
      input != PixelFormat::kFormatP010) {
    return input;
  }
  const auto color = format.getColorInfo();
  const bool hdr = color.colorTransfer == ColorInfo::TransferType::kTransferST2084 ||
                   color.colorTransfer == ColorInfo::TransferType::kTransferHLG;
  if (input == PixelFormat::kFormatP010 || hdr) {
    return PixelFormat::kFormatP010;
  }
  return input;
}

/** Copies a P010 system-memory frame into the locked planes of a decoder output buffer. */
bool copyP010Frame(const AVFrame* source, PixelBufferPlane* planes, const uint32_t planeCount) {
  if (source == nullptr || planes == nullptr || planeCount < 2 || source->data[0] == nullptr ||
      source->data[1] == nullptr) {
    return false;
  }
  const int width = planes[0].width;
  const int height = planes[0].height;
  const int chromaWidth = (width + 1) / 2;
  const int chromaHeight = (height + 1) / 2;
  const int rowBytes = width * 2;
  const int chromaRowBytes = chromaWidth * 4;
  if (planes[0].data == nullptr || planes[1].data == nullptr ||
      planes[0].rowBytes < rowBytes || planes[1].rowBytes < chromaRowBytes) {
    return false;
  }
  for (int row = 0; row < height; ++row) {
    std::memcpy(planes[0].data + static_cast<ptrdiff_t>(row) * planes[0].rowBytes,
      source->data[0] + static_cast<ptrdiff_t>(row) * source->linesize[0],
      static_cast<size_t>(rowBytes));
  }
  for (int row = 0; row < chromaHeight; ++row) {
    std::memcpy(planes[1].data + static_cast<ptrdiff_t>(row) * planes[1].rowBytes,
      source->data[1] + static_cast<ptrdiff_t>(row) * source->linesize[1],
      static_cast<size_t>(chromaRowBytes));
  }
  return true;
}

} // namespace anonymous

SimpleVideoDecoder::SimpleVideoDecoder(const bool preferHardware)
        : SimpleDecoder(NUM_BUFFERS, NUM_BUFFERS), mPreferHardware(preferHardware) {
  mCacheFrame = std::unique_ptr<AVFrame, AVFrameDeleter>(av_frame_alloc());
  mCachePacket = std::unique_ptr<AVPacket, AVPacketDeleter>(av_packet_alloc());
  if (mPreferHardware) {
    mHwFrame = std::unique_ptr<AVFrame, AVFrameDeleter>(av_frame_alloc());
  }
}

void SimpleVideoDecoder::configure(const std::shared_ptr<MediaFormat> &format) {
  mInputFormat = format;
  // The cached converter's target depends on the output format, so a reconfigure has to rebuild it.
  pSwsContext.reset();
  mSwsSourceFormat = -1;
  mSwsSourceWidth = 0;
  mSwsSourceHeight = 0;
  initDecoder(format);
  SimpleDecoder::configure(format);
  mOutputFormat = format->buildUpon();
  if (outputPixelFormatFor(*format) == PixelFormat::kFormatP010) {
    mOutputFormat->setPixelFormat(PixelFormat::kFormatP010);
  }
}

std::shared_ptr<AVPacketBuffer> SimpleVideoDecoder::createInputBuffer() {
  return std::make_shared<AVPacketBuffer>(MediaType::kMediaTypeVideo);
}

std::shared_ptr<PixelBuffer> SimpleVideoDecoder::createOutputBuffer() {
  const auto format = outputPixelFormatFor(*mInputFormat);
  auto buffer = PixelBuffer::createCpu(format, mInputFormat->getWidth(),
    mInputFormat->getHeight());
  if (buffer != nullptr) {
    buffer->setColorInfo(mInputFormat->getColorInfo());
  }
  return buffer;
}

std::optional<Error>
SimpleVideoDecoder::decodeBuffer(const std::shared_ptr<AVPacketBuffer> &inputBuffer,
    const std::shared_ptr<PixelBuffer> &outputBuffer,
    bool reset) {
  if (reset) {
    resetDecoder();
    if (!mCodecContext) {
      return Error("Failed to reset decoder");
    }
  }

  if (mCodecContext == nullptr) {
    // initDecoder() could not create a decoder for this stream (unknown codec, unsupported profile or
    // a missing FFmpeg codec). Return an error instead of dereferencing the null context.
    return Error("no video decoder for this stream");
  }

  // The packet must own its data: the decoder keeps a reference to it after avcodec_send_packet
  // returns, and the renderer reuses the input buffer for the next frame.
  auto packet = mCachePacket.get();
  av_packet_unref(packet);
  const int size = static_cast<int>(inputBuffer->size());
  if (mNalLengthSize > 0 && size > 0) {
    // AVCC -> Annex-B. FFmpeg's HEVC decoder only parses raw H.265 NAL units, and the extractor
    // hands the samples over with length prefixes.
    std::vector<uint8_t> annexB;
    annexB.reserve(static_cast<size_t>(size) + 16);
    const auto* data = inputBuffer->array();
    int offset = 0;
    bool converted = true;
    while (offset + mNalLengthSize <= size) {
      uint32_t length = 0;
      for (int i = 0; i < mNalLengthSize; ++i) {
        length = (length << 8) | data[offset + i];
      }
      offset += mNalLengthSize;
      if (length == 0 || offset + static_cast<int>(length) > size) {
        converted = false;
        break;
      }
      annexB.insert(annexB.end(), {0, 0, 0, 1});
      annexB.insert(annexB.end(), data + offset, data + offset + length);
      offset += static_cast<int>(length);
    }
    if (converted && offset == size && !annexB.empty()) {
      if (av_new_packet(packet, static_cast<int>(annexB.size())) < 0) {
        return Error("Failed to allocate the decoder packet");
      }
      std::memcpy(packet->data, annexB.data(), annexB.size());
    } else {
      if (av_new_packet(packet, size) < 0) {
        return Error("Failed to allocate the decoder packet");
      }
      std::memcpy(packet->data, inputBuffer->array(), static_cast<size_t>(size));
    }
  } else {
    if (av_new_packet(packet, size) < 0) {
      return Error("Failed to allocate the decoder packet");
    }
    std::memcpy(packet->data, inputBuffer->array(), static_cast<size_t>(size));
  }

  // convert pts to decoder context's time base
  auto pts = inputBuffer->timeUs();
  packet->dts = packet->pts = av_rescale_q(pts, AVRational{1, AV_TIME_BASE}, mCodecContext->time_base);
  packet->stream_index = inputBuffer->streamIndex();
  if (inputBuffer->isKeyFrame()) {
    packet->flags |= AV_PKT_FLAG_KEY;
  }

  int result = decodePacket(packet, outputBuffer);
  av_packet_unref(packet);
  if (result == CODEC_ERROR_OTHER) {
    // The decoder has not produced a frame for this packet yet (EAGAIN: it buffers packets until it
    // can reconstruct one). The output buffer is unpopulated but already carries the packet's
    // timestamp; queueing it delivered a zeroed frame, which the YUV -> RGB conversion renders as a
    // solid green first picture. Release it as skipped instead.
    outputBuffer->addFlag(PixelBufferFlags::Discard);
    return std::nullopt;
  } else if (result == CODEC_ERROR_INVALID_DATA) {
    outputBuffer->setFlags(PixelBufferFlags::Discard);
  } else if (result == CODEC_ERROR_EOF) {
    outputBuffer->setFlags(PixelBufferFlags::EndOfStream);
  }
  return std::nullopt;
}

void SimpleVideoDecoder::onRelease() {
  mHardwareActive.store(false);
  mHwPixelFormat = AV_PIX_FMT_NONE;
  mHwDeviceType = AV_HWDEVICE_TYPE_NONE;
  mHwDeviceContext.reset();
  mHwFrame.reset();
  mName = "FfmpegVideoDecoder";
  mCodecContext.reset();
}

void SimpleVideoDecoder::initDecoder(const std::shared_ptr<MediaFormat> &format) {
  int ret;
  auto mimeType = format->getMimeType();
  if (mimeType.empty()) {
    MINILOG_ERROR("Failed to find video mime to configure.");
    return;
  }

  auto codec_id = FfmpegUtils::convertToCodecID(mimeType);
  if (codec_id == AV_CODEC_ID_NONE) {
    MINILOG_ERROR("Failed to init: codec id is none.");
    return;
  }

  const AVCodec* codec = nullptr;
  // FFmpeg 9's native AV1 decoder only drives hardware acceleration; the software path is libdav1d.
  // The native decoder is the only one with an AV1 hardware configuration (AV1_NVDEC/AV1_VAAPI), so
  // a hardware request tries it first and libdav1d stays the software decoder.
  bool av1HardwareCandidate = false;
  if (codec_id == AV_CODEC_ID_AV1) {
    if (mPreferHardware) {
      codec = avcodec_find_decoder_by_name("av1");
      av1HardwareCandidate = codec != nullptr;
    }
    if (codec == nullptr) {
      codec = avcodec_find_decoder_by_name("libdav1d");
    }
  }
  if (codec == nullptr) {
    codec = avcodec_find_decoder(codec_id);
  }
  if (!codec) {
    MINILOG_ERROR("Failed to find decoder: {}", avcodec_get_name(codec_id));
    return;
  }

  // create codec context
  auto codecContext = avcodec_alloc_context3(nullptr);
  if (!codecContext) {
    MINILOG_ERROR("Failed to allocate decoder context.");
    return;
  }

  codecContext->codec_id = codec_id;
  codecContext->codec_type = AVMEDIA_TYPE_VIDEO;
  codecContext->width = format->getWidth();
  codecContext->height = format->getHeight();
  if (format->getFrameRate() > 0) {
    codecContext->framerate = {(int)format->getFrameRate(), 1};
  } else {
    codecContext->framerate = {DEFAULT_FRAME_RATE, 1};
  }
  codecContext->thread_count = 1;
  codecContext->thread_type = FF_THREAD_SLICE;

  // Decoder timestamps are in the packet time base; the renderer asks for microseconds, so both
  // the input rescaler and the output one need the same definition.
  codecContext->time_base = AVRational{1, 1'000'000};
  switch (format->getPixelFormat()) {
    case PixelFormat::kFormatI420: {
      codecContext->pix_fmt = AV_PIX_FMT_YUV420P;
      break;
    }
    case PixelFormat::kFormatNV12: {
      codecContext->pix_fmt = AV_PIX_FMT_NV12;
      break;
    }
    case PixelFormat::kFormatRGBA: {
      codecContext->pix_fmt = AV_PIX_FMT_RGBA;
      break;
    }
    case PixelFormat::kFormatP010: {
      codecContext->pix_fmt = AV_PIX_FMT_P010LE;
      break;
    }
    default: {
      codecContext->pix_fmt = AV_PIX_FMT_YUV420P;
      break;
    }
  }
  if (outputPixelFormatFor(*format) == PixelFormat::kFormatP010) {
    // Let FFmpeg decide the decoder's native precision (ten-bit planar, P010, or an eight-bit
    // stream upconverted by the decode path) instead of forcing a format the codec may not emit.
    codecContext->pix_fmt = AV_PIX_FMT_NONE;
  }

  // handle extra data
  auto const &csdBuffers = format->csdList();
  if (!csdBuffers.empty()) {
    // The MP4 extractor stores one length-prefixed parameter set per CSD entry for H.264. FFmpeg
    // expects a complete AVCDecoderConfigurationRecord, not the bare SPS/PPS concatenation; the
    // latter makes the first packet fail with AVERROR_INVALIDDATA.
    std::vector<uint8_t> extradata;
    const bool h264 = format->getMimeType() == MimeTypes::VIDEO_H264;
    if (h264) {
      std::vector<uint8_t> sps;
      std::vector<uint8_t> pps;
      for (const auto& buffer : csdBuffers) {
        if (buffer.size() < 2) {
          continue;
        }
        const size_t length = buffer[0];
        if (length == 0 || length + 1 > buffer.size()) {
          continue;
        }
        const size_t nalType = buffer[1] & 0x1F;
        if (nalType == 7 && sps.empty()) {
          sps.assign(buffer.begin() + 1, buffer.begin() + 1 + length);
        } else if (nalType == 8 && pps.empty()) {
          pps.assign(buffer.begin() + 1, buffer.begin() + 1 + length);
        }
      }
      if (sps.size() >= 4 && !pps.empty()) {
        extradata.insert(extradata.end(), {1, sps[1], sps[2], sps[3], 0xFF, 0xE1,
          static_cast<uint8_t>(sps.size() >> 8), static_cast<uint8_t>(sps.size() & 0xFF)});
        extradata.insert(extradata.end(), sps.begin(), sps.end());
        extradata.push_back(1);
        extradata.push_back(static_cast<uint8_t>(pps.size() >> 8));
        extradata.push_back(static_cast<uint8_t>(pps.size() & 0xFF));
        extradata.insert(extradata.end(), pps.begin(), pps.end());
      }
    }
    const bool hevc = format->getMimeType() == MimeTypes::VIDEO_H265;
    if (hevc) {
      // The MP4 extractor hands HEVC parameter sets as an `hvcC` record while the packets stay in
      // the length prefixed (AVCC) form. FFmpeg's HEVC decoder expects a raw Annex-B stream: feed it
      // Annex-B extradata here and convert every packet in `decodeBuffer`. The NAL length size also
      // comes from the record, so the conversion knows how wide each length prefix is.
      std::vector<uint8_t> annexB;
      for (const auto& buffer : csdBuffers) {
        if (buffer.size() < 23 || buffer[0] != 1) {
          continue;
        }
        mNalLengthSize = (buffer[21] & 0x03) + 1;
        size_t offset = 22;
        const size_t arrayCount = buffer[offset++];
        for (size_t array = 0; array < arrayCount && offset + 3 <= buffer.size(); ++array) {
          ++offset;  // array_completeness + reserved + NAL_unit_type
          const size_t nalCount = (static_cast<size_t>(buffer[offset]) << 8) | buffer[offset + 1];
          offset += 2;
          for (size_t nal = 0; nal < nalCount; ++nal) {
            if (offset + 2 > buffer.size()) {
              break;
            }
            const size_t length = (static_cast<size_t>(buffer[offset]) << 8) | buffer[offset + 1];
            offset += 2;
            if (length == 0 || offset + length > buffer.size()) {
              break;
            }
            annexB.insert(annexB.end(), {0, 0, 0, 1});
            annexB.insert(annexB.end(), buffer.begin() + static_cast<std::ptrdiff_t>(offset),
              buffer.begin() + static_cast<std::ptrdiff_t>(offset + length));
            offset += length;
          }
        }
      }
      if (!annexB.empty()) {
        extradata = std::move(annexB);
      }
    }    if (extradata.empty()) {
      for (const auto& buffer : csdBuffers) {
        extradata.insert(extradata.end(), buffer.begin(), buffer.end());
      }
    }
    codecContext->extradata_size = static_cast<int>(extradata.size());
    if (std::getenv("CORAL_DECODER_DEBUG") != nullptr) {
      const size_t shown = std::min<size_t>(extradata.size(), 12);
      std::string head;
      for (size_t i = 0; i < shown; ++i) {
        char byte[4];
        std::snprintf(byte, sizeof(byte), "%02x", extradata[i]);
        head += byte;
      }
      MINILOG_INFO("decoder debug: extradata size={} head={} pixelFormat={} mime={}", extradata.size(), head,
        static_cast<int>(format->getPixelFormat()), format->getMimeType());
    }
    codecContext->extradata = (uint8_t *)av_malloc(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!codecContext->extradata) {
      releaseCodecContext(codecContext);
      codecContext = nullptr;
      return;
    }
    memcpy(codecContext->extradata, extradata.data(), extradata.size());
    memset(codecContext->extradata + extradata.size(), 0, AV_INPUT_BUFFER_PADDING_SIZE);
  }

  // The hardware device has to be installed before avcodec_open2: the decoder picks its output
  // format through get_format() while it opens. When no device works the context stays untouched
  // and FFmpeg decodes in software, so a machine without a usable accelerator still plays.
  mHwPixelFormat = AV_PIX_FMT_NONE;
  if (mPreferHardware) {
    setupHardwareDecoder(codec, codecContext);
  }
  if (av1HardwareCandidate && mHwPixelFormat == AV_PIX_FMT_NONE) {
    // No AV1 device could be opened: use libdav1d, because the native decoder of FFmpeg 9 does not
    // decode AV1 in software at all.
    if (const AVCodec* softwareDecoder = avcodec_find_decoder_by_name("libdav1d")) {
      codec = softwareDecoder;
      MINILOG_DEBUG("AV1: no hardware device, decoding with libdav1d");
    }
  }

  // open video decoder
  if ((ret = avcodec_open2(codecContext, codec, nullptr)) < 0) {
    MINILOG_ERROR("Failed to open video decoder, result: {}", ffErrorString(ret));
    mHwPixelFormat = AV_PIX_FMT_NONE;
    releaseCodecContext(codecContext);
    codecContext = nullptr;
    return;
  }

  mHardwareActive.store(false);
  mName = "FfmpegVideoDecoder";
  mCodecContext.reset(codecContext);
}

void SimpleVideoDecoder::resetDecoder() {
  mCodecContext.reset();
  initDecoder(mInputFormat);
}

void SimpleVideoDecoder::setupHardwareDecoder(const AVCodec* codec, AVCodecContext* context) {
  // `CORAL_FORCE_FFMPEG_VIDEO` is the user's "software decoding" preference; it must win over the
  // automatic probe, otherwise the setting would not do what the settings panel says.
  if (std::getenv("CORAL_FORCE_FFMPEG_VIDEO") != nullptr) {
    MINILOG_DEBUG("software decoding was requested; the hardware decoder is not probed");
    return;
  }
  std::string mode = "auto";
  if (const char* requested = std::getenv("CORAL_HW_DECODE");
      requested != nullptr && *requested != '\0') {
    mode = lowerCase(requested);
  }
  if (mode == "off" || mode == "none" || mode == "software" || mode == "0") {
    return;
  }
  std::string device;
  if (const char* configured = std::getenv("CORAL_HW_DEVICE");
      configured != nullptr && *configured != '\0') {
    device = configured;
  }
  for (const HardwareCandidate& candidate: hardwareCandidates(mode)) {
    AVPixelFormat pixelFormat = AV_PIX_FMT_NONE;
    if (!findHardwarePixelFormat(codec, candidate.type, &pixelFormat)) {
      continue;
    }
    if (!mHwDeviceContext || mHwDeviceType != candidate.type) {
      AVBufferRef* created = nullptr;
      const char* deviceName = device.empty() ? nullptr : device.c_str();
      const int result = av_hwdevice_ctx_create(&created, candidate.type, deviceName, nullptr, 0);
      if (result < 0) {
        MINILOG_DEBUG("hardware decoder {} is unavailable: {}",
          av_hwdevice_get_type_name(candidate.type), ffErrorString(result));
        continue;
      }
      mHwDeviceContext.reset(created);
      mHwDeviceType = candidate.type;
    }
    context->hw_device_ctx = av_buffer_ref(mHwDeviceContext.get());
    if (context->hw_device_ctx == nullptr) {
      mHwDeviceContext.reset();
      mHwDeviceType = AV_HWDEVICE_TYPE_NONE;
      continue;
    }
    // get_format() reads the chosen format back through opaque; releaseCodecContext() must not
    // interpret opaque as a sws context (it no longer does).
    context->opaque = this;
    context->get_format = selectHardwareFormat;
    mHwPixelFormat = pixelFormat;
    MINILOG_INFO("hardware video decoder: {} ({})",
      av_hwdevice_get_type_name(candidate.type),
      device.empty() ? "default device" : device);
    return;
  }
  MINILOG_DEBUG("no hardware video decoder for {}; FFmpeg decodes in software",
    avcodec_get_name(context->codec_id));
}

int SimpleVideoDecoder::decodePacket(AVPacket *inputPacket, const std::shared_ptr<PixelBuffer> &outputBuffer) {
  if (std::getenv("CORAL_DECODER_DEBUG") != nullptr) {
    static int calls = 0;
    if (calls++ < 5) {
      MINILOG_INFO("decoder debug: decodePacket call {} size={}", calls,
        inputPacket != nullptr ? inputPacket->size : -1);
    }
  }
  int result;

  // Sends video packet to decode
  result = avcodec_send_packet(mCodecContext.get(), inputPacket);
  if (result == AVERROR(EAGAIN)) {
    // The decoder still owns a packet whose frame was not read yet. Keep it for the next call; the
    // caller treats this as "no output yet", not as a broken frame.
    return CODEC_ERROR_OTHER;
  }
  if (result < 0) {
    MINILOG_ERROR("Failed to call avcodec_send_packet: {}", ffErrorString(result));
    return result == AVERROR_INVALIDDATA ? CODEC_ERROR_INVALID_DATA : CODEC_ERROR_OTHER;
  }

  // A hardware decoder hands over a frame that lives on the device; it is received separately and
  // copied into mCacheFrame below, so the rest of this method only ever sees system memory.
  const bool receivingHardwareFrame = mHwPixelFormat != AV_PIX_FMT_NONE && mHwFrame != nullptr;
  auto frame = receivingHardwareFrame ? mHwFrame.get() : mCacheFrame.get();
  av_frame_unref(frame);
  result = avcodec_receive_frame(mCodecContext.get(), frame);
  if (std::getenv("CORAL_DECODER_DEBUG") != nullptr) {
    static int receives = 0;
    if (receives++ < 5) {
      MINILOG_INFO("decoder debug: receive_frame result={}", result);
    }
  }
  if (result == AVERROR(EAGAIN)) {
    // VP9/AV1 buffer packets until a frame can be reconstructed. This is not an invalid frame.
    return CODEC_ERROR_OTHER;
  }
  if (result == AVERROR_EOF) {
    return CODEC_ERROR_EOF;
  }
  if (result < 0) {
    av_frame_unref(mCacheFrame.get());
    if (receivingHardwareFrame) av_frame_unref(mHwFrame.get());
    MINILOG_ERROR("Failed to call avcodec_receive_frame: {}", ffErrorString(result));
    return CODEC_ERROR_INVALID_DATA;
  }

  if (receivingHardwareFrame) {
    if (mHwFrame->format == mHwPixelFormat) {
      av_frame_unref(mCacheFrame.get());
      const int transfer = av_hwframe_transfer_data(mCacheFrame.get(), mHwFrame.get(), 0);
      if (transfer < 0) {
        MINILOG_ERROR("Failed to copy the hardware frame back to system memory: {}",
          ffErrorString(transfer));
        av_frame_unref(mHwFrame.get());
        return CODEC_ERROR_INVALID_DATA;
      }
      av_frame_copy_props(mCacheFrame.get(), mHwFrame.get());
      av_frame_unref(mHwFrame.get());
      if (!mHardwareActive.exchange(true)) {
        MINILOG_INFO("the hardware decoder produced its first frame ({} -> {})",
          av_hwdevice_get_type_name(mHwDeviceType),
          av_get_pix_fmt_name(static_cast<AVPixelFormat>(mCacheFrame->format)));
        mName = std::string("FfmpegVideoDecoder (") +
                av_hwdevice_get_type_name(mHwDeviceType) + ")";
      }
    } else {
      // The device was opened but this stream ended up in a software format (a profile the
      // accelerator does not implement). Keep the frame and report software to the player.
      av_frame_unref(mCacheFrame.get());
      av_frame_move_ref(mCacheFrame.get(), mHwFrame.get());
      mName = "FfmpegVideoDecoder";
      mHardwareActive.store(false);
    }
  }

  if (std::getenv("CORAL_DECODER_DEBUG") != nullptr) {
    static int logged = 0;
    if (logged++ < 3) {
      MINILOG_INFO("decoder debug: frame format={} size={}x{} linesize={}/{}/{}", mCacheFrame->format,
        mCacheFrame->width, mCacheFrame->height, mCacheFrame->linesize[0], mCacheFrame->linesize[1],
        mCacheFrame->linesize[2]);
    }
  }
  // Copy to output buffer
  auto timeUs = av_rescale_q(mCacheFrame->pts, mCodecContext->time_base, AVRational{1, AV_TIME_BASE});
  outputBuffer->setTimeUs(timeUs);
  const auto targetInfo = outputBuffer->info();
  const auto frameType = targetInfo.format;
  if (std::getenv("CORAL_DECODER_DEBUG") != nullptr) {
    static int logged = 0;
    if (logged++ < 3) {
      MINILOG_INFO("decoder debug: frame={} out={} frameSize={}x{} outSize={}x{}", mCacheFrame->format,
        static_cast<int>(frameType), mCacheFrame->width, mCacheFrame->height, targetInfo.width,
        targetInfo.height);
    }
  }
  PixelBufferPlane planes[4] = {};
  uint32_t planeCount = 0;
  PixelBufferLockGuard outputLock(outputBuffer);
  if (!outputLock.lock(PixelBufferLockMode::Write, planes, &planeCount)) {
    av_frame_unref(mCacheFrame.get());
    return CODEC_ERROR_INVALID_DATA;
  }
  const int width = targetInfo.width;
  const int height = targetInfo.height;
  // A rotated or scaled track can request a presentation size that differs from the decoded
  // picture (a 1280x720 stream with a 90 degree display matrix is read as 720x1280). The direct
  // plane copies below are only valid when both sizes match; otherwise libyuv reads past the
  // source chroma planes. Let the scale path handle the size change (and any pixel conversion).
  const bool sameSize = mCacheFrame->width == width && mCacheFrame->height == height;
  const auto sourceFormat = static_cast<AVPixelFormat>(mCacheFrame->format);
  bool copied = false;
  if (sameSize && sourceFormat == AV_PIX_FMT_P010LE && frameType == PixelFormat::kFormatP010 &&
      planeCount >= 2) {
    copied = copyP010Frame(mCacheFrame.get(), planes, planeCount);
  } else if (sameSize && sourceFormat == AV_PIX_FMT_YUV420P10LE && frameType == PixelFormat::kFormatP010 &&
             planeCount >= 2) {
    copied = libyuv::I010ToP010(
      reinterpret_cast<const uint16_t*>(mCacheFrame->data[0]), mCacheFrame->linesize[0] / 2,
      reinterpret_cast<const uint16_t*>(mCacheFrame->data[1]), mCacheFrame->linesize[1] / 2,
      reinterpret_cast<const uint16_t*>(mCacheFrame->data[2]), mCacheFrame->linesize[2] / 2,
      reinterpret_cast<uint16_t*>(planes[0].data), planes[0].rowBytes / 2,
      reinterpret_cast<uint16_t*>(planes[1].data), planes[1].rowBytes / 2,
      width, height) == 0;
  } else if (sameSize && sourceFormat == AV_PIX_FMT_NV12 && frameType == PixelFormat::kFormatNV12 &&
             planeCount >= 2) {
    const auto lumaBytes = std::min(static_cast<size_t>(width), static_cast<size_t>(planes[0].rowBytes));
    const auto chromaBytes = std::min(static_cast<size_t>((width + 1) / 2) * 2,
      static_cast<size_t>(planes[1].rowBytes));
    const auto chromaRows = (height + 1) / 2;
    copied = lumaBytes > 0 && chromaBytes > 0;
    if (copied) {
      for (int row = 0; row < height; ++row) {
        std::memcpy(planes[0].data + static_cast<ptrdiff_t>(row) * planes[0].rowBytes,
          mCacheFrame->data[0] + static_cast<ptrdiff_t>(row) * mCacheFrame->linesize[0],
          lumaBytes);
      }
      for (int row = 0; row < chromaRows; ++row) {
        std::memcpy(planes[1].data + static_cast<ptrdiff_t>(row) * planes[1].rowBytes,
          mCacheFrame->data[1] + static_cast<ptrdiff_t>(row) * mCacheFrame->linesize[1],
          chromaBytes);
      }
    }
  } else if (sameSize && sourceFormat == AV_PIX_FMT_NV12 && frameType == PixelFormat::kFormatI420 &&
             planeCount >= 3) {
    copied = libyuv::NV12ToI420(mCacheFrame->data[0], mCacheFrame->linesize[0],
      mCacheFrame->data[1], mCacheFrame->linesize[1], planes[0].data, planes[0].rowBytes,
      planes[1].data, planes[1].rowBytes, planes[2].data, planes[2].rowBytes, width, height) == 0;
  } else if (sameSize && sourceFormat == AV_PIX_FMT_YUV420P && frameType == PixelFormat::kFormatNV12 &&
             planeCount >= 2) {
    copied = libyuv::I420ToNV12(mCacheFrame->data[0], mCacheFrame->linesize[0],
      mCacheFrame->data[1], mCacheFrame->linesize[1], mCacheFrame->data[2],
      mCacheFrame->linesize[2], planes[0].data, planes[0].rowBytes, planes[1].data,
      planes[1].rowBytes, width, height) == 0;
  } else if (sameSize && sourceFormat == AV_PIX_FMT_YUV420P && frameType == PixelFormat::kFormatI420 &&
             planeCount >= 3) {
    copied = libyuv::I420Copy(mCacheFrame->data[0], mCacheFrame->linesize[0],
      mCacheFrame->data[1], mCacheFrame->linesize[1], mCacheFrame->data[2],
      mCacheFrame->linesize[2], planes[0].data, planes[0].rowBytes, planes[1].data,
      planes[1].rowBytes, planes[2].data, planes[2].rowBytes, width, height) == 0;
  } else {
    const bool targetP010 = frameType == PixelFormat::kFormatP010;
    const AVPixelFormat targetFormat = targetP010 ? AV_PIX_FMT_P010LE : AV_PIX_FMT_YUV420P;
    auto cacheFrame = av_frame_alloc();
    if (cacheFrame == nullptr) {
      av_frame_unref(mCacheFrame.get());
      return CODEC_ERROR_INVALID_DATA;
    }
    cacheFrame->width = width;
    cacheFrame->height = height;
    cacheFrame->format = targetFormat;
    if (av_image_alloc(cacheFrame->data, cacheFrame->linesize, width, height, targetFormat, 1) < 0) {
      av_frame_free(&cacheFrame);
      av_frame_unref(mCacheFrame.get());
      return CODEC_ERROR_INVALID_DATA;
    }
    if (pSwsContext == nullptr || mSwsSourceFormat != mCacheFrame->format ||
        mSwsSourceWidth != mCacheFrame->width || mSwsSourceHeight != mCacheFrame->height) {
      pSwsContext.reset(sws_getContext(mCacheFrame->width, mCacheFrame->height,
          static_cast<AVPixelFormat>(mCacheFrame->format), width, height,
          targetFormat, SWS_BICUBIC, nullptr, nullptr, nullptr));
      mSwsSourceFormat = mCacheFrame->format;
      mSwsSourceWidth = mCacheFrame->width;
      mSwsSourceHeight = mCacheFrame->height;
    }
    if (pSwsContext == nullptr) {
      MINILOG_ERROR("no converter for pixel format {}", mCacheFrame->format);
      av_freep(&cacheFrame->data[0]);
      av_frame_free(&cacheFrame);
      av_frame_unref(mCacheFrame.get());
      return CODEC_ERROR_INVALID_DATA;
    }
    sws_scale(pSwsContext.get(), mCacheFrame->data, mCacheFrame->linesize, 0, mCacheFrame->height,
      cacheFrame->data, cacheFrame->linesize);
    if (targetP010) {
      copied = copyP010Frame(cacheFrame, planes, planeCount);
    } else if (frameType == PixelFormat::kFormatNV12 && planeCount >= 2) {
      copied = libyuv::I420ToNV12(cacheFrame->data[0], cacheFrame->linesize[0],
        cacheFrame->data[1], cacheFrame->linesize[1], cacheFrame->data[2],
        cacheFrame->linesize[2], planes[0].data, planes[0].rowBytes, planes[1].data,
        planes[1].rowBytes, width, height) == 0;
    } else if (planeCount >= 3) {
      copied = libyuv::I420Copy(cacheFrame->data[0], cacheFrame->linesize[0],
        cacheFrame->data[1], cacheFrame->linesize[1], cacheFrame->data[2],
        cacheFrame->linesize[2], planes[0].data, planes[0].rowBytes, planes[1].data,
        planes[1].rowBytes, planes[2].data, planes[2].rowBytes, width, height) == 0;
    }
    av_freep(&cacheFrame->data[0]);
    av_frame_free(&cacheFrame);
  }
  av_frame_unref(mCacheFrame.get());
  return copied ? 0 : CODEC_ERROR_INVALID_DATA;
}

void SimpleVideoDecoder::releaseCodecContext(AVCodecContext *context) {
  if (!context) {
    return;
  }

  // `opaque` belongs to the decoder instance: get_format() reads the configured hardware format
  // through it. The sws context is a member of this decoder, not a codec-context attachment.
  avcodec_free_context(&context);
}

} // namespace coral
