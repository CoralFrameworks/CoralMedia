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
#ifndef CORAL_CODEC_SIMPLE_DECODER_H
#define CORAL_CODEC_SIMPLE_DECODER_H

#include <coral/codec/Error.h>
#include <coral/media/Buffer.h>
#include <coral/media/Format.h>
#include <coral/media/PixelBuffer.h>

#include <minilog/log.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <type_traits>
#include <thread>
#include <vector>

namespace coral {

namespace simple_decoder_detail {

/** The output-buffer operations which differ between an AVFrameBuffer and the PixelBuffer handle. */
inline bool shouldSkip(const AVFrameBuffer& buffer) {
  return buffer.shouldBeSkipped;
}
inline bool shouldSkip(const PixelBuffer& buffer) {
  return buffer.isDiscard();
}
inline void markSkipped(AVFrameBuffer& buffer) {
  buffer.shouldBeSkipped = true;
}
inline void markSkipped(PixelBuffer& buffer) {
  buffer.addFlag(PixelBufferFlags::Discard);
}
inline void clearOutput(AVFrameBuffer& buffer) {
  buffer.clear();
}
inline void clearOutput(PixelBuffer& buffer) {
  buffer.setFlags(PixelBufferFlags::None);
  buffer.setTimeUs(0);
  buffer.setDurationUs(0);
  buffer.setSkippedOutputBufferCount(0);
}
inline void markEndOfStream(AVFrameBuffer& buffer) {
  buffer.addFlag(AVBufferFlags::kEndOfStream);
}
inline void markEndOfStream(PixelBuffer& buffer) {
  buffer.addFlag(PixelBufferFlags::EndOfStream);
}
inline void markFirstSample(AVFrameBuffer& buffer) {
  buffer.addFlag(AVBufferFlags::kFirstSample);
}
inline void markFirstSample(PixelBuffer& buffer) {
  buffer.addFlag(PixelBufferFlags::FirstSample);
}
inline void setTimeUs(AVFrameBuffer& buffer, const int64_t timeUs) {
  buffer.timeUs(timeUs);
}
inline void setTimeUs(PixelBuffer& buffer, const int64_t timeUs) {
  buffer.setTimeUs(timeUs);
}
inline void setSkippedOutputBufferCount(AVFrameBuffer& buffer, const int count) {
  buffer.skippedOutputBufferCount = count;
}
inline void setSkippedOutputBufferCount(PixelBuffer& buffer, const int count) {
  buffer.setSkippedOutputBufferCount(count);
}
inline void releaseOutput(AVFrameBuffer& buffer) {
  buffer.release();
}
inline void releaseOutput(PixelBuffer&) {
  // A PixelBuffer is released by the last shared_ptr; dropping the reference is the release.
}

} // namespace simple_decoder_detail

/**
 * Base class for {@link SimpleDecoder}s that use their own decode thread and decode each input
 * buffer immediately into a corresponding output buffer.
 */
template<typename I, typename O>
class SimpleDecoder {
private:
  mutable std::condition_variable notify_cv_;
  mutable std::mutex pending_lock_;
  std::unique_ptr<std::thread> thread;

  std::deque<std::shared_ptr<I>> queuedInputBuffers;
  std::deque<std::shared_ptr<O>> queuedOutputBuffers;
  std::vector<std::shared_ptr<I>> availableInputBuffers;
  std::vector<std::shared_ptr<O>> availableOutputBuffers;

  int availableInputBufferCount;
  int availableOutputBufferCount;
  std::shared_ptr<I> dequeuedInputBuffer;

  std::optional<Error> error;
  bool flushed;
  bool released;
  bool requestEof;
  int skippedOutputBufferCount;
  int64_t outputStartTimeUs;

public:
  virtual void configure(const std::shared_ptr<MediaFormat> &format) {
    auto maxInputBufferSize = format->getMaxInputSize();
    for (auto i = 0; i < availableInputBuffers.size(); ++i) {
      availableInputBuffers[i] = std::move(createInputBuffer());
      availableInputBuffers[i]->ensureSpaceForWrite(maxInputBufferSize);
    }
    if constexpr (!std::is_same_v<O, PixelBuffer>) {
      for (auto i = 0; i < availableOutputBuffers.size(); ++i) {
        availableOutputBuffers[i] = std::move(createOutputBuffer());
      }
    }
  }

  void start() {
    if (!thread) {
      thread = std::make_unique<std::thread>(&SimpleDecoder::run, this);
    }
  }

