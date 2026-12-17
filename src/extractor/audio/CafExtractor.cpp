#include <coral/extractor/audio/CafExtractor.h>

#include <coral/extractor/Utility.h>
#include <coral/media/Utilities.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace coral {
namespace {

constexpr uint32_t kCaf = 0x63616666; // "caff"
constexpr uint32_t kDesc = 0x64657363; // "desc"
constexpr uint32_t kData = 0x64617461; // "data"
constexpr uint32_t kLpcm = 0x6C70636D; // "lpcm"
constexpr size_t kDataChunkReadSize = 16 * 1024;

uint64_t readU64BE(const uint8_t* data) {
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value = (value << 8) | data[i];
  }
  return value;
}

double readDoubleBE(const uint8_t* data) {
  const uint64_t bits = readU64BE(data);
  double value = 0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

void swapToLittle(uint8_t* data, const size_t size, const int bytesPerSample) {
  if (bytesPerSample <= 1) {
    return;
  }
  for (size_t offset = 0; offset + static_cast<size_t>(bytesPerSample) <= size;
       offset += static_cast<size_t>(bytesPerSample)) {
    for (int i = 0; i < bytesPerSample / 2; ++i) {
      std::swap(data[offset + static_cast<size_t>(i)],
        data[offset + static_cast<size_t>(bytesPerSample - 1 - i)]);
    }
  }
}

} // namespace anonymous

int AVCafExtractor::sniff(AVExtractorInput& input) {
  sniffFailureReason_.clear();
  input.resetPeekPosition();
  uint8_t scratch[8];
  const long peeked = input.peek(scratch, 0, sizeof(scratch));
  input.resetPeekPosition();
  if (peeked < 8 || AVUtil::readUnsignedInt(scratch, 0) != kCaf) {
    sniffFailureReason_ = "The CAF magic was not found.";
    return AVExtractorsFactory::kSniffResultNone;
  }
  return AVExtractorsFactory::kSniffResultCertain;
}

void AVCafExtractor::init(AVExtractorOutput& output) {
  output_ = &output;
  trackOutput_ = output.track(0, MediaType::kMediaTypeAudio, AVTrackOutput::emptyConsumer());
  output.seekMap(std::make_shared<AVUnseekableSeekMap>(Definitions::kTimeUnset));
  output.endTracks();
  scratch_.reset(static_cast<uint32_t>(kDataChunkReadSize));
}

