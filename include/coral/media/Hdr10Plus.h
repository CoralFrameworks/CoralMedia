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

inline bool readLeb128(const uint8_t* data, const size_t size, size_t& position,
    uint32_t& value) {
  uint32_t result = 0;
  for (int shift = 0; shift < 35; shift += 7) {
    if (position >= size) {
      return false;
    }
    const uint8_t byte = data[position++];
    result |= static_cast<uint32_t>(byte & 0x7Fu) << shift;
    if ((byte & 0x80u) == 0) {
      value = result;
      return true;
    }
  }
  return false;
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
  if (out->isEmpty()) {
    return false;
  }
  out->rawPayload.assign(data, data + size);
  return true;
}

inline std::vector<uint8_t> escapeRbsp(const std::vector<uint8_t>& rbsp) {
  std::vector<uint8_t> escaped;
  escaped.reserve(rbsp.size() + rbsp.size() / 16);
  size_t zeros = 0;
  for (const uint8_t byte: rbsp) {
    if (zeros >= 2 && byte <= 3) {
      escaped.push_back(3);
      zeros = 0;
    }
    escaped.push_back(byte);
    if (byte == 0) {
      ++zeros;
    } else {
      zeros = 0;
    }
  }
  return escaped;
}

} // namespace detail

/**
 * Serializes a parsed HDR10+ T.35 payload back into an SEI NAL unit (header included, without a
 * start code or length prefix). Returns an empty vector when the metadata carries no raw payload.
 */
inline std::vector<uint8_t> buildSeiNal(const Hdr10PlusMetadata& metadata, const bool hevc) {
  if (metadata.rawPayload.empty()) {
    return {};
  }
  std::vector<uint8_t> rbsp;
  rbsp.push_back(4); // user_data_registered_itu_t_t35
  size_t payloadSize = metadata.rawPayload.size();
  while (payloadSize >= 255) {
    rbsp.push_back(0xFF);
    payloadSize -= 255;
  }
  rbsp.push_back(static_cast<uint8_t>(payloadSize));
  rbsp.insert(rbsp.end(), metadata.rawPayload.begin(), metadata.rawPayload.end());
  rbsp.push_back(0x80); // rbsp_trailing_bits

  std::vector<uint8_t> nal;
  if (hevc) {
    nal.push_back(0x4E); // nal_unit_type 39 (prefix SEI), nuh_layer_id 0, temporal_id_plus1 1
    nal.push_back(0x01);
  } else {
    nal.push_back(0x06); // nal_unit_type 6 (SEI)
  }
  const auto escaped = detail::escapeRbsp(rbsp);
  nal.insert(nal.end(), escaped.begin(), escaped.end());
  return nal;
}

/**
 * Prepends the HDR10+ SEI NAL of @p metadata to an encoded video sample. @p annexB selects the
 * Annex B start-code form instead of the four-byte length-prefixed form.
 */
inline std::vector<uint8_t> prependSeiToSample(const uint8_t* sample, const size_t size,
    const bool hevc, const Hdr10PlusMetadata& metadata, const bool annexB) {
  const auto nal = buildSeiNal(metadata, hevc);
  if (sample == nullptr || size == 0 || nal.empty()) {
    return {};
  }
  std::vector<uint8_t> result;
  if (annexB) {
    result = { 0, 0, 0, 1 };
  } else {
    const auto length = static_cast<uint32_t>(nal.size());
    result = {
      static_cast<uint8_t>(length >> 24),
      static_cast<uint8_t>(length >> 16),
      static_cast<uint8_t>(length >> 8),
      static_cast<uint8_t>(length),
    };
  }
  result.insert(result.end(), nal.begin(), nal.end());
  result.insert(result.end(), sample, sample + size);
  return result;
}

/**
 * Serializes a parsed HDR10+ T.35 payload as an AV1 OBU_METADATA (type 5) with
 * METADATA_TYPE_ITUT_T35 (4).
 */
inline std::vector<uint8_t> buildAv1MetadataObu(const Hdr10PlusMetadata& metadata) {
  if (metadata.rawPayload.empty()) {
    return {};
  }
  std::vector<uint8_t> obu;
  obu.push_back(0x2A); // OBU_METADATA with has_size_field=1
  uint32_t payloadSize = static_cast<uint32_t>(metadata.rawPayload.size()) + 1;
  while (payloadSize >= 128) {
    obu.push_back(static_cast<uint8_t>((payloadSize & 0x7F) | 0x80));
    payloadSize >>= 7;
  }
  obu.push_back(static_cast<uint8_t>(payloadSize));
  obu.push_back(4); // METADATA_TYPE_ITUT_T35
  obu.insert(obu.end(), metadata.rawPayload.begin(), metadata.rawPayload.end());
  return obu;
}

/** Prepends the AV1 HDR10+ OBU of @p metadata to an AV1 sample. */
inline std::vector<uint8_t> prependAv1MetadataObu(const uint8_t* sample, const size_t size,
    const Hdr10PlusMetadata& metadata) {
  const auto obu = buildAv1MetadataObu(metadata);
  if (sample == nullptr || size == 0 || obu.empty()) {
    return {};
  }
  std::vector<uint8_t> result = obu;
  result.insert(result.end(), sample, sample + size);
  return result;
}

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

/**
 * Extracts HDR10+ metadata from an AV1 sample's metadata OBUs.
 *
 * HDR10+ is carried in an OBU_METADATA with METADATA_TYPE_ITUT_T35 (4); its payload is the same
 * T.35 user-data payload used by the HEVC/H.264 SEI path.
 */
inline bool extractFromAv1Sample(const uint8_t* data, const size_t size, Hdr10PlusMetadata* out) {
  if (data == nullptr || out == nullptr || size < 2) {
    return false;
  }
  size_t position = 0;
  while (position < size) {
    const uint8_t header = data[position++];
    if ((header & 0x80u) != 0) {
      return false;
    }
    const uint32_t obuType = (header >> 3) & 0x0Fu;
    const bool hasExtension = (header & 0x04u) != 0;
    const bool hasSizeField = (header & 0x02u) != 0;
    if (hasExtension) {
      if (position >= size) {
        return false;
      }
      ++position;
    }
    size_t payloadSize = 0;
    if (hasSizeField) {
      uint32_t decodedSize = 0;
      if (!detail::readLeb128(data, size, position, decodedSize)) {
        return false;
      }
      payloadSize = decodedSize;
    } else {
      payloadSize = size - position;
    }
    if (payloadSize > size - position) {
      return false;
    }
    if (obuType == 5) { // OBU_METADATA
      const size_t payloadStart = position;
      const size_t payloadEnd = payloadStart + payloadSize;
      size_t cursor = payloadStart;
      uint32_t metadataType = 0;
      if (detail::readLeb128(data, payloadEnd, cursor, metadataType) && metadataType == 4) {
        if (detail::parseT35Payload(data + cursor, payloadEnd - cursor, out)) {
          return true;
        }
      }
    }
    position += payloadSize;
  }
  return false;
}

} // namespace hdr10plus
} // namespace coral

#endif // CORAL_MEDIA_HDR10_PLUS_H
