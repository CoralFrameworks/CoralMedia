#pragma once

#include <coral/datasource/DataSource.h>
#include <coral/datasource/MediaResourceCache.h>

#include <memory>
#include <string>
#include <vector>

namespace coral {

/** An AVDataSource that serves a MediaResourceCache entry as an in-memory resource. */
class CachedResourceDataSource final : public AVDataSource {
public:
  CachedResourceDataSource(std::shared_ptr<MediaResourceCache> cache, std::string key);

  bool open(const std::string& uri) override;
  int readAt(long position, uint8_t* buffer, size_t offset, size_t length) override;
  [[nodiscard]] long getLength() const override;
  [[nodiscard]] const std::string& getUri() const override;
  void close() override;
  [[nodiscard]] bool isOpen() const override;

private:
  std::shared_ptr<MediaResourceCache> mCache;
  std::string mKey;
  std::string mUri;
  std::vector<uint8_t> mData;
  bool mOpen = false;
};

} // namespace coral
