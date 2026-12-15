#include <coral/media/CryptoDecryptor.h>

#include <algorithm>

namespace coral {
namespace {

constexpr uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

uint8_t inverseSbox(const uint8_t value) {
  for (int i = 0; i < 256; ++i) {
    if (kSbox[i] == value) {
      return static_cast<uint8_t>(i);
    }
  }
  return 0;
}

} // namespace anonymous

uint8_t Aes128CbcDecryptor::multiply(uint8_t a, uint8_t b) {
  uint8_t result = 0;
  while (b != 0) {
    if ((b & 1) != 0) {
      result ^= a;
    }
    const bool high = (a & 0x80) != 0;
    a <<= 1;
    if (high) {
      a ^= 0x1b;
    }
    b >>= 1;
  }
  return result;
}

void Aes128CbcDecryptor::expandKey(const uint8_t* key, uint8_t* roundKey) {
  std::copy(key, key + 16, roundKey);
  uint8_t temp[4];
  uint8_t rcon = 1;
  for (int i = 16; i < 176; i += 4) {
    std::copy(roundKey + i - 4, roundKey + i, temp);
    if (i % 16 == 0) {
      const uint8_t first = temp[0];
      temp[0] = static_cast<uint8_t>(kSbox[temp[1]] ^ rcon);
      temp[1] = kSbox[temp[2]];
      temp[2] = kSbox[temp[3]];
      temp[3] = kSbox[first];
      rcon = multiply(rcon, 2);
    }
    for (int j = 0; j < 4; ++j) {
      roundKey[i + j] = static_cast<uint8_t>(roundKey[i - 16 + j] ^ temp[j]);
    }
  }
}

void Aes128CbcDecryptor::encryptBlock(const uint8_t* roundKey, uint8_t* block) {
  auto addRoundKey = [&](const int round) {
    for (int i = 0; i < 16; ++i) {
      block[i] ^= roundKey[round * 16 + i];
    }
  };
  auto shiftRows = [&]() {
    uint8_t copy[16];
    std::copy(block, block + 16, copy);
    for (int row = 0; row < 4; ++row) {
      for (int column = 0; column < 4; ++column) {
        block[row + 4 * column] = copy[row + 4 * ((column + row) % 4)];
      }
    }
  };
  auto subBytes = [&]() {
    for (int i = 0; i < 16; ++i) {
      block[i] = kSbox[block[i]];
    }
  };
  auto mixColumns = [&]() {
    for (int column = 0; column < 4; ++column) {
      const int offset = 4 * column;
      const uint8_t a = block[offset];
      const uint8_t b = block[offset + 1];
      const uint8_t c = block[offset + 2];
      const uint8_t d = block[offset + 3];
      block[offset] = static_cast<uint8_t>(multiply(a, 2) ^ multiply(b, 3) ^ c ^ d);
      block[offset + 1] = static_cast<uint8_t>(a ^ multiply(b, 2) ^ multiply(c, 3) ^ d);
      block[offset + 2] = static_cast<uint8_t>(a ^ b ^ multiply(c, 2) ^ multiply(d, 3));
      block[offset + 3] = static_cast<uint8_t>(multiply(a, 3) ^ b ^ c ^ multiply(d, 2));
    }
  };

  addRoundKey(0);
  for (int round = 1; round <= 9; ++round) {
    subBytes();
    shiftRows();
    mixColumns();
    addRoundKey(round);
  }
  subBytes();
  shiftRows();
  addRoundKey(10);
}

void Aes128CbcDecryptor::ctrDecrypt(const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    uint8_t* data,
    const size_t size) {
  if (key.size() < 16 || data == nullptr || size == 0) {
    return;
  }
  uint8_t roundKey[176] = {};
  expandKey(key.data(), roundKey);
  uint8_t counter[16] = {};
  for (int i = 0; i < 16; ++i) {
    counter[i] = i < static_cast<int>(iv.size()) ? iv[i] : 0;
  }
  for (size_t offset = 0; offset < size; offset += 16) {
    uint8_t keyStream[16];
    std::copy(counter, counter + 16, keyStream);
    encryptBlock(roundKey, keyStream);
    const size_t blockSize = std::min<size_t>(16, size - offset);
    for (size_t i = 0; i < blockSize; ++i) {
      data[offset + i] ^= keyStream[i];
    }
    for (int i = 15; i >= 0; --i) {
      if (++counter[i] != 0) {
        break;
      }
    }
  }
}


void Aes128CbcDecryptor::ctrDecryptSubsamples(const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    uint8_t* data,
    const size_t size,
    const std::vector<int>& clearSizes,
    const std::vector<int>& encryptedSizes) {
  if (key.size() < 16 || data == nullptr || size == 0) {
    return;
  }
  uint8_t roundKey[176] = {};
  expandKey(key.data(), roundKey);
  uint8_t counter[16] = {};
  for (int i = 0; i < 16; ++i) {
    counter[i] = i < static_cast<int>(iv.size()) ? iv[i] : 0;
  }
  size_t offset = 0;
  uint8_t keyStream[16] = {};
  size_t keyStreamOffset = 16;
  for (size_t i = 0; i < clearSizes.size() && i < encryptedSizes.size(); ++i) {
    offset += static_cast<size_t>(std::max(0, clearSizes[i]));
    size_t encrypted = static_cast<size_t>(std::max(0, encryptedSizes[i]));
    while (encrypted > 0 && offset < size) {
      if (keyStreamOffset == 16) {
        std::copy(counter, counter + 16, keyStream);
        encryptBlock(roundKey, keyStream);
        keyStreamOffset = 0;
        for (int j = 15; j >= 0; --j) {
          if (++counter[j] != 0) {
            break;
          }
        }
      }
      data[offset] ^= keyStream[keyStreamOffset];
      ++offset;
      ++keyStreamOffset;
      --encrypted;
    }
  }
}


void Aes128CbcDecryptor::decryptBlock(const uint8_t* roundKey, uint8_t* block) {
  auto addRoundKey = [&](const int round) {
    for (int i = 0; i < 16; ++i) {
      block[i] ^= roundKey[round * 16 + i];
    }
  };
  auto invShiftRows = [&]() {
    uint8_t copy[16];
    std::copy(block, block + 16, copy);
    for (int row = 0; row < 4; ++row) {
      for (int column = 0; column < 4; ++column) {
        block[row + 4 * column] = copy[row + 4 * ((column - row + 4) % 4)];
      }
    }
  };
  auto invSubBytes = [&]() {
    for (int i = 0; i < 16; ++i) {
      block[i] = inverseSbox(block[i]);
    }
  };
  auto invMixColumns = [&]() {
    for (int column = 0; column < 4; ++column) {
      const int offset = 4 * column;
      const uint8_t a = block[offset];
      const uint8_t b = block[offset + 1];
      const uint8_t c = block[offset + 2];
      const uint8_t d = block[offset + 3];
      block[offset] = static_cast<uint8_t>(multiply(a, 0x0e) ^ multiply(b, 0x0b) ^
                                           multiply(c, 0x0d) ^ multiply(d, 0x09));
      block[offset + 1] = static_cast<uint8_t>(multiply(a, 0x09) ^ multiply(b, 0x0e) ^
                                               multiply(c, 0x0b) ^ multiply(d, 0x0d));
      block[offset + 2] = static_cast<uint8_t>(multiply(a, 0x0d) ^ multiply(b, 0x09) ^
                                               multiply(c, 0x0e) ^ multiply(d, 0x0b));
      block[offset + 3] = static_cast<uint8_t>(multiply(a, 0x0b) ^ multiply(b, 0x0d) ^
                                               multiply(c, 0x09) ^ multiply(d, 0x0e));
    }
  };

  addRoundKey(10);
  for (int round = 9; round >= 1; --round) {
    invShiftRows();
    invSubBytes();
    addRoundKey(round);
    invMixColumns();
  }
  invShiftRows();
  invSubBytes();
  addRoundKey(0);
}

std::vector<uint8_t> Aes128CbcDecryptor::decrypt(const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& ciphertext) {
  if (key.size() < 16 || ciphertext.empty() || ciphertext.size() % 16 != 0) {
    return {};
  }
  uint8_t roundKey[176] = {};
  expandKey(key.data(), roundKey);
  uint8_t previous[16] = {};
  for (int i = 0; i < 16; ++i) {
    previous[i] = i < static_cast<int>(iv.size()) ? iv[i] : 0;
  }
  std::vector<uint8_t> result(ciphertext.size());
  for (size_t offset = 0; offset < ciphertext.size(); offset += 16) {
    uint8_t block[16];
    std::copy(ciphertext.begin() + offset, ciphertext.begin() + offset + 16, block);
    uint8_t current[16];
    std::copy(block, block + 16, current);
    decryptBlock(roundKey, block);
    for (int i = 0; i < 16; ++i) {
      result[offset + i] = static_cast<uint8_t>(block[i] ^ previous[i]);
      previous[i] = current[i];
    }
  }
  const uint8_t padding = result.back();
  if (padding >= 1 && padding <= 16 && padding <= result.size()) {
    bool valid = true;
    for (size_t i = 0; i < padding; ++i) {
      valid = valid && result[result.size() - 1 - i] == padding;
    }
    if (valid) {
      result.resize(result.size() - padding);
    }
  }
  return result;
}

void Aes128CbcDecryptor::cbcPatternDecrypt(const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv, uint8_t* data, const size_t size,
    const int cryptBlocks, const int skipBlocks) {
  if (key.size() < 16 || data == nullptr || size < 16 || cryptBlocks <= 0) {
    return;
  }
  const int period = cryptBlocks + skipBlocks;
  if (period <= 0) {
    return;
  }
  uint8_t roundKey[176] = {};
  expandKey(key.data(), roundKey);
  uint8_t previous[16] = {};
  for (int i = 0; i < 16; ++i) {
    previous[i] = i < static_cast<int>(iv.size()) ? iv[i] : 0;
  }
  for (size_t offset = 0; offset + 16 <= size; offset += 16) {
    const int index = static_cast<int>((offset / 16) % static_cast<size_t>(period));
    if (index >= cryptBlocks) {
      continue;
    }
    uint8_t ciphertext[16];
    std::copy(data + offset, data + offset + 16, ciphertext);
    decryptBlock(roundKey, data + offset);
    for (int i = 0; i < 16; ++i) {
      data[offset + i] ^= previous[i];
      previous[i] = ciphertext[i];
    }
  }
}

void Aes128CbcDecryptor::cbcPatternDecryptSubsamples(const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv, uint8_t* data, const size_t size,
    const std::vector<int>& clearSizes, const std::vector<int>& encryptedSizes,
    const int cryptBlocks, const int skipBlocks) {
  if (key.size() < 16 || data == nullptr || size < 16 || cryptBlocks <= 0 ||
      clearSizes.size() != encryptedSizes.size()) {
    return;
  }
  const int period = cryptBlocks + skipBlocks;
  if (period <= 0) {
    return;
  }
  size_t offset = 0;
  for (size_t i = 0; i < clearSizes.size(); ++i) {
    offset += static_cast<size_t>(std::max(0, clearSizes[i]));
    const size_t encrypted = static_cast<size_t>(std::max(0, encryptedSizes[i]));
    if (offset + encrypted > size) {
      return;
    }
    cbcPatternDecrypt(key, iv, data + offset, encrypted, cryptBlocks, skipBlocks);
    offset += encrypted;
  }
}
void Aes128CbcDecryptor::cbcPatternEncrypt(const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv, uint8_t* data, const size_t size,
    const int cryptBlocks, const int skipBlocks) {
  if (key.size() < 16 || data == nullptr || size < 16 || cryptBlocks <= 0) {
    return;
  }
  const int period = cryptBlocks + skipBlocks;
  if (period <= 0) {
    return;
  }
  uint8_t roundKey[176] = {};
  expandKey(key.data(), roundKey);
  uint8_t previous[16] = {};
  for (int i = 0; i < 16; ++i) {
    previous[i] = i < static_cast<int>(iv.size()) ? iv[i] : 0;
  }
  for (size_t offset = 0; offset + 16 <= size; offset += 16) {
    const int index = static_cast<int>((offset / 16) % static_cast<size_t>(period));
    if (index >= cryptBlocks) {
      continue;
    }
    for (int i = 0; i < 16; ++i) {
      data[offset + i] ^= previous[i];
    }
    encryptBlock(roundKey, data + offset);
    std::copy(data + offset, data + offset + 16, previous);
  }
}

} // namespace coral
