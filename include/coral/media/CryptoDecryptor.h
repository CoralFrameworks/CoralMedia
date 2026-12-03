#ifndef CORAL_MEDIA_CRYPTO_DECRYPTOR_H
#define CORAL_MEDIA_CRYPTO_DECRYPTOR_H

#include <cstdint>
#include <vector>

namespace coral {

/**
 * A small AES-128-CBC decryptor for HLS AES-128 segments.
 *
 * <p>HLS encrypts a whole segment at the transport layer with AES-128-CBC and PKCS#7 padding, which
 * is different from the sample-level CENC CryptoInfo a decoder consumes. Keeping the transport
 * decryption here mirrors ExoPlayer's Aes128DataSource.
 */
class Aes128CbcDecryptor final {
public:
  static std::vector<uint8_t> decrypt(const std::vector<uint8_t>& key,
      const std::vector<uint8_t>& iv,
      const std::vector<uint8_t>& ciphertext);

  static void ctrDecrypt(const std::vector<uint8_t>& key,
      const std::vector<uint8_t>& iv,
      uint8_t* data,
      size_t size);

  /** Decrypts AES-CBC blocks using the CENC cbcs crypt/skip pattern. */
  static void cbcPatternDecrypt(const std::vector<uint8_t>& key,
      const std::vector<uint8_t>& iv, uint8_t* data, size_t size,
      int cryptBlocks, int skipBlocks);

  /** Applies the cbcs pattern to each encrypted subsample range. */
  static void cbcPatternDecryptSubsamples(const std::vector<uint8_t>& key,
      const std::vector<uint8_t>& iv, uint8_t* data, size_t size,
      const std::vector<int>& clearSizes,
      const std::vector<int>& encryptedSizes,
      int cryptBlocks, int skipBlocks);

  /** Encrypts AES-CBC blocks using the CENC cbcs pattern, for tests. */
  static void cbcPatternEncrypt(const std::vector<uint8_t>& key,
      const std::vector<uint8_t>& iv, uint8_t* data, size_t size,
      int cryptBlocks, int skipBlocks);

  static void ctrDecryptSubsamples(const std::vector<uint8_t>& key,
      const std::vector<uint8_t>& iv,
      uint8_t* data,
      size_t size,
      const std::vector<int>& clearSizes,
      const std::vector<int>& encryptedSizes);

private:
  static void decryptBlock(const uint8_t* roundKey, uint8_t* block);
  static void encryptBlock(const uint8_t* roundKey, uint8_t* block);
  static void expandKey(const uint8_t* key, uint8_t* roundKey);
  static uint8_t multiply(uint8_t a, uint8_t b);
};

} // namespace coral

#endif // CORAL_MEDIA_CRYPTO_DECRYPTOR_H
