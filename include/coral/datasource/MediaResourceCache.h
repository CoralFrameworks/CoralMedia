#pragma once

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace coral {

/**
 * Local byte cache for downloaded media resources.
 *
 * HLS playlists, segments and keys can be stored by an opaque key. Files are written atomically
 * and a path is derived from a stable FNV-1a hash of the key, so a cache directory can be reopened
 * by a later process or playback session.
 */
class MediaResourceCache final {
public:
  explicit MediaResourceCache(std::string directory);
  ~MediaResourceCache();

  MediaResourceCache(const MediaResourceCache&) = delete;
  MediaResourceCache& operator=(const MediaResourceCache&) = delete;

  [[nodiscard]] bool has(const std::string& key) const;
  [[nodiscard]] std::vector<uint8_t> load(const std::string& key) const;
  [[nodiscard]] std::string pathForKey(const std::string& key) const;
  bool store(const std::string& key, const std::vector<uint8_t>& data);
  bool store(const std::string& key, const uint8_t* data, size_t size);
  bool remove(const std::string& key);
  /** Total bytes of cache files currently stored under the directory. */
  [[nodiscard]] size_t getTotalSizeBytes() const;
  /** Removes cache files older than the maximum age; returns the removed count. */
  size_t removeOlderThan(std::chrono::seconds maxAge);
  /** Removes every cache file owned by this cache; returns the removed count. */
  size_t clear();
  [[nodiscard]] const std::string& directory() const;

private:
  struct Impl;
  std::unique_ptr<Impl> mImpl;
};

} // namespace coral
