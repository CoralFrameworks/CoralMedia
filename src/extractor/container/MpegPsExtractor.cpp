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

#include <coral/extractor/container/MpegPsExtractor.h>

#include <coral/extractor/audio/MpegAudio.h>
#include <coral/media/Types.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <minilog/log.h>

namespace coral {

namespace {

/** The 24 bit start code prefix that every program stream structure begins with. */
constexpr uint32_t kStartCodePrefix = 0x000001;

constexpr uint8_t kPackStartCode = 0xBA;
constexpr uint8_t kSystemHeaderStartCode = 0xBB;
constexpr uint8_t kProgramEndStartCode = 0xB9;
constexpr uint8_t kSequenceStartCode = 0xB3;
constexpr uint8_t kPictureStartCode = 0x00;

/** A PES packet whose stream id is in these ranges carries video or audio. */
bool isVideoStreamId(const int streamId) {
  return streamId >= 0xE0 && streamId <= 0xEF;
}

bool isAudioStreamId(const int streamId) {
  return streamId >= 0xC0 && streamId <= 0xDF;
}

/** Returns whether a byte can start a program stream structure rather than bare payload. */
bool isStructureByte(const uint8_t byte) {
  // A program end code inside the payload of an unbounded video PES is data, not the end of the
  // stream: only a new pack or PES packet terminates that payload.
  return byte == kPackStartCode || byte == kSystemHeaderStartCode ||
         (byte >= 0xC0 && byte <= 0xEF) || byte == 0xBD;
}

/** Reads a big endian unsigned 16 bit value. */
uint16_t readUInt16(const uint8_t* data) {
  return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

/** Reads the 33 bit PTS that follows a `0010`/`0011` marker. */
int64_t readPts(const uint8_t* data) {
  return (static_cast<int64_t>(data[0] & 0x0E) << 29) | (static_cast<int64_t>(data[1]) << 22) |
         (static_cast<int64_t>(data[2] & 0xFE) << 14) | (static_cast<int64_t>(data[3]) << 7) |
         (static_cast<int64_t>(data[4]) >> 1);
}

/** Converts a 90 kHz timestamp to microseconds. */
int64_t ptsToUs(const int64_t pts) {
  return pts * 1000000 / 90000;
}

/** Reads a big endian unsigned 32 bit value. */
uint32_t readUInt32(const uint8_t* data) {
  return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) | data[3];
}

/**
 * Returns the 33 bit system clock reference of a pack header, given the bytes that follow the pack
 * start code. An MPEG-2 pack starts with the `01` marker, an MPEG-1 pack with the `0010` prefix of
 * the SCR itself. The SCR extension is ignored: it is too small to matter for a duration.
 */
int64_t readScrValueFromPackHeader(const uint8_t* scr) {
  if ((scr[0] & 0xC0) == 0x40) {
    // ISO/IEC 13818-1, Table 2-33: 01 + SCR[32..30] + marker + SCR[29..15] + marker + SCR[14..0].
    return ((static_cast<int64_t>(scr[0]) & 0x38) >> 3) << 30 |
           (static_cast<int64_t>(scr[0]) & 0x03) << 28 | (static_cast<int64_t>(scr[1])) << 20 |
           ((static_cast<int64_t>(scr[2]) & 0xF8) >> 3) << 15 |
           (static_cast<int64_t>(scr[2]) & 0x03) << 13 | (static_cast<int64_t>(scr[3])) << 5 |
           ((static_cast<int64_t>(scr[4]) & 0xF8) >> 3);
  }
  // ISO/IEC 11172-1: 0010 + SCR[32..30] + marker + SCR[29..15] + marker + SCR[14..0] + marker, with
  // the same bit layout as a PTS.
  return readPts(scr);
}

/** Returns whether the bytes after a pack start code carry a valid SCR. */
bool isPackHeaderWithScr(const uint8_t* scr, const size_t size) {
  if (size < 9) {
    return false;
  }
  if ((scr[0] & 0xC0) == 0x40) {
    return (scr[0] & 0xC4) == 0x44 && (scr[2] & 0x04) == 0x04 && (scr[4] & 0x04) == 0x04 &&
           (scr[5] & 0x01) == 0x01 && (scr[8] & 0x03) == 0x03;
  }
  if ((scr[0] & 0xC0) != 0x00) {
    return false;
  }
  // MPEG-1: 0010 prefix and the three marker bits of the PTS layout.
  return (scr[0] & 0xF0) == 0x20 && (scr[0] & 0x01) == 0x01 && (scr[2] & 0x01) == 0x01 &&
         (scr[4] & 0x01) == 0x01;
}

/** Returns the SCR of the first pack of a buffer, or the unset time when it holds none. */
int64_t findFirstScr(const uint8_t* data, const size_t size) {
  for (size_t i = 0; i + 13 <= size; ++i) {
    if (readUInt32(data + i) != 0x000001BA) {
      continue;
    }
    if (!isPackHeaderWithScr(data + i + 4, size - (i + 4))) {
      continue;
    }
    return readScrValueFromPackHeader(data + i + 4);
  }
  return Definitions::kTimeUnset;
}

/** Returns the SCR of the last pack of a buffer, or the unset time when it holds none. */
int64_t findLastScr(const uint8_t* data, const size_t size) {
  if (size < 13) {
    return Definitions::kTimeUnset;
  }
  for (size_t i = size - 13; i + 13 <= size; --i) {
    if (readUInt32(data + i) == 0x000001BA &&
        isPackHeaderWithScr(data + i + 4, size - (i + 4))) {
      return readScrValueFromPackHeader(data + i + 4);
    }
    if (i == 0) {
      break;
    }
  }
  return Definitions::kTimeUnset;
}

} // namespace anonymous

/** The seek map of a program stream: seekable from the start, duration known after the read. */
class AVMpegPsSeekMap final : public AVSeekMap {
public:
  [[nodiscard]] bool isSeekable() const override { return true; }

