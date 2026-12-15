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

// The POSIX file API is used rather than the MSVC specific "secure" replacements, because the
// implementation is shared by every platform the project supports.
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <coral/datasource/DataSource.h>
#include <coral/datasource/HttpDataSource.h>

#include <minilog/log.h>

#if defined(__ANDROID__)
#include <coral/datasource/AndroidDataSource.h>
#endif

#if defined(__APPLE__)
#include <coral/datasource/DarwinDataSource.h>
#endif

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace coral {

namespace {

/**
 * Opens @p path as UTF-8.
 *
 * The rest of CoralMedia addresses files by their UTF-8 path; the CRT's narrow `fopen` on Windows
 * interprets that path in the process code page, so a non-ASCII name such as a Chinese directory
 * would be looked up under mojibake and fail. Converting to UTF-16 first is the only way to make the
 * Windows file APIs honour the bytes every caller actually produced. A malformed UTF-8 string keeps
 * the old narrow behaviour instead of being rejected outright.
 */
std::FILE* openFile(const std::string& path) {
#if defined(_WIN32)
  if (path.empty()) return nullptr;
  const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(),
    static_cast<int>(path.size()), nullptr, 0);
  if (length <= 0) return std::fopen(path.c_str(), "rb");
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), static_cast<int>(path.size()),
    wide.data(), length);
  return _wfopen(wide.c_str(), L"rb");
#else
  return std::fopen(path.c_str(), "rb");
#endif
}

/**
 * A small RAII wrapper around {@code std::FILE}, so that the file handle can never be leaked, not
 * even when an early return happens while opening the data source.
 */
class FileHandle final {
public:
  FileHandle() noexcept = default;

  explicit FileHandle(std::FILE* file) noexcept : file_(file) {}

  FileHandle(const FileHandle& other) = delete;

  FileHandle& operator=(const FileHandle& other) = delete;

  FileHandle(FileHandle&& other) noexcept : file_(other.file_) { other.file_ = nullptr; }

  FileHandle& operator=(FileHandle&& other) noexcept {
    if (this != &other) {
      close();
      file_ = other.file_;
      other.file_ = nullptr;
    }
    return *this;
  }

  ~FileHandle() { close(); }

  [[nodiscard]] bool isValid() const { return file_ != nullptr; }

  [[nodiscard]] std::FILE* get() const { return file_; }

  void close() {
    if (file_ != nullptr) {
      std::fclose(file_);
      file_ = nullptr;
    }
  }

private:
  std::FILE* file_ = nullptr;
};

bool seekTo(std::FILE* file, const long position) {
#if defined(_WIN32)
  return _fseeki64(file, static_cast<long long>(position), SEEK_SET) == 0;
#else
  return std::fseek(file, position, SEEK_SET) == 0;
#endif
}

bool seekToEnd(std::FILE* file) {
#if defined(_WIN32)
  return _fseeki64(file, 0, SEEK_END) == 0;
#else
  return std::fseek(file, 0, SEEK_END) == 0;
#endif
}

long tell(std::FILE* file) {
#if defined(_WIN32)
  return static_cast<long>(_ftelli64(file));
#else
  return static_cast<long>(std::ftell(file));
#endif
}

} // namespace anonymous

// ==================================================================================================
// AVFileDataSource
// ==================================================================================================

struct AVFileDataSource::Handle final {
  FileHandle file;
};

AVFileDataSource::AVFileDataSource() noexcept = default;

AVFileDataSource::~AVFileDataSource() { close(); }

bool AVFileDataSource::open(const std::string& uri) {
  close();

  FileHandle file(openFile(uri));
  if (!file.isValid()) {
    return false;
  }

  // The length of the file is the position of its end, therefore the stream is moved there and
  // then back to its beginning.
  if (!seekToEnd(file.get())) {
    return false;
  }
  const long fileLength = tell(file.get());
  if (fileLength < 0 || !seekTo(file.get(), 0)) {
    return false;
  }

  handle_ = std::unique_ptr<Handle>(new Handle());
  handle_->file = std::move(file);
  uri_ = uri;
  length_ = fileLength;
  return true;
}

int AVFileDataSource::readAt(const long position, uint8_t* buffer, const size_t offset,
                             const size_t length) {
  if (!isOpen() || buffer == nullptr) {
    return -1;
  }
  if (position < 0 || length == 0) {
    return 0;
  }
  if (length_ >= 0 && position >= length_) {
    return 0;
  }
  if (!seekTo(handle_->file.get(), position)) {
    return -1;
  }
  const size_t read = std::fread(buffer + offset, 1, length, handle_->file.get());
  if (read == 0 && std::ferror(handle_->file.get()) != 0) {
    return -1;
  }
  return static_cast<int>(read);
}

