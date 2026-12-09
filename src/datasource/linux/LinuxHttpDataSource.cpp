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

/**
 * @file LinuxHttpDataSource.cpp
 *
 * The Linux http data source.
 *
 * libcurl performs the requests when its development headers were present at build time (the normal
 * packaging path: the player then depends on the distribution's libcurl). A build without the
 * headers keeps a fallback that drives the runtime `curl` command and leaves each response in a
 * private temporary file, so an image with only the command line tool can still play a network
 * source. Either way HttpDataSourceBase owns the range/window strategy.
 */

#include "HttpDataSourceBase.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <minilog/log.h>
#include <unistd.h>

#if defined(CORAL_HAVE_LIBCURL)
#include <curl/curl.h>
#endif

namespace coral {

namespace {

std::string shellQuote(const std::string& value) {
  std::string quoted = "'";
  for (const char character: value) {
    if (character == '\'') quoted.append("'\\''");
    else quoted.push_back(character);
  }
  quoted.push_back('\'');
  return quoted;
}

std::string trim(const std::string& value) {
  const auto begin = value.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) return {};
  const auto end = value.find_last_not_of(" \t\r\n");
  return value.substr(begin, end - begin + 1);
}

std::string toLower(std::string value) {
  for (char& character: value) {
    if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
  }
  return value;
}

std::string temporaryPath() {
  std::string pattern = (std::filesystem::temp_directory_path() / "coral-http-XXXXXX").string();
  std::vector<char> buffer(pattern.begin(), pattern.end());
  buffer.push_back('\0');
  const int descriptor = mkstemp(buffer.data());
  if (descriptor < 0) return {};
  close(descriptor);
  return buffer.data();
}

/** The connection performs one request and exposes the response body as a byte stream. */
class CurlCliConnection final : public HttpDataSourceBase::Connection {
public:
  CurlCliConnection(std::string uri, AVHttpDataSource::Parameters parameters)
          : uri_(std::move(uri)), parameters_(std::move(parameters)) {}

  ~CurlCliConnection() override { closeRequest(); }

  bool openRequest(const long position, const std::string& headers) override {
    closeRequest();
    bodyPath_ = temporaryPath();
    headerPath_ = temporaryPath();
    statusPath_ = temporaryPath();
    if (bodyPath_.empty() || headerPath_.empty() || statusPath_.empty()) return false;

    // HttpDataSourceBase requests a bounded window. `curl -r position-` would override that bounded
    // header and let a server stream a whole multi-megabyte segment; keep the exact range so the
    // command returns once the window is read.
    std::string range = std::to_string(position) + "-";
    std::string requestHeaders;
    std::istringstream headerStream(headers);
    std::string header;
    while (std::getline(headerStream, header)) {
      if (!header.empty() && header.back() == '\r') header.pop_back();
      if (header.empty()) continue;
      if (header.rfind("Range:", 0) == 0) {
        range = trim(header.substr(6));
        const auto bytes = range.find("bytes=");
        if (bytes != std::string::npos) range = range.substr(bytes + 6);
        continue;
      }
      requestHeaders += " -H " + shellQuote(header);
    }

    std::ostringstream command;
    command << "curl -sS -L --connect-timeout " << (parameters_.connectTimeoutMs / 1000)
            // A DASH/Smooth segment can be several megabytes; the 8 s read timeout that is right for
            // a small HLS segment makes the first range request fail on a slower link.
            << " --max-time " << std::max<int64_t>(30, parameters_.readTimeoutMs / 1000)
            << " -D " << shellQuote(headerPath_)
            << " -o " << shellQuote(bodyPath_)
            << " -r " << shellQuote(range) << requestHeaders;
    command << " " << shellQuote(uri_) << " > " << shellQuote(statusPath_);

    const int status = std::system(command.str().c_str());
    if (status != 0) {
      MINILOG_ERROR("curl failed to read {} (exit={})", uri_, status);
      closeRequest();
      return false;
    }

    std::ifstream statusStream(statusPath_);
    std::string statusText;
    if (statusStream.is_open()) std::getline(statusStream, statusText);
    try {
      responseCode_ = std::stoi(trim(statusText));
    } catch (...) {
      responseCode_ = 0;
    }

    std::ifstream headerStreamFile(headerPath_);
    std::string line;
    while (headerStreamFile.is_open() && std::getline(headerStreamFile, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.rfind("HTTP/", 0) == 0) {
        // A redirect chain has several status lines; the last one is the response we consume.
        const auto codeStart = line.find(' ');
        if (codeStart != std::string::npos) {
          try {
            responseCode_ = std::stoi(line.substr(codeStart + 1));
          } catch (...) {
          }
        }
        responseHeaders_.clear();
        continue;
      }
      const auto separator = line.find(':');
      if (separator == std::string::npos) continue;
      responseHeaders_[toLower(trim(line.substr(0, separator)))] = trim(line.substr(separator + 1));
    }

    std::ifstream bodyStream(bodyPath_, std::ios::binary);
    if (!bodyStream.is_open()) {
      closeRequest();
      return false;
    }
    body_.assign(std::istreambuf_iterator<char>(bodyStream), std::istreambuf_iterator<char>());
    bodyOffset_ = 0;
    return true;
  }