  [[nodiscard]] int64_t getDurationUs() const override { return durationUs_; }

  [[nodiscard]] const std::vector<SeekPoint>& getSeekPoints() const override { return points_; }

  bool getSeekPoints(const int64_t timeUs, SeekPoint& first, SeekPoint& second) const override {
    first = SeekPoint(0, 0);
    second = SeekPoint(durationUs_ != Definitions::kTimeUnset ? durationUs_ : 0, 0);
    static_cast<void>(timeUs);
    return true;
  }

  void setDurationUs(const int64_t durationUs) { durationUs_ = durationUs; }

private:
  int64_t durationUs_ = Definitions::kTimeUnset;
  std::vector<SeekPoint> points_ = { SeekPoint(0, 0) };
};

AVMpegPsExtractor::AVMpegPsExtractor() {
  seekMap_ = std::make_shared<AVMpegPsSeekMap>();
}

int AVMpegPsExtractor::sniff(AVExtractorInput& input) {
  sniffFailureReason_.clear();
  uint8_t data[kSniffWindow];
  const long read = input.peek(data, 0, sizeof(data));
  if (read <= 0) {
    sniffFailureReason_ = "The input is empty.";
    return AVExtractorsFactory::kSniffResultNone;
  }
  for (long i = 0; i + 4 <= read; ++i) {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1) {
      continue;
    }
    const uint8_t code = data[i + 3];
    if (code == kPackStartCode || code == kSystemHeaderStartCode || code == kSequenceStartCode) {
      // A pack header, a system header or a bare MPEG video sequence header: a program stream.
      return AVExtractorsFactory::kSniffResultCertain;
    }
  }
  sniffFailureReason_ = "No program stream pack or sequence header was found.";
  return AVExtractorsFactory::kSniffResultNone;
}

void AVMpegPsExtractor::init(AVExtractorOutput& output) {
  output_ = &output;
  output.seekMap(seekMap_);
}

bool AVMpegPsExtractor::readMore(AVExtractorInput& input) {
  if (eof_) {
    return false;
  }
  if (buffer_.size() > 4 * kReadBufferSize) {
    compact();
  }
  uint8_t chunk[kReadBufferSize];
  const long read = input.read(chunk, 0, sizeof(chunk));
  if (read <= 0) {
    eof_ = true;
    return false;
  }
  buffer_.insert(buffer_.end(), chunk, chunk + read);
  return true;
}

bool AVMpegPsExtractor::fill(AVExtractorInput& input, const size_t minBytes) {
  while (buffer_.size() - consumed_ < minBytes) {
    if (!readMore(input)) {
      return false;
    }
  }
  return true;
}