  void stop() {
    {
      std::unique_lock<std::mutex> lock(pending_lock_);
      released = true;
      lock.unlock();
      notify_cv_.notify_all();
    }
    if (thread) {
      if (thread->joinable()) {
        thread->join();
      } else {
        thread->detach();
      }
    }
    thread.reset();
  }

  void setOutputStartTimeUs(int64_t newStartTimeUs) {
    std::unique_lock<std::mutex> lock(pending_lock_);
    this->outputStartTimeUs = newStartTimeUs;
  }

  std::shared_ptr<I> dequeueInputBuffer() {
    static const std::shared_ptr<I> sEmptyBuffer = nullptr;
    std::unique_lock<std::mutex> lock(pending_lock_);
    maybeNotifyError();
    dequeuedInputBuffer =
        availableInputBufferCount == 0
            ? sEmptyBuffer
            : availableInputBuffers[--availableInputBufferCount];
    return dequeuedInputBuffer;
  }

  void queueInputBuffer(std::shared_ptr<I> inputBuffer) {
    std::unique_lock<std::mutex> lock(pending_lock_);
    maybeNotifyError();
    queuedInputBuffers.push_back(std::move(inputBuffer));
    maybeNotifyProcessLoop();
    dequeuedInputBuffer = nullptr;
  }

  std::shared_ptr<O> dequeueOutputBuffer() {
    static const std::shared_ptr<O> sEmptyBuffer = nullptr;
    std::unique_lock<std::mutex> lock(pending_lock_);
    maybeNotifyError();
    if (queuedOutputBuffers.empty()) {
      return sEmptyBuffer;
    }
    auto outputBuffer = queuedOutputBuffers.front();
    queuedOutputBuffers.pop_front();
    return outputBuffer;
  }

  void signalEndOfInputStream() {
    auto inputBuffer = dequeueInputBuffer();
    if (inputBuffer != nullptr) {
      inputBuffer->clear();
      inputBuffer->setFlags(AVBufferFlags::kEndOfStream);
      queueInputBuffer(inputBuffer);
    } else {
      std::unique_lock<std::mutex> lock(pending_lock_);
      requestEof = true;
      maybeNotifyProcessLoop();
    }
  }

  void flush() {
    // The output buffers have to be released *after* the lock is dropped: release() calls back into
    // recycleBuffer() -> releaseOutputBuffer(), which takes pending_lock_ again. Releasing them while
    // holding the lock made flush() deadlock the calling thread, which is what turned a seek or a
    // paused frame step into a playback thread that never stops. This is the same defect that was
    // fixed in process(); flush() carried a second copy of it.
    std::deque<std::shared_ptr<O>> releasedOutputBuffers;
    {
      std::unique_lock<std::mutex> lock(pending_lock_);
      requestEof = false;
      flushed = true;
      skippedOutputBufferCount = 0;
      if (dequeuedInputBuffer != nullptr) {
        releaseInputBufferInternal(std::move(dequeuedInputBuffer));
        dequeuedInputBuffer = nullptr;
      }
      while (!queuedInputBuffers.empty()) {
        releaseInputBufferInternal(queuedInputBuffers.front());
        queuedInputBuffers.pop_front();
      }
      while (!queuedOutputBuffers.empty()) {
        releasedOutputBuffers.push_back(std::move(queuedOutputBuffers.front()));
        queuedOutputBuffers.pop_front();
      }
    }
    for (auto& outputBuffer: releasedOutputBuffers) {
      if (outputBuffer != nullptr) {
        simple_decoder_detail::releaseOutput(*outputBuffer);
      }
    }
  }

  void release() {
    stop();
    onRelease();
  }

  virtual const char *getName() const {
    return "SimpleDecoder";
  }

protected:
  explicit SimpleDecoder(int availableInputBufferCount, int availableOutputBufferCount) noexcept
      : availableInputBufferCount(availableInputBufferCount),
        availableOutputBufferCount(availableOutputBufferCount),
        flushed(false),
        released(false),
        requestEof(false),
        skippedOutputBufferCount(0),
        outputStartTimeUs(Definitions::kTimeUnset) {
    availableInputBuffers.resize(availableInputBufferCount);
    if constexpr (std::is_same_v<O, PixelBuffer>) {
      availableOutputBufferCount = 0;
      availableOutputBuffers.clear();
    } else {
      availableOutputBuffers.resize(availableOutputBufferCount);
    }
  }

