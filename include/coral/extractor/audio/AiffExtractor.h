#ifndef CORAL_EXTRACTOR_AUDIO_AIFF_EXTRACTOR_H
#define CORAL_EXTRACTOR_AUDIO_AIFF_EXTRACTOR_H

#include <coral/extractor/Extractor.h>

#include <memory>
#include <string>

namespace coral {

/** Extracts the PCM samples of an AIFF or AIFF-C (uncompressed) file. */
class AVAiffExtractor final : public AVExtractor {
public:
  AVAiffExtractor() = default;
  ~AVAiffExtractor() override = default;

  AVAiffExtractor(const AVAiffExtractor&) = delete;
  AVAiffExtractor& operator=(const AVAiffExtractor&) = delete;

  int sniff(AVExtractorInput& input) override;
  void init(AVExtractorOutput& output) override;
  Result read(AVExtractorInput& input) override;
  void setTrackSamplePayloadRequired(int trackIndex, bool required) override;
  bool seek(long position, int64_t timeUs) override;
  [[nodiscard]] long getPosition() const override { return position_; }
  [[nodiscard]] std::string getName() const override { return "AIFF"; }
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
    bool littleEndian = false;
    bool floating = false;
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

#endif // CORAL_EXTRACTOR_AUDIO_AIFF_EXTRACTOR_H