bool AVCafExtractor::readHeaders(AVExtractorInput& input) {
  if (!input.readFully(scratch_, 8) || AVUtil::readUnsignedInt(scratch_.array(), 0) != kCaf) {
    return false;
  }
  if ((scratch_.array()[4] << 8 | scratch_.array()[5]) != 1) {
    return false;
  }
  const long fileLength = input.getLength();
  bool foundFormat = false;
  while (true) {
    if (!input.readFully(scratch_, 12)) {
      return false;
    }
    const long chunkStart = input.getPosition() - 12;
    const auto id = AVUtil::readUnsignedInt(scratch_.array(), 0);
    const int64_t chunkSize = static_cast<int64_t>(readU64BE(scratch_.array() + 4));
    const long payloadStart = input.getPosition();
    if (id == kDesc) {
      if (chunkSize < 32 || !input.readFully(scratch_, 32)) {
        return false;
      }
      const uint8_t* data = scratch_.array();
      format_.sampleRate = static_cast<int>(std::lround(readDoubleBE(data)));
      if (!(data[8] == 'l' && data[9] == 'p' && data[10] == 'c' && data[11] == 'm')) {
        return false;
      }
      const uint32_t flags = (static_cast<uint32_t>(data[12]) << 24) |
                             (static_cast<uint32_t>(data[13]) << 16) |
                             (static_cast<uint32_t>(data[14]) << 8) | data[15];
      const uint32_t bytesPerPacket = (static_cast<uint32_t>(data[16]) << 24) |
                                      (static_cast<uint32_t>(data[17]) << 16) |
                                      (static_cast<uint32_t>(data[18]) << 8) | data[19];
      const uint32_t framesPerPacket = (static_cast<uint32_t>(data[20]) << 24) |
                                       (static_cast<uint32_t>(data[21]) << 16) |
                                       (static_cast<uint32_t>(data[22]) << 8) | data[23];
      format_.channelCount = static_cast<int>((static_cast<uint32_t>(data[24]) << 24) |
        (static_cast<uint32_t>(data[25]) << 16) | (static_cast<uint32_t>(data[26]) << 8) | data[27]);
      format_.bitsPerSample = static_cast<int>((static_cast<uint32_t>(data[28]) << 24) |
        (static_cast<uint32_t>(data[29]) << 16) | (static_cast<uint32_t>(data[30]) << 8) | data[31]);
      format_.floating = (flags & 1u) != 0;
      format_.littleEndian = (flags & 2u) != 0;
      format_.blockAlign = static_cast<int>(bytesPerPacket);
      if (framesPerPacket != 1 || bytesPerPacket == 0 || format_.blockAlign !=
          format_.channelCount * (format_.bitsPerSample / 8)) {
        return false;
      }
      format_.byteRate = format_.sampleRate * format_.blockAlign;
      const long skip = static_cast<long>(chunkSize - 32);
      if (skip > 0 && !input.setPosition(payloadStart + skip, true)) {
        return false;
      }
      foundFormat = true;
    } else if (id == kData) {
      if (chunkSize < 4) {
        return false;
      }
      if (!input.readFully(scratch_, 4)) {
        return false;
      }
      dataStartPosition_ = input.getPosition();
      if (chunkSize < 0) {
        dataEndPosition_ = -1;
      } else {
        dataEndPosition_ = chunkStart + 12 + static_cast<long>(chunkSize);
        if (fileLength >= 0 && dataEndPosition_ > fileLength) {
          dataEndPosition_ = fileLength;
        }
      }
    } else {
      if (chunkSize < 0) {
        return false;
      }
      const long next = payloadStart + static_cast<long>(chunkSize);
      if (fileLength >= 0 && next > fileLength) {
        return false;
      }
      if (!input.setPosition(next, true)) {
        return false;
      }
    }
    if (foundFormat && dataStartPosition_ >= 0) {
      break;
    }
  }
  if (format_.sampleRate <= 0 || format_.channelCount <= 0 || format_.blockAlign <= 0 ||
      (format_.bitsPerSample != 16 && format_.bitsPerSample != 24 &&
       format_.bitsPerSample != 32) ||
      (format_.floating && format_.bitsPerSample != 32)) {
    return false;
  }
  durationUs_ = dataEndPosition_ > dataStartPosition_
                  ? static_cast<int64_t>((dataEndPosition_ - dataStartPosition_) *
                                         AVUtil::kMicrosPerSecond / format_.byteRate)
                  : Definitions::kTimeUnset;
  hasFormat_ = true;
  return true;
}

std::shared_ptr<MediaFormat> AVCafExtractor::buildFormat() const {
  auto format = MediaFormat::CreateAudioFormat(MimeTypes::AUDIO_RAW,
    format_.sampleRate, format_.channelCount);
  format->setContainerMimeType(MimeTypes::AUDIO_CAF);
  format->setMaxInputSize(format_.blockAlign);
  format->setDurationUs(durationUs_);
  format->setAverageBitrate(format_.byteRate * 8);
  format->setSampleFormat(format_.floating ? AudioSampleFormat::kFloat
                                          : MediaUtils::getSampleFormat(format_.bitsPerSample));
  return format;
}

