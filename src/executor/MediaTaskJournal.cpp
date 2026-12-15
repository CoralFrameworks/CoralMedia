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

#include <coral/executor/MediaTaskJournal.h>

#include <coral/core/task/Mutex.h>

#include <minilog/log.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace coral {
namespace {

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

[[nodiscard]] int hexValue(const char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  if (character >= 'A' && character <= 'F') {
    return character - 'A' + 10;
  }
  return -1;
}

[[nodiscard]] std::string jsonUnescape(const std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (std::size_t index = 0; index < text.size(); ++index) {
    const char value = text[index];
    if (value != '\\' || index + 1 >= text.size()) {
      result.push_back(value);
      continue;
    }
    const char escape = text[++index];
    switch (escape) {
      case '"':
        result.push_back('"');
        break;
      case '\\':
        result.push_back('\\');
        break;
      case '/':
        result.push_back('/');
        break;
      case 'b':
        result.push_back('\b');
        break;
      case 'f':
        result.push_back('\f');
        break;
      case 'n':
        result.push_back('\n');
        break;
      case 'r':
        result.push_back('\r');
        break;
      case 't':
        result.push_back('\t');
        break;
      case 'u': {
        if (index + 4 < text.size()) {
          const int digits[4] = { hexValue(text[index + 1]), hexValue(text[index + 2]), hexValue(text[index + 3]),
            hexValue(text[index + 4]) };
          if (digits[0] >= 0 && digits[1] >= 0 && digits[2] >= 0 && digits[3] >= 0) {
            const auto codePoint = static_cast<unsigned>(digits[0] << 12 | digits[1] << 8 | digits[2] << 4 | digits[3]);
            index += 4;
            if (codePoint < 0x80) {
              result.push_back(static_cast<char>(codePoint));
            } else if (codePoint < 0x800) {
              result.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
              result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
            } else {
              result.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
              result.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
              result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
            }
            break;
          }
        }
        result.push_back('u');
        break;
      }
      default:
        result.push_back(escape);
        break;
    }
  }
  return result;
}

using JsonFields = std::unordered_map<std::string, std::string>;

[[nodiscard]] JsonFields parseFlatJson(const std::string_view line) {
  JsonFields fields;
  std::size_t index = 0;
  const auto skipWhitespace = [&line, &index]() {
    while (index < line.size() && std::isspace(static_cast<unsigned char>(line[index])) != 0) {
      ++index;
    }
  };

  skipWhitespace();
  if (index >= line.size() || line[index] != '{') {
    return fields;
  }
  ++index;

  for (;;) {
    skipWhitespace();
    if (index >= line.size() || line[index] == '}') {
      break;
    }
    if (line[index] != '"') {
      break;
    }
    ++index;
    std::string key;
    while (index < line.size() && line[index] != '"') {
      if (line[index] == '\\' && index + 1 < line.size()) {
        key.push_back(line[index]);
        key.push_back(line[index + 1]);
        index += 2;
        continue;
      }
      key.push_back(line[index]);
      ++index;
    }
    if (index >= line.size()) {
      break;
    }
    ++index; // closing quote
    skipWhitespace();
    if (index >= line.size() || line[index] != ':') {
      break;
    }
    ++index;
    skipWhitespace();

    std::string value;
    if (index < line.size() && line[index] == '"') {
      ++index;
      while (index < line.size() && line[index] != '"') {
        if (line[index] == '\\' && index + 1 < line.size()) {
          value.push_back(line[index]);
          value.push_back(line[index + 1]);
          index += 2;
          continue;
        }
        value.push_back(line[index]);
        ++index;
      }
      if (index < line.size()) {
        ++index;
      }
      fields[jsonUnescape(key)] = jsonUnescape(value);
    } else {
      while (index < line.size() && line[index] != ',' && line[index] != '}') {
        value.push_back(line[index]);
        ++index;
      }
      while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.pop_back();
      }
      fields[jsonUnescape(key)] = value;
    }
  }
  return fields;
}

[[nodiscard]] std::string fieldText(const JsonFields& fields, const std::string& key) {
  auto it = fields.find(key);
  return it == fields.end() ? std::string{} : it->second;
}

[[nodiscard]] int64_t fieldInt(const JsonFields& fields, const std::string& key, const int64_t fallback) {
  auto it = fields.find(key);
  if (it == fields.end() || it->second.empty()) {
    return fallback;
  }
  try {
    return std::stoll(it->second);
  } catch (...) {
    return fallback;
  }
}

[[nodiscard]] double fieldDouble(const JsonFields& fields, const std::string& key, const double fallback) {
  auto it = fields.find(key);
  if (it == fields.end() || it->second.empty()) {
    return fallback;
  }
  try {
    return std::stod(it->second);
  } catch (...) {
    return fallback;
  }
}

