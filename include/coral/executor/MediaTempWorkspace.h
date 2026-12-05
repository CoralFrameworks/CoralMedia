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

#ifndef CORAL_EXECUTOR_MEDIA_TEMP_WORKSPACE_H
#define CORAL_EXECUTOR_MEDIA_TEMP_WORKSPACE_H

#include <coral/executor/MediaTaskTypes.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace coral {

/**
 * The path rule a media task's files must obey.
 *
 * Media work is driven by identifiers that come from outside: a file name in a container, a tenant
 * identifier from an HTTP request, a track path from a manifest. Concatenating those into a path is
 * how a `../` becomes an arbitrary-file read, so every path the framework creates or validates goes
 * through this policy:
 *
 *  - a *component* (a tenant name, a file name) is reduced to `[A-Za-z0-9._-]`, may not be `.` or
 *    `..`, and is truncated to a byte budget that leaves room for the rest of the path;
 *  - a *relative path* may contain subdirectories but no absolute root, no drive letter, no `..`
 *    component, no empty component and no NUL;
 *  - a *resolved path* is lexically normalized and must still be inside the allowed root, which is
 *    checked again after normalization so that a symlinked parent cannot escape it.
 *
 * The policy is pure path arithmetic plus `std::filesystem` queries; it performs no IO of its own.
 */
class MediaPathPolicy final {
  public:
  /** Creates a policy with no allowed root: every `isAllowed()` call answers false. */
  MediaPathPolicy() = default;

  explicit MediaPathPolicy(std::vector<std::filesystem::path> allowedRoots);

  /** Adds an absolute root that resolved paths may live under. */
  void addAllowedRoot(std::filesystem::path root);

  /** @return the roots the policy accepts. */
  [[nodiscard]] const std::vector<std::filesystem::path>& allowedRoots() const noexcept { return mAllowedRoots; }

  /** @return true when @p candidate resolves to a path inside an allowed root. */
  [[nodiscard]] bool isAllowed(const std::filesystem::path& candidate) const;

  /**
   * @return true when @p candidate is @p root or is inside it.
   *
   * The comparison is lexical on weakly canonicalized paths when the paths exist, and on
   * lexically normalized paths when they do not, so it can validate a file that is about to be
   * created.
   */
  [[nodiscard]] static bool isWithin(const std::filesystem::path& root, const std::filesystem::path& candidate);

  /**
   * Reduces an untrusted identifier to a safe single path component.
   *
   * @param name      the untrusted identifier.
   * @param maxLength the maximum number of bytes of the result.
   * @return a component made of `[A-Za-z0-9._-]`; empty when nothing safe remains.
   */
  [[nodiscard]] static std::string sanitizeComponent(std::string_view name, std::size_t maxLength = 64);

  /**
   * @return true when @p relative is a safe relative path: no root, no drive, no `..`, no empty
   *         component and no NUL.
   */
  [[nodiscard]] static bool isSafeRelativePath(std::string_view relative);

  /**
   * Resolves @p relative under @p root and proves the result stays inside it.
   *
   * @throws MediaTaskException with `kInvalidArgument` when the relative path is unsafe or the
   *         result escapes @p root.
   */
  [[nodiscard]] static std::filesystem::path resolveWithin(const std::filesystem::path& root,
          std::string_view relative);

  private:
  std::vector<std::filesystem::path> mAllowedRoots;
};

/** How a task's workspace is created. */
struct MediaTempWorkspaceOptions {
  //!< The executor's instance root. The workspace is a directory below it.
  std::filesystem::path root;
  //!< The tenant that owns the task. It becomes a directory level, so tenants never share one.
  std::string tenantId;
  //!< The task identifier, used in the directory name for forensics.
  std::string taskId;
  //!< The bytes the workspace may reserve. 0 means the executor's default.
  uint64_t budgetBytes = 0;
  //!< Keep the directory after cleanup, for debugging a failed task. The sweeper still removes it.
  bool keepOnFailure = false;
};

/** A measured view of a workspace. */
struct MediaTempWorkspaceUsage {
  uint64_t actualBytes = 0;
  uint64_t reservedBytes = 0;
  uint64_t budgetBytes = 0;
  uint32_t fileCount = 0;
  uint32_t directoryCount = 0;
};

/**
 * A task-scoped temporary directory with a byte budget.
 *
 * ## Lifetime
 *
 * The workspace is created on the first `MediaTaskContext::workspace()` call and destroyed with the
 * context, in every exit path: success, failure, cancellation, timeout and an exception escaping the
 * task. The destructor removes the directory tree; a file that the platform refuses to delete (a
 * child process that still holds it on Windows) is left to `MediaTempWorkspaceSweeper`, which is
 * what keeps a failed cancellation from leaking disk forever.
 *
 * ## Isolation
 *
 * Every workspace is a fresh directory named `<root>/<tenant>/<taskId>-<random>`. Two tenants never
 * share a directory, a retried task gets a fresh one instead of inheriting the previous attempt's
 * partial output, and a task that guesses another task's identifier cannot address its files through
 * this API because every path is resolved under the workspace root.
 *
 * ## Budget
 *
 * `resources.tempDiskBytes` reserves the estimate globally; the workspace enforces it locally. A
 * `createFile()` call reserves the expected size before it returns the path, and a task that expects
 * an external process to write a file calls `reserveBytes()` first. The budget is a guard rail, not
 * a jail: a process that writes more than it reserved is detected by `usage()` and the executor
 * reports it, but the bytes have already been written.
 */
