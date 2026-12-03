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

#ifndef CORAL_CODEC_CRYPTO_CONFIG_H
#define CORAL_CODEC_CRYPTO_CONFIG_H

namespace coral {

/**
 * Decoder configuration for encrypted content.
 *
 * <p>This is the counterpart of ExoPlayer's CryptoConfig: a DrmSession returns one of these when a
 * decoder is configured. It is deliberately separate from CryptoInfo, which is per-sample metadata.
 */
class CryptoConfig {
public:
  virtual ~CryptoConfig() = default;
};

/** A CryptoConfig that carries platform CDM handles for a native decoder. */
class NativeCryptoConfig : public CryptoConfig {
public:
  [[nodiscard]] virtual void* nativeModule() const = 0;
  [[nodiscard]] virtual void* nativeSession() const = 0;
  [[nodiscard]] virtual void* nativeTrustedInput() const { return nullptr; }
};

} // namespace coral

#endif // CORAL_CODEC_CRYPTO_CONFIG_H