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

#ifndef CORAL_EXECUTOR_MEDIA_TASK_JOURNAL_H
#define CORAL_EXECUTOR_MEDIA_TASK_JOURNAL_H

#include <coral/executor/MediaTaskTypes.h>

#include <coral/core/task/Mutex.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace coral {

class MediaTask;
using MediaTaskRef = std::shared_ptr<MediaTask>;

/**
 * The durable form of a submitted task.
 *
 * A journal record is what survives a process restart: the specification, the attempt count and the
 * state at the time of writing, plus the opaque `payload` the application needs to rebuild the task.
 * It is not a serialized lambda — a task object cannot be reconstructed from data by the framework —
 * which is why recovery goes through `MediaTaskRecoveryHandler`: the application maps `resumeKey` and
 * `payload` back to a task, and the executor restores the scheduling metadata around it.
 */
struct MediaTaskJournalRecord {
  std::string taskId;
  std::string tenantId;
  std::string userId;
  std::string traceId;
  std::string idempotencyKey;
  std::string dependencyKey;
  std::string resumeKey;
  std::string businessTag;
  std::string payload;
  MediaTaskType type = MediaTaskType::kGeneric;
  MediaTaskLane lane = MediaTaskLane::kCompute;
  MediaTaskPriority priority = MediaTaskPriority::kNormal;
  MediaTaskState state = MediaTaskState::kQueued;
  uint32_t attempts = 0;
  MediaResourceRequest resources;
  MediaRetryPolicy retry;
  std::chrono::milliseconds queueTimeout{ 0 };
  std::chrono::milliseconds executionTimeout{ 0 };
  std::chrono::milliseconds totalTimeout{ 0 };
  int64_t createdAtEpochMs = 0;
  //!< True when this record is a tombstone written by `remove()`.
  bool removed = false;

  /** @return the record for @p spec at @p state with @p attempts. */
  static MediaTaskJournalRecord fromSpec(const MediaTaskSpec& spec, MediaTaskState state, uint32_t attempts);

  /** @return the specification the record describes. */
  [[nodiscard]] MediaTaskSpec toSpec() const;

  /** @return the record as one JSON object. */
  [[nodiscard]] std::string toJson() const;

  /**
   * @return the record parsed from one JSON object, or an empty optional when the line is not a
   *         record this implementation wrote.
   */
  [[nodiscard]] static std::optional<MediaTaskJournalRecord> fromJson(std::string_view json);
};

/**
 * The recovery journal an executor writes.
 *
 * The interface is deliberately small and synchronous: `append`, `remove`, `load`, `compact`. A
 * journal that blocks on a slow disk slows submissions down, which is why the executor only journals
 * tasks whose spec asks for it (`surviveRestart`) and why an implementation may buffer.
 *
 * Implementations must be thread-safe: submissions arrive from any thread, and the executor's
 * scheduler compacts at the same time.
 */
class MediaTaskJournal {
  public:
  virtual ~MediaTaskJournal() = default;

  /** Records @p record. A later record with the same task id supersedes an earlier one. */
  virtual bool append(const MediaTaskJournalRecord& record) = 0;

  /** Records that @p taskId no longer needs recovery. */
  virtual bool remove(const std::string& taskId) = 0;

  /** @return every recoverable record, one per task id. */
  virtual std::vector<MediaTaskJournalRecord> load() = 0;

  /** Rewrites the journal so that it holds only the live records. */
  virtual bool compact() { return true; }
};

/**
 * A journal that keeps its records in memory.
 *
 * It proves the recovery path without touching a disk and is what a test uses. It does not survive a
 * process restart, which is the whole point of the durable journal, so a production tree uses
 * `FileMediaTaskJournal`.
 */
class InMemoryMediaTaskJournal final : public MediaTaskJournal {
  public:
  bool append(const MediaTaskJournalRecord& record) override;
  bool remove(const std::string& taskId) override;
  std::vector<MediaTaskJournalRecord> load() override;

  private:
  coral::Mutex mMutex;
  std::vector<MediaTaskJournalRecord> mRecords;
};

/**
 * An append-only journal on disk.
 *
 * Each change is one JSON object on its own line, flushed before `append()` returns, so a crash can
 * lose at most the line that was being written. A line with the same task id supersedes the earlier
 * one and a tombstone line removes it, which makes `load()` a replay rather than a scan of a
 * rewrite. `compact()` rewrites the file with the live records when the executor asks.
 *
 * The file is opened in append mode and is never truncated by `append()`; a directory that does not
 * exist is created. A failure to write is reported as false and counted by the executor, but it does
 * not fail a submission: the task still runs, it just will not be recovered.
 */
class FileMediaTaskJournal final : public MediaTaskJournal {
  public:
  /**
   * Opens @p path, creating the parent directory and the file when needed.
   *
   * @param error receives the reason on failure.
   */
  static std::shared_ptr<FileMediaTaskJournal> open(const std::filesystem::path& path, MediaTaskError* error = nullptr);

  ~FileMediaTaskJournal() override;

  bool append(const MediaTaskJournalRecord& record) override;
  bool remove(const std::string& taskId) override;
  std::vector<MediaTaskJournalRecord> load() override;
  bool compact() override;

  private:
  explicit FileMediaTaskJournal(std::filesystem::path path);

  std::filesystem::path mPath;
  mutable coral::Mutex mMutex;
  std::vector<MediaTaskJournalRecord> mRecords;
};

/**
 * The application's hook that rebuilds a task after a restart.
 *
 * `restoreTask()` is called once per live journal record during `MediaThreadPoolExecutor::recoverTasks()`.
 * Returning null means the record cannot be restored; the executor then reports it at warn level and
 * drops it from the journal instead of retrying forever.
 */
class MediaTaskRecoveryHandler {
  public:
  virtual ~MediaTaskRecoveryHandler() = default;

  /** @return the task to re-enqueue, or null when the record is not restorable. */
  virtual MediaTaskRef restoreTask(const MediaTaskJournalRecord& record) = 0;

  /** Called for a record the handler could not restore. */
  virtual void onUnrecoverable(const MediaTaskJournalRecord& record, const std::string& reason) {
    (void) record;
    (void) reason;
  }
};

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_TASK_JOURNAL_H
