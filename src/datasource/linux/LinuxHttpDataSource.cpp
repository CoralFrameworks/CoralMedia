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
 * The development image does not ship libcurl headers, while the runtime does ship the `curl`
 * command. The connection therefore performs one request with the command and leaves the response in
 * a private temporary file; HttpDataSourceBase still owns the range/window strategy. The command is
 * invoked with an argv-style quoted command line and every URL/header is single-quoted, so a URL that
 * contains shell metacharacters cannot inject a second command.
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

class LinuxHttpDataSource final : public HttpDataSourceBase {
public:
  explicit LinuxHttpDataSource(Parameters parameters) : HttpDataSourceBase(std::move(parameters)) {}

  [[nodiscard]] std::unique_ptr<Connection> createConnection(const std::string& uri) override {
    return std::make_unique<CurlCliConnection>(uri, getParameters());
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
