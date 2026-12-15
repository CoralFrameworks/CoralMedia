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

#include <coral/executor/MediaExecutorConfig.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <thread>

namespace coral {
namespace {

constexpr uint32_t kMaxThreadsPerLane = 512;
constexpr uint32_t kMaxQueueCapacity = 1000000;
constexpr uint64_t kMaxResourceBytes = 1ull << 50;
constexpr uint64_t kMaxTaskTempBytes = 1ull << 40;

[[nodiscard]] std::string jsonEscape(const std::string& text) {
  std::string escaped;
  escaped.reserve(text.size() + 8);
  for (const char value: text) {
    switch (value) {
      case '"':
        escaped.append("\\\"");
        break;
      case '\\':
        escaped.append("\\\\");
        break;
      case '\n':
        escaped.append("\\n");
        break;
      case '\r':
        escaped.append("\\r");
        break;
      case '\t':
        escaped.append("\\t");
        break;
      default:
        if (static_cast<unsigned char>(value) < 0x20) {
          char buffer[8] = {};
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(value));
          escaped.append(buffer);
        } else {
          escaped.push_back(value);
        }
        break;
    }
  }
  return escaped;
}

[[nodiscard]] std::string laneName(const std::size_t index) {
  if (index < kMediaTaskLaneCount) {
    return convertToText(static_cast<MediaTaskLane>(index));
  }
  return "lane-" + std::to_string(index);
}

template<typename T>
void appendChange(std::vector<std::string>& changes, const std::string& field, const T& before, const T& after) {
  if (!(before == after)) {
    std::ostringstream out;
    out << field << ": " << before << " -> " << after;
    changes.push_back(out.str());
  }
}

[[nodiscard]] bool validName(const std::string& name) {
  if (name.empty() || name.size() > 64) {
    return false;
  }
  for (const char value: name) {
    const auto character = static_cast<unsigned char>(value);
    if (std::isalnum(character) == 0 && value != '-' && value != '_' && value != '.') {
      return false;
    }
  }
  return name != "." && name != "..";
}

} // namespace anonymous

