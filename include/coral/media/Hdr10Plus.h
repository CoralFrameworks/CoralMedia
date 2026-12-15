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

#ifndef CORAL_MEDIA_HDR10_PLUS_H
#define CORAL_MEDIA_HDR10_PLUS_H

#include <coral/media/ColorInfo.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace coral {
namespace hdr10plus {

namespace detail {

class BitReader {
public:
  BitReader(const uint8_t* data, const size_t size)
    : mData(data), mBitCount(static_cast<size_t>(size) * 8) {}

  bool read(const int count, uint32_t& value) {
    if (count < 0 || count > 32 || mPosition + static_cast<size_t>(count) > mBitCount) {
      return false;
    }
    value = 0;
    for (int bit = 0; bit < count; ++bit) {
      const size_t position = mPosition++;
      value = (value << 1) | ((mData[position / 8] >> (7 - (position % 8))) & 1u);
    }
    return true;
  }

  bool skip(const size_t count) {
    if (count > mBitCount - mPosition) {
      return false;
    }
    mPosition += count;
    return true;
  }

private:
  const uint8_t* mData;
  size_t mBitCount;
  size_t mPosition = 0;
};

inline std::vector<uint8_t> unescapeRbsp(const uint8_t* data, const size_t size) {
  std::vector<uint8_t> rbsp;
  rbsp.reserve(size);
  for (size_t i = 0; i < size; ++i) {
    if (i + 2 < size && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 3) {
      rbsp.push_back(0);
      rbsp.push_back(0);
      i += 2;
    } else {
      rbsp.push_back(data[i]);
    }
  }
  return rbsp;
}

inline bool parseT35Payload(const uint8_t* data, const size_t size, Hdr10PlusMetadata* out) {
  if (data == nullptr || out == nullptr || size < 7) {
    return false;
  }
  // itu_t_t35_country_code (0xB5), terminal_provider_code (0x003C),
  // terminal_provider_oriented_code (0x0001), application_identifier (4).
  if (data[0] != 0xB5 || data[1] != 0x00 || data[2] != 0x3C || data[3] != 0x00 ||
      data[4] != 0x01 || data[5] != 0x04) {
    return false;
  }
  BitReader reader(data + 6, size - 6);
  uint32_t applicationVersion = 0;
  uint32_t numWindows = 0;
  if (!reader.read(8, applicationVersion) || !reader.read(2, numWindows)) {
    return false;
  }
  static_cast<void>(applicationVersion);
  if (numWindows < 1 || numWindows > 3) {
    return false;
  }
  // Each additional window is a 153-bit processing-window description.
  for (uint32_t window = 1; window < numWindows; ++window) {
    if (!reader.skip(153)) {
      return false;
    }
  }
  uint32_t targeted = 0;
  uint32_t actualPeakFlag = 0;
  if (!reader.read(27, targeted) || !reader.read(1, actualPeakFlag)) {
    return false;
  }
  if (actualPeakFlag != 0) {
    uint32_t rows = 0;
    uint32_t cols = 0;
    if (!reader.read(5, rows) || !reader.read(5, cols) || rows < 2 || rows > 25 ||
        cols < 2 || cols > 25 || !reader.skip(static_cast<size_t>(rows) * cols * 4)) {
      return false;
    }
  }
  for (uint32_t window = 0; window < numWindows; ++window) {
    if (!reader.skip(3 * 17)) {
      return false;
    }
    uint32_t averageMaxRgb = 0;
    if (!reader.read(17, averageMaxRgb)) {
      return false;
    }
    uint32_t percentileCount = 0;
    if (!reader.read(4, percentileCount) || !reader.skip(percentileCount * 24)) {
      return false;
    }
    uint32_t fractionBright = 0;
    if (!reader.read(10, fractionBright)) {
      return false;
    }
    if (window == 0) {
      out->targetedDisplayMaximumLuminance = static_cast<float>(targeted);
      out->averageMaxRgb = static_cast<float>(averageMaxRgb) / 100000.0f;
      out->fractionBrightPixels = static_cast<float>(fractionBright) / 1000.0f;
    }
  }
  return !out->isEmpty();
}

} // namespace detail

/**
 * Extracts HDR10+ metadata from one SEI NAL unit (header included, no start code or length prefix).
 */
inline bool extractFromSeiNal(const uint8_t* nal, const size_t size, const bool hevc,
    Hdr10PlusMetadata* out) {
  const size_t headerSize = hevc ? 2 : 1;
  if (nal == nullptr || out == nullptr || size <= headerSize) {
    return false;
  }
  const int nalType = hevc ? ((nal[0] >> 1) & 0x3F) : (nal[0] & 0x1F);
  if (hevc ? (nalType != 39 && nalType != 40) : nalType != 6) {
    return false;
  }
  const std::vector<uint8_t> rbsp = detail::unescapeRbsp(nal + headerSize, size - headerSize);
  size_t position = 0;
  while (position + 1 < rbsp.size()) {
    uint32_t payloadType = 0;
    while (position < rbsp.size() && rbsp[position] == 0xFF) {
      payloadType += 255;
      ++position;
    }
    if (position >= rbsp.size()) {
      break;
    }
    payloadType += rbsp[position++];
    uint32_t payloadSize = 0;
    while (position < rbsp.size() && rbsp[position] == 0xFF) {
      payloadSize += 255;
      ++position;
    }
    if (position >= rbsp.size()) {
      break;
    }
    payloadSize += rbsp[position++];
    if (payloadSize > rbsp.size() - position) {
      break;
    }
    if (payloadType == 4 && detail::parseT35Payload(rbsp.data() + position, payloadSize, out)) {
      return true;
    }
    position += payloadSize;
  }
  return false;
}

/**
 * Extracts HDR10+ metadata from an Annex B access unit (the form MP4/TS/Matroska video samples use
 * after the extractor converts their NAL length prefixes).
 */
inline bool extractFromAnnexB(const uint8_t* data, const size_t size, const bool hevc,
    Hdr10PlusMetadata* out) {
  if (data == nullptr || out == nullptr || size < 4) {
    return false;
  }
  size_t position = 0;
  while (position + 3 <= size) {
    size_t start = 0;
    if (position + 4 <= size && data[position] == 0 && data[position + 1] == 0 &&
        data[position + 2] == 0 && data[position + 3] == 1) {
      start = position + 4;
    } else if (data[position] == 0 && data[position + 1] == 0 && data[position + 2] == 1) {
      start = position + 3;
    } else {
      ++position;
      continue;
    }
    size_t end = start;
    bool nextStartCode = false;
    while (end + 2 < size) {
      if (data[end] == 0 && data[end + 1] == 0 &&
          (data[end + 2] == 1 ||
           (end + 3 < size && data[end + 2] == 0 && data[end + 3] == 1))) {
        nextStartCode = true;
        break;
      }
      ++end;
    }
    if (!nextStartCode) {
      end = size;
    }
    if (extractFromSeiNal(data + start, end - start, hevc, out)) {
      return true;
    }
    position = end;
  }
  return false;
}

/**
 * Extracts HDR10+ metadata from a video sample in either Annex B or four-byte length-prefixed form.
 */
inline bool extractFromSample(const uint8_t* data, const size_t size, const bool hevc,
    Hdr10PlusMetadata* out) {
  if (data == nullptr || out == nullptr || size < 4) {
    return false;
  }
  const bool annexB = data[0] == 0 && data[1] == 0 &&
                      (data[2] == 1 || (size > 3 && data[2] == 0 && data[3] == 1));
  if (annexB) {
    return extractFromAnnexB(data, size, hevc, out);
  }
  size_t position = 0;
  while (position + 4 <= size) {
    const uint32_t length = (static_cast<uint32_t>(data[position]) << 24) |
                            (static_cast<uint32_t>(data[position + 1]) << 16) |
                            (static_cast<uint32_t>(data[position + 2]) << 8) |
                            static_cast<uint32_t>(data[position + 3]);
    position += 4;
    if (length == 0 || length > size - position) {
      break;
    }
    if (extractFromSeiNal(data + position, length, hevc, out)) {
      return true;
    }
    position += length;
  }
  return false;
}

} // namespace hdr10plus
} // namespace coral

#endif // CORAL_MEDIA_HDR10_PLUS_H
