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

#include <coral/executor/MediaExecutorMetrics.h>

#include <sstream>

namespace coral {
namespace {

[[nodiscard]] std::string laneName(const MediaTaskLane lane) { return convertToText(lane); }

} // namespace anonymous

std::string MediaExecutorMetricsSnapshot::toJson() const {
  std::ostringstream out;
  out << "{";
  out << "\"executor\":\"" << executorName << "\",";
  out << "\"capturedEpochMs\":" << capturedEpochMs << ",";

  out << "\"admission\":{"
      << "\"submitted\":" << submitted << ","
      << "\"accepted\":" << accepted << ","
      << "\"merged\":" << merged << ","
      << "\"callerRuns\":" << callerRuns << ","
      << "\"persisted\":" << persisted << ","
      << "\"rejected\":" << rejected << "},";

  out << "\"execution\":{"
      << "\"started\":" << started << ","
      << "\"completed\":" << completed << ","
      << "\"failed\":" << failed << ","
      << "\"cancelled\":" << cancelled << ","
      << "\"timedOut\":" << timedOut << ","
      << "\"retried\":" << retried << ","
      << "\"deadLettered\":" << deadLettered << ","
      << "\"recovered\":" << recovered << ","
      << "\"spilled\":" << spilled << "},";

  out << "\"gauges\":{"
      << "\"queueDepth\":" << queueDepth << ","
      << "\"queueCapacity\":" << queueCapacity << ","
      << "\"running\":" << running << ","
      << "\"subprocesses\":" << subprocesses << ","
      << "\"oldestWaitMs\":" << oldestWaitMs << "},";

  out << "\"latency\":{"
      << "\"averageQueueWaitMs\":" << averageQueueWaitMs << ","
      << "\"p95QueueWaitMs\":" << p95QueueWaitMs << ","
      << "\"averageExecutionMs\":" << averageExecutionMs << ","
      << "\"p95ExecutionMs\":" << p95ExecutionMs << ","
      << "\"rejectionRate\":" << rejectionRate << ","
      << "\"timeoutRate\":" << timeoutRate << "},";

  out << "\"resources\":{"
      << "\"memoryBytes\":" << resources.memoryBytes << ","
      << "\"memoryLimit\":" << resources.memoryLimit << ","
      << "\"tempDiskBytes\":" << resources.tempDiskBytes << ","
      << "\"tempDiskLimit\":" << resources.tempDiskLimit << ","
      << "\"gpuUnits\":" << resources.gpuUnits << ","
      << "\"gpuLimit\":" << resources.gpuLimit << ","
      << "\"processSlots\":" << resources.processSlots << ","
      << "\"processLimit\":" << resources.processLimit << "},";

  out << "\"lanes\":[";
  for (std::size_t index = 0; index < lanes.size(); ++index) {
    const MediaLaneMetrics& lane = lanes[index];
    if (index > 0) {
      out << ",";
    }
    out << "{"
        << "\"lane\":\"" << laneName(static_cast<MediaTaskLane>(index)) << "\","
        << "\"threads\":" << lane.threadCount << ","
        << "\"coreThreads\":" << lane.coreThreads << ","
        << "\"maxThreads\":" << lane.maxThreads << ","
        << "\"active\":" << lane.activeThreads << ","
        << "\"idle\":" << lane.idleThreads << ","
        << "\"queueDepth\":" << lane.queueDepth << ","
        << "\"queueCapacity\":" << lane.queueCapacity << ","
        << "\"oldestWaitMs\":" << lane.oldestWaitMs << ","
        << "\"submitted\":" << lane.submitted << ","
        << "\"started\":" << lane.started << ","
        << "\"completed\":" << lane.completed << ","
        << "\"failed\":" << lane.failed << ","
        << "\"cancelled\":" << lane.cancelled << ","
        << "\"timedOut\":" << lane.timedOut << ","
        << "\"retried\":" << lane.retried << ","
        << "\"rejected\":" << lane.rejected << ","
        << "\"deduplicated\":" << lane.deduplicated << ","
        << "\"averageQueueWaitMs\":" << lane.averageQueueWaitMs << ","
        << "\"p95QueueWaitMs\":" << lane.p95QueueWaitMs << ","
        << "\"averageExecutionMs\":" << lane.averageExecutionMs << ","
        << "\"p95ExecutionMs\":" << lane.p95ExecutionMs << "}";
  }
  out << "]";
  out << "}";
  return out.str();
}

std::string MediaExecutorMetricsSnapshot::toString() const {
  std::ostringstream out;
  out << "executor=" << executorName << " submitted=" << submitted << " accepted=" << accepted << " merged=" << merged
      << " rejected=" << rejected << " started=" << started << " completed=" << completed << " failed=" << failed
      << " cancelled=" << cancelled << " timedOut=" << timedOut << " retried=" << retried << " queued=" << queueDepth
      << " running=" << running << " subprocesses=" << subprocesses << " queueWaitMs(avg/p95)=" << averageQueueWaitMs
      << "/" << p95QueueWaitMs << " execMs(avg/p95)=" << averageExecutionMs << "/" << p95ExecutionMs
      << " rejectedRate=" << rejectionRate << " timeoutRate=" << timeoutRate << " tempDisk=" << resources.tempDiskBytes
      << "/" << resources.tempDiskLimit << " gpu=" << resources.gpuUnits << "/" << resources.gpuLimit;
  return out.str();
}

} // namespace coral
