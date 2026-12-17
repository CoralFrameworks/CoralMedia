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

#include <coral/ffcodec/FfmpegMuxer.h>

#include <coral/media/Types.h>

#include <minilog/log.h>

#include <algorithm>
#include <cstring>

namespace coral {

namespace {

bool startsWithStartCode(const uint8_t* data, const size_t size) {
  return size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1;
}

void appendAnnexBNal(std::vector<uint8_t>& target, const uint8_t* data, const size_t size) {
  if (data == nullptr || size == 0) {
    return;
  }
  target.insert(target.end(), { 0, 0, 0, 1 });
  target.insert(target.end(), data, data + size);
}

/** Turns the H.264 configuration of a MediaFormat into Annex-B parameter sets. */
std::vector<uint8_t> h264Extradata(const std::vector<std::vector<uint8_t>>& csdList) {
  std::vector<uint8_t> result;
  for (const auto& entry: csdList) {
    if (entry.empty()) {
      continue;
    }
    if (startsWithStartCode(entry.data(), entry.size())) {
      result.insert(result.end(), entry.begin(), entry.end());
      continue;
    }
    if (entry[0] == 1 && entry.size() >= 7) {
      // An AVCDecoderConfigurationRecord: the SPS and PPS arrays follow the five byte header.
      size_t cursor = 5;
      const size_t spsCount = entry[cursor++] & 0x1F;
      for (size_t i = 0; i < spsCount && cursor + 2 <= entry.size(); ++i) {
        const size_t length = (static_cast<size_t>(entry[cursor]) << 8) | entry[cursor + 1];
        cursor += 2;
        if (cursor + length > entry.size()) {
          return result;
        }
        appendAnnexBNal(result, entry.data() + cursor, length);
        cursor += length;
      }
      if (cursor >= entry.size()) {
        continue;
      }
      const size_t ppsCount = entry[cursor++];
      for (size_t i = 0; i < ppsCount && cursor + 2 <= entry.size(); ++i) {
        const size_t length = (static_cast<size_t>(entry[cursor]) << 8) | entry[cursor + 1];
        cursor += 2;
        if (cursor + length > entry.size()) {
          return result;
        }
        appendAnnexBNal(result, entry.data() + cursor, length);
        cursor += length;
      }
      continue;
    }
    if (entry.size() >= 2 && static_cast<size_t>(entry[0]) + 1 == entry.size()) {
      // The Coral convention stores one parameter set per entry with a one byte NAL length.
      appendAnnexBNal(result, entry.data() + 1, entry.size() - 1);
      continue;
    }
    appendAnnexBNal(result, entry.data(), entry.size());
  }
  return result;
}

/** Turns an hvcC record (or an Annex-B entry) into Annex-B parameter sets. */
std::vector<uint8_t> hevcExtradata(const std::vector<std::vector<uint8_t>>& csdList) {
  std::vector<uint8_t> result;
  for (const auto& entry: csdList) {
    if (entry.empty()) {
      continue;
    }
    if (startsWithStartCode(entry.data(), entry.size())) {
      result.insert(result.end(), entry.begin(), entry.end());
      continue;
    }
    if (entry[0] == 1 && entry.size() > 23) {
      size_t cursor = 23;
      const size_t arrays = entry[22];
      for (size_t array = 0; array < arrays && cursor + 3 <= entry.size(); ++array) {
        cursor += 1; // array_completeness, reserved and NAL_unit_type
        const size_t count = (static_cast<size_t>(entry[cursor]) << 8) | entry[cursor + 1];
        cursor += 2;
        for (size_t i = 0; i < count && cursor + 2 <= entry.size(); ++i) {
          const size_t length = (static_cast<size_t>(entry[cursor]) << 8) | entry[cursor + 1];
          cursor += 2;
          if (cursor + length > entry.size()) {
            return result;
          }
          appendAnnexBNal(result, entry.data() + cursor, length);
          cursor += length;
        }
      }
      continue;
    }
    appendAnnexBNal(result, entry.data(), entry.size());
  }
  return result;
}

std::vector<uint8_t> extradataForFormat(const MediaFormat& format, const AVCodecID codecId) {
  const auto& csdList = format.csdList();
  if (csdList.empty()) {
    return {};
  }
  if (codecId == AV_CODEC_ID_H264) {
    return h264Extradata(csdList);
  }
  if (codecId == AV_CODEC_ID_HEVC) {
    return hevcExtradata(csdList);
  }
  if (csdList.size() == 1) {
    return csdList.front();
  }
  std::vector<uint8_t> combined;
  for (const auto& entry: csdList) {
    combined.insert(combined.end(), entry.begin(), entry.end());
  }
  return combined;
}

} // namespace anonymous

FfmpegMuxer::FfmpegMuxer() : pFormatContext(nullptr) {
  mCachePacket = std::unique_ptr<AVPacket, AVPacketDeleter>(av_packet_alloc());
}

FfmpegMuxer::~FfmpegMuxer() {
  closeMuxer();
  mCachePacket.reset();
}

bool FfmpegMuxer::prepare(std::string url, const MuxerFormat format) {
  if (format == MuxerFormat::kMuxerFormatInvalid) {
    MINILOG_ERROR("Failed to prepare: the muxer format is invalid");
    return false;
  }

  if (isStarted()) {
    MINILOG_ERROR("Failed to prepare: the muxer is started");
    return false;
  }

  mOutputUrl = std::move(url);
  if (mOutputUrl.empty()) {
    MINILOG_ERROR("Failed to prepare muxer: output url is empty");
    return false;
  }
  auto formatStr = getMuxerFormatName(format);
  AVFormatContext *formatContext = nullptr;
  auto ret = avformat_alloc_output_context2(&formatContext, nullptr, formatStr,
      mOutputUrl.c_str());
  if (!formatContext || ret < 0) {
    MINILOG_ERROR("Failed to create muxer context: {}", ffErrorString(ret));
    return false;
  }
  pFormatContext.reset(formatContext);
  mLastDts.clear();
  mTrackReordering.clear();
  mStatus = Status::kMuxerStatusPrepared;
  return true;
}

int FfmpegMuxer::addTrack(const std::shared_ptr<MediaFormat> &format) {
  if (isStarted()) {
    MINILOG_ERROR("Failed to add track: the muxer is started");
    return kInvalidTrack;
  }

  int bitrate = format->getBitrate() == Definitions::kInvalidValue
      ? DEFAULT_AUDIO_BIT_RATE
      : format->getBitrate();

  auto const &codecID = FfmpegUtils::convertToCodecID(format->getMimeType());
  int index = kInvalidTrack;
  if (format->isAudio()) {
    index = addAudioTrack(codecID, format->getSampleRate(), format->getChannelCount(), bitrate);
  } else if (format->isVideo()) {
    int frameRate = format->getFrameRate() == Definitions::kInvalidValue
        ? DEFAULT_FRAME_RATE
        : format->getFrameRate();
    index = addVideoTrack(codecID, format->getWidth(), format->getHeight(), frameRate, bitrate);
  }
  if (index < 0) {
    return index;
  }
  if (mLastDts.size() <= static_cast<size_t>(index)) {
    mLastDts.resize(static_cast<size_t>(index) + 1, AV_NOPTS_VALUE);
    mTrackReordering.resize(static_cast<size_t>(index) + 1, 0);
  }
  mLastDts[index] = AV_NOPTS_VALUE;
  mTrackReordering[index] = format->requiresFrameReordering() ? 1 : 0;
  const std::vector<uint8_t> extraData = extradataForFormat(*format, codecID);
  if (!extraData.empty()) {
    writeExtraData(index, const_cast<uint8_t*>(extraData.data()), extraData.size());
  }

  return index;
}

void FfmpegMuxer::writeFrame(const std::shared_ptr<AVPacketBuffer> &buffer) {
  if (!pFormatContext) {
    MINILOG_ERROR("Failed to write frame: muxer context is null");
    return;
  }

  if (!isStarted()) {
    MINILOG_ERROR("Failed to write frame: muxer is not started");
    return;
  }

  if (!buffer) {
    MINILOG_ERROR("no media data to write.");
    return;
  }

  // write extra data to muxer
  if (buffer->isCodecConfig()) {
    writeExtraData(buffer->streamIndex(), buffer->array(), buffer->size());
    return;
  } else if (buffer->isEndOfStream()) {
    av_interleaved_write_frame(pFormatContext.get(), nullptr);
    return;
  }

  // write packet to muxer
  av_packet_unref(mCachePacket.get());
  if (mCachePacket->data != nullptr) {
    mCachePacket->data = (uint8_t *)av_realloc(mCachePacket->data, buffer->size());
  } else {
    mCachePacket->data = (uint8_t *)av_malloc(buffer->size());
  }
  mCachePacket->size = (int)buffer->size();
  const int streamIndex = buffer->streamIndex();
  if (streamIndex < 0 || streamIndex >= pFormatContext->nb_streams) {
    MINILOG_ERROR("Failed to write frame: the stream index {} is not known", streamIndex);
    return;
  }
  mCachePacket->stream_index = streamIndex;
  auto time_base = pFormatContext->streams[streamIndex]->time_base;
  const int64_t pts = av_rescale_q(buffer->timeUs(), AVRational{1, AV_TIME_BASE}, time_base);
  mCachePacket->pts = pts;
  int64_t dts = pts;
  if (mLastDts.size() > static_cast<size_t>(streamIndex)) {
    const int64_t last = mLastDts[streamIndex];
    if (mTrackReordering[streamIndex] != 0) {
      // Decode order is the arrival order; presentation times may be reordered by B frames.
      dts = last == AV_NOPTS_VALUE ? pts : last + 1;
    } else if (last != AV_NOPTS_VALUE && pts <= last) {
      dts = last + 1;
    }
    mLastDts[streamIndex] = dts;
  }
  mCachePacket->dts = dts;
  memcpy(mCachePacket->data, buffer->array(), buffer->size());
  auto ret = av_interleaved_write_frame(pFormatContext.get(), mCachePacket.get());
  if (ret < 0) {
    MINILOG_ERROR(
        "Failed to write buffer to the muxer: {}, pts: {}, buffer timeUs: {}, buffer size: {}, media type: {}",
        ffErrorString(ret), mCachePacket->pts, buffer->timeUs(), buffer->size(), convertToText(buffer->getMediaType()));
  }
}

void FfmpegMuxer::start() {
  if (isStarted()) {
    return;
  }
  int ret = openMuxer();
  if (ret < 0) {
    MINILOG_ERROR("Failed to open ffmpeg muxer");
    return;
  }
  ret = writeHeader();
  if (ret < 0) {
    MINILOG_ERROR("Failed to write header");
    mStatus = Status::kMuxerStatusError;
  } else {
    mStatus = Status::kMuxerStatusStarted;
  }
}

void FfmpegMuxer::stop() {
  if (!isStarted()) {
    return;
  }
  int ret = writeTrailer();
  if (ret < 0) {
    MINILOG_ERROR("Failed to write trailer");
  }
  mStatus = Status::kMuxerStatusStopped;
}

void FfmpegMuxer::release() {
  closeMuxer();
}

const char *FfmpegMuxer::getName() const {
  return "FfmpegMuxer";
}

int FfmpegMuxer::openMuxer() {
  if (!pFormatContext) {
    MINILOG_ERROR("Failed to open muxer: context is null");
    return -1;
  }

  int ret;
  if (!(pFormatContext->oformat->flags & AVFMT_NOFILE)) {
    if ((ret = avio_open(&pFormatContext->pb, mOutputUrl.c_str(), AVIO_FLAG_WRITE)) < 0) {
      MINILOG_ERROR("Failed to open output file: {}", mOutputUrl);
      return ret;
    }
  }
  return 0;
}

int FfmpegMuxer::addAudioTrack(AVCodecID codecId, int sampleRate,
    int channelCount, int bitRate) {
  if (codecId == AV_CODEC_ID_NONE) {
    return kInvalidTrack;
  }
  auto stream = createStream(codecId);
  if (stream != nullptr) {
    stream->time_base = AVRational{1, sampleRate};
    stream->codecpar->sample_rate = sampleRate;
    ffSetChannels(stream->codecpar, channelCount);
    stream->codecpar->bit_rate = bitRate;
    stream->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    stream->codecpar->codec_id = codecId;
    stream->codecpar->codec_tag = 0;
    return stream->index;
  }
  return kInvalidTrack;
}

int FfmpegMuxer::addVideoTrack(AVCodecID codecId, int width, int height,
    int frameRate, int bitRate) {
  if (codecId == AV_CODEC_ID_NONE) {
    return kInvalidTrack;
  }
  auto stream = createStream(codecId);
  if (stream != nullptr) {
    stream->time_base = av_d2q(1.0 / frameRate, 120);
    stream->codecpar->width = width;
    stream->codecpar->height = height;
    stream->codecpar->bit_rate = bitRate;
    stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    stream->codecpar->codec_id = codecId;
    stream->codecpar->codec_tag = 0;
    return stream->index;
  }
  return kInvalidTrack;
}

AVStream *FfmpegMuxer::createStream(AVCodecID id) {
  if (!pFormatContext) {
    MINILOG_ERROR("Failed to create stream: muxer context is null");
    return nullptr;
  }

  if (id == AV_CODEC_ID_NONE) {
    MINILOG_ERROR("Failed to find encoder: {}", avcodec_get_name(id));
    return nullptr;
  }

  // Muxing takes already encoded samples: the stream needs no encoder. Looking one up made a
  // passthrough track fail on a machine that has a decoder for the codec but no encoder (for
  // example H.264 on a Linux machine without a hardware encoder).
  return avformat_new_stream(pFormatContext.get(), nullptr);
}

int FfmpegMuxer::writeHeader() {
  if (!pFormatContext) {
    MINILOG_ERROR("Failed to writer header: muxer context is null");
    return -1;
  }
  if (!(pFormatContext->oformat->flags & AVFMT_GLOBALHEADER)) {
    return 0;
  }
  int ret = avformat_write_header(pFormatContext.get(), nullptr);
  if (ret < 0) {
    MINILOG_ERROR("Failed to call avformat_write_header: ");
    return ret;
  }
  return 0;
}

bool FfmpegMuxer::writeExtraData(int trackIndex, uint8_t *extraData,
    size_t size) {
  if (trackIndex < 0 || trackIndex >= pFormatContext->nb_streams ||
      !extraData || size <= 0) {
    MINILOG_ERROR("Failed to write extra data");
    return false;
  }

  auto stream = pFormatContext->streams[trackIndex];
  if (stream != nullptr && stream->codecpar != nullptr) {
    av_freep(&stream->codecpar->extradata);
    stream->codecpar->extradata_size = 0;
    stream->codecpar->extradata =
        (uint8_t *)av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(stream->codecpar->extradata, extraData, size);
    stream->codecpar->extradata_size = static_cast<int>(size);
    return true;
  }

  MINILOG_ERROR("Failed to write extra data: stream is empty");
  return false;
}

int FfmpegMuxer::writeTrailer() {
  if (!pFormatContext) {
    MINILOG_ERROR("Failed to find muxer context");
    return -1;
  }
  int ret = av_write_trailer(pFormatContext.get());
  if (ret < 0) {
    MINILOG_ERROR("Failed to call av_write_trailer: {}", ffErrorString(ret));
    return ret;
  }
  return 0;
}

void FfmpegMuxer::closeMuxer() {
  if (pFormatContext) {
    MINILOG_DEBUG("Close file success: {}", mOutputUrl);
  }
  pFormatContext.reset();
  mStatus = Status::kMuxerStatusIdle;
}

void FfmpegMuxer::setMetadata(const char *key, const char *val) {
  if (pFormatContext) {
    av_dict_set(&pFormatContext->metadata, key, val, 0);
  }
}

const char *FfmpegMuxer::getMuxerFormatName(MuxerFormat format) {
  switch (format) {
    case MuxerFormat::kMuxerFormatMpeg4: {
      return "mp4";
    }
    case MuxerFormat::kMuxerFormatQuickTime: {
      return "mov";
    }
    case MuxerFormat::kMuxerFormatWebm: {
      return "webm";
    }
    case MuxerFormat::kMuxerFormat3Gpp: {
      return "3gp";
    }
    case MuxerFormat::kMuxerFormatOgg: {
      return "ogg";
    }
    case MuxerFormat::kMuxerFormatOpus: {
      return "opus";
    }
    case MuxerFormat::kMuxerFormatFlac: {
      return "flac";
    }
    case MuxerFormat::kMuxerFormatH263: {
      return "h263";
    }
    case MuxerFormat::kMuxerFormatH264: {
      return "h264";
    }
    case MuxerFormat::kMuxerFormatWav: {
      return "wav";
    }
    default: {
      return "";
    }
  }
}

FfmpegMuxerFactory::FfmpegMuxerFactory() = default;

FfmpegMuxerFactory::~FfmpegMuxerFactory() = default;

bool FfmpegMuxerFactory::isSupportMuxerFormat(const MuxerFormat muxerFormat) {
  return muxerFormat != MuxerFormat::kMuxerFormatInvalid;
}

std::unique_ptr<AVMediaMuxer> FfmpegMuxerFactory::createMuxer() {
  return std::make_unique<FfmpegMuxer>();
}

std::unique_ptr<MediaMuxerFactory> CreateFfmpegMuxerFactory() {
  return std::make_unique<FfmpegMuxerFactory>();
}

} // namespace coral
