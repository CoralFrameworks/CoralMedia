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

#include <coral/ffcodec/FfmpegVideoEncoder.h>

#include <coral/media/Format.h>
#include <coral/media/PixelBuffer.h>
#include <coral/media/Utilities.h>

#include "private/ffcodec/FfmpegCodecSupport.h"

#include <minilog/log.h>

#include <libavutil/hwcontext.h>

#include <libyuv.h>

#include <cstdlib>
#include <cstring>
#include <utility>

namespace coral {
namespace {

/**
 * Converts one input buffer into the software frame the encoder consumes. Hardware encoders take
 * different software formats (NVENC: YUV420P, VAAPI/QSV: NV12), so the conversion follows the target
 * format instead of assuming I420 like the original implementation did.
 */
bool convertToSoftwareFrame(const std::shared_ptr<AVPixelBuffer>& input, AVFrame* target,
    const AVPixelFormat format, SwsContext* swsContext) {
  if (input == nullptr || target == nullptr) return false;
  const int width = target->width;
  const int height = target->height;
  if (format == AV_PIX_FMT_YUV422P10LE) {
    if (swsContext == nullptr) return false;
    const uint8_t* sourceData[4] = {};
    int sourceLinesize[4] = {};
    if (input->getFormat() == PixelFormat::kFormatI420) {
      auto* sourceBuffer = static_cast<I420PixelBuffer*>(input.get());
      sourceData[0] = sourceBuffer->dataY();
      sourceData[1] = sourceBuffer->dataU();
      sourceData[2] = sourceBuffer->dataV();
      sourceLinesize[0] = sourceBuffer->strideY();
      sourceLinesize[1] = sourceBuffer->strideU();
      sourceLinesize[2] = sourceBuffer->strideV();
    } else if (input->getFormat() == PixelFormat::kFormatNV12) {
      auto* sourceBuffer = static_cast<NV12PixelBuffer*>(input.get());
      sourceData[0] = sourceBuffer->dataY();
      sourceData[1] = sourceBuffer->dataUV();
      sourceLinesize[0] = sourceBuffer->strideY();
      sourceLinesize[1] = sourceBuffer->strideUV();
    } else {
      return false;
    }
    return sws_scale(swsContext, sourceData, sourceLinesize, 0, height,
        target->data, target->linesize) > 0;
  }
  if (input->getFormat() == PixelFormat::kFormatI420) {
    auto* source = static_cast<I420PixelBuffer*>(input.get());
    if (format == AV_PIX_FMT_YUV420P) {
      return libyuv::I420Copy(source->dataY(), source->strideY(), source->dataU(),
                 source->strideU(), source->dataV(), source->strideV(), target->data[0],
                 target->linesize[0], target->data[1], target->linesize[1], target->data[2],
                 target->linesize[2], width, height) == 0;
    }
    if (format == AV_PIX_FMT_NV12) {
      return libyuv::I420ToNV12(source->dataY(), source->strideY(), source->dataU(),
                 source->strideU(), source->dataV(), source->strideV(), target->data[0],
                 target->linesize[0], target->data[1], target->linesize[1], width, height) == 0;
    }
    return false;
  }
  if (input->getFormat() == PixelFormat::kFormatNV12) {
    auto* source = static_cast<NV12PixelBuffer*>(input.get());
    if (format == AV_PIX_FMT_NV12) {
      return libyuv::NV12Copy(source->dataY(), source->strideY(), source->dataUV(),
                 source->strideUV(), target->data[0], target->linesize[0], target->data[1],
                 target->linesize[1], width, height) == 0;
    }
    if (format == AV_PIX_FMT_YUV420P) {
      return libyuv::NV12ToI420(source->dataY(), source->strideY(), source->dataUV(),
                 source->strideUV(), target->data[0], target->linesize[0], target->data[1],
                 target->linesize[1], target->data[2], target->linesize[2], width, height) == 0;
    }
  }
  return false;
}

} // namespace anonymous

FfmpegVideoEncoder::FfmpegVideoEncoder(const bool preferHardware)
    : running(false),
      requestEof(false),
      flushed(false),
      pCodecContext(nullptr),
      mPreferHardware(preferHardware) {
  cacheFrame = std::unique_ptr<AVFrame, AVFrameDeleter>(av_frame_alloc());
  cachePacket = std::unique_ptr<AVPacket, AVPacketDeleter>(av_packet_alloc());
  // The output pool was declared but never populated, so prepareFormat() indexed an empty vector and
  // crashed on the first software/hardware encode. Create the recyclable video packets up front.
  availableOutputBuffers.resize(availableOutputBufferCount);
  for (int index = 0; index < availableOutputBufferCount; ++index) {
    availableOutputBuffers[index] =
        std::make_shared<AVPacketBuffer>(this, MediaType::kMediaTypeVideo);
  }
}

FfmpegVideoEncoder::~FfmpegVideoEncoder() {
  releaseHardware();
  releaseSoftwareFrame();
  cacheFrame.reset();
  cachePacket.reset();
  mediaFormat.reset();
}

bool FfmpegVideoEncoder::configure(const std::shared_ptr<MediaFormat> &format,
  const std::shared_ptr<VideoSurface> &surface) {
  mediaFormat = format;
  auto result = initEncoder();
  if (result) {
    running = false;
    flushed = false;
  }
  return result;
}

void FfmpegVideoEncoder::start() {
  if (!pCodecContext) {
    MINILOG_ERROR("Failed to configure before start encoding");
    return;
  }
  if (thread == nullptr) {
    thread = std::make_unique<std::thread>(&FfmpegVideoEncoder::run, this);
  }
}

void FfmpegVideoEncoder::stop() {
  {
    std::unique_lock<std::mutex> lock(pending_lock_);
    if (running) {
      running = false;
      lock.unlock();
    }
    notify_cv_.notify_all();
  }
  if (thread) {
    if (thread->joinable()) {
      thread->join();
    } else {
      thread->detach();
    }
  }
  thread.reset();
}

void FfmpegVideoEncoder::flush() {
  std::unique_lock<std::mutex> lock(pending_lock_);
  if (running) {
    flushed = true;
    lock.unlock();
    notify_cv_.notify_all();
  } else {
    flushed = false;
    flushInternal();
  }
}

void FfmpegVideoEncoder::release() {
  stop();
  releaseHardware();
  releaseSoftwareFrame();
  pCodecContext.reset();
  clearBufferQueuesLocked();
}

std::shared_ptr<AVPixelBuffer> FfmpegVideoEncoder::dequeueInputBuffer() {
  std::unique_lock<std::mutex> lock(pending_lock_);
  if (availableInputBuffers.empty()) {
    auto pixelFormat = mediaFormat->getPixelFormat();
    if (pixelFormat == PixelFormat::kFormatI420) {
      return std::make_shared<I420PixelBuffer>(mediaFormat->getWidth(), mediaFormat->getHeight());
    } else if (pixelFormat == PixelFormat::kFormatNV12) {
      return std::make_shared<NV12PixelBuffer>(mediaFormat->getWidth(), mediaFormat->getHeight());
    }
    return nullptr;
  } else {
    auto buffer = std::move(availableInputBuffers.front());
    availableInputBuffers.pop_front();
    return buffer;
  }
}

void FfmpegVideoEncoder::queueInputBuffer(std::shared_ptr<AVPixelBuffer> buffer) {
  std::unique_lock<std::mutex> lock(pending_lock_);
  maybeNotifyError();
  if (buffer != nullptr) {
    queuedInputBuffers.push_back(buffer);
    maybeNotifyProcessLoop();
  }
}

void FfmpegVideoEncoder::recycleInputBuffer(const std::shared_ptr<AVPixelBuffer>& buffer) {
  if (buffer == nullptr) {
    return;
  }
  std::unique_lock<std::mutex> lock(pending_lock_);
  availableInputBuffers.push_back(buffer);
}

std::shared_ptr<AVPacketBuffer> FfmpegVideoEncoder::dequeueOutputBuffer() {
  std::shared_ptr<AVPacketBuffer> outputBuffer = nullptr;
  std::unique_lock<std::mutex> lock(pending_lock_);
  maybeNotifyError();
  if (!queuedOutputBuffers.empty()) {
    outputBuffer = std::move(queuedOutputBuffers.front());
    queuedOutputBuffers.pop_front();
  }
  return outputBuffer;
}

void FfmpegVideoEncoder::releaseOutputBuffer(const std::shared_ptr<AVPacketBuffer> &outputBuffer, bool render) {
  if (outputBuffer) {
    outputBuffer->release();
  }
}

void FfmpegVideoEncoder::signalEndOfInputStream() {
  auto inputBuffer = dequeueInputBuffer();
  if (inputBuffer != nullptr) {
    inputBuffer->clear();
    inputBuffer->setFlags(AVBufferFlags::kEndOfStream);
    queueInputBuffer(inputBuffer);
  } else {
    std::unique_lock<std::mutex> lock(pending_lock_);
    requestEof = true;
    maybeNotifyProcessLoop();
  }
}

void FfmpegVideoEncoder::recycleBuffer(std::shared_ptr<AVPixelBuffer> inputBuffer) {
  std::unique_lock<std::mutex> lock(pending_lock_);
  if (inputBuffer != nullptr) {
    inputBuffer->clear();
    availableInputBuffers.push_back(std::move(inputBuffer));
    maybeNotifyProcessLoop();
  }
}

void FfmpegVideoEncoder::recycleBuffer(std::shared_ptr<AVPacketBuffer> packetBuffer) {
  std::unique_lock<std::mutex> lock(pending_lock_);
  if (packetBuffer != nullptr) {
    packetBuffer->clear();
    availableOutputBuffers[availableOutputBufferCount++] = std::move(packetBuffer);
    maybeNotifyProcessLoop();
  }
}

bool FfmpegVideoEncoder::encode() {
  std::shared_ptr<AVPixelBuffer> inputBuffer;
  bool flushEncoder;
  {
    std::unique_lock<std::mutex> lock(pending_lock_);
    while (running && !canProcessBuffer()) {
      notify_cv_.wait(lock);
    }
    if (!running) {
      return false;
    }
    inputBuffer = queuedInputBuffers.front();
    queuedInputBuffers.pop_front();
    flushEncoder = flushed;
    flushed = false;
  }

  if (flushEncoder) {
    flushInternal();
  }

  // discard frame
  if (inputBuffer->isDiscard()) {
    inputBuffer->release();
    return true;
  }

  // queue end of stream frame
  if (inputBuffer->isEndOfStream()) {
    inputBuffer->release();
    auto outputBuffer = dequeueAvailableOutputBuffer();
    outputBuffer->clear();
    outputBuffer->setFlags(AVBufferFlags::kEndOfStream);
    queueOutputBuffer(std::move(outputBuffer));
    return true;
  }

  // prepare cache frame
  cacheFrame->pts = av_rescale_q(inputBuffer->timeUs(), AVRational{1, AV_TIME_BASE}, pCodecContext->time_base);
  if (!convertToSoftwareFrame(inputBuffer, cacheFrame.get(), mSoftwarePixelFormat, mSwsContext)) {
    inputBuffer->release();
    MINILOG_ERROR("Unsupported frame conversion for encoding: {} -> {}",
        static_cast<int>(inputBuffer->getFormat()),
        av_get_pix_fmt_name(mSoftwarePixelFormat) != nullptr
            ? av_get_pix_fmt_name(mSoftwarePixelFormat)
            : "none");
    return false;
  }

  if (isVaapi()) {
    if (mHwFramesContext == nullptr || mHwFrame == nullptr) {
      inputBuffer->release();
      MINILOG_ERROR("The VAAPI encoder has no hardware frames context");
      return false;
    }
    av_frame_unref(mHwFrame.get());
    int ret = av_hwframe_get_buffer(mHwFramesContext, mHwFrame.get(), 0);
    if (ret < 0) {
      inputBuffer->release();
      MINILOG_ERROR("Failed to allocate a VAAPI frame: {}", ffErrorString(ret));
      return false;
    }
    mHwFrame->pts = cacheFrame->pts;
    ret = av_hwframe_transfer_data(mHwFrame.get(), cacheFrame.get(), 0);
    if (ret < 0) {
      inputBuffer->release();
      MINILOG_ERROR("Failed to upload the frame to VAAPI: {}", ffErrorString(ret));
      return false;
    }
    encodeFrame(mHwFrame.get());
  } else {
    // NVENC and QSV accept system-memory frames and upload internally.
    encodeFrame(cacheFrame.get());
  }
  inputBuffer->release();
  return true;
}

bool FfmpegVideoEncoder::initEncoder() {
  int ret;
  auto mimeType = mediaFormat->getMimeType();
  if (mimeType.empty()) {
    MINILOG_ERROR("Failed to find mime type to configure video encoder");
    return false;
  }

  auto codec_id = FfmpegUtils::convertToCodecID(mimeType);
  if (codec_id == AV_CODEC_ID_NONE) {
    MINILOG_ERROR("Failed to init: codec id is {}", avcodec_get_name(codec_id));
    return false;
  }

  auto inputPixelFormat = FfmpegUtils::convertToAVPixelFormat(mediaFormat->getPixelFormat());
  if (inputPixelFormat == AV_PIX_FMT_NONE) {
    MINILOG_ERROR("Failed to find pixel format: {}", av_get_pix_fmt_name(inputPixelFormat));
    return false;
  }

  // A reconfigure owns a new device and frames context; release the previous encoder's ones first.
  releaseHardware();
  releaseSoftwareFrame();

  const AVCodec* codec = nullptr;
  mEncoderName.clear();
  mVaapiEncoding = false;
  mQsvEncoding = false;
  if (mPreferHardware) {
    auto codecType = mediaFormat->getVideoCodecType();
    if (codecType == VideoCodecType::kVideoCodecTypeInvalid) {
      codecType = FfmpegUtils::convertToVideoCodecType(codec_id);
    }
    mEncoderName = ffmpeg_detail::selectHardwareEncoder(codecType);
    if (mEncoderName.empty()) {
      MINILOG_ERROR("No hardware encoder is available for {}", avcodec_get_name(codec_id));
      return false;
    }
    codec = avcodec_find_encoder_by_name(mEncoderName.c_str());
    if (codec == nullptr) {
      MINILOG_ERROR("Failed to find the hardware encoder {}", mEncoderName);
      return false;
    }
  } else {
    auto codecType = mediaFormat->getVideoCodecType();
    if (codecType == VideoCodecType::kVideoCodecTypeInvalid) {
      codecType = FfmpegUtils::convertToVideoCodecType(codec_id);
    }
    // Resolve the software encoder by name. avcodec_find_encoder() returns the first registered
    // encoder for the codec and may pick h264_nvenc/h264_vaapi, while the software path must pick
    // the CPU encoder (libopenh264/libkvazaar, or prores_ks for ProRes).
    mEncoderName = ffmpeg_detail::selectSoftwareEncoder(codecType);
    if (mEncoderName.empty()) {
      MINILOG_ERROR("Failed to find a software encoder for {}", avcodec_get_name(codec_id));
      return false;
    }
    codec = avcodec_find_encoder_by_name(mEncoderName.c_str());
    if (codec == nullptr) {
      MINILOG_ERROR("Failed to find encoder {}: {}", mEncoderName, avcodec_get_name(codec_id));
      return false;
    }
  }

  // create codec context
  pCodecContext.reset(avcodec_alloc_context3(codec));
  if (!pCodecContext) {
    MINILOG_ERROR("Failed to allocate encoder context.");
    return false;
  }

  pCodecContext->width = mediaFormat->getWidth();
  pCodecContext->height = mediaFormat->getHeight();
  auto frameRate = DEFAULT_FRAME_RATE;
  if (mediaFormat->getFrameRate() > 0) {
    frameRate = mediaFormat->getFrameRate();
  }
  pCodecContext->framerate = AVRational{frameRate, 1};
  pCodecContext->gop_size = frameRate;
  pCodecContext->time_base = av_d2q(1.0 / frameRate, 120);
  pCodecContext->max_b_frames = 0;
  pCodecContext->err_recognition = AV_EF_IGNORE_ERR;
  if (!mPreferHardware &&
      (codec_id == AV_CODEC_ID_H264 || codec_id == AV_CODEC_ID_HEVC)) {
    // OpenH264 and Kvazaar only emit their parameter sets as extradata when global headers are
    // requested. The MP4/QuickTime sample description needs those headers out-of-band; in-band
    // SPS/PPS alone gives an empty avcC/hvcC box.
    pCodecContext->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  }
  // The exported bitrate is a property of the track format, not a decoder setting. Hardware
  // encoders pick their own default (often a much higher one) when the context leaves it unset,
  // which made the export presets and the multi-pass file-length targeting ineffective.
  const int averageBitrate = mediaFormat->getAverageBitrate();
  const int peakBitrate = mediaFormat->getPeakBitrate();
  const int bitrate = averageBitrate > 0 ? averageBitrate
    : (peakBitrate > 0 ? peakBitrate : mediaFormat->getBitrate());
  if (bitrate > 0) {
    pCodecContext->bit_rate = bitrate;
    if (peakBitrate > 0) {
      pCodecContext->rc_max_rate = peakBitrate;
    }
  }
  if (!mPreferHardware && mEncoderName == "libopenh264" && bitrate > 0) {
    // OpenH264 defaults to quality mode, which ignores the target bitrate and lets an export
    // ignore its file-length limit. Use its bitrate controller and allow it to skip frames, as the
    // hardware encoders do when the requested rate cannot be met.
    av_opt_set(pCodecContext->priv_data, "rc_mode", "bitrate", 0);
    av_opt_set_int(pCodecContext->priv_data, "allow_skip_frames", 1, 0);
  }
  if (!mPreferHardware && codec_id == AV_CODEC_ID_H264) {
    // Keep the profile the export preset/source asked for where OpenH264 supports it; otherwise it
    // falls back to Constrained Baseline even when the input format is High profile.
    switch (mediaFormat->getProfile()) {
      case AV_PROFILE_H264_HIGH:
      case AV_PROFILE_H264_MAIN:
      case AV_PROFILE_H264_CONSTRAINED_BASELINE:
        pCodecContext->profile = mediaFormat->getProfile();
        break;
      default:
        break;
    }
  }

  if (mPreferHardware) {
    const auto hasSuffix = [this](const char* suffix) {
      const size_t length = std::strlen(suffix);
      return mEncoderName.size() > length &&
             mEncoderName.compare(mEncoderName.size() - length, length, suffix) == 0;
    };
    if (hasSuffix("_vaapi")) {
      // VAAPI encodes AV_PIX_FMT_VAAPI frames, uploaded from a system-memory NV12 frame.
      mVaapiEncoding = true;
      mSoftwarePixelFormat = AV_PIX_FMT_NV12;
      pCodecContext->pix_fmt = AV_PIX_FMT_VAAPI;
      pCodecContext->sw_pix_fmt = AV_PIX_FMT_NV12;
      if (!initVaapiFrames()) {
        releaseHardware();
        pCodecContext.reset();
        return false;
      }
      mHwFrame = std::unique_ptr<AVFrame, AVFrameDeleter>(av_frame_alloc());
      if (mHwFrame == nullptr) {
        MINILOG_ERROR("Failed to allocate the VAAPI encode frame");
        releaseHardware();
        pCodecContext.reset();
        return false;
      }
    } else if (hasSuffix("_qsv")) {
      // The QSV encoders accept system-memory NV12 frames and upload them to the GPU internally.
      mQsvEncoding = true;
      mSoftwarePixelFormat = AV_PIX_FMT_NV12;
      pCodecContext->pix_fmt = AV_PIX_FMT_NV12;
    } else {
      // NVENC takes system-memory frames (the pipeline provides I420) and uploads them itself.
      mSoftwarePixelFormat = AV_PIX_FMT_YUV420P;
      pCodecContext->pix_fmt = AV_PIX_FMT_YUV420P;
    }
  } else {
    if (codec_id == AV_CODEC_ID_PRORES) {
      // FFmpeg's ProRes encoders consume planar 10-bit 4:2:2 (or 4:4:4), never the 8-bit I420/NV12
      // the rest of the pipeline produces. The conversion is done by the swscale context created
      // below; the output format still names the source pixel format for the upstream frames.
      mSoftwarePixelFormat = AV_PIX_FMT_YUV422P10LE;
      pCodecContext->pix_fmt = mSoftwarePixelFormat;
      const int profile = mediaFormat->getProfile();
      pCodecContext->profile =
          profile > 0 ? profile : AV_PROFILE_PRORES_STANDARD;
      if (pCodecContext->priv_data != nullptr) {
        av_opt_set_int(pCodecContext->priv_data, "profile", pCodecContext->profile, 0);
      }
    } else {
      pCodecContext->pix_fmt = inputPixelFormat;
      mSoftwarePixelFormat = inputPixelFormat;
    }
  }

  if (mSoftwarePixelFormat == AV_PIX_FMT_YUV422P10LE) {
    mSwsContext = sws_getContext(mediaFormat->getWidth(), mediaFormat->getHeight(),
        inputPixelFormat, mediaFormat->getWidth(), mediaFormat->getHeight(),
        mSoftwarePixelFormat, SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (mSwsContext == nullptr) {
      releaseHardware();
      releaseSoftwareFrame();
      pCodecContext.reset();
      MINILOG_ERROR("Failed to create the software conversion context for ProRes");
      return false;
    }
  }

  // open video encoder
  if ((ret = avcodec_open2(pCodecContext.get(), codec, nullptr)) < 0) {
    const std::string encoderName =
        mEncoderName.empty() ? avcodec_get_name(codec_id) : mEncoderName;
    MINILOG_ERROR("Failed to open video encoder {}: {}", encoderName, ffErrorString(ret));
    releaseHardware();
    pCodecContext.reset();
    return false;
  }

  cacheFrame->width = pCodecContext->width;
  cacheFrame->height = pCodecContext->height;
  cacheFrame->format = mSoftwarePixelFormat;
  ret = av_image_alloc(cacheFrame->data, cacheFrame->linesize, cacheFrame->width,
      cacheFrame->height, mSoftwarePixelFormat, 1);
  if (ret < 0) {
    MINILOG_ERROR("Failed to allocate the software encode frame: {}", ffErrorString(ret));
    releaseHardware();
    pCodecContext.reset();
    cacheFrame->format = AV_PIX_FMT_NONE;
    return false;
  }

  if ((codec_id == AV_CODEC_ID_H264 || codec_id == AV_CODEC_ID_HEVC) &&
      pCodecContext->extradata != nullptr && pCodecContext->extradata_size > 0) {
    // The input format carries the source's parameter sets. The encoder may produce a different
    // SPS/PPS (OpenH264 defaults to a different profile than the source), and the native muxer
    // writes the sample entry from the format marker rather than the codec-config packet. Publish
    // the encoder's parameter sets on the output format so the container describes the samples it
    // actually contains.
    mediaFormat->setCsdList({ std::vector<uint8_t>(pCodecContext->extradata,
      pCodecContext->extradata + pCodecContext->extradata_size) });
    if (pCodecContext->profile > 0) {
      mediaFormat->setProfile(pCodecContext->profile);
    }
    if (pCodecContext->level > 0) {
      mediaFormat->setLevel(pCodecContext->level);
    }
  }

  return true;
}

bool FfmpegVideoEncoder::initVaapiFrames() {
  const char* configured = std::getenv("CORAL_HW_DEVICE");
  const char* deviceName = (configured != nullptr && *configured != '\0') ? configured : nullptr;

  AVBufferRef* device = nullptr;
  int ret = av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, deviceName, nullptr, 0);
  if (ret < 0) {
    MINILOG_ERROR("Failed to open the VAAPI encoder device: {}", ffErrorString(ret));
    return false;
  }
  mHwDeviceContext = device;

  AVBufferRef* frames = av_hwframe_ctx_alloc(device);
  if (frames == nullptr) {
    MINILOG_ERROR("Failed to allocate the VAAPI frames context");
    return false;
  }
  auto* framesContext = reinterpret_cast<AVHWFramesContext*>(frames->data);
  framesContext->format = AV_PIX_FMT_VAAPI;
  framesContext->sw_format = AV_PIX_FMT_NV12;
  framesContext->width = pCodecContext->width;
  framesContext->height = pCodecContext->height;
  framesContext->initial_pool_size = 20;
  ret = av_hwframe_ctx_init(frames);
  if (ret < 0) {
    MINILOG_ERROR("Failed to initialise the VAAPI frames context: {}", ffErrorString(ret));
    av_buffer_unref(&frames);
    return false;
  }
  mHwFramesContext = frames;
  pCodecContext->hw_frames_ctx = av_buffer_ref(frames);
  if (pCodecContext->hw_frames_ctx == nullptr) {
    MINILOG_ERROR("Failed to reference the VAAPI frames context");
    return false;
  }
  return true;
}

void FfmpegVideoEncoder::releaseHardware() {
  // The hardware frame references the frames context, so it goes first.
  mHwFrame.reset();
  if (pCodecContext != nullptr && pCodecContext->hw_frames_ctx != nullptr) {
    av_buffer_unref(&pCodecContext->hw_frames_ctx);
  }
  if (mHwFramesContext != nullptr) {
    av_buffer_unref(&mHwFramesContext);
  }
  if (mHwDeviceContext != nullptr) {
    av_buffer_unref(&mHwDeviceContext);
  }
  mVaapiEncoding = false;
  mQsvEncoding = false;
  mEncoderName.clear();
}

void FfmpegVideoEncoder::releaseSoftwareFrame() {
  if (mSwsContext != nullptr) {
    sws_freeContext(mSwsContext);
    mSwsContext = nullptr;
  }
  if (cacheFrame != nullptr) {
    // av_image_alloc() owns one allocation at data[0]; av_frame_unref() does not free it because the
    // frame has no buf[] reference to it.
    if (cacheFrame->data[0] != nullptr) {
      av_freep(&cacheFrame->data[0]);
    }
    av_frame_unref(cacheFrame.get());
    cacheFrame->format = AV_PIX_FMT_NONE;
  }
  mSoftwarePixelFormat = AV_PIX_FMT_NONE;
}

void FfmpegVideoEncoder::prepareFormat() {
  auto frameRate = (int)av_q2d(pCodecContext->framerate);
  if (frameRate < 0) {
    frameRate = DEFAULT_FRAME_RATE;
  }
  mediaFormat->setFrameRate(frameRate);
  if (pCodecContext->bit_rate > 0) {
    mediaFormat->setAverageBitrate(pCodecContext->bit_rate);
  }

  auto outputBuffer = dequeueAvailableOutputBuffer();
  outputBuffer->clear();
  outputBuffer->setFormat(getOutputFormat());
  queueOutputBuffer(std::move(outputBuffer));
}

void FfmpegVideoEncoder::prepareCodecConfig() {
  // copy extra data to output buffer
  if (pCodecContext != nullptr
      && pCodecContext->extradata != nullptr
      && pCodecContext->extradata_size > 0) {
    auto outputBuffer = dequeueAvailableOutputBuffer();
    outputBuffer->clear();
    outputBuffer->setFlags(AVBufferFlags::kCodecConfig);
    outputBuffer->timeUs(0);
    auto outputData = outputBuffer->data();
    if (outputData == nullptr) {
      outputBuffer->ensureSpaceForWrite(pCodecContext->extradata_size);
      outputData = outputBuffer->data();
    }
    outputData->position(0);
    outputData->put(pCodecContext->extradata, pCodecContext->extradata_size);
    outputData->flip();
    queueOutputBuffer(std::move(outputBuffer));
  }
}

void FfmpegVideoEncoder::flushInternal() {
  clearBufferQueuesLocked();
  if (pCodecContext) {
    avcodec_flush_buffers(pCodecContext.get());
  }
}

void FfmpegVideoEncoder::clearBufferQueuesLocked() {
  while (!queuedInputBuffers.empty()) {
    queuedInputBuffers.front()->release();
    queuedInputBuffers.pop_front();
  }
  while (!queuedOutputBuffers.empty()) {
    queuedOutputBuffers.front()->release();
    queuedOutputBuffers.pop_front();
  }
}

void FfmpegVideoEncoder::encodeFrame(AVFrame *frame) {
  int ret;

  // send video frame to encode
  ret = avcodec_send_frame(pCodecContext.get(), frame);
  if (ret < 0) {
    MINILOG_ERROR("Failed to call avcodec_send_frame: {}", ffErrorString(ret));
    return;
  }

  auto packet = cachePacket.get();
  av_packet_unref(packet);
  while (true) {
    // Receive one encoded frame from the encoder.
    ret = avcodec_receive_packet(pCodecContext.get(), packet);
    if (ret == AVERROR(EAGAIN)) {
      break;
    } else if (ret == AVERROR_EOF) {
      auto outputBuffer = dequeueAvailableOutputBuffer();
      outputBuffer->clear();
      outputBuffer->setFlags(AVBufferFlags::kEndOfStream);
      queueOutputBuffer(std::move(outputBuffer));
      break;
    } else if (ret < 0) {
      MINILOG_ERROR("Failed to call avcodec_receive_packet: {}", ffErrorString(ret));
      break;
    } else {
      auto buffer = dequeueAvailableOutputBuffer();
      buffer->clear();
      if (packet->flags & AV_PKT_FLAG_KEY) {
        buffer->setFlags(AVBufferFlags::kKeyFrame);
      }
      auto timeUs = av_rescale_q(packet->pts, pCodecContext->time_base, AVRational{1, AV_TIME_BASE});
      buffer->timeUs(timeUs);
      auto outputBuffer = buffer->data();
      if (outputBuffer == nullptr) {
        buffer->ensureSpaceForWrite(packet->size);
        outputBuffer = buffer->data();
      }
      outputBuffer->position(0);
      outputBuffer->put(packet->data, packet->size);
      outputBuffer->flip();
      queueOutputBuffer(std::move(buffer));
    }
  }
}

void FfmpegVideoEncoder::releaseCodecContext(AVCodecContext *codecContext) {
  if (codecContext) {
    avcodec_free_context(&codecContext);
  }
}

} // namespace coral
