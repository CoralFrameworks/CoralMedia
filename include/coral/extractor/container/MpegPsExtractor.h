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

#ifndef CORAL_EXTRACTOR_CONTAINER_MPEG_PS_EXTRACTOR_H
#define CORAL_EXTRACTOR_CONTAINER_MPEG_PS_EXTRACTOR_H

#include <coral/extractor/Extractor.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace coral {

class AVMpegPsSeekMap;

/**
 * Extracts the audio and video tracks of an MPEG program stream (`.mpg`, `.mpeg`, `.vob`).
 *
 * <p>A program stream is a sequence of packs. Each pack starts with a pack header (`00 00 01 BA`)
 * and is followed by PES packets, whose payload carries one elementary stream. The extractor
 * creates one track for every video (`0xE0`-`0xEF`) and audio (`0xC0`-`0xDF`) stream it meets, splits
 * the elementary data into decodable units and publishes the format of the video track from the
 * sequence header.
 *
 * <p>The supported elementary streams are MPEG-1/MPEG-2 video and MPEG audio (layers I-III). The
 * codec of an audio stream is left to the decoder: the MPEG audio frames of all layers share the
 * same MIME type and FFmpeg's MP3 decoder decodes them all.
 *
 * <p>This is the extractor module counterpart of ExoPlayer's `PsExtractor`. It is the container that
 * `.mpg` files use, which the other extractors (TS, MP4, Matroska) do not recognize.
 */
class AVMpegPsExtractor final : public AVExtractor {
public:
  /** The largest PES packet that the extractor buffers, in bytes. */
  static constexpr size_t kMaxPesSize = 32U * 1024U * 1024U;

  /** The number of bytes of the read buffer. */
  static constexpr size_t kReadBufferSize = 64U * 1024U;

  /** The number of bytes that the sniffer scans for a pack header. */
  static constexpr size_t kSniffWindow = 2048;

  AVMpegPsExtractor();

  ~AVMpegPsExtractor() override = default;

  AVMpegPsExtractor(const AVMpegPsExtractor& other) = delete;

  AVMpegPsExtractor& operator=(const AVMpegPsExtractor& other) = delete;

  int sniff(AVExtractorInput& input) override;

  void init(AVExtractorOutput& output) override;

  Result read(AVExtractorInput& input) override;

  void setTrackSamplePayloadRequired(int trackIndex, bool required) override;

  bool seek(long position, int64_t timeUs) override;

  [[nodiscard]] long getPosition() const override { return position_; }

  [[nodiscard]] std::string getName() const override { return "MPEG-PS"; }

  [[nodiscard]] std::string getSniffFailureReason() const override { return sniffFailureReason_; }

private:
  /** One elementary stream of the program and the state that turns PES payloads into samples. */
  struct Track {
    int streamId = -1;
    MediaType mediaType = MediaType::kMediaTypeInvalid;
    /** The output of the track. */
    std::shared_ptr<AVTrackOutput> output;
    bool formatPublished = false;
    bool skipSamplePayload = false;
    /** The elementary data that was read but is not part of a complete sample yet. */
    std::vector<uint8_t> pending;
    /** The presentation time of the PES packet that contributed the pending data. */
    int64_t pesTimeUs = Definitions::kTimeUnset;
    /** The time the next sample of this track gets when the PES packet has no PTS. */
    int64_t nextTimeUs = Definitions::kTimeUnset;
    /** The width, height and frame rate parsed from the MPEG video sequence header. */
    int width = 0;
    int height = 0;
    int frameRateNumerator = 25;
    int frameRateDenominator = 1;
    /** The bit rate of the video stream from its sequence header, in bits per second. */
    int64_t bitrate = 0;
    /** True once a sample of the track was emitted, so the first sample flag is set once. */
    bool emittedSample = false;
  };

  enum class ParseResult {
    kSampleEmitted,
    kNeedMoreData,
    kEndOfInput,
  };

  /** Reads more bytes into the buffer; returns false at the end of the input. */
  bool fill(AVExtractorInput& input, size_t minBytes);

  /** Performs a single read of up to kReadBufferSize bytes; returns false at the end of the input. */
  bool readMore(AVExtractorInput& input);

  /** Drops the consumed bytes from the buffer and advances the byte position. */
  void compact();

  /** Parses the next pack header, system header or PES packet. */
  ParseResult parse(AVExtractorInput& input);

  /** Handles one PES packet whose payload begins at @p payloadOffset. */
  ParseResult handlePes(const int streamId, const size_t headerOffset, const size_t payloadStart,
    const size_t payloadEnd, const int64_t timeUs);

  /** Flushes the pending data and publishes the duration at the end of the input. */
  void finish(AVExtractorInput& input);

  /**
   * Reads the system clock reference of the first and of the last pack to compute the duration of
   * the program stream, which its header does not state.
   */
  void probeDuration(AVExtractorInput& input);

  /**
   * Declares the end of the track list once the streams of the program are known, so the reader can
   * finish its preparation. A program stream has no global header, therefore the tracks are declared
   * from the first PES packets that carry them.
   */
  void maybeEndTracks();

  /** Emits the complete samples of a track, keeping the incomplete tail buffered. */
  void emitVideoSamples(Track& track, bool flush = false);

  void emitAudioSamples(Track& track);

  /** Publishes the format of a video track once its sequence header was parsed. */
  void publishVideoFormat(Track& track);

  void emitSample(Track& track, const uint8_t* data, size_t size, int64_t timeUs, bool keyFrame);

  Track& trackFor(const int streamId, MediaType type);

  AVExtractorOutput* output_ = nullptr;
  std::string sniffFailureReason_;
  long position_ = 0;
  /** True once the input returned no more bytes. */
  bool eof_ = false;
  /** Bytes that were read from the input and not consumed by the parser yet. */
  std::vector<uint8_t> buffer_;
  /** The offset in `buffer_` where the parser continues. */
  size_t consumed_ = 0;
  std::map<int, Track> tracks_;
  std::shared_ptr<AVMpegPsSeekMap> seekMap_;
  /** The presentation time of the first sample, subtracted from every timestamp. */
  int64_t timeOffsetUs_ = Definitions::kTimeUnset;
  /** A seek that restarts at the beginning and drops samples before this time. */
  int64_t pendingSeekUs_ = Definitions::kTimeUnset;
  int64_t lastSampleTimeUs_ = Definitions::kTimeUnset;
  /** True when the last parse delivered a sample, which the read loop uses as progress. */
  bool sampleEmitted_ = false;
  /** The number of PES packets that were handled, used to decide when the track list is complete. */
  int pesHandled_ = 0;
  /** True once endTracks() was called. */
  bool tracksEnded_ = false;
  /** True once the duration was probed from the pack headers. */
  bool durationProbed_ = false;
};

} // namespace coral

#endif // CORAL_EXTRACTOR_CONTAINER_MPEG_PS_EXTRACTOR_H
