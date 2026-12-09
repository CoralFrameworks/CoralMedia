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

#ifndef CORAL_CODEC_SIMPLE_VIDEO_DECODER_H
#define CORAL_CODEC_SIMPLE_VIDEO_DECODER_H

#include "private/ffcodec/FfmpegUtils.h"
#include "private/ffcodec/SimpleDecoder.h"

#include <coral/media/PacketBuffer.h>
#include <coral/media/PixelBuffer.h>

#include <atomic>
#include <memory>
#include <string>

namespace coral {

/**
 * The implementation of the SimpleDecoder based on Ffmpeg
 */
class SimpleVideoDecoder final : public SimpleDecoder<AVPacketBuffer, AVPixelBuffer>,
                                 public AVPixelBuffer::Owner<AVPixelBuffer> {
public:
  /**
   * @param preferHardware Ask FFmpeg for a hardware decoder (VAAPI, CUDA/NVDEC) and copy its frames
   *     back into system memory. A host without a usable device keeps the software decoder; the
   *     decision is made by configure(), so construction never fails.
   */
  explicit SimpleVideoDecoder(bool preferHardware = false);

private:
  /** The number of input and output buffers. */
  static constexpr int NUM_BUFFERS = 8;

  static constexpr int CODEC_ERROR_INVALID_DATA = -1;
  static constexpr int CODEC_ERROR_OTHER = -2;
  static constexpr int CODEC_ERROR_EOF = -3;

  static constexpr int DEFAULT_MAX_BUFFER_COUNT = 8;
  static constexpr int DEFAULT_FRAME_RATE = 30;

  // The deleter for AVCodecContext
  struct AVCodecContextDeleter {
    void operator()(AVCodecContext *codecContext) const {
      SimpleVideoDecoder::releaseCodecContext(codecContext);
    }
  };

  std::shared_ptr<MediaFormat> mInputFormat;
  std::shared_ptr<MediaFormat> mOutputFormat;

  std::unique_ptr<AVCodecContext, AVCodecContextDeleter> mCodecContext;
  std::unique_ptr<SwsContext, SwsContextDeleter> pSwsContext;
  std::unique_ptr<AVFrame, AVFrameDeleter> mCacheFrame;
  std::unique_ptr<AVPacket, AVPacketDeleter> mCachePacket;
  /** NAL length prefix size read from the HEVC configuration record (1..4 bytes, 0 when unknown). */
  int mNalLengthSize = 0;
  /** Source format/size the current sws context was built for; the context is rebuilt on change. */
  int mSwsSourceFormat = -1;
  int mSwsSourceWidth = 0;
  int mSwsSourceHeight = 0;

  /** Whether configure() should ask FFmpeg for a hardware decoder. */
  bool mPreferHardware = false;
  /** The hardware device the frames are decoded on, owned by this decoder. */
  struct AVBufferRefDeleter {
    void operator()(AVBufferRef* buffer) const {
      if (buffer != nullptr) av_buffer_unref(&buffer);
    }
  };
  std::unique_ptr<AVBufferRef, AVBufferRefDeleter> mHwDeviceContext;
  /** The device type mHwDeviceContext was opened for; reused across a reset/seek. */
  AVHWDeviceType mHwDeviceType = AV_HWDEVICE_TYPE_NONE;
  /** The pixel format a hardware frame carries (AV_PIX_FMT_NONE when software). */
  AVPixelFormat mHwPixelFormat = AV_PIX_FMT_NONE;
  /** Receives a hardware frame before it is copied into mCacheFrame. */
  std::unique_ptr<AVFrame, AVFrameDeleter> mHwFrame;
  /** The name reported to the player, including the accelerator when one is active. */
  std::string mName = "FfmpegVideoDecoder";
  std::atomic<bool> mHardwareActive{ false };

public:
  void configure(const std::shared_ptr<MediaFormat> &format) override;

  void recycleBuffer(std::shared_ptr<AVPixelBuffer> outputBuffer) override;

  const std::shared_ptr<MediaFormat> &getOutputFormat() const {
    return mOutputFormat;
  }

  const char *getName() const override { return mName.c_str(); }

  [[nodiscard]] bool isHardwareAccelerated() const { return mHardwareActive.load(); }

  /** The hardware pixel format the decoder was configured with, or AV_PIX_FMT_NONE. */
  [[nodiscard]] AVPixelFormat hardwarePixelFormat() const { return mHwPixelFormat; }

protected:
  std::shared_ptr<AVPacketBuffer> createInputBuffer() override;

  std::shared_ptr<AVPixelBuffer> createOutputBuffer() override;

  std::optional<Error> decodeBuffer(const std::shared_ptr<AVPacketBuffer> &inputBuffer,
      const std::shared_ptr<AVPixelBuffer> &outputBuffer,
      bool reset) override;

  void onRelease() override;

private:
  void initDecoder(const std::shared_ptr<MediaFormat> &format);

  /**
   * Selects and opens a hardware device for @p codec when the environment allows it, and installs
   * the get_format callback on @p context. Leaves the context untouched when no device works.
   */
  void setupHardwareDecoder(const AVCodec *codec, AVCodecContext *context);

  void resetDecoder();

  int decodePacket(AVPacket *inputPacket, const std::shared_ptr<AVPixelBuffer> &outputBuffer);

  static void releaseCodecContext(AVCodecContext *context);
};

} // namespace coral

#endif // CORAL_CODEC_SIMPLE_VIDEO_DECODER_H