[[nodiscard]] bool fieldBool(const JsonFields& fields, const std::string& key, const bool fallback) {
  auto it = fields.find(key);
  if (it == fields.end()) {
    return fallback;
  }
  return it->second == "true" || it->second == "1";
}

template<typename Enum>
[[nodiscard]] Enum fieldEnum(const JsonFields& fields, const std::string& key, const Enum fallback,
        const int64_t maximum) {
  const int64_t value = fieldInt(fields, key, -1);
  if (value < 0 || value > maximum) {
    return fallback;
  }
  return static_cast<Enum>(value);
}

} // namespace anonymous

MediaTaskJournalRecord MediaTaskJournalRecord::fromSpec(const MediaTaskSpec& spec, const MediaTaskState state,
        const uint32_t attempts) {
  MediaTaskJournalRecord record;
  record.taskId = spec.metadata.taskId;
  record.tenantId = spec.metadata.tenantId;
  record.userId = spec.metadata.userId;
  record.traceId = spec.metadata.traceId;
  record.idempotencyKey = spec.metadata.idempotencyKey;
  record.dependencyKey = spec.metadata.dependencyKey;
  record.resumeKey = spec.metadata.resumeKey;
  record.businessTag = spec.metadata.businessTag;
  record.payload = spec.payload;
  record.type = spec.type;
  record.lane = spec.resolveLane();
  record.priority = spec.priority;
  record.state = state;
  record.attempts = attempts;
  record.resources = spec.resources;
  record.retry = spec.retry;
  record.queueTimeout = spec.queueTimeout;
  record.executionTimeout = spec.executionTimeout;
  record.totalTimeout = spec.totalTimeout;
  record.createdAtEpochMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                  .count();
  return record;
}

MediaTaskSpec MediaTaskJournalRecord::toSpec() const {
  MediaTaskSpec spec = MediaTaskSpec::create(type, priority);
  spec.metadata.taskId = taskId;
  spec.metadata.tenantId = tenantId;
  spec.metadata.userId = userId;
  spec.metadata.traceId = traceId;
  spec.metadata.idempotencyKey = idempotencyKey;
  spec.metadata.dependencyKey = dependencyKey;
  spec.metadata.resumeKey = resumeKey;
  spec.metadata.businessTag = businessTag;
  spec.lane = lane;
  spec.queueTimeout = queueTimeout;
  spec.executionTimeout = executionTimeout;
  spec.totalTimeout = totalTimeout;
  spec.retry = retry;
  spec.resources = resources;
  spec.deduplicate = true;
  spec.surviveRestart = true;
  spec.payload = payload;
  return spec;
}

std::string MediaTaskJournalRecord::toJson() const {
  std::ostringstream out;
  out << "{";
  out << "\"taskId\":\"" << jsonEscape(taskId) << "\",";
  out << "\"tenantId\":\"" << jsonEscape(tenantId) << "\",";
  out << "\"userId\":\"" << jsonEscape(userId) << "\",";
  out << "\"traceId\":\"" << jsonEscape(traceId) << "\",";
  out << "\"idempotencyKey\":\"" << jsonEscape(idempotencyKey) << "\",";
  out << "\"dependencyKey\":\"" << jsonEscape(dependencyKey) << "\",";
  out << "\"resumeKey\":\"" << jsonEscape(resumeKey) << "\",";
  out << "\"businessTag\":\"" << jsonEscape(businessTag) << "\",";
  out << "\"payload\":\"" << jsonEscape(payload) << "\",";
  out << "\"type\":" << static_cast<int32_t>(type) << ",";
  out << "\"lane\":" << static_cast<int32_t>(lane) << ",";
  out << "\"priority\":" << static_cast<int32_t>(priority) << ",";
  out << "\"state\":" << static_cast<int32_t>(state) << ",";
  out << "\"attempts\":" << attempts << ",";
  out << "\"cpuWeight\":" << resources.cpuWeight << ",";
  out << "\"memoryBytes\":" << resources.memoryBytes << ",";
  out << "\"tempDiskBytes\":" << resources.tempDiskBytes << ",";
  out << "\"gpuUnits\":" << resources.gpuUnits << ",";
  out << "\"processSlots\":" << resources.processSlots << ",";
  out << "\"inputBytes\":" << resources.inputBytes << ",";
  out << "\"maxAttempts\":" << retry.maxAttempts << ",";
  out << "\"initialBackoffMs\":" << retry.initialBackoff.count() << ",";
  out << "\"maxBackoffMs\":" << retry.maxBackoff.count() << ",";
  out << "\"backoffMultiplier\":" << retry.backoffMultiplier << ",";
  out << "\"jitterRatio\":" << retry.jitterRatio << ",";
  out << "\"retryOnTimeout\":" << (retry.retryOnTimeout ? "true" : "false") << ",";
  out << "\"queueTimeoutMs\":" << queueTimeout.count() << ",";
  out << "\"executionTimeoutMs\":" << executionTimeout.count() << ",";
  out << "\"totalTimeoutMs\":" << totalTimeout.count() << ",";
  out << "\"createdAtEpochMs\":" << createdAtEpochMs << ",";
  out << "\"removed\":" << (removed ? "true" : "false");
  out << "}";
  return out.str();
}

