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

#ifndef CORAL_MEDIA_FORMAT_H
#define CORAL_MEDIA_FORMAT_H

#include <coral/media/ColorInfo.h>
#include <coral/media/Definitions.h>
#include <coral/media/Metadata.h>
#include <coral/media/Types.h>

#include <cstdint>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <map>
#include <string>
#include <vector>

namespace coral {

/**
 * The clean aperture of a video track, in encoded pixels.
 *
 * The clean aperture is the part of a coded frame that is free of edge artifacts. Its offsets are
 * relative to the center of the encoded frame.
 */
struct CleanAperture {
  double width = 0.0;
  double height = 0.0;
  double horizontalOffset = 0.0;
  double verticalOffset = 0.0;
};

/** The presentation range of one movie fragment, in microseconds. */
struct MediaFragment {
  int64_t startUs = 0;
  int64_t durationUs = 0;
};

/**
 * Encapsulates the information describing the format of media data, be it audio or video,
 * as well as optional feature metadata.
 */
class MediaFormat final {
public:
  /**
   * A value for various fields to indicate that the field's value is unknown or not applicable.
   */
  static constexpr int NO_VALUE = Definitions::kUnspecified;

  /**
   * A value for {@link #getSubsampleOffsetUs()} to indicate that the offset is relative to each
   * sample, rather than to the start of the stream. Mirrors ExoPlayer's
   * {@code Format.OFFSET_SAMPLE_RELATIVE}.
   */
  static constexpr int64_t OFFSET_SAMPLE_RELATIVE = std::numeric_limits<int64_t>::min();

  static std::shared_ptr<MediaFormat>
  CreateAudioFormat(const std::string& mime, int sampleRate, int channelCount);

  static std::shared_ptr<MediaFormat>
  CreateVideoFormat(const std::string& mime, int width, int height);

  /**
   * Creates the format of a subtitle track.
   *
   * <p>A subtitle is neither audio nor video, so neither of the two factories above describes it: a
   * format that was created as audio would report a sample rate of zero and a format that was
   * created as video would report a size of zero, and both would be wrong rather than unset.
   */
  static std::shared_ptr<MediaFormat> CreateSubtitleFormat(const std::string& mime);

  void setId(const int newId) { id = newId; }

  [[nodiscard]] int getId() const { return id; }

  void setLabel(const std::string& newLabel) { label = newLabel; }

  [[nodiscard]] const std::string& getLabel() const { return label; }

  [[nodiscard]] int getAverageBitrate() const { return mAverageBitrate; }

  void setAverageBitrate(int bitrate);

  [[nodiscard]] int getPeakBitrate() const { return mPeakBitrate; }

  void setPeakBitrate(int bitrate);

  [[nodiscard]] const std::string& getContainerMimeType() const { return mContainerMimeType; }

  void setContainerMimeType(const std::string& mimeType) {
    mContainerMimeType = mimeType;
  }

  [[nodiscard]] const std::string& getMimeType() const { return mMimeType; }

  void setMimeType(const std::string& mimeType) { mMimeType = mimeType; }

  [[nodiscard]] const std::string& getLanguage() const { return mLanguage; }

  void setLanguage(const std::string& language) { mLanguage = language; }

  /**
   * The media timescale a track of a written file should use, or 0 to let the container choose it.
   *
   * @discussion
   * A caller that writes a track with AVAssetWriterInput.mediaTimeScale sets this on the format it
   * hands to the muxer; the muxer's track timescale is what the sample timestamps are expressed in.
   */
  [[nodiscard]] int32_t getMediaTimeScale() const { return mMediaTimeScale; }

  void setMediaTimeScale(const int32_t timeScale) {
    mMediaTimeScale = timeScale > 0 ? timeScale : 0;
  }

  /** Whether the track is presented by default, i.e. AVAssetWriterInput.marksOutputTrackAsEnabled. */
  [[nodiscard]] bool isEnabled() const { return mEnabled; }

  void setEnabled(const bool enabled) { mEnabled = enabled; }

  [[nodiscard]] MediaSelectionFlags getSelectionFlags() const { return mSelectionFlags; }

  void setSelectionFlags(const MediaSelectionFlags flags) {
    mSelectionFlags = flags;
  }

  /**
   * Returns the role flags of the track, i.e. the {@link RoleFlags} bit mask that describes what
   * the track is for, e.g. whether it is a caption track or an audio description.
   */
  [[nodiscard]] uint32_t getRoleFlags() const { return mRoleFlags; }

