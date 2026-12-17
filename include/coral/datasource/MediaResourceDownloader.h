#pragma once

#include <coral/datasource/MediaResourceCache.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace coral {

/**
 * Downloads a complete media resource or byte range into a MediaResourceCache.
 *
 * The transport is injected by the caller so CoralMedia does not depend on CoralCompose or a
 * particular HTTP implementation. A false fetch result leaves any existing cache entry intact.
 */
class MediaResourceDownloader final {
public:
  using Fetch = std::function<bool(const std::string& uri, int64_t rangeStart,
    int64_t rangeLength, std::vector<uint8_t>& output)>;

  MediaResourceDownloader(std::shared_ptr<MediaResourceCache> cache, Fetch fetch);

  bool download(const std::string& key, const std::string& uri,
    int64_t rangeStart = -1, int64_t rangeLength = -1);
  [[nodiscard]] bool isCached(const std::string& key) const;
  [[nodiscard]] std::vector<uint8_t> read(const std::string& key) const;

private:
  std::shared_ptr<MediaResourceCache> mCache;
  Fetch mFetch;
};

} // namespace coral