MediaExecutorConfig MediaExecutorConfig::defaults(const uint32_t hardwareConcurrency) {
  uint32_t cores = hardwareConcurrency;
  if (cores == 0) {
    cores = std::thread::hardware_concurrency();
    if (cores == 0) {
      cores = 4;
    }
  }
  cores = std::clamp<uint32_t>(cores, 1, 128);

  MediaExecutorConfig config;
  config.name = "coral-media";

  try {
    config.tempRoot = std::filesystem::temp_directory_path() / "coral-media";
  } catch (...) {
    config.tempRoot = std::filesystem::path("coral-media-tmp");
  }

  config.lanes.assign(kMediaTaskLaneCount, MediaLaneConfig{});
  {
    MediaLaneConfig& compute = config.lanes[static_cast<std::size_t>(MediaTaskLane::kCompute)];
    compute.coreThreads = std::max<uint32_t>(1, cores > 1 ? cores - 1 : 1);
    compute.maxThreads = std::max<uint32_t>(compute.coreThreads, cores);
    compute.queueCapacity = 512;
    compute.keepAlive = std::chrono::milliseconds(30000);
    compute.rejectPolicy = MediaRejectPolicy::kAbort;
    compute.workerPriority = MediaWorkerPriority::kNormal;
  }
  {
    MediaLaneConfig& io = config.lanes[static_cast<std::size_t>(MediaTaskLane::kIo)];
    io.coreThreads = std::min<uint32_t>(4, std::max<uint32_t>(2, cores / 2));
    io.maxThreads = std::max<uint32_t>(io.coreThreads, cores * 3);
    io.queueCapacity = 2048;
    io.keepAlive = std::chrono::milliseconds(30000);
    io.rejectPolicy = MediaRejectPolicy::kRetryLater;
    io.workerPriority = MediaWorkerPriority::kBackground;
  }
  {
    MediaLaneConfig& gpu = config.lanes[static_cast<std::size_t>(MediaTaskLane::kGpu)];
    gpu.coreThreads = 1;
    gpu.maxThreads = std::max<uint32_t>(2, std::min<uint32_t>(4, cores / 2));
    gpu.queueCapacity = 128;
    gpu.keepAlive = std::chrono::milliseconds(60000);
    gpu.rejectPolicy = MediaRejectPolicy::kRetryLater;
    gpu.workerPriority = MediaWorkerPriority::kDisplay;
  }
  {
    MediaLaneConfig& process = config.lanes[static_cast<std::size_t>(MediaTaskLane::kProcess)];
    process.coreThreads = 1;
    process.maxThreads = 2;
    process.queueCapacity = 64;
    process.keepAlive = std::chrono::milliseconds(60000);
    process.rejectPolicy = MediaRejectPolicy::kAbort;
    process.workerPriority = MediaWorkerPriority::kNormal;
  }

  config.resources.gpuDevices = std::max<uint32_t>(1, cores / 8);
  config.resources.processSlots = 2;
  config.resources.memoryBytes = 4ull * 1024 * 1024 * 1024;
  config.resources.tempDiskBytes = 20ull * 1024 * 1024 * 1024;

  config.defaultTenantQuota.tenantId = "*";
  config.defaultTenantQuota.maxQueued = 1024;
  config.defaultTenantQuota.maxRunning = 32;
  config.defaultTenantQuota.submissionsPerSecond = 0.0;
  config.defaultTenantQuota.burst = 64;
  config.defaultTenantQuota.maxQueuedBytes = 0;

  config.schedulerTick = std::chrono::milliseconds(20);
  config.orphanSweepAge = std::chrono::hours(24);
  config.defaultTaskTempDiskBytes = 512ull * 1024 * 1024;
  config.sweepOrphansOnStart = true;
  config.deadLetterCapacity = 256;
  config.auditHistoryCapacity = 32;

  return config;
}

