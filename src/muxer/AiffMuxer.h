#ifndef CORAL_MUXER_AIFF_MUXER_H
#define CORAL_MUXER_AIFF_MUXER_H

#include "MuxerOutput.h"
#include "coral/muxer/Muxer.h"

#include <memory>
#include <string>

namespace coral {
namespace muxer {

/** An AIFF writer for 16/24/32-bit integer PCM audio. */
class AiffMuxer final : public Muxer {
public:
  static std::unique_ptr<AiffMuxer> create(const std::string& url, const MuxerOptions& options,
    Error* error);

  ~AiffMuxer() override;

  int addTrack(const std::shared_ptr<MediaFormat>& format,
    const TrackOptions& options) override;

  bool writeSample(int trackId, const uint8_t* data, size_t size,
    const SampleInfo& info) override;

  bool addMetadata(const std::shared_ptr<Metadata>& metadata) override;

  bool finish() override;

  void cancel() override;

  [[nodiscard]] Status getStatus() const noexcept override { return mStatus; }
  [[nodiscard]] Error getError() const override { return mError; }
  [[nodiscard]] Container getContainer() const noexcept override { return Container::kAiff; }

private:
  AiffMuxer(std::unique_ptr<MuxerOutput> output, MuxerOptions options) noexcept;
  bool writeHeader();
  bool patchSizes();
  bool fail(std::string message);
  bool reject(std::string message);
  bool writeBytes(const uint8_t* data, size_t size);
  void writeSwapped(const uint8_t* data, size_t size);

  std::unique_ptr<MuxerOutput> mOutput;
  MuxerOptions mOptions;
  Status mStatus = Status::kIdle;
  Error mError;
  int mTrackId = -1;
  int mSampleRate = 0;
  int mChannelCount = 0;
  int mBitsPerSample = 16;
  int mBlockAlign = 0;
  int64_t mDataBytes = 0;
  int64_t mSampleCount = 0;
  bool mHeaderWritten = false;
};

} // namespace muxer
} // namespace coral

#endif // CORAL_MUXER_AIFF_MUXER_H