class MediaTempWorkspace final {
  public:
  /**
   * Creates the directory tree.
   *
   * @param options the root, tenant, task and budget.
   * @param error   receives the reason on failure.
   * @return the workspace, or null.
   */
  static std::unique_ptr<MediaTempWorkspace> create(const MediaTempWorkspaceOptions& options,
          MediaTaskError* error = nullptr);

  ~MediaTempWorkspace();

  MediaTempWorkspace(const MediaTempWorkspace&) = delete;
  MediaTempWorkspace& operator=(const MediaTempWorkspace&) = delete;
  MediaTempWorkspace(MediaTempWorkspace&&) = delete;
  MediaTempWorkspace& operator=(MediaTempWorkspace&&) = delete;

  /** @return the directory of this workspace. */
  [[nodiscard]] const std::filesystem::path& root() const noexcept { return mRoot; }

  /** @return the byte budget, or 0 when the workspace is unbudgeted. */
  [[nodiscard]] uint64_t budgetBytes() const noexcept { return mBudgetBytes; }

  /** @return the bytes reserved so far. */
  [[nodiscard]] uint64_t reservedBytes() const noexcept { return mReservedBytes; }

  /**
   * Creates (or truncates) a file below the workspace.
   *
   * @param relative      a safe relative path; intermediate directories are created.
   * @param expectedBytes the size to reserve.
   * @throws MediaTaskException with `kInvalidArgument` for an unsafe path and `kResourceExhausted`
   *         when the budget would be exceeded.
   */
  [[nodiscard]] std::filesystem::path createFile(std::string_view relative, uint64_t expectedBytes = 0);

  /**
   * Creates a directory below the workspace.
   *
   * @throws MediaTaskException with `kInvalidArgument` for an unsafe path.
   */
  [[nodiscard]] std::filesystem::path createDirectory(std::string_view relative);

  /**
   * Reserves bytes without creating a file, for an external process that will write one.
   *
   * @return true when the reservation fit the budget.
   */
  [[nodiscard]] bool reserveBytes(uint64_t bytes, std::string* reason = nullptr) noexcept;

  /** Returns a reservation that was not used. */
  void releaseBytes(uint64_t bytes) noexcept;

  /** @return the measured usage. Walks the tree; intended for completion and diagnostics. */
  [[nodiscard]] MediaTempWorkspaceUsage usage() const;

  /** Marks the workspace to be kept by `cleanup()`; diagnostics only. */
  void setKeepOnFailure(bool keep) noexcept { mKeep = keep; }

  /**
   * Removes the directory tree now.
   *
   * @return true when the directory is gone. A failure is not an error the task reports: the files
   *         are usually still open by a child process, and the sweeper will retry later.
   */
  bool cleanup() noexcept;

  private:
  MediaTempWorkspace(std::filesystem::path root, uint64_t budgetBytes, uint64_t reservedBytes);

  std::filesystem::path mRoot;
  uint64_t mBudgetBytes = 0;
  uint64_t mReservedBytes = 0;
  uint32_t mEntryCount = 0;
  bool mKeep = false;
  bool mCleaned = false;
};

/** The result of one orphan sweep. */
struct MediaTempWorkspaceSweepResult {
  uint32_t directoriesRemoved = 0;
  uint64_t bytesReclaimed = 0;
  uint32_t failures = 0;
  bool dryRun = false;
};

/**
 * Removes workspace directories that were left behind.
 *
 * A process that crashes, is killed or cannot delete a locked file leaves its workspace behind. The
 * executor sweeps its instance root at construction, and a maintenance task may sweep it again; both
 * use this function, which removes a directory only when its last write is older than `minAge`. The
 * age is what keeps one live executor from deleting another's active workspace, so the default is
 * deliberately generous (a day) and the executor's own instance root is always skipped.
 */
class MediaTempWorkspaceSweeper final {
  public:
  /**
   * @param root   the directory whose children are candidates.
   * @param minAge the minimum age of a directory before it may be removed.
   * @param skip   a subtree to leave alone, usually the current executor's instance root.
   * @param dryRun when true, measures without deleting.
   */
  [[nodiscard]] static MediaTempWorkspaceSweepResult sweep(const std::filesystem::path& root,
          std::chrono::milliseconds minAge, const std::filesystem::path& skip = {}, bool dryRun = false);
};

/**
 * @return whether a process with @p pid is alive.
 *
 * Used to explain a workspace: a directory whose owner is gone is an orphan. The check is advisory
 * (a pid can be reused), which is why age is the primary criterion of the sweeper.
 */
[[nodiscard]] bool isProcessAlive(uint64_t pid) noexcept;

/** @return the current process identifier, as a 64-bit value on every platform. */
[[nodiscard]] uint64_t currentProcessId() noexcept;

} // namespace coral

#endif // CORAL_EXECUTOR_MEDIA_TEMP_WORKSPACE_H