std::vector<std::string> MediaExecutorConfig::validate() const {
  std::vector<std::string> problems;

  if (!validName(name)) {
    problems.emplace_back("name must be 1-64 characters of [A-Za-z0-9._-]");
  }
  if (tempRoot.empty()) {
    problems.emplace_back("tempRoot must not be empty");
  }
  if (lanes.size() != kMediaTaskLaneCount) {
    problems.emplace_back("lanes must contain exactly " + std::to_string(kMediaTaskLaneCount) + " entries");
  }

  for (std::size_t index = 0; index < lanes.size(); ++index) {
    const MediaLaneConfig& laneConfig = lanes[index];
    const std::string prefix = "lanes[" + laneName(index) + "]";
    if (laneConfig.coreThreads == 0) {
      problems.emplace_back(prefix + ".coreThreads must be at least 1");
    }
    if (laneConfig.maxThreads < laneConfig.coreThreads) {
      problems.emplace_back(prefix + ".maxThreads must be at least coreThreads");
    }
    if (laneConfig.maxThreads > kMaxThreadsPerLane) {
      problems.emplace_back(prefix + ".maxThreads must not exceed " + std::to_string(kMaxThreadsPerLane));
    }
    if (laneConfig.queueCapacity == 0 || laneConfig.queueCapacity > kMaxQueueCapacity) {
      problems.emplace_back(prefix + ".queueCapacity must be in [1, " + std::to_string(kMaxQueueCapacity) + "]");
    }
    if (laneConfig.keepAlive.count() < 0 || laneConfig.keepAlive > std::chrono::hours(1)) {
      problems.emplace_back(prefix + ".keepAlive must be in [0, 1h]");
    }
    if (!(laneConfig.queueHighWatermark >= 0.0 && laneConfig.queueHighWatermark <= 1.0)) {
      problems.emplace_back(prefix + ".queueHighWatermark must be in [0, 1]");
    }
  }

  if (resources.memoryBytes == 0 || resources.memoryBytes > kMaxResourceBytes) {
    problems.emplace_back("resources.memoryBytes must be in [1, 1 TiB]");
  }
  if (resources.tempDiskBytes == 0 || resources.tempDiskBytes > kMaxResourceBytes) {
    problems.emplace_back("resources.tempDiskBytes must be in [1, 1 TiB]");
  }
  if (resources.gpuDevices > 256) {
    problems.emplace_back("resources.gpuDevices must not exceed 256");
  }
  if (resources.processSlots > 4096) {
    problems.emplace_back("resources.processSlots must not exceed 4096");
  }

  const auto& pressure = backpressure;
  if (!(pressure.queueHighWatermark > 0.0 && pressure.queueHighWatermark <= 1.0)) {
    problems.emplace_back("backpressure.queueHighWatermark must be in (0, 1]");
  }
  if (!(pressure.queueLowWatermark >= 0.0 && pressure.queueLowWatermark < pressure.queueHighWatermark)) {
    problems.emplace_back("backpressure.queueLowWatermark must be in [0, queueHighWatermark)");
  }
  if (pressure.maxQueueWait.count() < 0) {
    problems.emplace_back("backpressure.maxQueueWait must not be negative");
  }
  if (!(pressure.maxRejectionRate >= 0.0 && pressure.maxRejectionRate <= 1.0)) {
    problems.emplace_back("backpressure.maxRejectionRate must be in [0, 1]");
  }
  if (!(pressure.maxTimeoutRate >= 0.0 && pressure.maxTimeoutRate <= 1.0)) {
    problems.emplace_back("backpressure.maxTimeoutRate must be in [0, 1]");
  }
  if (!(pressure.resourceHighWatermark >= 0.0 && pressure.resourceHighWatermark <= 1.0)) {
    problems.emplace_back("backpressure.resourceHighWatermark must be in [0, 1]");
  }
  if (pressure.alertWindow.count() <= 0) {
    problems.emplace_back("backpressure.alertWindow must be positive");
  }

  if (shutdown.gracePeriod.count() < 0) {
    problems.emplace_back("shutdown.gracePeriod must not be negative");
  }
  if (shutdown.forceKillTimeout.count() < 0) {
    problems.emplace_back("shutdown.forceKillTimeout must not be negative");
  }

  if (circuitBreaker.failureThreshold == 0) {
    problems.emplace_back("circuitBreaker.failureThreshold must be at least 1");
  }
  if (circuitBreaker.openDuration.count() < 0) {
    problems.emplace_back("circuitBreaker.openDuration must not be negative");
  }
  if (circuitBreaker.halfOpenTrials == 0) {
    problems.emplace_back("circuitBreaker.halfOpenTrials must be at least 1");
  }

  if (defaultQueueTimeout.count() < 0) {
    problems.emplace_back("defaultQueueTimeout must not be negative");
  }
  if (defaultExecutionTimeout.count() < 0) {
    problems.emplace_back("defaultExecutionTimeout must not be negative");
  }

  const auto validateRetry = [&problems](const MediaRetryPolicy& retry, const std::string& prefix) {
    if (retry.maxAttempts == 0 || retry.maxAttempts > 64) {
      problems.emplace_back(prefix + ".maxAttempts must be in [1, 64]");
    }
    if (retry.initialBackoff.count() < 0 || retry.maxBackoff.count() < 0) {
      problems.emplace_back(prefix + " backoff must not be negative");
    }
    if (retry.maxBackoff < retry.initialBackoff) {
      problems.emplace_back(prefix + ".maxBackoff is smaller than initialBackoff");
    }
    if (retry.backoffMultiplier < 1.0) {
      problems.emplace_back(prefix + ".backoffMultiplier must be at least 1");
    }
    if (!(retry.jitterRatio >= 0.0 && retry.jitterRatio <= 1.0)) {
      problems.emplace_back(prefix + ".jitterRatio must be in [0, 1]");
    }
  };
  validateRetry(defaultRetry, "defaultRetry");
  for (std::size_t index = 0; index < typePolicies.size(); ++index) {
    const MediaTypePolicy& policy = typePolicies[index];
    const std::string prefix = "typePolicies[" + std::to_string(index) + "]";
    if (policy.queueTimeout.count() < 0 || policy.executionTimeout.count() < 0) {
      problems.emplace_back(prefix + " timeouts must not be negative");
    }
    validateRetry(policy.retry, prefix + ".retry");
  }

  if (schedulerTick.count() <= 0 || schedulerTick > std::chrono::minutes(1)) {
    problems.emplace_back("schedulerTick must be in (0, 60s]");
  }
  if (orphanSweepAge.count() < 0) {
    problems.emplace_back("orphanSweepAge must not be negative");
  }
  if (defaultTaskTempDiskBytes == 0 || defaultTaskTempDiskBytes > kMaxTaskTempBytes) {
    problems.emplace_back("defaultTaskTempDiskBytes must be in [1, 1 TiB]");
  } else if (defaultTaskTempDiskBytes > resources.tempDiskBytes) {
    problems.emplace_back("defaultTaskTempDiskBytes exceeds resources.tempDiskBytes");
  }
  if (deadLetterCapacity == 0 || deadLetterCapacity > 65536) {
    problems.emplace_back("deadLetterCapacity must be in [1, 65536]");
  }
  if (auditHistoryCapacity == 0 || auditHistoryCapacity > 1024) {
    problems.emplace_back("auditHistoryCapacity must be in [1, 1024]");
  }

  const auto validateQuota = [&problems](const MediaTenantQuota& quota, const std::string& prefix) {
    if (quota.maxQueued == 0) {
      problems.emplace_back(prefix + ".maxQueued must be at least 1");
    }
    if (quota.maxRunning == 0) {
      problems.emplace_back(prefix + ".maxRunning must be at least 1");
    }
    if (quota.submissionsPerSecond < 0.0) {
      problems.emplace_back(prefix + ".submissionsPerSecond must not be negative");
    }
    if (quota.submissionsPerSecond > 0.0 && quota.burst == 0) {
      problems.emplace_back(prefix + ".burst must be at least 1 when a rate limit is enabled");
    }
  };
  validateQuota(defaultTenantQuota, "defaultTenantQuota");
  for (std::size_t index = 0; index < tenantQuotas.size(); ++index) {
    validateQuota(tenantQuotas[index], "tenantQuotas[" + std::to_string(index) + "]");
  }

  return problems;
}