void AVMpegPsExtractor::compact() {
  if (consumed_ == 0) {
    return;
  }
  buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(consumed_));
  consumed_ = 0;
}

AVMpegPsExtractor::Track& AVMpegPsExtractor::trackFor(const int streamId, const MediaType type) {
  const auto found = tracks_.find(streamId);
  if (found != tracks_.end()) {
    return found->second;
  }
  Track track;
  track.streamId = streamId;
  track.mediaType = type;
  if (output_ != nullptr) {
    track.output = output_->track(streamId, type, AVTrackOutput::emptyConsumer());
  }
  const auto result = tracks_.emplace(streamId, std::move(track));
  return result.first->second;
}

void AVMpegPsExtractor::emitSample(Track& track, const uint8_t* data, const size_t size,
        const int64_t timeUs, const bool keyFrame) {
  if (track.output == nullptr || data == nullptr || size == 0) {
    return;
  }
  if (pendingSeekUs_ != Definitions::kTimeUnset && timeUs < pendingSeekUs_) {
    return;
  }
  if (pendingSeekUs_ != Definitions::kTimeUnset) {
    pendingSeekUs_ = Definitions::kTimeUnset;
  }
  auto buffer = std::make_shared<AVBlockBuffer>(static_cast<uint32_t>(size));
  buffer->put(data, size);
  buffer->position(0);
  buffer->limit(size);
  uint32_t flags = keyFrame ? AVSample::kFlagKeyFrame : AVSample::kFlagNone;
  if (!track.emittedSample) {
    flags |= AVSample::kFlagFirstSample;
    track.emittedSample = true;
  }
  const AVSample sample(track.output->id(), timeUs, flags, std::move(buffer));
  track.output->sample(sample);
  if (timeUs > lastSampleTimeUs_) {
    lastSampleTimeUs_ = timeUs;
  }
  sampleEmitted_ = true;
}

void AVMpegPsExtractor::publishVideoFormat(Track& track) {
  if (track.formatPublished || track.width <= 0 || track.height <= 0) {
    return;
  }
  auto format = MediaFormat::CreateVideoFormat(MimeTypes::VIDEO_MPEG2, track.width, track.height);
  format->setContainerMimeType(MimeTypes::VIDEO_PS);
  if (track.frameRateNumerator > 0 && track.frameRateDenominator > 0) {
    format->setFrameRateValue(static_cast<double>(track.frameRateNumerator) /
                              static_cast<double>(track.frameRateDenominator));
  }
  track.output->format(format);
  track.formatPublished = true;
}