  long read(uint8_t* buffer, size_t length) override {
    if (buffer == nullptr || bodyOffset_ >= body_.size()) return 0;
    const size_t available = body_.size() - bodyOffset_;
    const size_t count = std::min(available, length);
    std::memcpy(buffer, body_.data() + bodyOffset_, count);
    bodyOffset_ += count;
    return static_cast<long>(count);
  }

  void closeRequest() override {
    body_.clear();
    bodyOffset_ = 0;
    responseHeaders_.clear();
    responseCode_ = 0;
    for (std::string* path: { &bodyPath_, &headerPath_, &statusPath_ }) {
      if (!path->empty()) {
        std::error_code error;
        std::filesystem::remove(*path, error);
        path->clear();
      }
    }
  }

  [[nodiscard]] int getResponseCode() const override { return responseCode_; }

  [[nodiscard]] std::string getResponseHeader(const std::string& name) const override {
    const auto found = responseHeaders_.find(toLower(name));
    return found != responseHeaders_.end() ? found->second : std::string();
  }

private:
  std::string uri_;
  AVHttpDataSource::Parameters parameters_;
  std::string bodyPath_;
  std::string headerPath_;
  std::string statusPath_;
  std::string body_;
  size_t bodyOffset_ = 0;
  int responseCode_ = 0;
  std::map<std::string, std::string> responseHeaders_;
};

#if defined(CORAL_HAVE_LIBCURL)

/**
 * The connection of a build that links libcurl.
 *
 * <p>Compared with the command line fallback it keeps the easy handle (and therefore its connection
 * pool) between the range requests of a media, and it never writes the response to the filesystem:
 * the body is collected in memory, which is what a segment of a few megabytes wants.
 */
class LibcurlConnection final : public HttpDataSourceBase::Connection {
public:
  LibcurlConnection(std::string uri, AVHttpDataSource::Parameters parameters)
          : uri_(std::move(uri)), parameters_(std::move(parameters)) {
    static const bool initialized = [] {
      curl_global_init(CURL_GLOBAL_DEFAULT);
      return true;
    }();
    static_cast<void>(initialized);
    handle_ = curl_easy_init();
  }

  ~LibcurlConnection() override {
    closeRequest();
    if (handle_ != nullptr) {
      curl_easy_cleanup(handle_);
      handle_ = nullptr;
    }
  }

