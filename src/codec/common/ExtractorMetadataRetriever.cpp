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

#include "ExtractorMetadataRetriever.h"

#include <coral/datasource/DataSource.h>
#include <coral/extractor/DefaultExtractorsFactory.h>
#include <coral/extractor/Reader.h>
#include <coral/media/Types.h>

#include <minilog/log.h>

#include <memory>
#include <utility>

namespace coral {

namespace {

/**
 * The number of chunks read while waiting for the formats of the tracks of a media.
 *
 * <p>A reader stops preparing as soon as the first track is declared, while the format of a track may
 * only be published once the container was parsed: a WAV file, for instance, declares its track before
 * it read the header that describes it. The retriever reads until every track it knows has a format,
 * and a container that never publishes one is given up on after this many reads rather than read in
 * full.
 */
constexpr int kMaxFormatReads = 32;

/** Returns whether a track of the media was declared without its format being published. */
bool hasMissingFormat(const AVReader& reader) {
  for (const int trackId : reader.getTrackIds()) {
    if (reader.getTrackFormat(trackId) == nullptr) {
      return true;
    }
  }
  return false;
}

/** Returns whether any published track format can be extended but has not seen a movie fragment. */
bool needsFragmentScan(const AVReader& reader) {
  for (const int trackId : reader.getTrackIds()) {
    const auto format = reader.getTrackFormat(trackId);
    if (format != nullptr && format->canContainFragments() && !format->containsFragments()) {
      return true;
    }
  }
  return false;
}

} // namespace anonymous

ExtractorMetadataRetriever::ExtractorMetadataRetriever(std::string url,
        AVDataSourceFactory dataSourceFactory) noexcept
    : mUrl(std::move(url)),
      mDataSourceFactory(std::move(dataSourceFactory)) {
}

ExtractorMetadataRetriever::~ExtractorMetadataRetriever() {
  std::lock_guard<std::mutex> lock(mMutex);
  releaseLocked();
}

void ExtractorMetadataRetriever::cancelLoading() {
  mCancelled.store(true, std::memory_order_release);
  std::shared_ptr<AVDataSource> active;
  {
    const std::lock_guard<std::mutex> lock(mActiveDataSourceMutex);
    active = mActiveDataSource;
  }
  if (active != nullptr) {
    active->cancel();
  }
}

int ExtractorMetadataRetriever::getTrackCount() {
  std::lock_guard<std::mutex> lock(mMutex);
  prepareLocked();
  return static_cast<int>(mTrackIds.size());
}

std::shared_ptr<MediaFormat> ExtractorMetadataRetriever::getTrackFormat(const int trackIndex) {
  std::lock_guard<std::mutex> lock(mMutex);
  if (!prepareLocked()) {
    return nullptr;
  }
  if (trackIndex < 0 || trackIndex >= static_cast<int>(mTrackIds.size())) {
    return nullptr;
  }
  return mReader != nullptr ? mReader->getTrackFormat(mTrackIds[trackIndex]) : nullptr;
}

bool ExtractorMetadataRetriever::prepareLocked() {
  if (mPrepared) {
    return true;
  }
  if (mPrepareFailed) {
    // A media that was refused once is refused again: the retriever is asked about the same url.
    return false;
  }
  if (mCancelled.load(std::memory_order_acquire)) {
    mPrepareFailed = true;
    return false;
  }
  mPrepareFailed = true;
  if (mUrl.empty()) {
    MINILOG_WARN("the metadata of a media without a url cannot be read");
    return false;
  }

  // The media is read with the data source of its scheme, exactly as the player reads it: the asset
  // of the platform, the media of a content provider and a file of the file system are all uris.
  std::shared_ptr<AVDataSource> dataSource;
  if (mDataSourceFactory) {
    dataSource = mDataSourceFactory(mUrl);
    if (dataSource == nullptr) {
      MINILOG_WARN("the metadata of {} was not read: the data source factory returned nothing", mUrl);
      return false;
    }
  } else {
    dataSource = std::make_shared<AVDefaultDataSource>();
  }
  {
    const std::lock_guard<std::mutex> lock(mActiveDataSourceMutex);
    mActiveDataSource = dataSource;
  }
  const auto clearActive = [this, &dataSource]() {
    const std::lock_guard<std::mutex> lock(mActiveDataSourceMutex);
    if (mActiveDataSource == dataSource) {
      mActiveDataSource.reset();
    }
  };
  if (!dataSource->open(mUrl)) {
    MINILOG_WARN("the metadata of {} was not read: the data source could not open it", mUrl);
    clearActive();
    return false;
  }
  if (mCancelled.load(std::memory_order_acquire)) {
    dataSource->close();
    clearActive();
    return false;
  }
  const int fileType = FileTypes::inferFileTypeFromUrl(mUrl);
  auto reader = std::make_unique<AVReader>(
    dataSource, AVExtractorsFactory::createDefault(fileType), fileType);
  if (!reader->prepare()) {
    MINILOG_WARN("the metadata of {} was not read: {}", mUrl, reader->getLastError());
    // The data source of the reader is the one that was opened here, and the reader did not take it
    // over: closing it here is what releases the platform object of an asset or a provider.
    dataSource->close();
    clearActive();
    return false;
  }
  if (mCancelled.load(std::memory_order_acquire)) {
    clearActive();
    return false;
  }

  // The formats of the tracks are what the caller asks for, and a container may publish them after
  // the reader prepared: read the media until every declared track has one.
  bool missingFormat = hasMissingFormat(*reader);
  for (int read = 0; read < kMaxFormatReads && missingFormat; ++read) {
    if (mCancelled.load(std::memory_order_acquire)) {
      clearActive();
      return false;
    }
    const int result = reader->read();
    missingFormat = hasMissingFormat(*reader);
    if (result == AVReader::kResultError ||
        (result == AVReader::kResultEndOfInput && missingFormat)) {
      break;
    }
  }
  // A fragmented movie declares its ability to hold fragments in the movie box, before the first
  // movie fragment is parsed. Prime the reader through the first fragment so the asset can report
  // whether it actually contains fragments, not only that it could.
  for (int read = 0; read < kMaxFormatReads && needsFragmentScan(*reader); ++read) {
    if (mCancelled.load(std::memory_order_acquire)) {
      clearActive();
      return false;
    }
    const int result = reader->read();
    if (result == AVReader::kResultError || result == AVReader::kResultEndOfInput) {
      break;
    }
  }

  mTrackIds = reader->getTrackIds();
  mReader = std::move(reader);
  mDataSource = std::move(dataSource);
  mPrepared = true;
  mPrepareFailed = false;
  return true;
}

void ExtractorMetadataRetriever::releaseLocked() {
  mTrackIds.clear();
  mReader.reset();
  if (mDataSource != nullptr) {
    mDataSource->close();
    mDataSource.reset();
  }
  {
    const std::lock_guard<std::mutex> lock(mActiveDataSourceMutex);
    mActiveDataSource.reset();
  }
  mPrepared = false;
  mPrepareFailed = false;
}

} // namespace coral
