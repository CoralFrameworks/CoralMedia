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

#include <coral/executor/MediaTaskTypes.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

namespace coral {
namespace {

[[nodiscard]] uint64_t splitMix64(uint64_t value) noexcept {
  value += 0x9e3779b97f4a7c15ull;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

[[nodiscard]] bool tooLong(const std::string& value, const std::size_t limit) noexcept { return value.size() > limit; }

} // namespace anonymous

bool isTerminal(const MediaTaskState state) noexcept {
  switch (state) {
    case MediaTaskState::kSucceeded:
    case MediaTaskState::kFailed:
    case MediaTaskState::kCancelled:
    case MediaTaskState::kTimedOut:
    case MediaTaskState::kRejected:
      return true;
    case MediaTaskState::kCreated:
    case MediaTaskState::kQueued:
    case MediaTaskState::kDelayed:
    case MediaTaskState::kRunning:
    case MediaTaskState::kRetrying:
      return false;
  }
  return true;
}

const char* convertToText(const MediaTaskPriority priority) noexcept {
  switch (priority) {
    case MediaTaskPriority::kBackground:
      return "background";
    case MediaTaskPriority::kLow:
      return "low";
    case MediaTaskPriority::kNormal:
      return "normal";
    case MediaTaskPriority::kHigh:
      return "high";
    case MediaTaskPriority::kCritical:
      return "critical";
  }
  return "unknown";
}

const char* convertToText(const MediaTaskLane lane) noexcept {
  switch (lane) {
    case MediaTaskLane::kCompute:
      return "compute";
    case MediaTaskLane::kIo:
      return "io";
    case MediaTaskLane::kGpu:
      return "gpu";
    case MediaTaskLane::kProcess:
      return "process";
  }
  return "unknown";
}

const char* convertToText(const MediaTaskType type) noexcept {
  switch (type) {
    case MediaTaskType::kGeneric:
      return "generic";
    case MediaTaskType::kProbe:
      return "probe";
    case MediaTaskType::kDemux:
      return "demux";
    case MediaTaskType::kDecode:
      return "decode";
    case MediaTaskType::kEncode:
      return "encode";
    case MediaTaskType::kTranscode:
      return "transcode";
    case MediaTaskType::kRemux:
      return "remux";
    case MediaTaskType::kThumbnail:
      return "thumbnail";
    case MediaTaskType::kAudioProcess:
      return "audio-process";
    case MediaTaskType::kVideoProcess:
      return "video-process";
    case MediaTaskType::kUpload:
      return "upload";
    case MediaTaskType::kDownload:
      return "download";
    case MediaTaskType::kCallback:
      return "callback";
    case MediaTaskType::kMaintenance:
      return "maintenance";
  }
  return "unknown";
}

const char* convertToText(const MediaTaskState state) noexcept {
  switch (state) {
    case MediaTaskState::kCreated:
      return "created";
    case MediaTaskState::kQueued:
      return "queued";
    case MediaTaskState::kDelayed:
      return "delayed";
    case MediaTaskState::kRunning:
      return "running";
    case MediaTaskState::kRetrying:
      return "retrying";
    case MediaTaskState::kSucceeded:
      return "succeeded";
    case MediaTaskState::kFailed:
      return "failed";
    case MediaTaskState::kCancelled:
      return "cancelled";
    case MediaTaskState::kTimedOut:
      return "timed-out";
    case MediaTaskState::kRejected:
      return "rejected";
  }
  return "unknown";
}

const char* convertToText(const MediaCancelReason reason) noexcept {
  switch (reason) {
    case MediaCancelReason::kNone:
      return "none";
    case MediaCancelReason::kUserRequested:
      return "user";
    case MediaCancelReason::kTimeout:
      return "timeout";
    case MediaCancelReason::kQueueTimeout:
      return "queue-timeout";
    case MediaCancelReason::kShutdown:
      return "shutdown";
    case MediaCancelReason::kRejected:
      return "rejected";
    case MediaCancelReason::kDependencyFailed:
      return "dependency-failed";
    case MediaCancelReason::kQuotaExceeded:
      return "quota-exceeded";
  }
  return "unknown";
}

const char* convertToText(const MediaTaskErrorCode code) noexcept {
  switch (code) {
    case MediaTaskErrorCode::kNone:
      return "none";
    case MediaTaskErrorCode::kCancelled:
      return "cancelled";
    case MediaTaskErrorCode::kTimedOut:
      return "timed-out";
    case MediaTaskErrorCode::kQueueTimedOut:
      return "queue-timed-out";
    case MediaTaskErrorCode::kRejectedQueueFull:
      return "rejected-queue-full";
    case MediaTaskErrorCode::kRejectedShutdown:
      return "rejected-shutdown";
    case MediaTaskErrorCode::kRejectedTenantQuota:
      return "rejected-tenant-quota";
    case MediaTaskErrorCode::kRejectedRateLimited:
      return "rejected-rate-limited";
    case MediaTaskErrorCode::kRejectedCircuitOpen:
      return "rejected-circuit-open";
    case MediaTaskErrorCode::kResourceExhausted:
      return "resource-exhausted";
    case MediaTaskErrorCode::kInvalidArgument:
      return "invalid-argument";
    case MediaTaskErrorCode::kUnsupported:
      return "unsupported";
    case MediaTaskErrorCode::kTaskException:
      return "task-exception";
    case MediaTaskErrorCode::kSubprocessFailure:
      return "subprocess-failure";
    case MediaTaskErrorCode::kIoFailure:
      return "io-failure";
    case MediaTaskErrorCode::kDecodeFailure:
      return "decode-failure";
    case MediaTaskErrorCode::kEncodeFailure:
      return "encode-failure";
    case MediaTaskErrorCode::kInternal:
      return "internal";
    case MediaTaskErrorCode::kUnknown:
      return "unknown";
  }
  return "unknown";
}

const char* convertToText(const MediaRejectPolicy policy) noexcept {
  switch (policy) {
    case MediaRejectPolicy::kAbort:
      return "abort";
    case MediaRejectPolicy::kCallerRuns:
      return "caller-runs";
    case MediaRejectPolicy::kDiscardOldest:
      return "discard-oldest";
    case MediaRejectPolicy::kPersist:
      return "persist";
    case MediaRejectPolicy::kRetryLater:
      return "retry-later";
  }
  return "unknown";
}

const char* convertToText(const MediaShutdownMode mode) noexcept {
  switch (mode) {
    case MediaShutdownMode::kDrain:
      return "drain";
    case MediaShutdownMode::kCancelPending:
      return "cancel-pending";
    case MediaShutdownMode::kAbort:
      return "abort";
  }
  return "unknown";
}

const char* convertToText(const MediaSubmitOutcome outcome) noexcept {
  switch (outcome) {
    case MediaSubmitOutcome::kAccepted:
      return "accepted";
    case MediaSubmitOutcome::kMerged:
      return "merged";
    case MediaSubmitOutcome::kCallerRuns:
      return "caller-runs";
    case MediaSubmitOutcome::kPersisted:
      return "persisted";
    case MediaSubmitOutcome::kRejected:
      return "rejected";
  }
  return "unknown";
}

const char* convertToText(const MediaAlert alert) noexcept {
  switch (alert) {
    case MediaAlert::kQueueBacklog:
      return "queue-backlog";
    case MediaAlert::kRejectionRate:
      return "rejection-rate";
    case MediaAlert::kTimeoutRate:
      return "timeout-rate";
    case MediaAlert::kSubprocessCount:
      return "subprocess-count";
    case MediaAlert::kTempDiskUsage:
      return "temp-disk-usage";
    case MediaAlert::kCircuitOpen:
      return "circuit-open";
    case MediaAlert::kWorkerStarvation:
      return "worker-starvation";
  }
  return "unknown";
}

const char* convertToText(const MediaCircuitState state) noexcept {
  switch (state) {
    case MediaCircuitState::kClosed:
      return "closed";
    case MediaCircuitState::kOpen:
      return "open";
    case MediaCircuitState::kHalfOpen:
      return "half-open";
  }
  return "unknown";
}

MediaRetryPolicy MediaRetryPolicy::none() {
  MediaRetryPolicy policy;
  policy.maxAttempts = 1;
  return policy;
}

std::chrono::milliseconds MediaRetryPolicy::backoffForAttempt(const uint32_t attempt, const uint64_t jitterSeed) const {
  if (maxAttempts <= 1 || attempt == 0) {
    return std::chrono::milliseconds(0);
  }

  const double multiplier = backoffMultiplier < 1.0 ? 1.0 : backoffMultiplier;
  const double cap = std::max(0.0, static_cast<double>(maxBackoff.count()));
  double delay = std::max(0.0, static_cast<double>(initialBackoff.count()));
  for (uint32_t index = 1; index < attempt; ++index) {
    delay *= multiplier;
    if (delay >= cap) {
      delay = cap;
      break;
    }
  }
  delay = std::min(delay, cap);

  if (jitterRatio > 0.0 && delay > 0.0) {
    const double ratio = std::min(1.0, jitterRatio);
    const double noise = static_cast<double>(splitMix64(jitterSeed ^ attempt) >> 11) / static_cast<double>(1ull << 53);
    // Jitter only downward, so a caller that sized a timeout from `maxBackoff` is never surprised.
    delay *= 1.0 - ratio * noise;
  }
  return std::chrono::milliseconds(static_cast<int64_t>(std::llround(delay)));
}

MediaTaskSpec MediaTaskSpec::create(const MediaTaskType type) {
  MediaTaskSpec spec;
  spec.type = type;
  spec.priority = MediaTaskPriority::kNormal;
  spec.retry = MediaRetryPolicy::none();
  return spec;
}

MediaTaskSpec MediaTaskSpec::create(const MediaTaskType type, const MediaTaskPriority priority) {
  MediaTaskSpec spec = create(type);
  spec.priority = priority;
  return spec;
}

MediaTaskSpec& MediaTaskSpec::withTaskId(std::string id) {
  metadata.taskId = std::move(id);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withTenant(std::string tenantId) {
  metadata.tenantId = std::move(tenantId);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withUser(std::string userId) {
  metadata.userId = std::move(userId);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withTraceId(std::string traceId) {
  metadata.traceId = std::move(traceId);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withIdempotencyKey(std::string key) {
  metadata.idempotencyKey = std::move(key);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withDependencyKey(std::string key) {
  metadata.dependencyKey = std::move(key);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withResumeKey(std::string key) {
  metadata.resumeKey = std::move(key);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withBusinessTag(std::string tag) {
  metadata.businessTag = std::move(tag);
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withTag(std::string key, std::string value) {
  metadata.tags.emplace_back(std::move(key), std::move(value));
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withType(const MediaTaskType newType) {
  type = newType;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withPriority(const MediaTaskPriority newPriority) {
  priority = newPriority;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withLane(const MediaTaskLane newLane) {
  lane = newLane;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withQueueTimeout(const std::chrono::milliseconds timeout) {
  queueTimeout = timeout;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withExecutionTimeout(const std::chrono::milliseconds timeout) {
  executionTimeout = timeout;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withTotalTimeout(const std::chrono::milliseconds timeout) {
  totalTimeout = timeout;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withDelay(const std::chrono::milliseconds newDelay) {
  delay = newDelay;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withRetry(MediaRetryPolicy policy) {
  retry = policy;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withResources(MediaResourceRequest request) {
  resources = request;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withDeduplication(const bool enabled) {
  deduplicate = enabled;
  return *this;
}

MediaTaskSpec& MediaTaskSpec::withSurviveRestart(const bool enabled) {
  surviveRestart = enabled;
  return *this;
}

MediaTaskLane MediaTaskSpec::resolveLane() const noexcept {
  if (lane.has_value()) {
    return *lane;
  }
  switch (type) {
    case MediaTaskType::kUpload:
    case MediaTaskType::kDownload:
    case MediaTaskType::kCallback:
      return MediaTaskLane::kIo;
    case MediaTaskType::kThumbnail:
      return MediaTaskLane::kGpu;
    default:
      return MediaTaskLane::kCompute;
  }
}

bool MediaTaskSpec::validate(std::string* reason) const {
  const auto fail = [reason](std::string message) {
    if (reason != nullptr) {
      *reason = std::move(message);
    }
    return false;
  };

  if (tooLong(metadata.taskId, 128)) {
    return fail("taskId is longer than 128 bytes");
  }
  if (tooLong(metadata.tenantId, 128)) {
    return fail("tenantId is longer than 128 bytes");
  }
  if (tooLong(metadata.idempotencyKey, 256)) {
    return fail("idempotencyKey is longer than 256 bytes");
  }
  if (tooLong(metadata.traceId, 256)) {
    return fail("traceId is longer than 256 bytes");
  }
  if (queueTimeout.count() < 0) {
    return fail("queueTimeout must not be negative");
  }
  if (executionTimeout.count() < 0) {
    return fail("executionTimeout must not be negative");
  }
  if (totalTimeout.count() < 0) {
    return fail("totalTimeout must not be negative");
  }
  if (delay.count() < 0) {
    return fail("delay must not be negative");
  }
  if (totalTimeout.count() > 0) {
    if (executionTimeout.count() > totalTimeout.count()) {
      return fail("executionTimeout is larger than totalTimeout");
    }
    if (queueTimeout.count() > totalTimeout.count()) {
      return fail("queueTimeout is larger than totalTimeout");
    }
  }
  if (retry.maxAttempts == 0) {
    return fail("retry.maxAttempts must be at least 1");
  }
  if (retry.maxAttempts > 64) {
    return fail("retry.maxAttempts must not exceed 64");
  }
  if (retry.initialBackoff.count() < 0 || retry.maxBackoff.count() < 0) {
    return fail("retry backoff must not be negative");
  }
  if (retry.maxBackoff < retry.initialBackoff) {
    return fail("retry.maxBackoff is smaller than retry.initialBackoff");
  }
  if (retry.backoffMultiplier < 1.0) {
    return fail("retry.backoffMultiplier must be at least 1");
  }
  if (!(retry.jitterRatio >= 0.0 && retry.jitterRatio <= 1.0)) {
    return fail("retry.jitterRatio must be in [0, 1]");
  }
  if (resources.cpuWeight == 0 || resources.cpuWeight > 1024) {
    return fail("resources.cpuWeight must be in [1, 1024]");
  }
  if (resources.gpuUnits > 128) {
    return fail("resources.gpuUnits must not exceed 128");
  }
  if (resources.processSlots > 1024) {
    return fail("resources.processSlots must not exceed 1024");
  }
  if (surviveRestart && metadata.resumeKey.empty()) {
    return fail("surviveRestart requires a resumeKey");
  }
  return true;
}

std::string MediaTaskError::toString() const {
  std::ostringstream out;
  out << "{ code=" << convertToText(code) << ", domain=\"" << domain << "\""
      << ", message=\"" << message << "\""
      << ", nativeCode=" << nativeCode << ", retryable=" << (retryable ? "true" : "false") << " }";
  return out.str();
}

MediaTaskError MediaTaskError::cancelled(const MediaCancelReason reason) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kCancelled;
  error.domain = "executor";
  error.message = std::string("cancelled: ") + convertToText(reason);
  error.retryable = false;
  return error;
}

MediaTaskError MediaTaskError::timedOut(const std::chrono::milliseconds limit) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kTimedOut;
  error.domain = "executor";
  error.message = "execution timed out after " + std::to_string(limit.count()) + "ms";
  error.retryable = false;
  return error;
}

MediaTaskError MediaTaskError::queueTimedOut(const std::chrono::milliseconds limit) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kQueueTimedOut;
  error.domain = "executor";
  error.message = "queue timed out after " + std::to_string(limit.count()) + "ms";
  error.retryable = false;
  return error;
}

MediaTaskError MediaTaskError::rejected(const MediaTaskErrorCode code, std::string message) {
  MediaTaskError error;
  error.code = code;
  error.domain = "executor";
  error.message = std::move(message);
  error.retryable = false;
  return error;
}

MediaTaskError MediaTaskError::resourceExhausted(std::string message) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kResourceExhausted;
  error.domain = "executor";
  error.message = std::move(message);
  error.retryable = true;
  return error;
}

MediaTaskError MediaTaskError::invalidArgument(std::string message) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kInvalidArgument;
  error.domain = "executor";
  error.message = std::move(message);
  error.retryable = false;
  return error;
}

MediaTaskError MediaTaskError::subprocessFailed(std::string message, const int32_t nativeCode) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kSubprocessFailure;
  error.domain = "subprocess";
  error.message = std::move(message);
  error.nativeCode = nativeCode;
  error.retryable = true;
  return error;
}

MediaTaskError MediaTaskError::ioFailure(std::string message, const int32_t nativeCode, const bool retryable) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kIoFailure;
  error.domain = "io";
  error.message = std::move(message);
  error.nativeCode = nativeCode;
  error.retryable = retryable;
  return error;
}

MediaTaskError MediaTaskError::internal(std::string message) {
  MediaTaskError error;
  error.code = MediaTaskErrorCode::kInternal;
  error.domain = "executor";
  error.message = std::move(message);
  error.retryable = false;
  return error;
}

MediaTaskResult MediaTaskResult::success(const double progressValue) {
  MediaTaskResult result;
  result.state = MediaTaskState::kSucceeded;
  result.progress = progressValue < 0.0 ? 0.0 : (progressValue > 1.0 ? 1.0 : progressValue);
  return result;
}

MediaTaskResult MediaTaskResult::failure(MediaTaskError errorValue, const MediaTaskState state) {
  MediaTaskResult result;
  result.state = state;
  result.error = std::move(errorValue);
  return result;
}

} // namespace coral
