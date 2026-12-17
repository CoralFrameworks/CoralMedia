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

#include "FrameworkVideoCodecFactory.h"

#include <coral/media/Utilities.h>
#include <coral/media/VideoDecoderPolicy.h>

#include <minilog/log.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

#if defined(CORAL_SUPPORTS_FFMPEG)
#if defined(__linux__)
#include <coral/ffcodec/FfmpegPlatformVideoCodecFactory.h>
#endif
#include <coral/ffcodec/FfmpegVideoCodecFactory.h>
#endif

using namespace coral;

namespace {

/**
 * One input sample kept while the platform decoder is tried.
 *
 * The decoder pool reuses its input buffers, so keeping the `shared_ptr` only remembered the last
 * sample written into that pool slot. The fallback then replayed the same packet sixteen times and
 * lost the keyframe, which made the software decoder report an MMCO reference error and produce no
 * frame. The history owns the bytes.
 */
struct FallbackHistoryEntry {
  std::vector<uint8_t> data;
  int64_t timeUs = 0;
  int streamIndex = 0;
  bool keyFrame = false;
  bool codecConfig = false;
  bool firstSample = false;
};

/**
 * A video decoder that falls back to a software decoder when the platform decoder accepts input but
 * never produces a frame. This mirrors ExoPlayer's decoder fallback: the primary decoder is used
 * until it stalls, then the already configured software decoder is primed with the buffered input
 * samples.
 */
class FallbackVideoDecoder final : public VideoDecoder {
public:
  FallbackVideoDecoder(std::unique_ptr<VideoDecoder> primary,
    std::unique_ptr<VideoDecoder> secondary)
    : primary_(std::move(primary)),
      secondary_(std::move(secondary)),
      active_(primary_.get()) {
  }

  bool configure(const std::shared_ptr<MediaFormat>& format, const std::shared_ptr<VideoSurface>& surface) override {
    format_ = format;
    const bool primaryConfigured = primary_->configure(format, surface);
    const bool secondaryConfigured = secondary_->configure(format, surface);
    if (!primaryConfigured && !secondaryConfigured) {
      return false;
    }
    active_ = primaryConfigured ? primary_.get() : secondary_.get();
    return true;
  }

  void start() override {
    active_->start();
    if (active_ == primary_.get()) {
      secondary_->start();
    }
  }

  void stop() override {
    primary_->stop();
    secondary_->stop();
  }

  void flush() override {
    primary_->flush();
    secondary_->flush();
    history_.clear();
    outputs_ = 0;
    hasQueuedSinceFlush_ = false;
  }

  void release() override {
    primary_->release();
    secondary_->release();
  }

  std::shared_ptr<AVPacketBuffer> dequeueInputBuffer() override {
    return active_->dequeueInputBuffer();
  }

  void queueInputBuffer(std::shared_ptr<AVPacketBuffer> inputBuffer) override {
    // Count the time since the first sample queued after a flush as well as the sample count. The
    // renderer fills the whole input pool in a few milliseconds, before a hardware decoder can
    // return its first frame (a 4K HDR VideoToolbox session takes longer than that), so a sample
    // count alone made a healthy platform decoder look stalled immediately after a seek and
    // switched to FFmpeg for no reason.
    if (!hasQueuedSinceFlush_) {
      firstQueuedAt_ = std::chrono::steady_clock::now();
      hasQueuedSinceFlush_ = true;
    }
    if (active_ == primary_.get() && !switched_ && outputs_ == 0 && inputBuffer != nullptr &&
        !inputBuffer->flagsOnly() && inputBuffer->size() > 0 && inputBuffer->array() != nullptr) {
      FallbackHistoryEntry entry;
      entry.data.assign(inputBuffer->array(), inputBuffer->array() + inputBuffer->size());
      entry.timeUs = inputBuffer->timeUs();
      entry.streamIndex = inputBuffer->streamIndex();
      entry.keyFrame = inputBuffer->isKeyFrame();
      entry.codecConfig = inputBuffer->isCodecConfig();
      entry.firstSample = inputBuffer->isFirstSample();
      // Replaying from an arbitrary packet can start the software decoder mid-GOP, which is exactly
      // what produces FFmpeg's "mmco: unref short failure". Keep the replay range anchored at the
      // newest keyframe.
      if (entry.keyFrame) history_.clear();
      history_.push_back(std::move(entry));
      while (history_.size() > 32) {
        history_.pop_front();
      }
    }
    active_->queueInputBuffer(std::move(inputBuffer));
    ++queued_;
  }