MediaLaneConfig& MediaExecutorConfig::lane(const MediaTaskLane target) {
  const auto index = static_cast<std::size_t>(target);
  if (lanes.size() <= index) {
    lanes.resize(kMediaTaskLaneCount);
  }
  return lanes[index];
}

const MediaLaneConfig& MediaExecutorConfig::lane(const MediaTaskLane target) const {
  const auto index = static_cast<std::size_t>(target);
  static const MediaLaneConfig kFallback;
  if (index >= lanes.size()) {
    return kFallback;
  }
  return lanes[index];
}

MediaTenantQuota MediaExecutorConfig::quotaFor(const std::string& tenantId) const {
  for (const MediaTenantQuota& quota: tenantQuotas) {
    if (quota.tenantId == tenantId || (tenantId.empty() && quota.tenantId == "*")) {
      return quota;
    }
  }
  return defaultTenantQuota;
}

std::vector<std::string> MediaExecutorConfig::describeDifference(const MediaExecutorConfig& previous) const {
  std::vector<std::string> changes;
  appendChange(changes, "name", previous.name, name);
  appendChange(changes, "tempRoot", previous.tempRoot.string(), tempRoot.string());

  const std::size_t laneCount = std::max(previous.lanes.size(), lanes.size());
  for (std::size_t index = 0; index < laneCount; ++index) {
    const std::string prefix = "lanes[" + laneName(index) + "]";
    const MediaLaneConfig before = index < previous.lanes.size() ? previous.lanes[index] : MediaLaneConfig{};
    const MediaLaneConfig after = index < lanes.size() ? lanes[index] : MediaLaneConfig{};
    appendChange(changes, prefix + ".coreThreads", before.coreThreads, after.coreThreads);
    appendChange(changes, prefix + ".maxThreads", before.maxThreads, after.maxThreads);
    appendChange(changes, prefix + ".queueCapacity", before.queueCapacity, after.queueCapacity);
    appendChange(changes, prefix + ".keepAliveMs", before.keepAlive.count(), after.keepAlive.count());
    appendChange(changes, prefix + ".rejectPolicy", std::string(convertToText(before.rejectPolicy)),
            std::string(convertToText(after.rejectPolicy)));
    appendChange(changes, prefix + ".queueHighWatermark", before.queueHighWatermark, after.queueHighWatermark);
  }

  appendChange(changes, "resources.gpuDevices", previous.resources.gpuDevices, resources.gpuDevices);
  appendChange(changes, "resources.processSlots", previous.resources.processSlots, resources.processSlots);
  appendChange(changes, "resources.memoryBytes", previous.resources.memoryBytes, resources.memoryBytes);
  appendChange(changes, "resources.tempDiskBytes", previous.resources.tempDiskBytes, resources.tempDiskBytes);

  appendChange(changes, "backpressure.queueHighWatermark", previous.backpressure.queueHighWatermark,
          backpressure.queueHighWatermark);
  appendChange(changes, "backpressure.maxQueueWaitMs", previous.backpressure.maxQueueWait.count(),
          backpressure.maxQueueWait.count());
  appendChange(changes, "shutdown.gracePeriodMs", previous.shutdown.gracePeriod.count(), shutdown.gracePeriod.count());
  appendChange(changes, "schedulerTickMs", previous.schedulerTick.count(), schedulerTick.count());
  appendChange(changes, "defaultQueueTimeoutMs", previous.defaultQueueTimeout.count(), defaultQueueTimeout.count());
  appendChange(changes, "defaultExecutionTimeoutMs", previous.defaultExecutionTimeout.count(),
          defaultExecutionTimeout.count());
  appendChange(changes, "typePolicyCount", previous.typePolicies.size(), typePolicies.size());
  appendChange(changes, "defaultTenantQuota.maxRunning", previous.defaultTenantQuota.maxRunning,
          defaultTenantQuota.maxRunning);
  appendChange(changes, "defaultTenantQuota.maxQueued", previous.defaultTenantQuota.maxQueued,
          defaultTenantQuota.maxQueued);
  appendChange(changes, "tenantQuotaCount", previous.tenantQuotas.size(), tenantQuotas.size());
  appendChange(changes, "journalPath", previous.journalPath.string(), journalPath.string());
  appendChange(changes, "deadLetterCapacity", previous.deadLetterCapacity, deadLetterCapacity);

  if (changes.empty()) {
    changes.emplace_back("no changes");
  }
  return changes;
}