  /**
   * Returns whether a sample time is greater or equal to the {@link setOutputStartTimeUs output
   * start time}, if set.
   *
   * <p>If this method returns false, the buffer will not be made available as an output buffer.
   *
   * @param timeUs The buffer time, in microseconds.
   * @return Whether the buffer time is greater or equal to the output start time, or {@code true}
   *     if the output start time is not set.
   */
  bool isAtLeastOutputStartTimeUs(const int64_t timeUs) {
    std::unique_lock<std::mutex> lock(pending_lock_);
    return outputStartTimeUs == Definitions::kTimeUnset || timeUs >= outputStartTimeUs;
  }

  /**
   * Releases an input buffer back to the MediaCodec.
   *
   * @param inputBuffer The input buffer being released.
   */
  void releaseInputBuffer(std::shared_ptr<I> inputBuffer) {
    std::unique_lock<std::mutex> lock(pending_lock_);
    releaseInputBufferInternal(std::move(inputBuffer));
    maybeNotifyProcessLoop();
  }

  /**
   * Releases an output buffer back to the MediaCodec.
   *
   * @param outputBuffer The output buffer being released.
   */
  void releaseOutputBuffer(std::shared_ptr<O> outputBuffer) {
    std::unique_lock<std::mutex> lock(pending_lock_);
    releaseOutputBufferInternal(std::move(outputBuffer));
    maybeNotifyProcessLoop();
  }

  /** Creates a new input buffer. */
  virtual std::shared_ptr<I> createInputBuffer() = 0;

  /** Creates a new output buffer. */
  virtual std::shared_ptr<O> createOutputBuffer() = 0;

  /**
   * Processes the {@code inputBuffer} and stores any codec output in {@code outputBuffer}.
   *
   * @param inputBuffer The buffer to process.
   * @param outputBuffer The output buffer to store processed data. The output buffer will not be
   *     made available to dequeue if its {@link DecodedBuffer#timeUs} is not {@linkplain
   *     #isAtLeastOutputStartTimeUs at least the output start time} or when it's marked with
   *     {@link DecodedBuffer#shouldBeSkipped}. The output buffer may not have been populated in
   *     these cases.
   * @param reset Whether the MediaCodec must be reset before decoding or encoding.
   * @return A MediaCodec error if an error occurred, or std::nullopt if decoding or encoding
   *     was successful.
   */
  virtual std::optional<Error>
  decodeBuffer(const std::shared_ptr<I> &inputBuffer, const std::shared_ptr<O> &outputBuffer, bool reset) = 0;

  virtual void onRelease() {
    // Do nothing
  }

  std::shared_ptr<O> dequeueAvailableOutputBuffer() {
    std::unique_lock<std::mutex> lock(pending_lock_);
    if constexpr (std::is_same_v<O, PixelBuffer>) {
      return createOutputBuffer();
    } else {
      if (availableOutputBufferCount > 0) {
        return dequeueAvailableOutputBufferInternal();
      }
      return nullptr;
    }
  }

  void queueOutputBuffer(const std::shared_ptr<O> &outputBuffer) {
    std::unique_lock<std::mutex> lock(pending_lock_);
    if (outputBuffer) {
      queueOutputBufferInternal(outputBuffer);
    }
  }

private:
  void maybeNotifyError() {
    if (error != std::nullopt) {
      MINILOG_ERROR("error: {}", error->toString());
    }
  }

  /**
   * Notifies the process loop if there exists a queued input buffer and an available output buffer
   * to process into.
   *
   * <p>Should only be called whilst synchronized on the lock object.
   */
  void maybeNotifyProcessLoop() const {
    if (canProcessBuffer()) {
      notify_cv_.notify_all();
    }
  }

  void run() {
    while (process()) {
      // Do nothing.
    }
  }