void AVMpegPsExtractor::emitVideoSamples(Track& track, const bool flush) {
  if (track.pending.empty() || track.output == nullptr) {
    return;
  }
  if (!track.formatPublished) {
    // The sequence header precedes the first picture of the stream; publish the format from the
    // first PES that carries one, so the track is usable before the second PES arrives.
    for (size_t i = 0; i + 10 < track.pending.size(); ++i) {
      if (track.pending[i] != 0 || track.pending[i + 1] != 0 || track.pending[i + 2] != 1 ||
          track.pending[i + 3] != kSequenceStartCode) {
        continue;
      }
      track.width = (static_cast<int>(track.pending[i + 4]) << 4) | (track.pending[i + 5] >> 4);
      track.height = ((static_cast<int>(track.pending[i + 5]) & 0x0F) << 8) | track.pending[i + 6];
      static const int kFrameRateCodes[16] = { 0, 24, 24, 25, 30, 30, 50, 60, 60, 0, 0, 0, 0, 0, 0, 0 };
      track.bitrate = ((static_cast<int64_t>(track.pending[i + 8]) << 10) |
                       (static_cast<int64_t>(track.pending[i + 9]) << 2) |
                       (static_cast<int64_t>(track.pending[i + 10]) >> 6)) * 400;
      const int code = track.pending[i + 7] & 0x0F;
      if (code > 0 && kFrameRateCodes[code] > 0) {
        track.frameRateNumerator = kFrameRateCodes[code];
        track.frameRateDenominator = 1;
      }
      break;
    }
    publishVideoFormat(track);
  }
  if (!track.formatPublished) {
    return;
  }
  // A program stream carries the video as a stream of 2 KB PES payloads. A decoder (especially a
  // hardware one: NVDEC rejects an MPEG-2 picture split across packets) needs whole pictures, so
  // assemble one picture per sample like the FFmpeg demuxer does. The bytes before the first
  // picture of the stream (sequence and GOP headers) stay with that first picture.
  const int64_t frameDurationUs = track.frameRateNumerator > 0 && track.frameRateDenominator > 0
                                    ? 1000000LL * track.frameRateDenominator / track.frameRateNumerator
                                    : 40000;
  while (!track.pending.empty()) {
    size_t pictureStart = std::string::npos;
    for (size_t i = 0; i + 5 < track.pending.size(); ++i) {
      if (track.pending[i] == 0 && track.pending[i + 1] == 0 && track.pending[i + 2] == 1 &&
          track.pending[i + 3] == kPictureStartCode) {
        pictureStart = i;
        break;
      }
    }
    if (pictureStart == std::string::npos) {
      if (!flush) return;
      // The tail holds no picture: emit it so the decoder can finish the last slices.
      emitSample(track, track.pending.data(), track.pending.size(),
        track.pesTimeUs != Definitions::kTimeUnset ? track.pesTimeUs : track.nextTimeUs, false);
      track.pending.clear();
      return;
    }
    size_t nextPicture = std::string::npos;
    for (size_t i = pictureStart + 4; i + 5 < track.pending.size(); ++i) {
      if (track.pending[i] == 0 && track.pending[i + 1] == 0 && track.pending[i + 2] == 1 &&
          track.pending[i + 3] == kPictureStartCode) {
        nextPicture = i;
        break;
      }
    }
    if (nextPicture == std::string::npos && !flush) {
      return;  // wait for the rest of the picture
    }
    const size_t frameEnd = nextPicture == std::string::npos ? track.pending.size() : nextPicture;
    const bool keyFrame = ((track.pending[pictureStart + 5] >> 3) & 0x07) == 1;
    int64_t timeUs = track.pesTimeUs;
    if (timeUs == Definitions::kTimeUnset) {
      timeUs = track.nextTimeUs;
    }
    if (timeUs == Definitions::kTimeUnset) {
      timeUs = 0;
    }
    emitSample(track, track.pending.data(), frameEnd, timeUs, keyFrame);
    track.nextTimeUs = timeUs + frameDurationUs;
    track.pesTimeUs = Definitions::kTimeUnset;
    track.pending.erase(track.pending.begin(),
      track.pending.begin() + static_cast<std::ptrdiff_t>(frameEnd));
  }
}

void AVMpegPsExtractor::emitAudioSamples(Track& track) {
  size_t offset = 0;
  int frameIndex = 0;
  int sampleRate = 0;
  int channels = 0;
  while (offset + 4 <= track.pending.size()) {
    AVMpegAudioHeader header;
    if (!header.setForHeaderData(readUInt32(track.pending.data() + offset))) {
      ++offset;
      continue;
    }
    const int frameSize = header.getFrameSize();
    if (frameSize <= 0 || offset + static_cast<size_t>(frameSize) > track.pending.size()) {
      break;
    }
    if (!track.formatPublished) {
      if (header.sampleRate <= 0) {
        break;
      }
      auto format = MediaFormat::CreateAudioFormat(header.getMimeType(), header.sampleRate, header.channels);
      format->setContainerMimeType(MimeTypes::VIDEO_PS);
      format->setMaxInputSize(AVMpegAudioHeader::kMaxFrameSize);
      if (header.bitrate > 0) {
        format->setAverageBitrate(header.bitrate);
      }
      track.output->format(format);
      track.formatPublished = true;
      sampleRate = header.sampleRate;
      channels = header.channels;
      track.frameRateNumerator = sampleRate;
    }
    if (sampleRate <= 0) {
      sampleRate = header.sampleRate;
      channels = header.channels;
    }
    const int64_t baseTimeUs = track.pesTimeUs != Definitions::kTimeUnset ? track.pesTimeUs
                                                                          : track.nextTimeUs;
    const int64_t frameDurationUs = static_cast<int64_t>(header.getSamplesPerFrame()) * 1000000 /
                                    std::max(1, sampleRate);
    const int64_t sampleTimeUs = baseTimeUs != Definitions::kTimeUnset
                                   ? baseTimeUs + static_cast<int64_t>(frameIndex) * frameDurationUs
                                   : 0;
    emitSample(track, track.pending.data() + offset, static_cast<size_t>(frameSize), sampleTimeUs, true);
    track.nextTimeUs = sampleTimeUs + frameDurationUs;
    offset += static_cast<size_t>(frameSize);
    ++frameIndex;
  }
  if (offset > 0) {
    track.pending.erase(track.pending.begin(),
      track.pending.begin() + static_cast<std::ptrdiff_t>(offset));
  }
  if (frameIndex > 0) {
    track.pesTimeUs = Definitions::kTimeUnset;  // the frames of the next PES continue the timeline
  }
}

