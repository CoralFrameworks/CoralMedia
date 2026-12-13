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

#ifndef CORAL_MEDIA_VIDEO_DECODER_POLICY_H
#define CORAL_MEDIA_VIDEO_DECODER_POLICY_H

namespace coral {

/**
 * Whether a video decoder may fall back from the platform decoder to the software one.
 *
 * The fallback keeps playback alive when a platform decoder accepts samples but produces nothing. It is
 * also a second decoder on the same stream, and an export pipeline that writes what it decodes does not
 * survive the transition: the platform decoder stops producing frames before the first one, the samples
 * are re-fed, and the session ends with "the export made no progress".
 *
 * An export therefore disables the fallback for as long as it runs, which gives it the platform decoder
 * the codec registry would have chosen for the file. Callers that share the process (a preview) see the
 * same policy until the export settles; that is why the flag is documented as a process-wide policy
 * rather than a per-decoder option.
 */
void setVideoDecoderFallbackEnabled(bool enabled);

/** Whether a decoder created now may fall back to the software decoder. Defaults to true. */
[[nodiscard]] bool videoDecoderFallbackEnabled();

/**
 * Disables the decoder fallback for as long as an instance is alive.
 *
 * This is the ownership the process-wide policy needs: an export holds one guard for as long as it
 * runs, and the fallback comes back when the last guard is destroyed, instead of on every code path
 * that ends an export (a completion, a cancellation, a failure, a destroyed session) remembering to
 * re-enable it. The guards are counted, so two exports that overlap restore the fallback only when
 * both have finished; a plain `setVideoDecoderFallbackEnabled(false)` from one session used to
 * re-enable it under the other.
 *
 * The destructor never throws, and {@link release} is idempotent, so the guard can be released early
 * and then destroyed with the object that owns it.
 */
class ScopedVideoDecoderFallbackDisable final {
public:
  ScopedVideoDecoderFallbackDisable() noexcept;
  ~ScopedVideoDecoderFallbackDisable();

  ScopedVideoDecoderFallbackDisable(const ScopedVideoDecoderFallbackDisable&) = delete;
  ScopedVideoDecoderFallbackDisable& operator=(const ScopedVideoDecoderFallbackDisable&) = delete;
  ScopedVideoDecoderFallbackDisable(ScopedVideoDecoderFallbackDisable&&) = delete;
  ScopedVideoDecoderFallbackDisable& operator=(ScopedVideoDecoderFallbackDisable&&) = delete;

  /** Re-enables the fallback early. Calling it again has no effect. */
  void release() noexcept;

  /** Whether this guard still holds the policy disabled. */
  [[nodiscard]] bool active() const noexcept {
    return mActive;
  }

private:
  bool mActive = true;
};

} // namespace coral

#endif // CORAL_MEDIA_VIDEO_DECODER_POLICY_H
