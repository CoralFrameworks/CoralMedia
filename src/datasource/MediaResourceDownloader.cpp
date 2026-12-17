#include <coral/datasource/MediaResourceDownloader.h>

#include <utility>

namespace coral {

MediaResourceDownloader::MediaResourceDownloader(
  std::shared_ptr<MediaResourceCache> cache, Fetch fetch)
  : mCache(std::move(cache)),
    mFetch(std::move(fetch)) {
}

bool MediaResourceDownloader::download(const std::string& key, const std::string& uri,
  const int64_t rangeStart, const int64_t rangeLength) {
  if (mCache == nullptr || !mFetch || key.empty() || uri.empty()) {
    return false;
  }
  std::vector<uint8_t> data;
  try {
    if (!mFetch(uri, rangeStart, rangeLength, data)) {
      return false;
    }
  } catch (...) {
    return false;
  }
  return mCache->store(key, data);
}

bool MediaResourceDownloader::isCached(const std::string& key) const {
  return mCache != nullptr && mCache->has(key);
}

std::vector<uint8_t> MediaResourceDownloader::read(const std::string& key) const {
  return mCache != nullptr ? mCache->load(key) : std::vector<uint8_t>{};
}

} // namespace coral