  void setRoleFlags(const uint32_t roleFlags) { mRoleFlags = roleFlags; }

  /**
   * Returns the CEA-708 caption service number this track carries, or 0 when the track is not a
   * CEA-708 track or the service is unknown.
   */
  [[nodiscard]] int getCaptionServiceNumber() const { return mCaptionServiceNumber; }

  /** Sets the CEA-708 caption service number of the track. */
  void setCaptionServiceNumber(const int serviceNumber) { mCaptionServiceNumber = serviceNumber; }

  [[nodiscard]] int64_t getDurationUs() const { return mDurationUs; }

  void setDurationUs(const int64_t durationUs) { mDurationUs = durationUs; }

  /** Whether the container can be extended by movie fragments (an `mvex` box). */
  [[nodiscard]] bool canContainFragments() const { return mCanContainFragments; }

  void setCanContainFragments(const bool value) { mCanContainFragments = value; }

  /** Whether at least one movie fragment (a `moof` box) extends the asset. */
  [[nodiscard]] bool containsFragments() const { return mContainsFragments; }

  void setContainsFragments(const bool value) { mContainsFragments = value; }

  /**
   * The overall duration hint in microseconds, or {@link Definitions::kTimeUnset} when the container
   * does not declare one.
   */
  [[nodiscard]] int64_t getOverallDurationHintUs() const { return mOverallDurationHintUs; }

  void setOverallDurationHintUs(const int64_t value) { mOverallDurationHintUs = value; }

  /** The movie fragments the extractor has observed for this track. */
  [[nodiscard]] const std::vector<MediaFragment>& getFragments() const {
    return mFragments;
  }

  void setFragments(std::vector<MediaFragment> fragments) {
    mFragments = std::move(fragments);
  }

  /**
   * The total size of the stored samples of the track in bytes, or 0 when the container cannot
   * report it (for example a fragmented movie before its fragments are read).
   */
  [[nodiscard]] int64_t getTotalSampleDataLength() const { return mTotalSampleDataLength; }

  void setTotalSampleDataLength(const int64_t value) { mTotalSampleDataLength = value; }

  /** Whether the samples of the track are protected (encrypted) content. */
  [[nodiscard]] bool hasProtectedContent() const { return mHasProtectedContent; }

  void setHasProtectedContent(const bool value) { mHasProtectedContent = value; }

  /** Whether the track carries a per-pixel alpha channel (HEVC with alpha). */
  [[nodiscard]] bool hasAlphaChannel() const { return mHasAlphaChannel; }

  void setHasAlphaChannel(const bool hasAlpha) { mHasAlphaChannel = hasAlpha; }

  [[nodiscard]] int getTrackId() const { return mTrackId; }

  void setTrackId(const int trackId) { mTrackId = trackId; }

  /**
   * Returns whether the track was derived from another track instead of being declared by the
   * container, e.g. the CEA-708 caption track that an extractor derives from the SEI of an
   * H.264/H.265 video track. The samples of a derived track are already carried by its source
   * track, so a muxer rejects it and a remux skips it.
   */
  [[nodiscard]] bool isDerivedTrack() const { return mDerivedTrack; }

  /** Marks the track as derived from another track, see {@link #isDerivedTrack()}. */
  void setDerivedTrack(const bool derived) { mDerivedTrack = derived; }

  [[nodiscard]] int getFrameCount() const { return mFrameCount; }

  void setFrameCount(const int frameCount) { mFrameCount = frameCount; }

  [[nodiscard]] int getSampleRate() const { return mSampleRate; }

  void setSampleRate(const int sampleRate) { mSampleRate = sampleRate; }

  [[nodiscard]] int getChannelCount() const { return mChannelCount; }

  void setChannelCount(const int channelCount) { mChannelCount = channelCount; }

  [[nodiscard]] const AudioFormatType& getAudioFormatType() const { return mAudioFormatType; }

  void setAudioFormatType(const AudioFormatType codecType) {
    mAudioFormatType = codecType;
  }

  [[nodiscard]] const AudioSampleFormat& getSampleFormat() const { return mSampleFormat; }

  void setSampleFormat(const AudioSampleFormat format) {
    mSampleFormat = format;
  }

  [[nodiscard]] int getEncoderDelay() const { return mEncoderDelay; }

  void setEncoderDelay(const int encoderDelay) { mEncoderDelay = encoderDelay; }

  [[nodiscard]] int getEncoderPadding() const { return mEncoderPadding; }