void AVFileDataSource::close() {
  handle_.reset();
  uri_.clear();
  length_ = -1;
}

// ==================================================================================================
// AVByteArrayDataSource
// ==================================================================================================

bool AVByteArrayDataSource::open(const std::string& uri) {
  uri_ = uri;
  length_ = static_cast<long>(data_.size());
  open_ = true;
  return true;
}

int AVByteArrayDataSource::readAt(const long position, uint8_t* buffer, const size_t offset,
                                  const size_t length) {
  if (!open_ || buffer == nullptr) {
    return -1;
  }
  if (position < 0 || length == 0) {
    return 0;
  }
  const auto total = static_cast<long>(data_.size());
  if (position >= total) {
    return 0;
  }
  size_t available = static_cast<size_t>(total - position);
  if (available > length) {
    available = length;
  }
  std::memcpy(buffer + offset, data_.data() + position, available);
  return static_cast<int>(available);
}

// ==================================================================================================
// AVDefaultDataSource
// ==================================================================================================

namespace {

/** Returns the scheme of a uri in lower case, i.e. what precedes its first colon, or an empty string. */
std::string schemeOf(const std::string& uri) {
  const auto colon = uri.find(':');
  // A scheme is at least two characters long, which keeps the drive letter of a path of the platform,
  // e.g. "C:\media", from being read as the scheme of a uri.
  if (colon == std::string::npos || colon < 2) {
    return std::string();
  }
  std::string scheme = uri.substr(0, colon);
  for (char& character : scheme) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return scheme;
}

/** Returns the uri of a file, i.e. the uri without the scheme of a file uri. */
std::string filePathOf(const std::string& uri) {
  const std::string scheme = schemeOf(uri);
  if (scheme != "file") {
    return uri;
  }
  std::string path = uri.substr(scheme.size() + 1);
  // A file uri names the authority of the file, which is empty for a file of the local file system, and
  // the path of the platform follows it: "file:///C:/media" is the path "C:/media".
  if (path.rfind("//", 0) == 0) {
    path.erase(0, 2);
  }
  if (path.size() > 2 && path[0] == '/' && path[2] == ':') {
    path.erase(0, 1);
  }
  return path;
}

} // namespace anonymous

AVDefaultDataSource::AVDefaultDataSource()
  : httpDataSourceFactory_(createHttpDataSourceFactory()) {
}

AVDefaultDataSource::AVDefaultDataSource(
  std::unique_ptr<AVHttpDataSourceFactory> httpDataSourceFactory)
  : httpDataSourceFactory_(std::move(httpDataSourceFactory)) {
}

AVDefaultDataSource::~AVDefaultDataSource() { close(); }

