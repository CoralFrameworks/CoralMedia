#include <coral/datasource/MediaResourceCache.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace coral {

struct MediaResourceCache::Impl {
  std::string directory;
};

namespace {

std::string hashKey(const std::string& key) {
  uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char byte: key) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  std::ostringstream stream;
  stream << std::hex << std::setfill('0') << std::setw(16) << hash;
  return stream.str();
}

std::atomic<uint64_t> sTemporaryCounter{ 0 };

} // namespace anonymous

MediaResourceCache::MediaResourceCache(std::string directory)
  : mImpl(std::make_unique<Impl>()) {
  mImpl->directory = std::move(directory);
}

MediaResourceCache::~MediaResourceCache() = default;

const std::string& MediaResourceCache::directory() const {
  return mImpl->directory;
}

std::string MediaResourceCache::pathForKey(const std::string& key) const {
  if (mImpl->directory.empty()) {
    return {};
  }
  return (std::filesystem::path(mImpl->directory) / (hashKey(key) + ".cache")).string();
}

bool MediaResourceCache::has(const std::string& key) const {
  const auto path = pathForKey(key);
  if (path.empty()) {
    return false;
  }
  std::error_code error;
  return std::filesystem::is_regular_file(path, error);
}

std::vector<uint8_t> MediaResourceCache::load(const std::string& key) const {
  const auto path = pathForKey(key);
  if (path.empty()) {
    return {};
  }
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) {
    return {};
  }
  const auto end = input.tellg();
  if (end < 0) {
    return {};
  }
  std::vector<uint8_t> data(static_cast<size_t>(end));
  input.seekg(0);
  if (!data.empty()) {
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  }
  return input ? data : std::vector<uint8_t>{};
}

bool MediaResourceCache::store(const std::string& key, const std::vector<uint8_t>& data) {
  return store(key, data.data(), data.size());
}

bool MediaResourceCache::store(const std::string& key, const uint8_t* data, const size_t size) {
  const auto destination = pathForKey(key);
  if (destination.empty() || (size > 0 && data == nullptr)) {
    return false;
  }
  std::error_code error;
  const std::filesystem::path directory(mImpl->directory);
  std::filesystem::create_directories(directory, error);
  if (error) {
    return false;
  }
  const auto temporary = directory /
                         ("." + hashKey(key) + ".tmp." + std::to_string(sTemporaryCounter.fetch_add(1)));
  {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
      return false;
    }
    if (size > 0) {
      output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }
    if (!output) {
      output.close();
      std::filesystem::remove(temporary, error);
      return false;
    }
  }
  std::filesystem::rename(temporary, destination, error);
  if (error) {
    error.clear();
    std::filesystem::remove(destination, error);
    error.clear();
    std::filesystem::rename(temporary, destination, error);
  }
  if (error) {
    std::filesystem::remove(temporary, error);
    return false;
  }
  return true;
}

bool MediaResourceCache::remove(const std::string& key) {
  const auto path = pathForKey(key);
  if (path.empty()) {
    return false;
  }
  std::error_code error;
  return std::filesystem::remove(path, error) && !error;
}

size_t MediaResourceCache::getTotalSizeBytes() const {
  if (mImpl->directory.empty()) {
    return 0;
  }
  std::error_code error;
  size_t total = 0;
  for (const auto& entry: std::filesystem::directory_iterator(mImpl->directory, error)) {
    if (error || !entry.is_regular_file(error) ||
        entry.path().extension() != ".cache") {
      continue;
    }
    const auto size = entry.file_size(error);
    if (!error) {
      total += static_cast<size_t>(size);
    }
  }
  return total;
}

size_t MediaResourceCache::removeOlderThan(const std::chrono::seconds maxAge) {
  if (mImpl->directory.empty()) {
    return 0;
  }
  std::error_code error;
  const auto cutoff = std::filesystem::file_time_type::clock::now() - maxAge;
  size_t removed = 0;
  for (const auto& entry: std::filesystem::directory_iterator(mImpl->directory, error)) {
    if (error || !entry.is_regular_file(error) ||
        entry.path().extension() != ".cache") {
      continue;
    }
    const auto modified = entry.last_write_time(error);
    if (!error && modified < cutoff && std::filesystem::remove(entry.path(), error)) {
      ++removed;
    }
  }
  return removed;
}

size_t MediaResourceCache::clear() {
  if (mImpl->directory.empty()) {
    return 0;
  }
  std::error_code error;
  size_t removed = 0;
  for (const auto& entry: std::filesystem::directory_iterator(mImpl->directory, error)) {
    if (error || !entry.is_regular_file(error) ||
        entry.path().extension() != ".cache") {
      continue;
    }
    if (std::filesystem::remove(entry.path(), error)) {
      ++removed;
    }
  }
  return removed;
}

} // namespace coral