AVMpegPsExtractor::ParseResult AVMpegPsExtractor::handlePes(const int streamId,
        const size_t /*headerOffset*/, const size_t payloadStart, const size_t payloadEnd,
        const int64_t timeUs) {
  if (payloadStart >= payloadEnd || payloadEnd > buffer_.size()) {
    return ParseResult::kNeedMoreData;
  }

  const bool video = isVideoStreamId(streamId);
  if (!video && !isAudioStreamId(streamId) && streamId != 0xBD) {
    consumed_ = payloadEnd;
    return ParseResult::kSampleEmitted;
  }
  ++pesHandled_;
  Track& track = trackFor(streamId, video ? MediaType::kMediaTypeVideo : MediaType::kMediaTypeAudio);
  if (timeUs != Definitions::kTimeUnset) {
    track.pesTimeUs = timeUs;
    track.nextTimeUs = timeUs;
  }
  if (track.skipSamplePayload && track.formatPublished && track.output != nullptr) {
    if (pendingSeekUs_ == Definitions::kTimeUnset ||
        (track.pesTimeUs != Definitions::kTimeUnset && track.pesTimeUs >= pendingSeekUs_)) {
      pendingSeekUs_ = Definitions::kTimeUnset;
      auto buffer = std::make_shared<AVBlockBuffer>(0);
      uint32_t flags = AVSample::kFlagKeyFrame;
      if (!track.emittedSample) {
        flags |= AVSample::kFlagFirstSample;
        track.emittedSample = true;
      }
      const int64_t sampleTimeUs = track.pesTimeUs != Definitions::kTimeUnset
                                     ? track.pesTimeUs
                                     : (track.nextTimeUs != Definitions::kTimeUnset
                                          ? track.nextTimeUs : 0);
      AVSample sample(track.output->id(), sampleTimeUs, flags, std::move(buffer));
      track.output->sample(sample);
      if (sampleTimeUs > lastSampleTimeUs_) {
        lastSampleTimeUs_ = sampleTimeUs;
      }
      sampleEmitted_ = true;
    }
    consumed_ = payloadEnd;
    return ParseResult::kSampleEmitted;
  }
  track.pending.insert(track.pending.end(), buffer_.begin() + static_cast<std::ptrdiff_t>(payloadStart),
    buffer_.begin() + static_cast<std::ptrdiff_t>(payloadEnd));
  if (video) {
    emitVideoSamples(track);
  } else {
    emitAudioSamples(track);
  }
  consumed_ = payloadEnd;
  return ParseResult::kSampleEmitted;
}