bool AVDefaultDataSource::open(const std::string& uri) {
  close();
  cancelled_.store(false, std::memory_order_release);
  const std::string scheme = schemeOf(uri);
  std::shared_ptr<AVDataSource> delegate;
  const auto openDelegate = [this](const std::shared_ptr<AVDataSource>& source,
                                   const std::string& target) {
    {
      const std::lock_guard<std::mutex> lock(delegateMutex_);
      activeDelegate_ = source;
    }
    if (source != nullptr && source->open(target)) {
      return true;
    }
    {
      const std::lock_guard<std::mutex> lock(delegateMutex_);
      if (activeDelegate_ == source) {
        activeDelegate_.reset();
      }
    }
    return false;
  };
  if (scheme == "http" || scheme == "https") {
    // The data source of an http uri is the one of the platform, which the factory of the module
    // creates: the module holds the interface, and the platform holds the implementation.
    std::shared_ptr<AVHttpDataSource> httpDataSource =
      httpDataSourceFactory_ != nullptr ? httpDataSourceFactory_->create(AVHttpDataSource::Parameters())
                                        : nullptr;
    MINILOG_DEBUG("default data source: uri={} factory={} datasource={}", uri,
      httpDataSourceFactory_ != nullptr ? 1 : 0, httpDataSource != nullptr ? 1 : 0);
    if (httpDataSource == nullptr) {
      return false;
    }
    delegate = httpDataSource;
    if (!openDelegate(delegate, uri)) {
      lastHttpResponseCode_ = delegate->getResponseCode();
      MINILOG_ERROR("default data source: the http data source could not open {} (HTTP {})", uri,
        lastHttpResponseCode_);
      return false;
    }
    lastHttpResponseCode_ = 0;
  }
#if defined(__ANDROID__)
  else if (scheme == "asset") {
    // The asset of the APK the application was installed from, e.g. "asset:///video/a.mp4".
    delegate = std::make_shared<AVAssetDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  } else if (scheme == "content") {
    // The media of a content provider, e.g. the one a picker returned: read through the descriptor of
    // the provider rather than copied into the cache of the application.
    delegate = std::make_shared<AVContentDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  } else if (scheme == "rawresource" || scheme == "android.resource") {
    // The raw resource of the APK, e.g. "android.resource://com.example/raw/a".
    delegate = std::make_shared<AVRawResourceDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  } else if ((scheme.empty() || scheme == "file") &&
             filePathOf(uri).rfind("/android_asset/", 0) == 0) {
    // An asset named through the uri of a file, which is what an application that stores its media
    // under "assets/" commonly writes.
    delegate = std::make_shared<AVAssetDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  }
#endif
#if defined(__APPLE__)
  else if (scheme == "asset" || scheme == "bundle") {
    // A resource of the main bundle, e.g. "asset:///video/a.mp4" or "bundle:///video/a.mp4". The
    // scheme of Android is accepted by the same data source, so a media that is named once plays on
    // both platforms.
    delegate = std::make_shared<AVBundleDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  } else if ((scheme.empty() || scheme == "file") &&
             filePathOf(uri).rfind("/android_asset/", 0) == 0) {
    // The Android spelling of a bundled media, e.g. "file:///android_asset/video/a.mp4".
    delegate = std::make_shared<AVBundleDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  } else {
    // Every other uri names a file of the local file system, either by its path or with the scheme
    // of a file uri. The data source of the platform resolves a percent-encoded file uri, the
    // security scope of a url the system picker returned, and a relative path of the bundle.
    delegate = std::make_shared<AVDarwinFileDataSource>();
    if (!openDelegate(delegate, uri)) {
      return false;
    }
  }
#else
  else {
    // Every other uri names a file of the local file system, either by its path or with the scheme of a
    // file uri: an unknown scheme is not a reason to refuse to read the media of a path that happens to
    // contain a colon.
    delegate = std::make_shared<AVFileDataSource>();
    if (!openDelegate(delegate, filePathOf(uri))) {
      return false;
    }
  }
#endif
  {
    const std::lock_guard<std::mutex> lock(delegateMutex_);
    activeDelegate_.reset();
    delegate_ = std::move(delegate);
    uri_ = uri;
  }
  return true;
}

int AVDefaultDataSource::readAt(const long position, uint8_t* buffer, const size_t offset,
                                const size_t length) {
  if (cancelled_.load(std::memory_order_acquire)) {
    return -1;
  }
  std::shared_ptr<AVDataSource> delegate;
  {
    const std::lock_guard<std::mutex> lock(delegateMutex_);
    delegate = delegate_;
  }
  if (delegate == nullptr) {
    return -1;
  }
  return delegate->readAt(position, buffer, offset, length);
}

long AVDefaultDataSource::getLength() const {
  std::shared_ptr<AVDataSource> delegate;
  {
    const std::lock_guard<std::mutex> lock(delegateMutex_);
    delegate = delegate_;
  }
  return delegate != nullptr ? delegate->getLength() : -1;
}

void AVDefaultDataSource::close() {
  std::shared_ptr<AVDataSource> delegate;
  {
    const std::lock_guard<std::mutex> lock(delegateMutex_);
    delegate = std::move(delegate_);
    activeDelegate_.reset();
    uri_.clear();
  }
  if (delegate != nullptr) {
    delegate->close();
  }
}

void AVDefaultDataSource::cancel() {
  cancelled_.store(true, std::memory_order_release);
  std::shared_ptr<AVDataSource> delegate;
  {
    const std::lock_guard<std::mutex> lock(delegateMutex_);
    delegate = activeDelegate_ != nullptr ? activeDelegate_ : delegate_;
  }
  if (delegate != nullptr) {
    delegate->cancel();
  }
}

bool AVDefaultDataSource::isOpen() const {
  std::shared_ptr<AVDataSource> delegate;
  {
    const std::lock_guard<std::mutex> lock(delegateMutex_);
    delegate = delegate_;
  }
  return delegate != nullptr && delegate->isOpen();
}

AVDataSourceFactory createDefaultDataSourceFactory() {
  return [](const std::string& uri) -> std::shared_ptr<AVDataSource> {
    static_cast<void>(uri);
    return std::make_shared<AVDefaultDataSource>();
  };
}

} // namespace coral
