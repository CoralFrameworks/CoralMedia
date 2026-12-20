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

/**
 * A demo of the video pipeline: synthetic frames are encoded into an h264 elementary stream by the
 * platform video encoder and the encoded packets are decoded by the platform video decoder
 * afterwards.
 *
 * usage: codec_video_pipeline [output h264 file]
 */

#include <coral/codec/AudioFileWriter.h>
#include <coral/codec/MediaCodecFactory.h>
#include <coral/codec/MediaExtractor.h>

#include <coral/media/PixelBuffer.h>
#include <minilog/log.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace coral;

namespace {

constexpr int WIDTH = 640;
constexpr int HEIGHT = 480;
constexpr int FRAME_COUNT = 30;
constexpr int FRAME_RATE = 30;

struct Packet {
  std::vector<uint8_t> data;
  int64_t timeUs = 0;
  bool keyFrame = false;
};

std::shared_ptr<PixelBuffer> generateFrame(const int index) {
  auto frame = PixelBuffer::createCpu(PixelFormat::kFormatI420, WIDTH, HEIGHT);
  if (frame == nullptr) {
    return nullptr;
  }
  PixelBufferPlane planes[4] = {};
  uint32_t planeCount = 0;
  if (!frame->lock(PixelBufferLockMode::Write, planes, &planeCount) || planeCount < 3) {
    return nullptr;
  }
  for (int row = 0; row < HEIGHT; ++row) {
    auto* rowData = planes[0].data + static_cast<ptrdiff_t>(row) * planes[0].rowBytes;
    for (int column = 0; column < WIDTH; ++column) {
      rowData[column] = static_cast<uint8_t>((column / 2 + row / 2 + index * 4) & 0xFF);
    }
  }
  const int chromaWidth = (WIDTH + 1) / 2;
  const int chromaHeight = (HEIGHT + 1) / 2;
  for (int row = 0; row < chromaHeight; ++row) {
    auto* u = planes[1].data + static_cast<ptrdiff_t>(row) * planes[1].rowBytes;
    auto* v = planes[2].data + static_cast<ptrdiff_t>(row) * planes[2].rowBytes;
    for (int column = 0; column < chromaWidth; ++column) {
      u[column] = static_cast<uint8_t>(128 + ((column + index) & 0x1F));
      v[column] = static_cast<uint8_t>(128 - ((row + index) & 0x1F));
    }
  }
  frame->unlock();
  return frame;
}

void fillFrame(const std::shared_ptr<PixelBuffer>& target,
    const std::shared_ptr<PixelBuffer>& source) {
  if (target == nullptr || source == nullptr) {
    return;
  }
  PixelBufferPlane sourcePlanes[4] = {};
  PixelBufferPlane targetPlanes[4] = {};
  uint32_t sourceCount = 0;
  uint32_t targetCount = 0;
  if (!source->lock(PixelBufferLockMode::Read, sourcePlanes, &sourceCount) || sourceCount < 3) {
    return;
  }
  if (!target->lock(PixelBufferLockMode::Write, targetPlanes, &targetCount)) {
    source->unlock();
    return;
  }
  const int chromaWidth = (WIDTH + 1) / 2;
  const int chromaHeight = (HEIGHT + 1) / 2;
  if (target->format() == PixelFormat::kFormatI420 && targetCount >= 3) {
    for (int row = 0; row < HEIGHT; ++row) {
      memcpy(targetPlanes[0].data + static_cast<ptrdiff_t>(row) * targetPlanes[0].rowBytes,
        sourcePlanes[0].data + static_cast<ptrdiff_t>(row) * sourcePlanes[0].rowBytes, WIDTH);
    }
    for (int row = 0; row < chromaHeight; ++row) {
      memcpy(targetPlanes[1].data + static_cast<ptrdiff_t>(row) * targetPlanes[1].rowBytes,
        sourcePlanes[1].data + static_cast<ptrdiff_t>(row) * sourcePlanes[1].rowBytes, chromaWidth);
      memcpy(targetPlanes[2].data + static_cast<ptrdiff_t>(row) * targetPlanes[2].rowBytes,
        sourcePlanes[2].data + static_cast<ptrdiff_t>(row) * sourcePlanes[2].rowBytes, chromaWidth);
    }
  } else if (target->format() == PixelFormat::kFormatNV12 && targetCount >= 2) {
    for (int row = 0; row < HEIGHT; ++row) {
      memcpy(targetPlanes[0].data + static_cast<ptrdiff_t>(row) * targetPlanes[0].rowBytes,
        sourcePlanes[0].data + static_cast<ptrdiff_t>(row) * sourcePlanes[0].rowBytes, WIDTH);
    }
    for (int row = 0; row < chromaHeight; ++row) {
      const auto* u = sourcePlanes[1].data + static_cast<ptrdiff_t>(row) * sourcePlanes[1].rowBytes;
      const auto* v = sourcePlanes[2].data + static_cast<ptrdiff_t>(row) * sourcePlanes[2].rowBytes;
      auto* uv = targetPlanes[1].data + static_cast<ptrdiff_t>(row) * targetPlanes[1].rowBytes;
      for (int column = 0; column < chromaWidth; ++column) {
        uv[column * 2] = u[column];
        uv[column * 2 + 1] = v[column];
      }
    }
  }
  target->unlock();
  source->unlock();
}

} // namespace anonymous