AVMpegPsExtractor::ParseResult AVMpegPsExtractor::parse(AVExtractorInput& input) {
  // Find the next start code. The scan keeps the last two bytes when more data is needed, so a
  // start code that straddles two reads is still recognized.
  size_t search = consumed_;
  while (true) {
    bool found = false;
    for (; search + 3 < buffer_.size(); ++search) {
      if (buffer_[search] != 0 || buffer_[search + 1] != 0 || buffer_[search + 2] != 1) {
        continue;
      }
      // A picture or sequence start code of the video payload is not a structure of the container:
      // only a pack, a system header, a program end or a PES packet is.
      if (!isStructureByte(buffer_[search + 3])) {
        search += 3;
        continue;
      }
      found = true;
      break;
    }
    if (found) {
      break;
    }
    if (eof_) {
      consumed_ = buffer_.size();
      return ParseResult::kEndOfInput;
    }
    // No start code in the buffered bytes: keep the last three bytes (a start code may straddle the
    // next read) and read again. Every iteration reads, so the loop cannot spin.
    const size_t keep = buffer_.size() >= 3 ? buffer_.size() - 3 : 0;
    if (!readMore(input)) {
      consumed_ = buffer_.size();
      return ParseResult::kEndOfInput;
    }
    search = keep;
  }

  const uint8_t code = buffer_[search + 3];

  if (code == kProgramEndStartCode) {
    // The end code of a program stream, but the four bytes may also be payload of a video PES that
    // was not consumed exactly (a length that the muxer did not update). Skipping it instead of
    // ending the read keeps the rest of the file readable; the real end of the input is the end of
    // the data source.
    consumed_ = search + 4;
    return ParseResult::kSampleEmitted;
  }
  if (code == kPackStartCode) {
    if (!fill(input, (search - consumed_) + 14)) {
      consumed_ = buffer_.size();
      return ParseResult::kEndOfInput;
    }
    const bool mpeg2 = (buffer_[search + 4] & 0xC0) == 0x40;
    const size_t packSize = mpeg2 ? static_cast<size_t>(14 + (buffer_[search + 13] & 0x07)) : 12;
    if (search + packSize > buffer_.size()) {
      return ParseResult::kNeedMoreData;
    }
    consumed_ = search + packSize;
    return ParseResult::kSampleEmitted;
  }
  if (code == kSystemHeaderStartCode) {
    if (!fill(input, (search - consumed_) + 6)) {
      return ParseResult::kNeedMoreData;
    }
    const size_t size = 6 + readUInt16(buffer_.data() + search + 4);
    if (search + size > buffer_.size()) {
      return ParseResult::kNeedMoreData;
    }
    consumed_ = search + size;
    return ParseResult::kSampleEmitted;
  }
  // A PES packet: the stream id follows the start code.
  if (!fill(input, (search - consumed_) + 9)) {
    consumed_ = buffer_.size();
    return ParseResult::kEndOfInput;
  }
  const int streamId = buffer_[search + 3];
  const size_t pesLength = readUInt16(buffer_.data() + search + 4);
  if (pesLength > kMaxPesSize) {
    consumed_ = search + 4;
    return ParseResult::kSampleEmitted;
  }
  // The byte after the length is the `10` marker byte of an MPEG-2 PES header; the flags that
  // say whether a PTS and a DTS follow are the next byte. An MPEG-1 PES header has stuffing there.
  const uint8_t marker = buffer_[search + 6];
  const uint8_t flags = buffer_[search + 7];
  size_t payloadStart = search + 6;
  int64_t pts = Definitions::kTimeUnset;
  if ((marker & 0xC0) == 0x80) {
    const size_t headerDataLength = buffer_[search + 8];
    payloadStart = search + 9 + headerDataLength;
    if ((flags & 0x80) != 0 && search + 14 <= buffer_.size()) {
      pts = readPts(buffer_.data() + search + 9);
    }
  } else {
    // MPEG-1 PES: skip the stuffing bytes and the optional PTS that follows the header marker.
    size_t cursor = search + 6;
    if (!fill(input, (cursor - consumed_) + 3)) {
      consumed_ = buffer_.size();
      return ParseResult::kEndOfInput;
    }
    while (cursor < buffer_.size() && buffer_[cursor] == 0xFF) {
      ++cursor;
    }
    if (cursor + 2 <= buffer_.size() && (buffer_[cursor] & 0xC0) == 0x40) {
      const uint8_t mpeg1Flags = buffer_[cursor];
      cursor += 2;
      if ((mpeg1Flags & 0x20) != 0 && cursor + 5 <= buffer_.size()) {
        pts = readPts(buffer_.data() + cursor);
        cursor += 5;
      }
      payloadStart = cursor;
    } else if (cursor + 5 <= buffer_.size() &&
               ((buffer_[cursor] & 0xF0) == 0x20 || (buffer_[cursor] & 0xF0) == 0x30 ||
                (buffer_[cursor] & 0xF0) == 0x10)) {
      // Some MPEG-1 muxers (the FFmpeg `mpeg` muxer among them) drop the marker and the flag byte
      // and start the header with the PTS itself. `0011` means a DTS follows, `0010` and `0001` are
      // a standalone PTS and DTS.
      pts = readPts(buffer_.data() + cursor);
      const bool hasDts = (buffer_[cursor] & 0xF0) == 0x30;
      payloadStart = cursor + (hasDts ? 10 : 5);
    } else if (buffer_[cursor] == 0x0F) {
      // A PES without a PTS (the FFmpeg program-stream muxer writes one for every video packet
      // after the first) carries a 0x0F byte before its payload. FFmpeg's demuxer consumes it; it
      // is not part of the video bitstream, and leaving it in corrupted the first slice of every
      // frame (software concealed it as smear, NVDEC rejected the picture).
      payloadStart = cursor + 1;
    } else {
      payloadStart = search + 6;
    }
  }

  size_t payloadEnd = 0;
  if (pesLength != 0) {
    payloadEnd = search + 6 + pesLength;
    if (!fill(input, (payloadEnd - consumed_))) {
      if (eof_) {
        payloadEnd = std::min(payloadEnd, buffer_.size());
      } else {
        return ParseResult::kNeedMoreData;
      }
    }
  } else {
    // An unbounded video PES ends at the next pack header or PES packet. Scan for one; when the
    // rest of the buffer holds none, wait for more data.
    size_t cursor = payloadStart;
    while (cursor + 4 <= buffer_.size()) {
      if (buffer_[cursor] == 0 && buffer_[cursor + 1] == 0 && buffer_[cursor + 2] == 1 &&
          isStructureByte(buffer_[cursor + 3])) {
        break;
      }
      ++cursor;
    }
    if (cursor + 4 > buffer_.size()) {
      // Read a whole buffer more instead of a small increment: the scan restarts at the payload
      // start, so a small increment would rescan the same bytes thousands of times.
      if (!fill(input, (buffer_.size() - consumed_) + kReadBufferSize)) {
        cursor = buffer_.size();
      } else {
        return ParseResult::kNeedMoreData;
      }
    }
    payloadEnd = cursor;
  }
  if (payloadEnd <= payloadStart || payloadEnd > buffer_.size()) {
    if (eof_) {
      consumed_ = buffer_.size();
      return ParseResult::kEndOfInput;
    }
    return ParseResult::kNeedMoreData;
  }
  const int64_t timeUs = pts != Definitions::kTimeUnset ? ptsToUs(pts) : Definitions::kTimeUnset;
  if (timeOffsetUs_ == Definitions::kTimeUnset && timeUs != Definitions::kTimeUnset) {
    timeOffsetUs_ = timeUs;
  }
  const int64_t adjustedTimeUs = timeUs != Definitions::kTimeUnset
                                   ? (timeOffsetUs_ == Definitions::kTimeUnset
                                         ? timeUs
                                         : std::max<int64_t>(0, timeUs - timeOffsetUs_))
                                   : Definitions::kTimeUnset;
  return handlePes(streamId, search, payloadStart, payloadEnd, adjustedTimeUs);
}