std::optional<MediaTaskJournalRecord> MediaTaskJournalRecord::fromJson(const std::string_view json) {
  const JsonFields fields = parseFlatJson(json);
  if (fields.find("taskId") == fields.end()) {
    return std::nullopt;
  }

  MediaTaskJournalRecord record;
  record.taskId = fieldText(fields, "taskId");
  record.tenantId = fieldText(fields, "tenantId");
  record.userId = fieldText(fields, "userId");
  record.traceId = fieldText(fields, "traceId");
  record.idempotencyKey = fieldText(fields, "idempotencyKey");
  record.dependencyKey = fieldText(fields, "dependencyKey");
  record.resumeKey = fieldText(fields, "resumeKey");
  record.businessTag = fieldText(fields, "businessTag");
  record.payload = fieldText(fields, "payload");
  record.type = fieldEnum<MediaTaskType>(fields, "type", MediaTaskType::kGeneric,
          static_cast<int64_t>(MediaTaskType::kMaintenance));
  record.lane = fieldEnum<MediaTaskLane>(fields, "lane", MediaTaskLane::kCompute,
          static_cast<int64_t>(MediaTaskLane::kProcess));
  record.priority = fieldEnum<MediaTaskPriority>(fields, "priority", MediaTaskPriority::kNormal,
          static_cast<int64_t>(MediaTaskPriority::kCritical));
  record.state = fieldEnum<MediaTaskState>(fields, "state", MediaTaskState::kQueued,
          static_cast<int64_t>(MediaTaskState::kRejected));
  record.attempts = static_cast<uint32_t>(std::max<int64_t>(0, fieldInt(fields, "attempts", 0)));
  record.resources.cpuWeight = static_cast<uint32_t>(std::max<int64_t>(1, fieldInt(fields, "cpuWeight", 1)));
  record.resources.memoryBytes = static_cast<uint64_t>(std::max<int64_t>(0, fieldInt(fields, "memoryBytes", 0)));
  record.resources.tempDiskBytes = static_cast<uint64_t>(std::max<int64_t>(0, fieldInt(fields, "tempDiskBytes", 0)));
  record.resources.gpuUnits = static_cast<uint32_t>(std::max<int64_t>(0, fieldInt(fields, "gpuUnits", 0)));
  record.resources.processSlots = static_cast<uint32_t>(std::max<int64_t>(0, fieldInt(fields, "processSlots", 0)));
  record.resources.inputBytes = static_cast<uint64_t>(std::max<int64_t>(0, fieldInt(fields, "inputBytes", 0)));
  record.retry.maxAttempts = static_cast<uint32_t>(std::max<int64_t>(1, fieldInt(fields, "maxAttempts", 1)));
  record.retry.initialBackoff = std::chrono::milliseconds(fieldInt(fields, "initialBackoffMs", 250));
  record.retry.maxBackoff = std::chrono::milliseconds(fieldInt(fields, "maxBackoffMs", 30000));
  record.retry.backoffMultiplier = fieldDouble(fields, "backoffMultiplier", 2.0);
  record.retry.jitterRatio = fieldDouble(fields, "jitterRatio", 0.2);
  record.retry.retryOnTimeout = fieldBool(fields, "retryOnTimeout", false);
  record.queueTimeout = std::chrono::milliseconds(fieldInt(fields, "queueTimeoutMs", 0));
  record.executionTimeout = std::chrono::milliseconds(fieldInt(fields, "executionTimeoutMs", 0));
  record.totalTimeout = std::chrono::milliseconds(fieldInt(fields, "totalTimeoutMs", 0));
  record.createdAtEpochMs = fieldInt(fields, "createdAtEpochMs", 0);
  record.removed = fieldBool(fields, "removed", false);
  return record;
}

bool InMemoryMediaTaskJournal::append(const MediaTaskJournalRecord& record) {
  coral::Lock lock(mMutex);
  for (MediaTaskJournalRecord& existing: mRecords) {
    if (existing.taskId == record.taskId) {
      existing = record;
      return true;
    }
  }
  mRecords.push_back(record);
  return true;
}

