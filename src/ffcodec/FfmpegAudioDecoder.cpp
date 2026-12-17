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

#include <coral/ffcodec/FfmpegAudioDecoder.h>

#include <coral/media/CryptoDecryptor.h>

namespace coral {
namespace {
void decryptSecurePacket(const std::shared_ptr<AVPacketBuffer>& inputBuffer,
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

FfmpegAudioDecoder::FfmpegAudioDecoder(int numInputBuffers, int numOutputBuffers, bool outputFloat) noexcept
  : decoder(std::make_unique<SimpleAudioDecoder>(numInputBuffers, numOutputBuffers, outputFloat)) {

}

FfmpegAudioDecoder::~FfmpegAudioDecoder() {
  // The decoder thread is owned by the SimpleDecoder. A frame lease can destroy the decoder on an
  // arbitrary thread after the renderer dropped its reference without calling stop(), so the
  // destructor has to join the thread before the members are released.
  if (decoder) {
    decoder->release();
  }
  decoder.reset();
}

bool FfmpegAudioDecoder::configure(std::shared_ptr<MediaFormat> const &format) {
  if (format->isAudio()) {
    decoder->configure(format);
    return true;
  }
  return false;
}

void FfmpegAudioDecoder::start() {
  decoder->start();
}

void FfmpegAudioDecoder::stop() {
  decoder->stop();
}

void FfmpegAudioDecoder::flush() {
  decoder->flush();
}

void FfmpegAudioDecoder::release() {
  decoder->release();
}

std::shared_ptr<AVPacketBuffer> FfmpegAudioDecoder::dequeueInputBuffer() {
  return decoder->dequeueInputBuffer();
}

void FfmpegAudioDecoder::queueSecureInputBuffer(std::shared_ptr<AVPacketBuffer> inputBuffer,
    const std::shared_ptr<CryptoInfo>& cryptoInfo) {
  decryptSecurePacket(inputBuffer, cryptoInfo);
  decoder->queueInputBuffer(std::move(inputBuffer));
}

void FfmpegAudioDecoder::queueInputBuffer(std::shared_ptr<AVPacketBuffer> inputBuffer) {
  decoder->queueInputBuffer(std::move(inputBuffer));
}

std::shared_ptr<AVSampleBuffer> FfmpegAudioDecoder::dequeueOutputBuffer() {
  return decoder->dequeueOutputBuffer();
}

void FfmpegAudioDecoder::releaseOutputBuffer(const std::shared_ptr<AVSampleBuffer> &outputBuffer, bool render) {
  if (outputBuffer) {
    outputBuffer->release();
  }
}

void FfmpegAudioDecoder::signalEndOfInputStream() {
  decoder->signalEndOfInputStream();
}

std::shared_ptr<MediaFormat> const &FfmpegAudioDecoder::getOutputFormat() const {
  return decoder->getOutputFormat();
}

char const *FfmpegAudioDecoder::getName() const {
  return decoder->getName();
}

void FfmpegAudioDecoder::setOutputStartTimeUs(int64_t outputStartTimeUs) {
  decoder->setOutputStartTimeUs(outputStartTimeUs);
}

} // namespace coral
