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

#include <media/Utilities.h>

#include <cstdlib>
#include <deque>

#if defined(CORAL_SUPPORTS_FFMPEG)
#include <ffcodec/FfmpegVideoCodecFactory.h>
#endif

using namespace coral;

namespace {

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
      : primary_(std::move(primary)), secondary_(std::move(secondary)),
        active_(primary_.get()) {}

  bool configure(const std::shared_ptr<MediaFormat>& format,
      const std::shared_ptr<VideoSurface>& surface) override {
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
  }

  void release() override {
    primary_->release();
    secondary_->release();
  }

  std::shared_ptr<AVPacketBuffer> dequeueInputBuffer() override {
    return active_->dequeueInputBuffer();
  }

  void queueInputBuffer(std::shared_ptr<AVPacketBuffer> inputBuffer) override {
    if (inputBuffer != nullptr && !inputBuffer->flagsOnly()) {
      history_.push_back(inputBuffer);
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
    if (active_ == primary_.get() && !switched_ && outputs_ == 0 && queued_ >= 16) {
      switchToSecondary();
      output = active_->dequeueOutputBuffer();
      if (output != nullptr) {
        ++outputs_;
        history_.clear();
      }
    }
    return output;
  }

  void releaseOutputBuffer(const std::shared_ptr<AVPixelBuffer>& outputBuffer, bool render) override {
    active_->releaseOutputBuffer(outputBuffer, render);
  }

  void signalEndOfInputStream() override {
    active_->signalEndOfInputStream();
  }

  [[nodiscard]] const std::shared_ptr<MediaFormat>& getOutputFormat() const override {
    return active_->getOutputFormat();
  }

  [[nodiscard]] const char* getName() const override {
    return "FallbackVideoDecoder";
  }

  void setOutputStartTimeUs(int64_t outputStartTimeUs) override {
    primary_->setOutputStartTimeUs(outputStartTimeUs);
    secondary_->setOutputStartTimeUs(outputStartTimeUs);
  }

private:
  void switchToSecondary() {
    switched_ = true;
    secondary_->flush();
    secondary_->start();
    active_ = secondary_.get();
    for (const auto& packet : history_) {
      secondary_->queueInputBuffer(packet);
    }
    history_.clear();
  }

  std::unique_ptr<VideoDecoder> primary_;
  std::unique_ptr<VideoDecoder> secondary_;
  VideoDecoder* active_;
  std::shared_ptr<MediaFormat> format_;
  std::deque<std::shared_ptr<AVPacketBuffer>> history_;
  int64_t queued_ = 0;
  int64_t outputs_ = 0;
  bool switched_ = false;
};

} // namespace


FrameworkVideoCodecFactory::FrameworkVideoCodecFactory() {
  builtinFactory = CreateBuiltinVideoCodecFactory();
#if defined(CORAL_SUPPORTS_FFMPEG)
  softwareFactory = std::make_unique<FfmpegVideoCodecFactory>();
#endif
}

FrameworkVideoCodecFactory::~FrameworkVideoCodecFactory() = default;

void FrameworkVideoCodecFactory::setSoftwareFactory(std::unique_ptr<VideoCodecFactory> factory) {
  softwareFactory = std::move(factory);
}

bool FrameworkVideoCodecFactory::isSupportedCodec(VideoCodecType codecType, bool decoder) {
  if (builtinFactory->isSupportedCodec(codecType, decoder) ||
      (softwareFactory && softwareFactory->isSupportedCodec(codecType, decoder))) {
    return true;
  }
  return false;
}

bool FrameworkVideoCodecFactory::requiresSecureDecoder(const VideoCodecType codecType) {
  return builtinFactory->requiresSecureDecoder(codecType);
}

std::unique_ptr<VideoDecoder>
FrameworkVideoCodecFactory::createSecureVideoDecoder(const VideoCodecType codecType,
    const CodecManufacturer manufacturer) {
  return builtinFactory->createSecureVideoDecoder(codecType, manufacturer);
}
std::unique_ptr<VideoDecoder>
FrameworkVideoCodecFactory::createVideoDecoder(const VideoCodecType codecType, const CodecManufacturer manufacturer) {
  const bool forceSoftware = std::getenv("CORAL_FORCE_FFMPEG_VIDEO") != nullptr;
  if (forceSoftware && softwareFactory && softwareFactory->isSupportedCodec(codecType, true)) {
    return softwareFactory->createVideoDecoder(codecType, manufacturer);
  }
  if (!std::getenv("CORAL_FORCE_WMF_VIDEO") &&
      codecType == VideoCodecType::kVideoCodecTypeH264 && softwareFactory &&
      softwareFactory->isSupportedCodec(codecType, true)) {
    return softwareFactory->createVideoDecoder(codecType, manufacturer);
  }
  std::unique_ptr<VideoDecoder> primary = nullptr;
  if (builtinFactory->isSupportedCodec(codecType, true)) {
    primary = builtinFactory->createVideoDecoder(codecType, manufacturer);
  }
  if (std::getenv("CORAL_FORCE_WMF_VIDEO") && primary != nullptr) {
    return primary;
  }
  std::unique_ptr<VideoDecoder> secondary = nullptr;
  if (softwareFactory && softwareFactory->isSupportedCodec(codecType, true)) {
    secondary = softwareFactory->createVideoDecoder(codecType, manufacturer);
  }
  if (primary != nullptr && secondary != nullptr) {
    return std::make_unique<FallbackVideoDecoder>(std::move(primary), std::move(secondary));
  }
  return primary != nullptr ? std::move(primary) : std::move(secondary);
}

std::unique_ptr<VideoEncoder>
FrameworkVideoCodecFactory::createVideoEncoder(const VideoCodecType codecType, const CodecManufacturer manufacturer,
  const std::shared_ptr<SurfaceHolder>& surfaceHolder) {
  std::unique_ptr<VideoEncoder> encoder = nullptr;
  if (builtinFactory->isSupportedCodec(codecType, false)) {
    encoder = builtinFactory->createVideoEncoder(codecType, manufacturer, surfaceHolder);
  }
  if (!encoder && softwareFactory && softwareFactory->isSupportedCodec(codecType, false)) {
    encoder = softwareFactory->createVideoEncoder(codecType, manufacturer, surfaceHolder);
  }
  return encoder;
}