  bool openRequest(const long position, const std::string& headers) override {
    closeRequest();
    if (handle_ == nullptr) {
      return false;
    }
    std::string range = std::to_string(position) + "-";
    std::istringstream headerStream(headers);
    std::string header;
    while (std::getline(headerStream, header)) {
      if (!header.empty() && header.back() == '\r') header.pop_back();
      if (header.empty()) continue;
      if (header.rfind("Range:", 0) == 0) {
        range = trim(header.substr(6));
        const auto bytes = range.find("bytes=");
        if (bytes != std::string::npos) range = range.substr(bytes + 6);
        continue;
      }
      requestHeaders_ = curl_slist_append(requestHeaders_, header.c_str());
    }
    curl_easy_setopt(handle_, CURLOPT_URL, uri_.c_str());
    curl_easy_setopt(handle_, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle_, CURLOPT_CONNECTTIMEOUT_MS,
      static_cast<long>(parameters_.connectTimeoutMs));
    // A DASH/Smooth segment can take longer than an HLS one on a slow link.
    curl_easy_setopt(handle_, CURLOPT_TIMEOUT_MS,
      static_cast<long>(std::max<int64_t>(30000, parameters_.readTimeoutMs)));
    // A server that accepts the request and then stops sending must not keep the load (and the
    // player's teardown) blocked for the whole timeout: a transfer that moves less than a byte per
    // second for five seconds is treated as stalled, which is what turns "the stream died" into a
    // retry instead of a hang.
    curl_easy_setopt(handle_, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(handle_, CURLOPT_LOW_SPEED_TIME, 5L);
    curl_easy_setopt(handle_, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(handle_, CURLOPT_HTTPHEADER, requestHeaders_);
    curl_easy_setopt(handle_, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(handle_, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle_, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(handle_, CURLOPT_WRITEDATA, this);
    curl_easy_setopt(handle_, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(handle_, CURLOPT_HEADERDATA, this);

    body_.clear();
    bodyOffset_ = 0;
    responseHeaders_.clear();
    responseCode_ = 0;
    const CURLcode result = curl_easy_perform(handle_);
    if (result != CURLE_OK) {
      MINILOG_ERROR("libcurl failed to read {}: {}", uri_, curl_easy_strerror(result));
      closeRequest();
      return false;
    }
    long code = 0;
    curl_easy_getinfo(handle_, CURLINFO_RESPONSE_CODE, &code);
    responseCode_ = static_cast<int>(code);
    return true;
  }

  long read(uint8_t* buffer, const size_t length) override {
    if (buffer == nullptr || bodyOffset_ >= body_.size()) {
      return 0;
    }
    const size_t available = body_.size() - bodyOffset_;
    const size_t count = std::min(available, length);
    std::memcpy(buffer, body_.data() + bodyOffset_, count);
    bodyOffset_ += count;
    return static_cast<long>(count);
  }

  void closeRequest() override {
    body_.clear();
    bodyOffset_ = 0;
    responseHeaders_.clear();
    responseCode_ = 0;
    if (requestHeaders_ != nullptr) {
      curl_slist_free_all(requestHeaders_);
      requestHeaders_ = nullptr;
    }
    if (handle_ != nullptr) {
      curl_easy_setopt(handle_, CURLOPT_HTTPHEADER, static_cast<curl_slist*>(nullptr));
      curl_easy_reset(handle_);
    }
  }

  [[nodiscard]] int getResponseCode() const override { return responseCode_; }

  [[nodiscard]] std::string getResponseHeader(const std::string& name) const override {
    const auto found = responseHeaders_.find(toLower(name));
    return found != responseHeaders_.end() ? found->second : std::string();
  }

private:
  static size_t onBody(char* data, size_t size, size_t count, void* userdata) {
    auto* self = static_cast<LibcurlConnection*>(userdata);
    self->body_.append(data, size * count);
    return size * count;
  }

  static size_t onHeader(char* data, size_t size, size_t count, void* userdata) {
    auto* self = static_cast<LibcurlConnection*>(userdata);
    std::string line(data, size * count);
    if (!line.empty() && line.back() == '\n') line.pop_back();
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("HTTP/", 0) == 0) {
      // A redirect chain has several status lines; the last one is the response we consume.
      const auto codeStart = line.find(' ');
      if (codeStart != std::string::npos) {
        try {
          self->responseCode_ = std::stoi(line.substr(codeStart + 1));
        } catch (...) {
        }
      }
      self->responseHeaders_.clear();
      return size * count;
    }
    const auto separator = line.find(':');
    if (separator != std::string::npos) {
      self->responseHeaders_[toLower(trim(line.substr(0, separator)))] =
          trim(line.substr(separator + 1));
    }
    return size * count;
  }

  std::string uri_;
  AVHttpDataSource::Parameters parameters_;
  CURL* handle_ = nullptr;
  curl_slist* requestHeaders_ = nullptr;
  std::string body_;
  size_t bodyOffset_ = 0;
  int responseCode_ = 0;
  std::map<std::string, std::string> responseHeaders_;
};

#endif // CORAL_HAVE_LIBCURL

class LinuxHttpDataSource final : public HttpDataSourceBase {
public:
  explicit LinuxHttpDataSource(Parameters parameters) : HttpDataSourceBase(std::move(parameters)) {}

  [[nodiscard]] std::unique_ptr<Connection> createConnection(const std::string& uri) override {
#if defined(CORAL_HAVE_LIBCURL)
    return std::make_unique<LibcurlConnection>(uri, getParameters());
#else
    return std::make_unique<CurlCliConnection>(uri, getParameters());
#endif
  }
};

class LinuxHttpDataSourceFactory final : public AVHttpDataSourceFactory {
public:
  [[nodiscard]] std::shared_ptr<AVHttpDataSource>
  create(AVHttpDataSource::Parameters parameters) override {
    return std::make_shared<LinuxHttpDataSource>(std::move(parameters));
  }
};

} // namespace anonymous

bool isHttpDataSourceSupported() { return true; }

std::unique_ptr<AVHttpDataSourceFactory> createHttpDataSourceFactory() {
  return std::make_unique<LinuxHttpDataSourceFactory>();
}

} // namespace coral