  void setEncoderPadding(const int encoderPadding) {
    mEncoderPadding = encoderPadding;
  }

  [[nodiscard]] int getWidth() const { return mWidth; }

  void setWidth(const int width) { mWidth = width; }

  [[nodiscard]] int getHeight() const { return mHeight; }

  void setHeight(const int height) { mHeight = height; }

  [[nodiscard]] VideoCodecType getVideoCodecType() const { return mVideoCodecType; }

  void setVideoCodecType(const VideoCodecType videoCodecType) {
    mVideoCodecType = videoCodecType;
  }

  void setPixelFormat(const PixelFormat format) { mPixelFormat = format; }

  [[nodiscard]] PixelFormat getPixelFormat() const { return mPixelFormat; }

  /**
   * Requests the raw frame layout this codec should process.
   *
   * <p>The direction follows the codec's role: for a decoder it is the layout of the frames the
   * decoder produces, and for an encoder it is the layout of the frames the caller feeds it. This
   * is a hint rather than a promise: a codec that cannot honour it keeps its platform default, and
   * the caller falls back to a conversion. The default is {@link PixelFormat::kFormatInvalid},
   * which leaves the codec's choice untouched.
   *
   * <p>An Apple consumer that samples one BGRA IOSurface sets this to
   * {@link PixelFormat::kFormatBGRA}; VideoToolbox then converts YUV to RGB while decoding, and the
   * frame needs no second GPU conversion. No encoder honours the field yet; it is part of the
   * format so an encoder can later request its input layout without another API change.
   */
  void setProcessFormat(const PixelFormat format) { mProcessFormat = format; }

  [[nodiscard]] PixelFormat getProcessFormat() const { return mProcessFormat; }

  [[nodiscard]] int getFrameRate() const { return mFrameRate; }

  void setFrameRate(const int frameRate) {
    mFrameRate = frameRate;
    mFrameRateValue = frameRate > 0 ? static_cast<double>(frameRate) : 0.0;
  }

  /**
   * The frame rate in frames per second, retaining a fractional rate such as 29.97.
   *
   * @discussion
   * {@link getFrameRate()} keeps the integer field used by codecs and muxers; this value is the
   * exact rate the container declared. A format whose rate was set through {@link setFrameRate()}
   * reports the same value as that integer.
   */
  [[nodiscard]] double getFrameRateValue() const { return mFrameRateValue; }

  void setFrameRateValue(const double frameRate) {
    if (frameRate > 0.0) {
      mFrameRateValue = frameRate;
      mFrameRate = static_cast<int>(frameRate + 0.5);
    } else {
      mFrameRateValue = 0.0;
      mFrameRate = NO_VALUE;
    }
  }

  /**
   * The natural timescale of the track's container samples, or 0 when the container did not
   * declare one. For example an MP4 video track commonly uses its media timescale rather than its
   * frame rate, and audio uses its sample rate.
   */
  [[nodiscard]] int getNaturalTimeScale() const { return mNaturalTimeScale; }

  void setNaturalTimeScale(const int timeScale) {
    mNaturalTimeScale = timeScale > 0 ? timeScale : 0;
  }

  /**
   * Whether the track's samples are presented in an order different from their decode order, e.g. a
   * video track with B-frames. The extractor sets this when the container declares composition
   * offsets that differ from the decode timestamps.
   */
  [[nodiscard]] bool requiresFrameReordering() const { return mRequiresFrameReordering; }

  void setRequiresFrameReordering(const bool reordering) {
    mRequiresFrameReordering = reordering;
  }

  /**
   * The preferred playback volume the container declared, in the range 0 to 1. A container that does
   * not state one leaves the default of 1.0.
   */
  [[nodiscard]] float getPreferredVolume() const { return mPreferredVolume; }

  void setPreferredVolume(const float volume) {
    if (!(volume >= 0.0f)) {
      mPreferredVolume = 0.0f;
    } else {
      mPreferredVolume = volume > 1.0f ? 1.0f : volume;
    }
  }

  [[nodiscard]] int getIFrameInterval() const { return mIFrameInterval; }

  void setIFrameInterval(int iFrameInterval) {
    mIFrameInterval = iFrameInterval;
  }

  [[nodiscard]] int getMaxBFrames() const { return mMaxBFrames; }

  void setMaxBFrames(const int maxBFrames) { mMaxBFrames = maxBFrames; }

  [[nodiscard]] int getMaxSubLayers() const { return mMaxSubLayers; }

  void setMaxSubLayers(const int maxSubLayers) { mMaxSubLayers = maxSubLayers; }

