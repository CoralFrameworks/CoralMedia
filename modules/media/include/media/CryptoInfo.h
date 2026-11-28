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
#ifndef CORAL_MEDIA_CRYPTO_INFO_H
#define CORAL_MEDIA_CRYPTO_INFO_H

#include <cstdint>`n#include <utility>
#include <vector>

namespace coral {

/**
 * Crypto modes for a codec. One of {@link CRYPTO_MODE_UNENCRYPTED}, {@link CRYPTO_MODE_AES_CTR}
 * or {@link CRYPTO_MODE_AES_CBC}.
 */
enum class CryptoMode : uint8_t {
  CRYPTO_MODE_UNENCRYPTED = 0,
  CRYPTO_MODE_AES_CTR = 1,
  CRYPTO_MODE_AES_CBC = 2,
};

/**
 * Metadata describing the structure of an encrypted input sample.
 */
class CryptoInfo {
private:
  /**
   * The 16 byte initialization vector. If the initialization vector of the content is shorter than
   * 16 bytes, 0 byte padding is appended to extend the vector to the required 16 byte length.
   */
  std::vector<uint8_t> ivBuffer;
  /**
   * The 16 byte key id.
   */
  std::vector<uint8_t> keyBuffer;
  /** The 16 byte key id of the sample, when it carries one. */
  std::vector<uint8_t> keyIdBuffer;
  /** cbcs/cens crypt_byte_block, 0 for whole-block CBC. */
  int cryptByteBlock = 0;
  /** cbcs/cens skip_byte_block. */
  int skipByteBlock = 0;
  /** The constant IV used when a sample has no per-sample IV. */
  std::vector<uint8_t> constantIvBuffer;

  /**
   * The type of encryption that has been applied. Must be one of the {@link CryptoMode} values.
   */
  CryptoMode cryptoMode = CryptoMode::CRYPTO_MODE_UNENCRYPTED;

  /**
   * The number of leading unencrypted bytes in each subsample. If null, all bytes are treated as
   * encrypted and {@link #numBytesOfEncryptedData} must be specified.
   */
  std::vector<int> numBytesOfClearData;

  /**
   * The number of trailing encrypted bytes in each subsample. If null, all bytes are treated as
   * clear and {@link numBytesOfClearData} must be specified.
   */
  std::vector<int> numBytesOfEncryptedData;

public:
  CryptoInfo() = default;

  CryptoInfo(CryptoMode mode, std::vector<uint8_t> key, std::vector<uint8_t> iv)
      : ivBuffer(std::move(iv)),
        keyBuffer(std::move(key)),
        cryptoMode(mode) {
  }

  void setMode(const CryptoMode mode) { cryptoMode = mode; }
  void setKey(std::vector<uint8_t> key) { keyBuffer = std::move(key); }
  void setKeyId(std::vector<uint8_t> keyId) { keyIdBuffer = std::move(keyId); }
  void setCbcPattern(const int cryptBlocks, const int skipBlocks) {
    cryptByteBlock = cryptBlocks;
    skipByteBlock = skipBlocks;
  }
  void setConstantIv(std::vector<uint8_t> iv) { constantIvBuffer = std::move(iv); }
  void setIv(std::vector<uint8_t> iv) { ivBuffer = std::move(iv); }
  void setSubsampleCount(const size_t count) {
    numBytesOfClearData.assign(count, 0);
    numBytesOfEncryptedData.assign(count, 0);
  }
  void setClearDataSize(const size_t index, const int size) {
    if (index < numBytesOfClearData.size()) {
      numBytesOfClearData[index] = size;
    }
  }
  void setEncryptedDataSize(const size_t index, const int size) {
    if (index < numBytesOfEncryptedData.size()) {
      numBytesOfEncryptedData[index] = size;
    }
  }
  /**
   * Increases the clear byte count of the first subsample, e.g. when codec configuration bytes were
   * prepended to an encrypted buffer. Mirrors ExoPlayer's
   * CryptoInfo.increaseClearDataFirstSubSampleBy.
   */
  void increaseClearDataFirstSubSampleBy(const int count) {
    if (count <= 0 || numBytesOfClearData.empty()) {
      return;
    }
    numBytesOfClearData[0] += count;
  }

  [[nodiscard]] const std::vector<uint8_t>& keyData() const { return keyBuffer; }
  [[nodiscard]] const std::vector<uint8_t>& keyIdData() const { return keyIdBuffer; }
  [[nodiscard]] int cryptByteBlockCount() const { return cryptByteBlock; }
  [[nodiscard]] int skipByteBlockCount() const { return skipByteBlock; }
  [[nodiscard]] const std::vector<uint8_t>& constantIvData() const {
    return constantIvBuffer;
  }
  [[nodiscard]] const std::vector<uint8_t>& ivData() const { return ivBuffer; }
  [[nodiscard]] size_t subsampleCount() const { return numBytesOfClearData.size(); }
  [[nodiscard]] const std::vector<int>& clearDataSizes() const { return numBytesOfClearData; }
  [[nodiscard]] const std::vector<int>& encryptedDataSizes() const {
    return numBytesOfEncryptedData;
  }

  /**
   * Returns the 16 byte initialization vector.
   */
  [[nodiscard]] const uint8_t* iv() const {
    return ivBuffer.data();
  }

  /**
   * Returns the 16 byte key id.
   */
  [[nodiscard]] const uint8_t* key() const {
    return keyBuffer.data();
  }

  /**
   * Returns the type of encryption that has been applied
   */
  [[nodiscard]] CryptoMode mode() const {
    return cryptoMode;
  }
};

} // namespace coral

#endif //CORAL_MEDIA_CRYPTO_INFO_H
