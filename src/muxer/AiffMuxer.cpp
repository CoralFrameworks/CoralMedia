#include "AiffMuxer.h"

#include <minilog/log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace coral {
namespace muxer {
namespace {

void putU16BE(uint8_t* data, const size_t offset, const uint32_t value) {
  data[offset] = static_cast<uint8_t>(value >> 8);
  data[offset + 1] = static_cast<uint8_t>(value);
}

void putU32BE(uint8_t* data, const size_t offset, const uint32_t value) {
  data[offset] = static_cast<uint8_t>(value >> 24);
  data[offset + 1] = static_cast<uint8_t>(value >> 16);
  data[offset + 2] = static_cast<uint8_t>(value >> 8);
  data[offset + 3] = static_cast<uint8_t>(value);
}

void putExtended80(uint8_t* data, const uint32_t sampleRate) {
  if (sampleRate == 0) {
    std::fill(data, data + 10, 0);
    return;
  }
  int exponent = 0;
  double normalized = static_cast<double>(sampleRate);
  while (normalized >= 2.0) {
    normalized /= 2.0;
    ++exponent;
  }
  exponent += 16383;
  uint64_t mantissa = static_cast<uint64_t>(std::ldexp(normalized, 63));
  putU16BE(data, 0, static_cast<uint32_t>(exponent));
  for (int i = 0; i < 8; ++i) {
    data[2 + i] = static_cast<uint8_t>(mantissa >> (56 - 8 * i));
  }
}

bool isRawAudio(const std::shared_ptr<MediaFormat>& format) {
  return format != nullptr &&
         (format->getAudioFormatType() == AudioFormatType::kAudioFormatTypeLinearPCM ||
          format->getMimeType() == "audio/raw" || format->getMimeType() == "audio/aiff");
}

} // namespace anonymous

AiffMuxer::AiffMuxer(std::unique_ptr<MuxerOutput> output, MuxerOptions options) noexcept
  : mOutput(std::move(output)), mOptions(options) {
}

AiffMuxer::~AiffMuxer() {
  if (mStatus == Status::kWriting) {
    cancel();
  }
}

std::unique_ptr<AiffMuxer> AiffMuxer::create(const std::string& url, const MuxerOptions& options,
    Error* error) {
  std::string openError;
  auto output = openFileOutput(url, &openError);
  if (output == nullptr) {
    if (error != nullptr) {
      error->code = 3;
      error->message = openError;
    }
    return nullptr;
  }
  auto muxer = std::unique_ptr<AiffMuxer>(new AiffMuxer(std::move(output), options));
  muxer->mStatus = Status::kWriting;
  return muxer;
}

int AiffMuxer::addTrack(const std::shared_ptr<MediaFormat>& format,
    const TrackOptions& options) {
  if (mStatus != Status::kWriting) {
    fail("tracks can be added only while the muxer is writing");
    return -1;
  }
  if (format == nullptr) {
    fail("the track format is null");
    return -1;
  }
  if (mTrackId >= 0) {
    reject("an AIFF file holds only one track");
    return -1;
  }
  if (!isRawAudio(format)) {
    reject("the AIFF muxer supports raw PCM audio only");
    return -1;
  }
  if (mHeaderWritten) {
    fail("the track must be added before the first sample");
    return -1;
  }
  mSampleRate = format->getSampleRate() > 0 ? format->getSampleRate() : 48000;
  mChannelCount = format->getChannelCount() > 0 ? format->getChannelCount() : 2;
  switch (format->getSampleFormat()) {
    case AudioSampleFormat::kInt24:
      mBitsPerSample = 24;
      break;
    case AudioSampleFormat::kInt32:
      mBitsPerSample = 32;
      break;
    case AudioSampleFormat::kInt16:
    default:
      mBitsPerSample = 16;
      break;
  }
  mBlockAlign = mChannelCount * (mBitsPerSample / 8);
  mTrackId = 0;
  (void) options;
  return mTrackId;
}

bool AiffMuxer::writeSample(const int trackId, const uint8_t* data, const size_t size,
    const SampleInfo& info) {
  (void) info;
  if (mStatus != Status::kWriting) {
    return fail("the muxer is not writing");
  }
  if (trackId != mTrackId) {
    return fail("the sample references an unknown track");
  }
  if (data == nullptr && size > 0) {
    return fail("the sample data is null");
  }
  if (size > static_cast<size_t>(std::numeric_limits<uint32_t>::max() - 54)) {
    return fail("the AIFF payload is larger than 4 GB");
  }
  if (!mHeaderWritten && !writeHeader()) {
    return false;
  }
  writeSwapped(data, size);
  if (mError.code != 0) {
    return false;
  }
  mDataBytes += static_cast<int64_t>(size);
  ++mSampleCount;
  return true;
}

bool AiffMuxer::writeHeader() {
  std::array<uint8_t, 54> header{};
  std::copy_n("FORM", 4, header.begin());
  std::copy_n("AIFF", 4, header.begin() + 8);
  std::copy_n("COMM", 4, header.begin() + 12);
  putU32BE(header.data(), 16, 18);
  putU16BE(header.data(), 20, static_cast<uint32_t>(mChannelCount));
  putU16BE(header.data(), 26, static_cast<uint32_t>(mBitsPerSample));
  putExtended80(header.data() + 28, static_cast<uint32_t>(mSampleRate));
  std::copy_n("SSND", 4, header.begin() + 38);
  if (!writeBytes(header.data(), header.size())) {
    return fail("cannot write the AIFF header");
  }
  mHeaderWritten = true;
  return true;
}

void AiffMuxer::writeSwapped(const uint8_t* data, const size_t size) {
  if (mBitsPerSample != 16 && mBitsPerSample != 24 && mBitsPerSample != 32) {
    fail("the AIFF muxer supports 16/24/32-bit integer PCM only");
    return;
  }
  const size_t sampleBytes = static_cast<size_t>(mBitsPerSample / 8);
  std::vector<uint8_t> swapped;
  if (mBitsPerSample != 32) {
    swapped.resize(size);
    for (size_t offset = 0; offset + sampleBytes <= size; offset += sampleBytes) {
      for (size_t i = 0; i < sampleBytes; ++i) {
        swapped[offset + i] = data[offset + sampleBytes - 1 - i];
      }
    }
  } else if (sampleBytes == 4) {
    swapped.resize(size);
    for (size_t offset = 0; offset + 4 <= size; offset += 4) {
      swapped[offset] = data[offset + 3];
      swapped[offset + 1] = data[offset + 2];
      swapped[offset + 2] = data[offset + 1];
      swapped[offset + 3] = data[offset];
    }
  }
  if (!swapped.empty()) {
    if (!writeBytes(swapped.data(), swapped.size())) {
      fail("cannot write the AIFF sample");
    }
  } else if (size > 0 && !writeBytes(data, size)) {
    fail("cannot write the AIFF sample");
  }
}

bool AiffMuxer::patchSizes() {
  const uint32_t dataSize = static_cast<uint32_t>(mDataBytes);
  const uint32_t formSize = static_cast<uint32_t>(mDataBytes + 46);
  const uint32_t sampleFrames = mBlockAlign > 0
                                  ? static_cast<uint32_t>(mDataBytes / mBlockAlign) : 0;
  std::array<uint8_t, 4> value{};
  putU32BE(value.data(), 0, formSize);
  if (!mOutput->seek(4) || !writeBytes(value.data(), value.size())) {
    return fail("cannot patch the AIFF FORM size");
  }
  putU32BE(value.data(), 0, sampleFrames);
  if (!mOutput->seek(22) || !writeBytes(value.data(), value.size())) {
    return fail("cannot patch the AIFF COMM frames");
  }
  putU32BE(value.data(), 0, dataSize + 8);
  if (!mOutput->seek(42) || !writeBytes(value.data(), value.size())) {
    return fail("cannot patch the AIFF SSND size");
  }
  return true;
}

bool AiffMuxer::addMetadata(const std::shared_ptr<Metadata>& metadata) {
  (void) metadata;
  return mStatus == Status::kWriting;
}

bool AiffMuxer::finish() {
  if (mStatus != Status::kWriting) {
    return fail("the muxer is not writing");
  }
  if (!mHeaderWritten || mSampleCount == 0) {
    return fail("the muxer has no samples");
  }
  if (!patchSizes()) {
    return false;
  }
  if (!mOutput->close()) {
    return fail("cannot close the output file");
  }
  mStatus = Status::kCompleted;
  return true;
}

void AiffMuxer::cancel() {
  if (mStatus == Status::kCompleted || mStatus == Status::kCancelled) {
    return;
  }
  if (mOutput != nullptr) {
    mOutput->close();
  }
  mStatus = Status::kCancelled;
}

bool AiffMuxer::writeBytes(const uint8_t* data, const size_t size) {
  if (size == 0) {
    return true;
  }
  return mOutput != nullptr && mOutput->write(data, size);
}

bool AiffMuxer::fail(std::string message) {
  mError.code = 1;
  mError.message = std::move(message);
  mStatus = Status::kFailed;
  return false;
}

bool AiffMuxer::reject(std::string message) {
  mError.code = 2;
  mError.message = std::move(message);
  return false;
}

} // namespace muxer
} // namespace coral