  [[nodiscard]] int getRotation() const { return mRotationDegrees; }

  void setRotation(const int rotation) { mRotationDegrees = rotation; }

  /**
   * The 3x3 track transformation matrix in MP4's [a b u c d v x y w] order, when the container
   * declares a transform that is not just a quarter-turn rotation.
   */
  [[nodiscard]] bool hasTransformMatrix() const { return mHasTransformMatrix; }
  [[nodiscard]] const std::array<float, 9>& getTransformMatrix() const { return mTransformMatrix; }
  void setTransformMatrix(const std::array<float, 9>& matrix) {
    mTransformMatrix = matrix;
    mHasTransformMatrix = true;
  }
  void clearTransformMatrix() {
    mTransformMatrix = {};
    mHasTransformMatrix = false;
  }

  /** The MP4 alternate group of the track; zero means the track has no alternate relationship. */
  [[nodiscard]] int getAlternateGroup() const { return mAlternateGroup; }

  void setAlternateGroup(int alternateGroup) { mAlternateGroup = alternateGroup; }

  /** The track references by MP4 reference type, e.g. `cdsc`; each value is a referenced track ID. */
  [[nodiscard]] const std::map<std::string, std::vector<int>>& getTrackReferences() const {
    return mTrackReferences;
  }

  void setTrackReferences(std::map<std::string, std::vector<int>> references) {
    mTrackReferences = std::move(references);
  }

  /** HDR/color information of the video, or default-constructed values when unknown. */
  [[nodiscard]] const ColorInfo& getColorInfo() const { return mColorInfo; }

  void setColorInfo(const ColorInfo& colorInfo) { mColorInfo = colorInfo; }

  /** Whether the video format declares a clean aperture. */
  [[nodiscard]] bool hasCleanAperture() const { return mHasCleanAperture; }

  /** The clean aperture of the video, or default zero values when none was declared. */
  [[nodiscard]] const CleanAperture& getCleanAperture() const { return mCleanAperture; }

  void setCleanAperture(const CleanAperture& aperture) {
    mCleanAperture = aperture;
    mHasCleanAperture = true;
  }

  /** The pixel aspect ratio of the video, or 1.0 when unknown or square. */
  [[nodiscard]] double getPixelAspectRatio() const { return mPixelAspectRatio; }

  void setPixelAspectRatio(const double ratio) {
    mPixelAspectRatio = std::isfinite(ratio) && ratio > 0.0 ? ratio : 1.0;
  }

  [[nodiscard]] int getBitrate() const { return mBitrate; }

  [[nodiscard]] int getMaxInputSize() const { return mMaxInputSize; }

  void setMaxInputSize(const int maxInputSize) { mMaxInputSize = maxInputSize; }

  [[nodiscard]] int getProfile() const { return mProfile; }

  void setProfile(const int profile) { mProfile = profile; }

  [[nodiscard]] int getLevel() const { return mLevel; }

  void setLevel(const int level) { mLevel = level; }

  void setCodecSpecificData(int index, const uint8_t* data, size_t size);

  void setCodecSpecificData(int index, const std::vector<uint8_t>& data);

  void setCodecSpecificData(const std::vector<std::vector<uint8_t>>& data);

  [[nodiscard]] const std::shared_ptr<Metadata>& getMetadata() const {
    return mMetadata;
  }

  void setMetadata(const std::shared_ptr<Metadata>& metadata) {
    mMetadata = metadata;
  }

  [[nodiscard]] const std::string& getCodecs() const { return codecs; }

  void setCodecs(std::string newCodecs) { codecs = std::move(newCodecs); }

  [[nodiscard]] bool isAudio() const {
    return (mMimeType.find("audio/") != std::string::npos);
  }

  [[nodiscard]] bool isVideo() const {
    return (mMimeType.find("video/") != std::string::npos);
  }

  [[nodiscard]] bool isImage() const {
    return (mContainerMimeType.find("image/") != std::string::npos);
  }

  [[nodiscard]] bool isSubtitle() const {
    return MimeTypes::isText(mMimeType);
  }

  /**
   * Returns the replacement behavior of the cues of this text track.
   *
   * <p>Mirrors ExoPlayer's {@code Format.cueReplacementBehavior}: a player uses it to decide whether
   * the cues of a sample add to the ones that are still shown or replace them. The value is
   * meaningful for a subtitle format only, and defaults to {@link CueReplacementBehavior::kMerge}.
   */
  [[nodiscard]] CueReplacementBehavior getCueReplacementBehavior() const {
    return mCueReplacementBehavior;
  }