  bool process() {
    std::shared_ptr<I> inputBuffer;
    std::shared_ptr<O> outputBuffer;
    bool resetMediaCodec;

    {
      std::unique_lock<std::mutex> lock(pending_lock_);
      while (!released && !canProcessBuffer()) {
        notify_cv_.wait(lock);
      }
      if (released) {
        return false;
      }
      inputBuffer = queuedInputBuffers.front();
      queuedInputBuffers.pop_front();
      if constexpr (std::is_same_v<O, PixelBuffer>) {
        outputBuffer = createOutputBuffer();
        if (outputBuffer == nullptr) {
          // Put the input back at the front: no output slot could be allocated, so nothing was
          // consumed. The caller will be notified by the next process loop.
          queuedInputBuffers.push_front(std::move(inputBuffer));
          return false;
        }
      } else {
        outputBuffer = dequeueAvailableOutputBufferInternal();
      }
      resetMediaCodec = flushed;
      flushed = false;
    }

    if (inputBuffer->isEndOfStream()) {
      simple_decoder_detail::markEndOfStream(*outputBuffer);
    } else {
      simple_decoder_detail::setTimeUs(*outputBuffer, inputBuffer->timeUs());
      if (inputBuffer->isFirstSample()) {
        simple_decoder_detail::markFirstSample(*outputBuffer);
      }
      if (!isAtLeastOutputStartTimeUs(inputBuffer->timeUs())) {
        simple_decoder_detail::markSkipped(*outputBuffer);
      }
      auto result = decodeBuffer(inputBuffer, outputBuffer, resetMediaCodec);
      if (result != std::nullopt) {
        std::unique_lock<std::mutex> lock(pending_lock_);
        error = result;
        return false;
      }
    }

    // The output buffer must be released *after* the lock is dropped: releasing it calls back into
    // recycleBuffer() -> releaseOutputBuffer(), which takes pending_lock_ again. Releasing it while
    // holding the lock deadlocked the decoder thread (std::mutex throws in Debug, the wait hangs in
    // Release), which is what made a flushed VP9 stream take ten seconds to tear down.
    bool releaseOutput = false;
    {
      std::unique_lock<std::mutex> lock(pending_lock_);
      if (flushed) {
        releaseOutput = true;
      } else if (simple_decoder_detail::shouldSkip(*outputBuffer)) {
        skippedOutputBufferCount++;
        releaseOutput = true;
      } else {
        simple_decoder_detail::setSkippedOutputBufferCount(*outputBuffer, skippedOutputBufferCount);
        skippedOutputBufferCount = 0;
        queueOutputBufferInternal(outputBuffer);
      }
    }
    if (releaseOutput) {
      simple_decoder_detail::releaseOutput(*outputBuffer);
      outputBuffer = nullptr;
    }
    // Make the input buffer available again and service a pending end-of-stream request under the
    // lock: flush(), signalEndOfInputStream() and the renderer's releases mutate the same pools from
    // another thread. Releasing the buffer without the lock moved a shared_ptr while flush() was
    // iterating the pool, which corrupted the control block and crashed inside
    // _Sp_counted_base::_M_release during a seek storm.
    {
      std::unique_lock<std::mutex> lock(pending_lock_);
      releaseInputBufferInternal(inputBuffer);
      if (requestEof && availableInputBufferCount != 0) {
        requestEof = false;
        auto buffer = availableInputBuffers[--availableInputBufferCount];
        buffer->clear();
        buffer->setFlags(AVBufferFlags::kEndOfStream);
        queuedInputBuffers.push_back(buffer);
      }
    }

    return true;
  }

  [[nodiscard]] bool canProcessBuffer() const {
    if constexpr (std::is_same_v<O, PixelBuffer>) {
      return !queuedInputBuffers.empty();
    }
    return !queuedInputBuffers.empty() && availableOutputBufferCount > 0;
  }

  std::shared_ptr<O> dequeueAvailableOutputBufferInternal() {
    if constexpr (std::is_same_v<O, PixelBuffer>) {
      return createOutputBuffer();
    } else {
      return availableOutputBuffers[--availableOutputBufferCount];
    }
  }

  void queueOutputBufferInternal(std::shared_ptr<O> outputBuffer) {
    queuedOutputBuffers.push_back(std::move(outputBuffer));
  }

  void releaseInputBufferInternal(std::shared_ptr<I> inputBuffer) {
    inputBuffer->clear();
    availableInputBuffers[availableInputBufferCount++] = std::move(inputBuffer);
  }

  void releaseOutputBufferInternal(std::shared_ptr<O> outputBuffer) {
    if constexpr (std::is_same_v<O, PixelBuffer>) {
      // Dropping the last reference is the release; there is no reusable slot to push back.
      static_cast<void>(outputBuffer);
    } else {
      outputBuffer->clear();
      availableOutputBuffers[availableOutputBufferCount++] = std::move(outputBuffer);
    }
  }
};

} // namespace coral

#endif //CORAL_CODEC_SIMPLE_DECODER_H
