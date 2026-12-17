#include <coral/datasource/CachedResourceDataSource.h>

#include <algorithm>
#include <utility>

namespace coral {

CachedResourceDataSource::CachedResourceDataSource(
  std::shared_ptr<MediaResourceCache> cache, std::string key)
  : mCache(std::move(cache)),
    mKey(std::move(key)) {
}

bool CachedResourceDataSource::open(const std::string& uri) {
  close();
  if (mCache == nullptr || !mCache->has(mKey)) {
    return false;
  }
  mData = mCache->load(mKey);
  if (mData.empty()) {
    return false;
  }
  mUri = uri;
  mOpen = true;
  return true;
}

int CachedResourceDataSource::readAt(
  const long position, uint8_t* buffer, const size_t offset, const size_t length) {
  if (!mOpen || position < 0 || buffer == nullptr || position >= getLength()) {
    return mOpen && position >= getLength() && buffer != nullptr ? 0 : -1;
  }
  const auto available = mData.size() - static_cast<size_t>(position);
  const auto count = std::min(available, length);
  std::copy_n(mData.data() + position, count, buffer + offset);
  return static_cast<int>(count);
}

long CachedResourceDataSource::getLength() const {
  return static_cast<long>(mData.size());
}

const std::string& CachedResourceDataSource::getUri() const {
  return mUri;
}

void CachedResourceDataSource::close() {
  mData.clear();
  mOpen = false;
}

bool CachedResourceDataSource::isOpen() const {
  return mOpen;
}

} // namespace coral