  void setCueReplacementBehavior(const CueReplacementBehavior behavior) {
    mCueReplacementBehavior = behavior;
  }

  /**
   * Returns the codec specific data list.
   */
  [[nodiscard]] const std::vector<std::vector<uint8_t>>& csdList() const {
    return mCsdList;
  }

  /**
   * Replaces the codec specific data list. Encoders use this to publish the parameter sets they
   * actually produced (for example the SPS/PPS of a software H.264 encoder) so the track format
   * handed to the muxer matches the encoded samples.
   */
  void setCsdList(std::vector<std::vector<uint8_t>> csdList) {
    mCsdList = std::move(csdList);
  }

  /**
   * Returns the number of pixels if this is a video format whose {@link mWidth}
   * and {@link mHeight} are known, or {@link NO_VALUE} otherwise.
   */
  [[nodiscard]] int getPixelCount() const {
    return (getWidth() == NO_VALUE || getHeight() == NO_VALUE) ? NO_VALUE : (getWidth() * getHeight());
  }

  /**
   * The offset in microseconds to add to the presentation timestamps of the samples of this format,
   * or {@link #OFFSET_SAMPLE_RELATIVE} when the offset is relative to each sample.
   */
  [[nodiscard]] int64_t getSubsampleOffsetUs() const { return mSubsampleOffsetUs; }

  void setSubsampleOffsetUs(const int64_t subsampleOffsetUs) {
    mSubsampleOffsetUs = subsampleOffsetUs;
  }

  [[nodiscard]] std::shared_ptr<MediaFormat> buildUpon() const;

  [[nodiscard]] std::string toString() const;

private:
  MediaFormat();

  void adjustBitRate();

  static constexpr int MAX_CSD_LENGTH = 3;

  /** An identifier for the format, or null if unknown or not applicable. */
  int id;

  /**
   * The default human-readable label, or null if unknown or not applicable.
   */
  std::string label;

  /**
   * An identifier for the format, or null if unknown or not applicable.
   */
  int mTrackId;

  /** Whether the track was derived from another track instead of declared by the container. */
  bool mDerivedTrack = false;

  /**
   * The duration in microseconds.
   */
  int64_t mDurationUs;

  /** Whether the container can be extended by movie fragments. */
  bool mCanContainFragments = false;

  /** Whether at least one movie fragment extends the asset. */
  bool mContainsFragments = false;

  /** The overall duration hint in microseconds, or kTimeUnset when unknown. */
  int64_t mOverallDurationHintUs = Definitions::kTimeUnset;
  std::vector<MediaFragment> mFragments;

  /** The total size of the stored samples of the track in bytes. */
  int64_t mTotalSampleDataLength = 0;

  /** Whether the samples of the track are protected content. */
  bool mHasProtectedContent = false;

  /** Whether a video track carries an alpha channel. */
  bool mHasAlphaChannel = false;

  /**
   * The frame count
   */
  int mFrameCount;

  /**
   * The language as an IETF BCP 47 conformant tag, or null if unknown or not
   * applicable.
   */
  std::string mLanguage;

  /** The track timescale requested for a written track, or 0 for the container default. */
  int32_t mMediaTimeScale = 0;

  /** Whether a track of a written file is enabled by default. */
  bool mEnabled = true;

  /**
   * Media selection flags.
   */
  MediaSelectionFlags mSelectionFlags;

  /**
   * Role flags, see {@link RoleFlags}.
   */
  uint32_t mRoleFlags = kRoleFlagNone;

  /** The CEA-708 caption service number, or 0 when unknown. */
  int mCaptionServiceNumber = 0;

  /**
   * The average bitrate in bits per second, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mAverageBitrate;

  /**
   * The peak bitrate in bits per second, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mPeakBitrate;

  /**
   * The bitrate in bits per second. This is the peak bitrate if known, or else the average bitrate if known,
   * or else {@link Definitions::kUnspecified}.
   * Equivalent to:
   * {@code peakBitrate != Definitions::kUnspecified ? peakBitrate : averageBitrate}.
   */
  int mBitrate;

  /**
   * Codecs of the format as described in RFC 6381, or null if unknown or not applicable.
   */
  std::string codecs;

  /** Metadata, or null if unknown or not applicable. */
  std::shared_ptr<Metadata> mMetadata;

