#ifndef CORAL_EXTRACTOR_AUDIO_CAF_EXTRACTOR_H
#define CORAL_EXTRACTOR_AUDIO_CAF_EXTRACTOR_H

#include <coral/extractor/Extractor.h>

#include <memory>
#include <string>

namespace coral {

/** Extracts the LPCM samples of a Core Audio Format (CAF) file. */
class AVCafExtractor final : public AVExtractor {
public:
  AVCafExtractor() = default;
  ~AVCafExtractor() override = default;

  AVCafExtractor(const AVCafExtractor&) = delete;
  AVCafExtractor& operator=(const AVCafExtractor&) = delete;

  int sniff(AVExtractorInput& input) override;
  void init(AVExtractorOutput& output) override;
  Result read(AVExtractorInput& input) override;
  void setTrackSamplePayloadRequired(int trackIndex, bool required) override;
  bool seek(long position, int64_t timeUs) override;
  [[nodiscard]] long getPosition() const override { return position_; }
  [[nodiscard]] std::string getName() const override { return "CAF"; }
  [[nodiscard]] std::string getSniffFailureReason() const override {
    return sniffFailureReason_;
  }

private:
  enum class State { kReadingHeader, kReadingData };
  struct AudioFormat {
    int channelCount = 0;
    int sampleRate = 0;
    int bitsPerSample = 0;
    int blockAlign = 0;
    int byteRate = 0;
    bool floating = false;
    bool littleEndian = true;
  };

  bool readHeaders(AVExtractorInput& input);
  std::shared_ptr<MediaFormat> buildFormat() const;

  State state_ = State::kReadingHeader;
  AudioFormat format_;
  bool hasFormat_ = false;
  bool formatPublished_ = false;
  bool trackEnded_ = false;
  bool skipSamplePayload_ = false;
  long dataStartPosition_ = -1;
  long dataEndPosition_ = -1;
  long position_ = 0;
  int64_t durationUs_ = Definitions::kTimeUnset;
  std::string sniffFailureReason_;
  AVExtractorOutput* output_ = nullptr;
  std::shared_ptr<AVTrackOutput> trackOutput_;
  AVDataBuffer scratch_;
};

} // namespace coral

#endif // CORAL_EXTRACTOR_AUDIO_CAF_EXTRACTOR_H