std::string MediaExecutorConfig::summary() const {
  std::ostringstream out;
  out << "executor=" << name << " tempRoot=" << tempRoot.string();
  for (std::size_t index = 0; index < lanes.size(); ++index) {
    const MediaLaneConfig& laneConfig = lanes[index];
    out << " " << laneName(index) << "=" << laneConfig.coreThreads << "/" << laneConfig.maxThreads << "/"
        << laneConfig.queueCapacity;
  }
  out << " gpu=" << resources.gpuDevices << " processes=" << resources.processSlots
      << " memory=" << resources.memoryBytes << " tempDisk=" << resources.tempDiskBytes;
  return out.str();
}

std::string MediaExecutorConfig::toJson() const {
  std::ostringstream out;
  out << "{";
  out << "\"name\":\"" << jsonEscape(name) << "\",";
  out << "\"tempRoot\":\"" << jsonEscape(tempRoot.string()) << "\",";
  out << "\"lanes\":[";
  for (std::size_t index = 0; index < lanes.size(); ++index) {
    const MediaLaneConfig& laneConfig = lanes[index];
    if (index > 0) {
      out << ",";
    }
    out << "{"
        << "\"lane\":\"" << laneName(index) << "\","
        << "\"coreThreads\":" << laneConfig.coreThreads << ","
        << "\"maxThreads\":" << laneConfig.maxThreads << ","
        << "\"queueCapacity\":" << laneConfig.queueCapacity << ","
        << "\"keepAliveMs\":" << laneConfig.keepAlive.count() << ","
        << "\"rejectPolicy\":\"" << convertToText(laneConfig.rejectPolicy) << "\""
        << "}";
  }
  out << "],";
  out << "\"resources\":{"
      << "\"gpuDevices\":" << resources.gpuDevices << ","
      << "\"processSlots\":" << resources.processSlots << ","
      << "\"memoryBytes\":" << resources.memoryBytes << ","
      << "\"tempDiskBytes\":" << resources.tempDiskBytes << "},";
  out << "\"backpressure\":{"
      << "\"queueHighWatermark\":" << backpressure.queueHighWatermark << ","
      << "\"queueLowWatermark\":" << backpressure.queueLowWatermark << ","
      << "\"maxQueueWaitMs\":" << backpressure.maxQueueWait.count() << ","
      << "\"maxRejectionRate\":" << backpressure.maxRejectionRate << ","
      << "\"maxTimeoutRate\":" << backpressure.maxTimeoutRate << "},";
  out << "\"shutdown\":{"
      << "\"gracePeriodMs\":" << shutdown.gracePeriod.count() << ","
      << "\"forceKillTimeoutMs\":" << shutdown.forceKillTimeout.count() << "},";
  out << "\"circuitBreaker\":{"
      << "\"enabled\":" << (circuitBreaker.enabled ? "true" : "false") << ","
      << "\"failureThreshold\":" << circuitBreaker.failureThreshold << ","
      << "\"openDurationMs\":" << circuitBreaker.openDuration.count() << "},";
  out << "\"defaultTenantQuota\":{"
      << "\"maxQueued\":" << defaultTenantQuota.maxQueued << ","
      << "\"maxRunning\":" << defaultTenantQuota.maxRunning << ","
      << "\"submissionsPerSecond\":" << defaultTenantQuota.submissionsPerSecond << ","
      << "\"burst\":" << defaultTenantQuota.burst << "},";
  out << "\"schedulerTickMs\":" << schedulerTick.count() << ",";
  out << "\"defaults\":{"
      << "\"queueTimeoutMs\":" << defaultQueueTimeout.count() << ","
      << "\"executionTimeoutMs\":" << defaultExecutionTimeout.count() << ","
      << "\"retryMaxAttempts\":" << defaultRetry.maxAttempts << "},";
  out << "\"typePolicies\":[";
  for (std::size_t index = 0; index < typePolicies.size(); ++index) {
    const MediaTypePolicy& policy = typePolicies[index];
    if (index > 0) {
      out << ",";
    }
    out << "{"
        << "\"type\":\"" << convertToText(policy.type) << "\","
        << "\"priority\":\"" << convertToText(policy.priority) << "\","
        << "\"queueTimeoutMs\":" << policy.queueTimeout.count() << ","
        << "\"executionTimeoutMs\":" << policy.executionTimeout.count() << ","
        << "\"retryMaxAttempts\":" << policy.retry.maxAttempts << "}";
  }
  out << "],";
  out << "\"deadLetterCapacity\":" << deadLetterCapacity << ",";
  out << "\"journalPath\":\"" << jsonEscape(journalPath.string()) << "\"";
  out << "}";
  return out.str();
}

} // namespace coral