void AVMpegPsExtractor::maybeEndTracks() {
  if (tracksEnded_ || tracks_.empty()) {
    return;
  }
  // The program stream declares its streams in the PES packets: wait until the audio and the video
  // of the program showed up, or until enough packets were handled to be sure there is only one.
  if (tracks_.size() >= 2 || pesHandled_ >= 8) {
    tracksEnded_ = true;
    std::fflush(stderr);
    if (output_ != nullptr) {
      output_->endTracks();
    }
    std::fflush(stderr);
  }
}

void AVMpegPsExtractor::probeDuration(AVExtractorInput& input) {
  const long length = input.getLength();
  if (length <= 0 || seekMap_ == nullptr) {
    return;
  }
  constexpr size_t kWindow = 20000;
  const size_t window = static_cast<size_t>(std::min<long>(static_cast<long>(kWindow), length));
  std::vector<uint8_t> buffer(window);
  int64_t firstScr = Definitions::kTimeUnset;
  int64_t lastScr = Definitions::kTimeUnset;
  // The SCR of the first pack and of the last pack: their difference is the duration, because the
  // program stream itself does not state one (the same approach as ExoPlayer's PsDurationReader).
  if (input.setPosition(0, true)) {
    const long read = input.peek(buffer.data(), 0, window);
    if (read > 0) {
      firstScr = findFirstScr(buffer.data(), static_cast<size_t>(read));
    }
  }
  if (input.setPosition(length - static_cast<long>(window), true)) {
    const long read = input.peek(buffer.data(), 0, window);
    if (read > 0) {
      lastScr = findLastScr(buffer.data(), static_cast<size_t>(read));
    }
  }
  input.setPosition(0, true);
  buffer_.clear();
  consumed_ = 0;
  if (firstScr != Definitions::kTimeUnset && lastScr != Definitions::kTimeUnset) {
    int64_t delta = lastScr - firstScr;
    if (delta < 0) {
      // One wrap around of the 33 bit SCR fits in the stream.
      delta += (1LL << 33);
    }
    seekMap_->setDurationUs(delta * 1000000 / 90000);
  }
}

