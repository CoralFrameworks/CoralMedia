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

#ifndef CORAL_CODEC_ANDROID_PIXEL_BUFFER_COPY_H
#define CORAL_CODEC_ANDROID_PIXEL_BUFFER_COPY_H

#include <coral/media/PixelBuffer.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace coral {
namespace androidcodec {

inline bool copyRows(uint8_t* destination, const PixelBufferPlane& plane, const int rowBytes,
    const int rows) {
  if (destination == nullptr || plane.data == nullptr || plane.rowBytes < rowBytes ||
      plane.width < rowBytes || plane.height < rows || rowBytes <= 0) {
    return false;
  }
  for (int row = 0; row < rows; ++row) {
    std::memcpy(destination + static_cast<ptrdiff_t>(row) * rowBytes,
      plane.data + static_cast<ptrdiff_t>(row) * plane.rowBytes, static_cast<size_t>(rowBytes));
  }
  return true;
}

/** Packs the locked planes of an I420 frame into the tight layout MediaCodec expects. */
inline bool packI420(const PixelBufferPlane* planes, const uint32_t planeCount, const int width,
    const int height, std::vector<uint8_t>* out) {
  if (out == nullptr || width <= 0 || height <= 0 || planeCount < 3) {
    return false;
  }
  const int chromaWidth = (width + 1) / 2;
  const int chromaHeight = (height + 1) / 2;
  out->resize(static_cast<size_t>(width) * height +
              static_cast<size_t>(chromaWidth) * chromaHeight * 2);
  uint8_t* y = out->data();
  uint8_t* u = y + static_cast<size_t>(width) * height;
  uint8_t* v = u + static_cast<size_t>(chromaWidth) * chromaHeight;
  return copyRows(y, planes[0], width, height) &&
         copyRows(u, planes[1], chromaWidth, chromaHeight) &&
         copyRows(v, planes[2], chromaWidth, chromaHeight);
}

/** Packs the locked planes of an NV12 frame into the tight layout MediaCodec expects. */
inline bool packNv12(const PixelBufferPlane* planes, const uint32_t planeCount, const int width,
    const int height, std::vector<uint8_t>* out) {
  if (out == nullptr || width <= 0 || height <= 0 || planeCount < 2) {
    return false;
  }
  const int chromaWidth = (width + 1) / 2;
  const int chromaHeight = (height + 1) / 2;
  out->resize(static_cast<size_t>(width) * height +
              static_cast<size_t>(chromaWidth) * 2 * chromaHeight);
  uint8_t* y = out->data();
  uint8_t* uv = y + static_cast<size_t>(width) * height;
  return copyRows(y, planes[0], width, height) &&
         copyRows(uv, planes[1], chromaWidth * 2, chromaHeight);
}

} // namespace androidcodec
} // namespace coral

#endif // CORAL_CODEC_ANDROID_PIXEL_BUFFER_COPY_H