int main(int argc, char** argv) {
  std::string outputPath;
  if (argc > 1) {
    outputPath = argv[1];
  } else {
    outputPath = (std::filesystem::temp_directory_path() / "coral-video-pipeline.h264").string();
  }

  auto format = MediaFormat::CreateVideoFormat(MimeTypes::VIDEO_H264, WIDTH, HEIGHT);
  format->setVideoCodecType(VideoCodecType::kVideoCodecTypeH264);
  format->setFrameRate(FRAME_RATE);
  format->setAverageBitrate(2000000);

  auto encoder = CreateBuiltinVideoCodecFactory()->createVideoEncoder(
    VideoCodecType::kVideoCodecTypeH264, CodecManufacturer::kHardware, nullptr);
  if (encoder == nullptr) {
    printf("the platform does not provide an h264 encoder\n");
    return 1;
  }
  if (!encoder->configure(format, nullptr)) {
    printf("failed to configure the h264 encoder\n");
    return 1;
  }
  encoder->start();

  std::vector<Packet> packets;
  std::shared_ptr<MediaFormat> encodedFormat;

  const auto drain = [&]() {
    while (true) {
      auto packet = encoder->dequeueOutputBuffer();
      if (packet == nullptr) {
        return false;
      }
      if (packet->isFormatChanged()) {
        encodedFormat = packet->getFormat();
        continue;
      }
      if (packet->isEndOfStream()) {
        return true;
      }
      packets.push_back({ std::vector<uint8_t>(packet->array(), packet->array() + packet->size()),
        packet->timeUs(), packet->isKeyFrame() });
    }
  };

  for (int index = 0; index < FRAME_COUNT; ++index) {
    std::shared_ptr<PixelBuffer> input;
    int guard = 0;
    while (input == nullptr && guard++ < 1000) {
      input = encoder->dequeueInputBuffer();
      if (input == nullptr && drain()) {
        break;
      }
    }
    if (input == nullptr) {
      printf("the encoder did not accept the frame %d\n", index);
      break;
    }
    fillFrame(input, generateFrame(index));
    input->setTimeUs(static_cast<int64_t>(index) * Definitions::kMicrosPerSecond / FRAME_RATE);
    encoder->queueInputBuffer(input);
    drain();
  }
  encoder->signalEndOfInputStream();
  for (int guard = 0; guard < 1000 && !drain(); ++guard) {
  }
  encoder->stop();
  encoder->release();

  printf("encoded %d frames into %zu packets, %s\n", FRAME_COUNT, packets.size(),
    encodedFormat != nullptr ? encodedFormat->toString().c_str() : "");

  // writes the elementary stream for further inspection.
  {
    std::ofstream stream(outputPath, std::ios::binary);
    for (const auto& packet: packets) {
      stream.write(reinterpret_cast<const char*>(packet.data.data()),
        static_cast<std::streamsize>(packet.data.size()));
    }
    printf("wrote the h264 elementary stream into %s\n", outputPath.c_str());
  }

  auto decoder = CreateBuiltinVideoCodecFactory()->createVideoDecoder(
    VideoCodecType::kVideoCodecTypeH264, CodecManufacturer::kHardware);
  if (decoder == nullptr || encodedFormat == nullptr) {
    printf("the platform does not provide an h264 decoder\n");
    return 1;
  }
  if (!decoder->configure(encodedFormat, nullptr)) {
    printf("failed to configure the h264 decoder\n");
    return 1;
  }
  decoder->start();

  int64_t frames = 0;
  const auto drainDecoder = [&]() {
    while (true) {
      auto output = decoder->dequeueOutputBuffer();
      if (output == nullptr) {
        return false;
      }
      if (output->isEndOfStream()) {
        return true;
      }
      if (frames == 0) {
        printf("the decoded frame format is %s %dx%d\n",
          convertToText(output->format()), output->width(), output->height());
      }
      frames++;
    }
  };

  for (const auto& packet: packets) {
    int guard = 0;
    while (guard++ < 1000) {
      auto input = decoder->dequeueInputBuffer();
      if (input != nullptr) {
        input->ensureSpaceForWrite(packet.data.size());
        const auto data = input->data();
        data->position(0);
        data->put(packet.data.data(), packet.data.size());
        data->flip();
        input->timeUs(packet.timeUs);
        if (packet.keyFrame) {
          input->addFlag(AVBufferFlags::kKeyFrame);
        }
        decoder->queueInputBuffer(input);
        break;
      }
      if (drainDecoder()) {
        break;
      }
    }
    drainDecoder();
  }
  decoder->signalEndOfInputStream();
  for (int guard = 0; guard < 1000 && !drainDecoder(); ++guard) {
  }
  decoder->stop();
  decoder->release();

  printf("decoded %lld frames of %d encoded frames\n", static_cast<long long>(frames), FRAME_COUNT);
  return 0;
}