bool InMemoryMediaTaskJournal::remove(const std::string& taskId) {
  coral::Lock lock(mMutex);
  mRecords.erase(std::remove_if(mRecords.begin(), mRecords.end(),
                         [&taskId](const MediaTaskJournalRecord& record) { return record.taskId == taskId; }),
          mRecords.end());
  return true;
}

std::vector<MediaTaskJournalRecord> InMemoryMediaTaskJournal::load() {
  coral::Lock lock(mMutex);
  return mRecords;
}

FileMediaTaskJournal::FileMediaTaskJournal(std::filesystem::path path)
        : mPath(std::move(path)) {}

std::shared_ptr<FileMediaTaskJournal> FileMediaTaskJournal::open(const std::filesystem::path& path,
        MediaTaskError* error) {
  if (path.empty()) {
    if (error != nullptr) {
      *error = MediaTaskError::invalidArgument("journal path is empty");
    }
    return nullptr;
  }

  std::error_code filesystemError;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), filesystemError);
    if (filesystemError) {
      if (error != nullptr) {
        *error = MediaTaskError::ioFailure("cannot create the journal directory: " + filesystemError.message(),
                static_cast<int32_t>(filesystemError.value()), false);
      }
      return nullptr;
    }
  }

  std::ofstream probe(path, std::ios::app);
  if (!probe) {
    if (error != nullptr) {
      *error = MediaTaskError::ioFailure("cannot open the journal file: " + path.string(), 0, false);
    }
    return nullptr;
  }
  probe.close();

  auto journal = std::shared_ptr<FileMediaTaskJournal>(new FileMediaTaskJournal(path));
  journal->load();
  return journal;
}

FileMediaTaskJournal::~FileMediaTaskJournal() = default;

bool FileMediaTaskJournal::append(const MediaTaskJournalRecord& record) {
  coral::Lock lock(mMutex);
  std::ofstream stream(mPath, std::ios::app | std::ios::binary);
  if (!stream) {
    MINILOG_WARN("media journal cannot be appended: {}", mPath.string());
    return false;
  }
  stream << record.toJson() << '\n';
  stream.flush();
  if (!stream) {
    return false;
  }

  for (MediaTaskJournalRecord& existing: mRecords) {
    if (existing.taskId == record.taskId) {
      existing = record;
      return true;
    }
  }
  mRecords.push_back(record);
  return true;
}

bool FileMediaTaskJournal::remove(const std::string& taskId) {
  coral::Lock lock(mMutex);
  MediaTaskJournalRecord tombstone;
  tombstone.taskId = taskId;
  tombstone.removed = true;
  tombstone.createdAtEpochMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                  .count();

  std::ofstream stream(mPath, std::ios::app | std::ios::binary);
  if (!stream) {
    return false;
  }
  stream << tombstone.toJson() << '\n';
  stream.flush();
  if (!stream) {
    return false;
  }

  mRecords.erase(std::remove_if(mRecords.begin(), mRecords.end(),
                         [&taskId](const MediaTaskJournalRecord& record) { return record.taskId == taskId; }),
          mRecords.end());
  return true;
}

std::vector<MediaTaskJournalRecord> FileMediaTaskJournal::load() {
  coral::Lock lock(mMutex);
  mRecords.clear();

  std::ifstream stream(mPath, std::ios::binary);
  if (!stream) {
    return mRecords;
  }

  std::string line;
  while (std::getline(stream, line)) {
    if (line.empty()) {
      continue;
    }
    auto record = MediaTaskJournalRecord::fromJson(line);
    if (!record.has_value()) {
      continue;
    }
    const auto existing = std::find_if(mRecords.begin(), mRecords.end(),
            [&record](const MediaTaskJournalRecord& candidate) { return candidate.taskId == record->taskId; });
    if (record->removed) {
      if (existing != mRecords.end()) {
        mRecords.erase(existing);
      }
      continue;
    }
    if (existing != mRecords.end()) {
      *existing = *record;
    } else {
      mRecords.push_back(*record);
    }
  }
  return mRecords;
}

bool FileMediaTaskJournal::compact() {
  coral::Lock lock(mMutex);
  const std::filesystem::path temporary = mPath.string() + ".compact";
  {
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    if (!stream) {
      return false;
    }
    for (const MediaTaskJournalRecord& record: mRecords) {
      stream << record.toJson() << '\n';
    }
    stream.flush();
    if (!stream) {
      return false;
    }
  }

  std::error_code error;
  std::filesystem::rename(temporary, mPath, error);
  if (error) {
    // Windows refuses to replace an existing file with rename; remove first.
    std::filesystem::remove(mPath, error);
    error.clear();
    std::filesystem::rename(temporary, mPath, error);
  }
  return !error;
}

} // namespace coral