  std::shared_ptr<AVPixelBuffer> dequeueOutputBuffer() override {
    auto output = active_->dequeueOutputBuffer();
    if (output != nullptr) {
      ++outputs_;
      history_.clear();
      return output;
    }
    // A platform decoder that rejects input (HEVC on some drivers returns MF_E_INVALIDMEDIATYPE)
    // never produces an output buffer, so waiting for the "no frame after N samples" heuristic would
    // leave the picture black. Switch as soon as the decoder reports the error.
    const bool primaryFailed =
      active_ == primary_.get() && !switched_ && primary_->hasDecodeError();
    const bool waitedForOutput = hasQueuedSinceFlush_ &&
      std::chrono::steady_clock::now() - firstQueuedAt_ >= std::chrono::milliseconds(1000);
    if (primaryFailed) {
      MINILOG_INFO("video decoder factory: the primary decoder reported an error, switching to the software decoder");
    }
    if (active_ == primary_.get() && !switched_ &&
        (primaryFailed || (outputs_ == 0 && queued_ >= 16 && waitedForOutput))) {
      switchToSecondary();
      output = active_->dequeueOutputBuffer();
      if (output != nullptr) {
        ++outputs_;
        history_.clear();
      }
    }
    return output;
  }

  void releaseOutputBuffer(const std::shared_ptr<AVPixelBuffer>& outputBuffer, const bool render) override {
    active_->releaseOutputBuffer(outputBuffer, render);
  }

  void signalEndOfInputStream() override {
    active_->signalEndOfInputStream();
  }

  [[nodiscard]] const std::shared_ptr<MediaFormat>& getOutputFormat() const override {
    return active_->getOutputFormat();
  }

  [[nodiscard]] bool hasDecodeError() const override {
    // Only the decoder that is running can be failing. A secondary that was configured but never used
    // reports no frames of its own, and asking it made the export pipeline treat the decoder as broken
    // before the platform decoder had produced a single frame.
    return active_ != nullptr && active_->hasDecodeError();
  }

  [[nodiscard]] const char* getName() const override {
    // Reporting the active decoder rather than this wrapper's name is what makes the statistics
    // panel and the decoder-initialized log show the decoder that is really running; a fallback
    // switch is logged where it happens.
    return active_ != nullptr ? active_->getName() : "FallbackVideoDecoder";
  }

  /** Answers for the decoder it is currently using, so a fallback to software reports software. */
  [[nodiscard]] bool isHardwareAccelerated() const override {
    return active_ != nullptr && active_->isHardwareAccelerated();
  }

