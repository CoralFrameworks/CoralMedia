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
#ifndef CORAL_MEDIA_SAMPLE_BUFFER_H
#define CORAL_MEDIA_SAMPLE_BUFFER_H

#include <coral/media/BlockBuffer.h>
#include <coral/media/Buffer.h>
#include <coral/media/Configuration.h>

#include <memory>
#include <utility>

namespace coral {

class MediaFormat;

/**
 * The audio sample buffer.
 */
class AVSampleBuffer final : public AVFrameBuffer,
                             public std::enable_shared_from_this<AVSampleBuffer> {
public:
  explicit AVSampleBuffer(const AudioConfiguration &config) noexcept
      : AVSampleBuffer(nullptr, config) {
  }

  explicit AVSampleBuffer(Owner<AVSampleBuffer> *owner, const AudioConfiguration &config) noexcept
      : owner(owner),
        configuration(config) {
  }

  ~AVSampleBuffer() override;

  [[nodiscard]] AudioConfiguration getConfiguration() const {
    return configuration;
  }

  [[nodiscard]] MediaType getMediaType() const override {
    return mediaType;
  }

  void setMediaType(const MediaType type) {
    mediaType = type;
  }

  /** The media format of the sample, e.g. compressed video/audio configuration, or null. */
  [[nodiscard]] const std::shared_ptr<MediaFormat>& getFormat() const {
    return format;
  }

  void setFormat(const std::shared_ptr<MediaFormat>& newFormat) {
    format = newFormat;
  }

  void setConfiguration(const AudioConfiguration config) {
    if (configuration != config) {
      configuration = config;
    }
  }

  /**
   * Returns the data buffer of the AVSampleBuffer
   */
  const std::shared_ptr<AVBlockBuffer> &data() const {
    return buffer;
  }

  /**
   * Returns the array of the buffer
   */
  const uint8_t *array() const {
    return buffer != nullptr ? buffer->array() : nullptr;
  }

  /**
   * Returns the size of the buffer
   */
  [[nodiscard]] size_t size() const {
    return buffer ? buffer->limit() : 0;
  }

  /**
   * Initializes the buffer.
   *
   * @param timeUs The presentation timestamp for the buffer, in microseconds.
   * @param size An upper bound on the size of the data that will be written to the buffer.
   *
   * @return The buffer pointer, for convenience.
   */
  const std::shared_ptr<AVBlockBuffer> &init(int64_t timeUs, uint32_t size);

  void clear() override;

  /**
   * Ensures that buffer is large enough to accommodate a writer of a
   * given length at its current position.
   *
   * @param length The length of the writer that must be accommodated, in bytes.
   */
  void ensureSpaceForWrite(size_t length);

  void release() override;

  /**
   * Keeps @p token alive for as long as this buffer is alive.
   *
   * @discussion
   * A decoder can hand its frame to a consumer that may keep it after the decoder itself is reset.
   * The frame holds the decoder (or its buffer pool) through this token until the frame is released.
   * The token is cleared when the buffer is returned to its owner, so the owner's pool does not keep
   * the decoder alive, and the decoder does not keep the pool alive, in a cycle.
   */
  void setKeepAlive(std::shared_ptr<void> keepAlive) {
    mKeepAlive = std::move(keepAlive);
  }
  /** The ownership token of this frame, or null when it has none. */
  [[nodiscard]] const std::shared_ptr<void>& keepAlive() const {
    return mKeepAlive;
  }

  std::shared_ptr<AVSampleBuffer> asSampleBuffer() override {
    return shared_from_this();
  }

private:
  Owner<AVSampleBuffer> *owner;
  AudioConfiguration configuration;
  MediaType mediaType = MediaType::kMediaTypeInvalid;
  std::shared_ptr<MediaFormat> format;
  std::shared_ptr<AVBlockBuffer> buffer;
  std::shared_ptr<void> mKeepAlive;
};

} // namespace coral

#endif //CORAL_MEDIA_SAMPLE_BUFFER_H