AVExtractor::Result AVCafExtractor::read(AVExtractorInput& input) {
  if (state_ == State::kReadingHeader) {
    if (!readHeaders(input)) {
      position_ = input.getPosition();
      return kResultEndOfInput;
    }
    state_ = State::kReadingData;
    if (output_ != nullptr && durationUs_ != Definitions::kTimeUnset) {
      output_->seekMap(std::make_shared<AVUnseekableSeekMap>(durationUs_));
    }
  }
  position_ = input.getPosition();
  if (!hasFormat_ || trackOutput_ == nullptr) {
    return kResultEndOfInput;
  }
  if (!formatPublished_) {
    trackOutput_->format(buildFormat());
    formatPublished_ = true;
  }
  if (dataEndPosition_ >= 0 && position_ >= dataEndPosition_) {
    if (!trackEnded_) {
      trackOutput_->endTrack();
      trackEnded_ = true;
    }
    return kResultEndOfInput;
  }
  size_t toRead = kDataChunkReadSize;
  if (dataEndPosition_ >= 0) {
    const long remaining = dataEndPosition_ - position_;
    if (remaining < static_cast<long>(toRead)) {
      toRead = static_cast<size_t>(remaining);
    }
  }
  const long readStart = position_;
  if (skipSamplePayload_) {
    size_t usable = toRead;
    if (format_.blockAlign > 0) {
      usable -= usable % static_cast<size_t>(format_.blockAlign);
    }
    if (usable == 0) {
      if (!input.setPosition(readStart + static_cast<long>(toRead), true)) {
        position_ = input.getPosition();
        return kResultEndOfInput;
      }
      position_ = input.getPosition();
      return kResultContinue;
    }
    if (!input.setPosition(readStart + static_cast<long>(usable), true)) {
      position_ = input.getPosition();
      return kResultEndOfInput;
    }
    position_ = input.getPosition();
    const int64_t timeUs = format_.byteRate > 0
      ? static_cast<int64_t>((readStart - dataStartPosition_) *
                             AVUtil::kMicrosPerSecond / format_.byteRate)
      : Definitions::kTimeUnset;
    AVSample sample(0, timeUs, AVSample::kFlagKeyFrame, std::make_shared<AVBlockBuffer>(0));
    trackOutput_->sample(sample);
    return kResultContinue;
  }
  const long read = input.read(scratch_, toRead);
  if (read == kEndOfInput) {
    position_ = input.getPosition();
    if (!trackEnded_) {
      trackOutput_->endTrack();
      trackEnded_ = true;
    }
    return kResultEndOfInput;
  }
  position_ = input.getPosition();
  size_t usable = static_cast<size_t>(read);
  if (format_.blockAlign > 0) {
    usable -= usable % static_cast<size_t>(format_.blockAlign);
  }
  if (usable > 0) {
    if (!format_.littleEndian) {
      swapToLittle(scratch_.array(), usable, format_.bitsPerSample / 8);
    }
    const int64_t timeUs = format_.byteRate > 0
      ? static_cast<int64_t>((readStart - dataStartPosition_) *
                             AVUtil::kMicrosPerSecond / format_.byteRate)
      : Definitions::kTimeUnset;
    auto buffer = std::make_shared<AVBlockBuffer>(static_cast<uint32_t>(usable));
    buffer->put(scratch_.array(), usable);
    buffer->position(0);
    buffer->limit(usable);
    AVSample sample(0, timeUs, AVSample::kFlagKeyFrame, std::move(buffer));
    trackOutput_->sample(sample);
  }
  return kResultContinue;
}

void AVCafExtractor::setTrackSamplePayloadRequired(const int trackIndex, const bool required) {
  if (trackIndex == 0) {
    skipSamplePayload_ = !required;
  }
}

bool AVCafExtractor::seek(const long position, const int64_t timeUs) {
  (void) timeUs;
  if (dataStartPosition_ >= 0 && position < dataStartPosition_) {
    state_ = State::kReadingHeader;
    hasFormat_ = false;
    formatPublished_ = false;
    trackEnded_ = false;
  }
  return true;
}

} // namespace coral
