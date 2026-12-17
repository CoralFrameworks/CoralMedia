#include <coral/extractor/audio/AiffExtractor.h>

#include <coral/extractor/Utility.h>
#include <coral/media/Utilities.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace coral {
namespace {

constexpr uint32_t kForm = 0x464F524D; // "FORM"
constexpr uint32_t kAiff = 0x41494646; // "AIFF"
constexpr uint32_t kAifc = 0x41494643; // "AIFC"
constexpr uint32_t kCommon = 0x434F4D4D; // "COMM"
constexpr uint32_t kSoundData = 0x53534E44; // "SSND"
constexpr uint32_t kNone = 0x4E4F4E45; // "NONE"
constexpr uint32_t kTwos = 0x74776F73; // "twos"
constexpr uint32_t kSowt = 0x736F7774; // "sowt"
constexpr uint32_t kFl32 = 0x666C3332; // "fl32"
constexpr uint32_t kFL32 = 0x464C3332; // "FL32"
constexpr size_t kDataChunkReadSize = 16 * 1024;

int readExtendedSampleRate(const uint8_t* data) {
  const int exponent = static_cast<int>((static_cast<uint32_t>(data[0]) << 8) | data[1]);
  if (exponent == 0) {
    return 0;
  }
  uint64_t mantissa = 0;
  for (int i = 0; i < 8; ++i) {
    mantissa = (mantissa << 8) | data[2 + i];
  }
  const double value = std::ldexp(static_cast<double>(mantissa), exponent - 16383 - 63);
  return static_cast<int>(std::lround(value));
}

void swapBigEndianToLittle(uint8_t* data, const size_t size, const int bytesPerSample) {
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

int AVAiffExtractor::sniff(AVExtractorInput& input) {
  sniffFailureReason_.clear();
  input.resetPeekPosition();
  uint8_t scratch[12];
  const long peeked = input.peek(scratch, 0, sizeof(scratch));
  input.resetPeekPosition();
  if (peeked < 12) {
    sniffFailureReason_ = "The input is shorter than an AIFF header.";
    return AVExtractorsFactory::kSniffResultNone;
  }
  if (AVUtil::readUnsignedInt(scratch, 0) != kForm) {
    sniffFailureReason_ = "The FORM identifier was not found.";
    return AVExtractorsFactory::kSniffResultNone;
  }
  const auto formType = AVUtil::readUnsignedInt(scratch, 8);
  if (formType != kAiff && formType != kAifc) {
    sniffFailureReason_ = "The FORM type is not AIFF.";
    return AVExtractorsFactory::kSniffResultNone;
  }
  return AVExtractorsFactory::kSniffResultCertain;
}

void AVAiffExtractor::init(AVExtractorOutput& output) {
  output_ = &output;
  trackOutput_ = output.track(0, MediaType::kMediaTypeAudio, AVTrackOutput::emptyConsumer());
  output.seekMap(std::make_shared<AVUnseekableSeekMap>(Definitions::kTimeUnset));
  output.endTracks();
  scratch_.reset(static_cast<uint32_t>(kDataChunkReadSize));
}

bool AVAiffExtractor::readHeaders(AVExtractorInput& input) {
  if (!input.readFully(scratch_, 12)) {
    return false;
  }
  if (AVUtil::readUnsignedInt(scratch_.array(), 0) != kForm) {
    return false;
  }
  const auto formType = AVUtil::readUnsignedInt(scratch_.array(), 8);
  if (formType != kAiff && formType != kAifc) {
    return false;
  }
  const long fileLength = input.getLength();
  bool foundCommon = false;
  while (true) {
    const long chunkStart = input.getPosition();
    if (!input.readFully(scratch_, 8)) {
      return false;
    }
    const auto id = AVUtil::readUnsignedInt(scratch_.array(), 0);
    const auto chunkSize = AVUtil::readUnsignedInt(scratch_.array(), 4);
    const long payloadStart = input.getPosition();
    if (id == kCommon) {
      if (chunkSize < 18 || !input.readFully(scratch_, 18)) {
        return false;
      }
      format_.channelCount = (scratch_.array()[0] << 8) | scratch_.array()[1];
      uint32_t frames = (static_cast<uint32_t>(scratch_.array()[2]) << 24) |
                        (static_cast<uint32_t>(scratch_.array()[3]) << 16) |
                        (static_cast<uint32_t>(scratch_.array()[4]) << 8) | scratch_.array()[5];
      format_.bitsPerSample = (scratch_.array()[6] << 8) | scratch_.array()[7];
      format_.sampleRate = readExtendedSampleRate(scratch_.array() + 8);
      if (formType == kAifc && chunkSize >= 22) {
        if (!input.readFully(scratch_, 4)) {
          return false;
        }
        const auto compression = AVUtil::readUnsignedInt(scratch_.array(), 0);
        if (compression == kSowt) {
          format_.littleEndian = true;
        } else if (compression == kFl32 || compression == kFL32) {
          format_.floating = true;
          format_.bitsPerSample = 32;
          format_.littleEndian = compression == kFL32;
        } else if (compression != kNone && compression != kTwos) {
          return false;
        }
      }
      const long consumed = input.getPosition() - payloadStart;
      const long remaining = static_cast<long>(chunkSize) - consumed;
      if (remaining > 0 && !input.setPosition(payloadStart + static_cast<long>(chunkSize), true)) {
        return false;
      }
      format_.blockAlign = format_.channelCount * (format_.bitsPerSample / 8);
      format_.byteRate = format_.sampleRate * format_.blockAlign;
      (void) frames;
      foundCommon = true;
    } else if (id == kSoundData) {
      if (chunkSize < 8 || !input.readFully(scratch_, 8)) {
        return false;
      }
      const auto offset = AVUtil::readUnsignedInt(scratch_.array(), 0);
      dataStartPosition_ = input.getPosition() + static_cast<long>(offset);
      const long chunkDataStart = payloadStart + 8;
      const long chunkDataSize = static_cast<long>(chunkSize) - 8;
      dataEndPosition_ = chunkDataSize > 0 ? chunkDataStart + chunkDataSize : -1;
      if (dataStartPosition_ > input.getPosition()) {
        if (!input.setPosition(dataStartPosition_, true)) {
          return false;
        }
      }
      if (fileLength >= 0 && dataEndPosition_ > fileLength) {
        dataEndPosition_ = fileLength;
      }
    } else {
      const long next = chunkStart + 8 + static_cast<long>(chunkSize) + (chunkSize & 1);
      if (fileLength >= 0 && next > fileLength && chunkSize > 0) {
        return false;
      }
      if (!input.setPosition(next, true)) {
        return false;
      }
    }
    if (foundCommon && dataStartPosition_ >= 0) {
      break;
    }
  }
  if (format_.sampleRate <= 0 || format_.channelCount <= 0 || format_.blockAlign <= 0 ||
      (format_.bitsPerSample != 16 && format_.bitsPerSample != 24 &&
       format_.bitsPerSample != 32)) {
    return false;
  }
  durationUs_ = dataEndPosition_ > dataStartPosition_
                  ? static_cast<int64_t>((dataEndPosition_ - dataStartPosition_) *
                                         AVUtil::kMicrosPerSecond / format_.byteRate)
                  : Definitions::kTimeUnset;
  hasFormat_ = true;
  return true;
}

std::shared_ptr<MediaFormat> AVAiffExtractor::buildFormat() const {
  auto format = MediaFormat::CreateAudioFormat(MimeTypes::AUDIO_RAW,
    format_.sampleRate, format_.channelCount);
  format->setContainerMimeType(MimeTypes::AUDIO_AIFF);
  format->setMaxInputSize(format_.blockAlign);
  format->setDurationUs(durationUs_);
  format->setAverageBitrate(format_.byteRate * 8);
  format->setSampleFormat(format_.floating ? AudioSampleFormat::kFloat
                                          : MediaUtils::getSampleFormat(format_.bitsPerSample));
  return format;
}

AVExtractor::Result AVAiffExtractor::read(AVExtractorInput& input) {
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
      swapBigEndianToLittle(scratch_.array(), usable, format_.bitsPerSample / 8);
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

void AVAiffExtractor::setTrackSamplePayloadRequired(const int trackIndex, const bool required) {
  if (trackIndex == 0) {
    skipSamplePayload_ = !required;
  }
}

bool AVAiffExtractor::seek(const long position, const int64_t timeUs) {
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
