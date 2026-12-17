#include "CafMuxer.h"

#include <minilog/log.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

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

void putU64BE(uint8_t* data, const size_t offset, const uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    data[offset + static_cast<size_t>(i)] = static_cast<uint8_t>(value >> (56 - 8 * i));
  }
}

void putDoubleBE(uint8_t* data, const size_t offset, const double value) {
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  putU64BE(data, offset, bits);
}

bool isRawAudio(const std::shared_ptr<MediaFormat>& format) {
  return format != nullptr &&
         (format->getAudioFormatType() == AudioFormatType::kAudioFormatTypeLinearPCM ||
          format->getMimeType() == "audio/raw" || format->getMimeType() == "audio/x-caf");
}

} // namespace anonymous

CafMuxer::CafMuxer(std::unique_ptr<MuxerOutput> output, MuxerOptions options) noexcept
  : mOutput(std::move(output)), mOptions(options) {
}

CafMuxer::~CafMuxer() {
  if (mStatus == Status::kWriting) {
    cancel();
  }
}

std::unique_ptr<CafMuxer> CafMuxer::create(const std::string& url, const MuxerOptions& options,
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
  auto muxer = std::unique_ptr<CafMuxer>(new CafMuxer(std::move(output), options));
  muxer->mStatus = Status::kWriting;
  return muxer;
}

int CafMuxer::addTrack(const std::shared_ptr<MediaFormat>& format, const TrackOptions& options) {
  if (mStatus != Status::kWriting) {
    fail("tracks can be added only while the muxer is writing");
    return -1;
  }
  if (format == nullptr) {
    fail("the track format is null");
    return -1;
  }
  if (mTrackId >= 0) {
    reject("a CAF file holds only one recordable track");
    return -1;
  }
  if (!isRawAudio(format)) {
    reject("the CAF muxer supports LPCM audio only");
    return -1;
  }
  if (mHeaderWritten) {
    fail("the track must be added before the first sample");
    return -1;
  }
  mSampleRate = format->getSampleRate() > 0 ? format->getSampleRate() : 48000;
  mChannelCount = format->getChannelCount() > 0 ? format->getChannelCount() : 2;
  switch (format->getSampleFormat()) {
    case AudioSampleFormat::kFloat:
      mBitsPerSample = 32;
      mFlags = 1 | 2;
      break;
    case AudioSampleFormat::kInt24:
      mBitsPerSample = 24;
      mFlags = 2;
      break;
    case AudioSampleFormat::kInt32:
      mBitsPerSample = 32;
      mFlags = 2;
      break;
    case AudioSampleFormat::kInt16:
    default:
      mBitsPerSample = 16;
      mFlags = 2;
      break;
  }
  mBlockAlign = mChannelCount * (mBitsPerSample / 8);
  mTrackId = 0;
  (void) options;
  return mTrackId;
}

bool CafMuxer::writeSample(const int trackId, const uint8_t* data, const size_t size,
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
  if (!mHeaderWritten && !writeHeader()) {
    return false;
  }
  if (!writeBytes(data, size)) {
    return fail("cannot write the CAF sample");
  }
  mDataBytes += static_cast<int64_t>(size);
  ++mSampleCount;
  return true;
}

bool CafMuxer::writeHeader() {
  std::array<uint8_t, 68> header{};
  std::memcpy(header.data(), "caff", 4);
  putU16BE(header.data(), 4, 1);
  putU16BE(header.data(), 6, 0);
  std::memcpy(header.data() + 8, "desc", 4);
  putU64BE(header.data(), 12, 32);
  putDoubleBE(header.data(), 20, static_cast<double>(mSampleRate));
  std::memcpy(header.data() + 28, "lpcm", 4);
  putU32BE(header.data(), 32, static_cast<uint32_t>(mFlags));
  putU32BE(header.data(), 36, static_cast<uint32_t>(mBlockAlign));
  putU32BE(header.data(), 40, 1);
  putU32BE(header.data(), 44, static_cast<uint32_t>(mChannelCount));
  putU32BE(header.data(), 48, static_cast<uint32_t>(mBitsPerSample));
  std::memcpy(header.data() + 52, "data", 4);
  if (!writeBytes(header.data(), header.size())) {
    return fail("cannot write the CAF header");
  }
  mHeaderWritten = true;
  return true;
}

bool CafMuxer::patchSizes() {
  const uint64_t dataSize = static_cast<uint64_t>(mDataBytes) + 4;
  std::array<uint8_t, 8> value{};
  putU64BE(value.data(), 0, dataSize);
  if (!mOutput->seek(56) || !writeBytes(value.data(), value.size())) {
    return fail("cannot patch the CAF data size");
  }
  return true;
}

bool CafMuxer::addMetadata(const std::shared_ptr<Metadata>& metadata) {
  (void) metadata;
  return mStatus == Status::kWriting;
}

bool CafMuxer::finish() {
  if (mStatus != Status::kWriting) {
    return fail("the muxer is not writing");
  }
  if (!mHeaderWritten || mSampleCount == 0) {
    return fail("the muxer has no samples");
  }
  if (!patchSizes() || !mOutput->close()) {
    return fail("cannot finish the CAF file");
  }
  mStatus = Status::kCompleted;
  return true;
}

void CafMuxer::cancel() {
  if (mStatus == Status::kCompleted || mStatus == Status::kCancelled) {
    return;
  }
  if (mOutput != nullptr) {
    mOutput->close();
  }
  mStatus = Status::kCancelled;
}

bool CafMuxer::writeBytes(const uint8_t* data, const size_t size) {
  if (size == 0) {
    return true;
  }
  return mOutput != nullptr && mOutput->write(data, size);
}

bool CafMuxer::fail(std::string message) {
  mError.code = 1;
  mError.message = std::move(message);
  mStatus = Status::kFailed;
  return false;
}

bool CafMuxer::reject(std::string message) {
  mError.code = 2;
  mError.message = std::move(message);
  return false;
}

} // namespace muxer
} // namespace coral