void AVMpegPsExtractor::finish(AVExtractorInput& input) {
  for (auto& entry: tracks_) {
    if (entry.second.mediaType == MediaType::kMediaTypeVideo) {
      emitVideoSamples(entry.second, true);
    }
  }
  if (seekMap_ != nullptr) {
    // The SCR of the pack headers gives the duration of the container, but it includes the lead in
    // before the first PTS. The last sample timestamp is exact once the whole stream was read, but
    // it understates the duration when the parser dropped a PES body. The larger of the two is the
    // closest estimate, and the period republishes it when the seek map changes.
    const int64_t scrDurationUs = seekMap_->getDurationUs();
    int64_t sampleDurationUs = Definitions::kTimeUnset;
    if (lastSampleTimeUs_ != Definitions::kTimeUnset) {
      sampleDurationUs = lastSampleTimeUs_ + 40000;
    }
    if (sampleDurationUs != Definitions::kTimeUnset && scrDurationUs != Definitions::kTimeUnset) {
      seekMap_->setDurationUs(std::max(scrDurationUs, sampleDurationUs));
    } else if (sampleDurationUs != Definitions::kTimeUnset) {
      seekMap_->setDurationUs(sampleDurationUs);
    }
  }
  position_ = input.getPosition();
}

AVExtractor::Result AVMpegPsExtractor::read(AVExtractorInput& input) {
  if (!durationProbed_) {
    durationProbed_ = true;
    probeDuration(input);
  }
  // The reader measures progress by the position of the input, so every call reads at least once
  // before it returns; buffered bytes alone would look like a stall.
  if (!readMore(input)) {
    finish(input);
    return kResultEndOfInput;
  }
  int emitted = 0;
  while (emitted < 16 && buffer_.size() - consumed_ >= 4) {
    sampleEmitted_ = false;
    const size_t consumedBefore = consumed_;
    const ParseResult result = parse(input);
    if (result == ParseResult::kEndOfInput) {
      finish(input);
      return kResultEndOfInput;
    }
    if (sampleEmitted_) {
      ++emitted;
    }
    if (consumed_ == consumedBefore && !sampleEmitted_) {
      break;
    }
    if (result == ParseResult::kNeedMoreData) {
      break;
    }
  }
  position_ = input.getPosition() - static_cast<long>(buffer_.size() - consumed_);
  maybeEndTracks();
  if (consumed_ > kReadBufferSize / 2) {
    compact();
  }
  return kResultContinue;
}
bool AVMpegPsExtractor::seek(const long position, const int64_t timeUs) {
  buffer_.clear();
  consumed_ = 0;
  eof_ = false;
  timeOffsetUs_ = Definitions::kTimeUnset;
  lastSampleTimeUs_ = Definitions::kTimeUnset;
  for (auto& entry: tracks_) {
    entry.second.pending.clear();
    entry.second.emittedSample = false;
    entry.second.pesTimeUs = Definitions::kTimeUnset;
    entry.second.nextTimeUs = Definitions::kTimeUnset;
  }
  pendingSeekUs_ = timeUs > 0 ? timeUs : Definitions::kTimeUnset;
  position_ = position;
  return true;
}

void AVMpegPsExtractor::setTrackSamplePayloadRequired(const int trackIndex,
    const bool required) {
  const auto found = tracks_.find(trackIndex);
  if (found != tracks_.end()) {
    found->second.skipSamplePayload = !required;
  }
}

} // namespace coral