  void setOutputStartTimeUs(const int64_t outputStartTimeUs) override {
    primary_->setOutputStartTimeUs(outputStartTimeUs);
    secondary_->setOutputStartTimeUs(outputStartTimeUs);
  }

private:
  void switchToSecondary() {
    MINILOG_INFO("video decoder factory: switchToSecondary (queued={} outputs={})", queued_, outputs_);
    switched_ = true;
    secondary_->flush();
    secondary_->start();
    active_ = secondary_.get();
    // The history owns the payloads, so a replay cannot recycle a primary pool buffer into the
    // secondary. Each sample is still copied into a buffer the secondary allocated.
    for (const FallbackHistoryEntry& packet: history_) {
      auto copy = secondary_->dequeueInputBuffer();
      if (copy == nullptr) {
        break;
      }
      copy->ensureSpaceForWrite(packet.data.size());
      if (!packet.data.empty() && copy->array() != nullptr) {
        std::memcpy(copy->array(), packet.data.data(), packet.data.size());
      }
      // A packet is described by its limit and position, not only by its payload: without these the
      // decoder sees a zero-length sample.
      if (copy->data() != nullptr) {
        copy->data()->limit(static_cast<int>(packet.data.size()));
        copy->data()->position(0);
      }
      copy->timeUs(packet.timeUs);
      copy->setStreamIndex(packet.streamIndex);
      copy->setFlags(AVBuffer::Flags::kNone);
      if (packet.keyFrame) copy->addFlag(AVBuffer::Flags::kKeyFrame);
      if (packet.codecConfig) copy->addFlag(AVBuffer::Flags::kCodecConfig);
      if (packet.firstSample) copy->addFlag(AVBuffer::Flags::kFirstSample);
      secondary_->queueInputBuffer(std::move(copy));
    }
    history_.clear();
    MINILOG_DEBUG("the video decoder fell back to {} after {} queued buffers", secondary_->getName(),
      queued_);
  }

  std::unique_ptr<VideoDecoder> primary_;
  std::unique_ptr<VideoDecoder> secondary_;
  VideoDecoder* active_;
  std::shared_ptr<MediaFormat> format_;
  std::deque<FallbackHistoryEntry> history_;
  int64_t queued_ = 0;
  int64_t outputs_ = 0;
  bool switched_ = false;
  bool hasQueuedSinceFlush_ = false;
  std::chrono::steady_clock::time_point firstQueuedAt_{};
};

} // namespace anonymous


FrameworkVideoCodecFactory::FrameworkVideoCodecFactory() {
  builtinFactory = CreateBuiltinVideoCodecFactory();
#if defined(CORAL_SUPPORTS_FFMPEG)
#if defined(__linux__)
  // Linux has no OS codec API: FFmpeg's hardware codecs are the platform path. The software factory
  // stays the fallback for codecs the accelerators do not implement.
  platformFactory = CreateFfmpegPlatformVideoCodecFactory();
#endif
  softwareFactory = std::make_unique<FfmpegVideoCodecFactory>();
#endif
}

FrameworkVideoCodecFactory::~FrameworkVideoCodecFactory() = default;

void FrameworkVideoCodecFactory::setSoftwareFactory(std::unique_ptr<VideoCodecFactory> factory) {
  softwareFactory = std::move(factory);
}

bool FrameworkVideoCodecFactory::isSupportedCodec(VideoCodecType codecType, bool decoder) {
  if (builtinFactory->isSupportedCodec(codecType, decoder) ||
      (platformFactory && platformFactory->isSupportedCodec(codecType, decoder)) ||
      (softwareFactory && softwareFactory->isSupportedCodec(codecType, decoder))) {
    return true;
  }
  return false;
}

bool FrameworkVideoCodecFactory::supportsAlphaEncoding(const VideoCodecType codecType) {
  return (builtinFactory && builtinFactory->supportsAlphaEncoding(codecType)) ||
         (platformFactory && platformFactory->supportsAlphaEncoding(codecType)) ||
         (softwareFactory && softwareFactory->supportsAlphaEncoding(codecType));
}