  /**
   * The mime type of the container, or null if unknown or not applicable.
   *
   * For example, the Format is parsed from an audio file with .flac, the container mime type is "audio/flac".
   */
  std::string mContainerMimeType;

  /**
   * The sample mime type, or null if unknown or not applicable.
   */
  std::string mMimeType;

  /**
   * The maximum size of a buffer of data (typically one sample),
   * or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mMaxInputSize;

  /**
   * The profile for audio/video, or {@link Definitions::kUnspecified} if unknown or not applicable
   */
  int mProfile;

  /**
   * The level for audio/video, or {@link Definitions::kUnspecified} if unknown or not applicable
   */
  int mLevel;

  /**
   * Initialization data that must be provided to the decoder. Will not be null,
   * but may be empty if initialization data is not required.
   */
  std::vector<std::vector<uint8_t>> mCsdList;

  //--------------------------------- Audio specific -------------------------------------------
  /**
   * The number of audio channels, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mChannelCount;

  /**
   * The audio sampling rate in Hz, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mSampleRate;

  /**
   * The audio format type.
   */
  AudioFormatType mAudioFormatType;

  /**
   * The {@link AudioSampleFormat} for PCM audio.
   *
   * Set to {@link AudioSampleFormat::kInvalid} for other media types.
   */
  AudioSampleFormat mSampleFormat;

  /**
   * The number of frames to trim from the start of the decoded audio stream, or 0 if not applicable.
   */
  int mEncoderDelay;

  /**
   * The number of frames to trim from the end of the decoded audio stream, or 0 if not applicable.
   */
  int mEncoderPadding;

  //--------------------------------- Video specific. -------------------------------------------
  /**
   * The width of the video in pixels, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mWidth;

  /**
   * The height of the video in pixels, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mHeight;

  /**
   * The frame rate in frames per second, or {@link Definitions::kUnspecified} if unknown or not applicable.
   */
  int mFrameRate;
  /** The exact frame rate including a fractional part, or 0 when unknown. */
  double mFrameRateValue = 0.0;
  /** The natural timescale of the track's samples, or 0 when the container did not declare one. */
  int mNaturalTimeScale = 0;
  /** Whether decode order differs from presentation order, e.g. due to B-frames. */
  bool mRequiresFrameReordering = false;
  /** The container-declared preferred volume, in the range 0 to 1. */
  float mPreferredVolume = 1.0f;

  /**
   * The clockwise rotation that should be applied to the video for it to be rendered in the correct orientation,
   * or 0 if unknown or not applicable.
   * Only 0, 90, 180 and 270 are supported.
   */
  int mRotationDegrees;

  /** The HDR/color information of the video. */
  ColorInfo mColorInfo;

  /** The clean aperture of the video and whether the container declared one. */
  CleanAperture mCleanAperture;
  bool mHasCleanAperture = false;

  /** The pixel aspect ratio of the video; 1.0 for square pixels. */
  double mPixelAspectRatio = 1.0;

  /**
   * The video codec type.
   */
  VideoCodecType mVideoCodecType;

  /**
   * The pixel format for the video frame, or {@link PixelFormat::kFormatInvalid} if unknown or not applicable
   */
  PixelFormat mPixelFormat;

  /**
   * The raw frame layout this codec should process, or {@link PixelFormat::kFormatInvalid} to keep
   * the codec's default. A decoder reads it as its output layout and an encoder as its input layout.
   */
  PixelFormat mProcessFormat;

  /**
   * The frame interval for the video, or {@link Definitions::kUnspecified} if unknown or not applicable
   */
  int mIFrameInterval;

  /**
   * The max number of the b-frame for video, or 0 if unknown or not applicable.
   */
  int mMaxBFrames;

  /**
   * The maximum number of temporal scalable sub-layers in the video bitstream, or {@link NO_VALUE} if not applicable.
   */
  int mMaxSubLayers;

  /**
   * The offset in microseconds to add to the presentation timestamps of the samples of this format,
   * or {@link OFFSET_SAMPLE_RELATIVE} when the offset is relative to each sample.
   */
  int64_t mSubsampleOffsetUs;

  /**
   * The replacement behavior of the cues of this text track, see
   * {@link CueReplacementBehavior}.
   */
  CueReplacementBehavior mCueReplacementBehavior;

  std::array<float, 9> mTransformMatrix{};
  bool mHasTransformMatrix = false;
  int mAlternateGroup = 0;
  std::map<std::string, std::vector<int>> mTrackReferences;
};

} // namespace coral

#endif //CORAL_MEDIA_FORMAT_H
