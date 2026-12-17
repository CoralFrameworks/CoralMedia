#pragma once

#include <cstddef>
#include <cstdint>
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
  [[nodiscard]] const std::string& directory() const;

private:
  struct Impl;
  std::unique_ptr<Impl> mImpl;
};

} // namespace coral