std::unique_ptr<VideoDecoder>
FrameworkVideoCodecFactory::createVideoDecoder(const VideoCodecType codecType,
  const CodecManufacturer manufacturer, const bool secure) {
  if (secure) {
    return builtinFactory->createVideoDecoder(codecType, manufacturer, true);
  }
  // HEVC goes to FFmpeg by default: the Media Foundation HEVC transform on this class of machine
  // accepts the stream but rejects every sample (0xC00D3E8C), and its fallback frames cannot reach
  // the zero-copy input anyway. `CORAL_HEVC_MFT=1` opts back into the platform decoder.
  // The HEVC default is a Windows workaround: the Media Foundation HEVC transform of that class of
  // machine rejects every sample, so HEVC starts on FFmpeg. On Linux the FFmpeg decoder is the only
  // decoder and it may use NVDEC, so forcing software there would disable the hardware path.
  bool forceSoftware = std::getenv("CORAL_FORCE_FFMPEG_VIDEO") != nullptr;
#if defined(WINDOWS) || defined(WIN32)
  forceSoftware = forceSoftware ||
                  (codecType == VideoCodecType::kVideoCodecTypeHevc &&
                   std::getenv("CORAL_HEVC_MFT") == nullptr);
#endif
  MINILOG_DEBUG("video decoder factory: codecType={} forceSoftware={} builtinSupported={} softwareSupported={}",
    static_cast<int>(codecType), forceSoftware ? 1 : 0,
    builtinFactory->isSupportedCodec(codecType, true) ? 1 : 0,
    softwareFactory != nullptr && softwareFactory->isSupportedCodec(codecType, true) ? 1 : 0);
  if (forceSoftware && softwareFactory && softwareFactory->isSupportedCodec(codecType, true)) {
    return softwareFactory->createVideoDecoder(codecType, manufacturer, false);
  }
  // Prefer the platform decoder even for H.264/HEVC: it is the zero-copy path the effect input
  // expects, and the FallbackVideoDecoder below switches to FFmpeg only when the platform decoder
  // accepts input but stops producing frames. Forcing FFmpeg first made HLS/DASH H.264 streams
  // publish one frame and then stall, while local files still worked.
  std::unique_ptr<VideoDecoder> primary = nullptr;
  if (builtinFactory->isSupportedCodec(codecType, true)) {
    primary = builtinFactory->createVideoDecoder(codecType, manufacturer, false);
  }
  if (std::getenv("CORAL_FORCE_WMF_VIDEO") && primary != nullptr) {
    return primary;
  }
  std::unique_ptr<VideoDecoder> secondary = nullptr;
  if (softwareFactory && softwareFactory->isSupportedCodec(codecType, true)) {
    secondary = softwareFactory->createVideoDecoder(codecType, manufacturer, false);
  }
  // An export disables the fallback while it runs: pairing the platform decoder with a second decoder
  // stops the platform one from producing its first frame in the write pipeline (see
  // <media/VideoDecoderPolicy.h>). With the fallback off, a decoder is a single decoder -- the platform
  // one when it can decode the codec, the software one otherwise.
  const bool fallbackAllowed = videoDecoderFallbackEnabled();
  if (primary != nullptr && secondary != nullptr && fallbackAllowed) {
    return std::make_unique<FallbackVideoDecoder>(std::move(primary), std::move(secondary));
  }
  return primary != nullptr ? std::move(primary) : std::move(secondary);
}

std::unique_ptr<VideoEncoder>
FrameworkVideoCodecFactory::createVideoEncoder(const VideoCodecType codecType, const CodecManufacturer manufacturer,
  const std::shared_ptr<SurfaceHolder>& surfaceHolder) {
  std::unique_ptr<VideoEncoder> encoder = nullptr;
  // On Linux the hardware request is served by the FFmpeg platform factory (NVENC/VAAPI/QSV), which
  // is the counterpart of the Media Foundation/VideoToolbox encoder on the other platforms.
  if (manufacturer == CodecManufacturer::kHardware && platformFactory != nullptr &&
      platformFactory->isSupportedCodec(codecType, false)) {
    encoder = platformFactory->createVideoEncoder(codecType, manufacturer, surfaceHolder);
  }
  if (!encoder && builtinFactory->isSupportedCodec(codecType, false)) {
    encoder = builtinFactory->createVideoEncoder(codecType, manufacturer, surfaceHolder);
  }
  if (!encoder && softwareFactory && softwareFactory->isSupportedCodec(codecType, false)) {
    // The software factory only creates software encoders, so the fallback is a software request even
    // when the caller asked for hardware. Passing the original kHardware made the fallback return
    // null instead of using the software encoder of a codec such as MPEG-4.
    encoder = softwareFactory->createVideoEncoder(
        codecType, CodecManufacturer::kSoftware, surfaceHolder);
  }
  return encoder;
}
