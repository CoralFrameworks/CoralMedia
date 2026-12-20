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

#include <coral/ffcodec/FfmpegVideoDecoder.h>

#include <coral/media/CryptoDecryptor.h>

namespace coral {
namespace {
void decryptInputPacket(const std::shared_ptr<AVPacketBuffer>& inputBuffer,
    const std::shared_ptr<CryptoInfo>& cryptoInfo) {
  if (inputBuffer == nullptr || cryptoInfo == nullptr || inputBuffer->array() == nullptr ||
      cryptoInfo->mode() == CryptoMode::CRYPTO_MODE_UNENCRYPTED) {
    return;
  }
  const auto& key = cryptoInfo->keyData();
  const auto& iv = cryptoInfo->ivData();
  if (key.size() != 16 || iv.size() < 8) {
    return;
  }
  std::vector<uint8_t> iv16(16, 0);
  std::copy(iv.begin(), iv.end(), iv16.begin());
  if (cryptoInfo->mode() == CryptoMode::CRYPTO_MODE_AES_CTR) {
    Aes128CbcDecryptor::ctrDecryptSubsamples(key, iv16, inputBuffer->array(),
        inputBuffer->size(), cryptoInfo->clearDataSizes(), cryptoInfo->encryptedDataSizes());
  } else if (cryptoInfo->mode() == CryptoMode::CRYPTO_MODE_AES_CBC) {
    if (cryptoInfo->cryptByteBlockCount() > 0) {
      Aes128CbcDecryptor::cbcPatternDecryptSubsamples(key, iv16,
          inputBuffer->array(), inputBuffer->size(),
          cryptoInfo->clearDataSizes(), cryptoInfo->encryptedDataSizes(),
          cryptoInfo->cryptByteBlockCount(), cryptoInfo->skipByteBlockCount());
    } else {
      const auto plaintext = Aes128CbcDecryptor::decrypt(key, iv16,
          std::vector<uint8_t>(inputBuffer->array(), inputBuffer->array() + inputBuffer->size()));
      if (plaintext.size() == inputBuffer->size()) {
        std::copy(plaintext.begin(), plaintext.end(), inputBuffer->array());
      }
    }
  }
  inputBuffer->setCryptoInfo(nullptr);
}

} // namespace anonymous


FfmpegVideoDecoder::FfmpegVideoDecoder(const bool preferHardware) {
  decoder = std::make_unique<SimpleVideoDecoder>(preferHardware);
}

FfmpegVideoDecoder::~FfmpegVideoDecoder() {
  // Same ownership rule as the audio decoder: a frame lease may be the last reference, and the
  // destructor then runs without a preceding stop(). Join the decode thread before releasing the
  // codec context so the thread cannot outlive its members.
  if (decoder) {
    decoder->release();
  }
  decoder.reset();
}

bool FfmpegVideoDecoder::configure(const std::shared_ptr<MediaFormat>& format, const std::shared_ptr<VideoSurface>& surface) {
  if (format->isVideo()) {
    decoder->configure(format);
    return true;
  }
  return false;
}

void FfmpegVideoDecoder::start() {
  decoder->start();
}

void FfmpegVideoDecoder::stop() {
  decoder->stop();
}

void FfmpegVideoDecoder::flush() {
  decoder->flush();
}

void FfmpegVideoDecoder::release() {
  decoder->release();
}

std::shared_ptr<AVPacketBuffer> FfmpegVideoDecoder::dequeueInputBuffer() {
  return decoder->dequeueInputBuffer();
}

void FfmpegVideoDecoder::queueSecureInputBuffer(std::shared_ptr<AVPacketBuffer> inputBuffer,
    const std::shared_ptr<CryptoInfo>& cryptoInfo) {
  decryptInputPacket(inputBuffer, cryptoInfo);
  decoder->queueInputBuffer(std::move(inputBuffer));
}

void FfmpegVideoDecoder::queueInputBuffer(std::shared_ptr<AVPacketBuffer> inputBuffer) {
  decoder->queueInputBuffer(std::move(inputBuffer));
}

std::shared_ptr<PixelBuffer> FfmpegVideoDecoder::dequeueOutputBuffer() {
  return decoder->dequeueOutputBuffer();
}

void FfmpegVideoDecoder::releaseOutputBuffer(const std::shared_ptr<PixelBuffer> &frameBuffer, bool render) {
  static_cast<void>(frameBuffer);
  static_cast<void>(render);
  // The frame's storage is released by RAII when the last shared_ptr is dropped.
}

void FfmpegVideoDecoder::signalEndOfInputStream() {
  decoder->signalEndOfInputStream();
}

const std::shared_ptr<MediaFormat>& FfmpegVideoDecoder::getOutputFormat() const {
  return decoder->getOutputFormat();
}

char const* FfmpegVideoDecoder::getName() const {
  return decoder->getName();
}

bool FfmpegVideoDecoder::isHardwareAccelerated() const {
  return decoder->isHardwareAccelerated();
}

void FfmpegVideoDecoder::setOutputStartTimeUs(int64_t outputStartTimeUs) {
  decoder->setOutputStartTimeUs(outputStartTimeUs);
}

} // namespace coral
