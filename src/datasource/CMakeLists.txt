cmake_minimum_required(VERSION 3.19)
set(TARGET datasource)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})

# ==================================================================================================
# Sources and headers
# ==================================================================================================
# The module holds the data sources that read the bytes of a media, i.e. the counterpart of the
# ExoPlayer data sources: a file of the local file system, an in memory buffer, the uri of either of
# them, and an http or an https uri.
#
# The http data source is the only one that is implemented by a platform: the interface is common, and
# the file that talks to a server belongs to the platform. HttpDataSourceBase holds what does not
# depend on a platform, i.e. the window the reads are served from.

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/datasource/AndroidDataSource.h
    ${PUBLIC_HDR_DIR}/coral/datasource/DataSource.h
    ${PUBLIC_HDR_DIR}/coral/datasource/DarwinDataSource.h
    ${PUBLIC_HDR_DIR}/coral/datasource/HttpDataSource.h
    ${PUBLIC_HDR_DIR}/coral/datasource/MediaResourceCache.h
    ${PUBLIC_HDR_DIR}/coral/datasource/MediaResourceDownloader.h
    ${PUBLIC_HDR_DIR}/coral/datasource/CachedResourceDataSource.h
)

set(PRIVATE_HDRS
    ${CMAKE_CURRENT_SOURCE_DIR}/HttpDataSourceBase.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/DataSource.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/HttpDataSourceBase.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaResourceCache.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaResourceDownloader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/CachedResourceDataSource.cpp
)

# ==================================================================================================
# Platform sources
# ==================================================================================================

if (WIN32)
  # The media of an http uri is read with WinHTTP, the http API of the platform.
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/win32/WinHttpDataSource.cpp
  )
elseif (APPLE)
  # The media of an http uri is read with NSURLSession, the http API of the platform.
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinHttpDataSource.mm
  )
elseif (UNIX AND NOT ANDROID)
  # libcurl is the normal Linux connection; a build whose image only has the `curl` command keeps a
  # fallback that drives it (see LinuxHttpDataSource.cpp).
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/linux/LinuxHttpDataSource.cpp
  )
  find_package(CURL QUIET)
else ()
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/UnsupportedHttpDataSource.cpp
  )
endif ()

if (ANDROID)
  # The assets, the raw resources and the media of a content provider are read through the platform,
  # which is reached through the jni module: an asset or a resource is a region of the APK, and the
  # media of a content uri is a region of the file a provider hands out.
  list(APPEND PRIVATE_HDRS
      ${CMAKE_CURRENT_SOURCE_DIR}/android/AndroidDataSourceSupport.h
  )
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/android/AndroidDataSourceSupport.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/AssetDataSource.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/ContentDataSource.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/FileDescriptorDataSource.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/RawResourceDataSource.cpp
  )
endif ()

if (APPLE)
  # The file of the local file system and the resource of the main bundle are read with Foundation:
  # a url the system picker returned is security scoped, and a bundle resource is looked up rather
  # than named by a path.
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinDataSource.mm
  )
endif ()

# ==================================================================================================
# Include and target definitions
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(${TARGET} OBJECT ${PUBLIC_HDRS} ${PRIVATE_HDRS} ${SRCS})
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
target_link_libraries(${TARGET} PRIVATE minilog)

if (UNIX AND NOT APPLE AND NOT ANDROID AND CURL_FOUND)
  # The connection is verified at build time, so the fallback that shells out to `curl` is only
  # compiled into an image that cannot link libcurl.
  target_compile_definitions(${TARGET} PRIVATE CORAL_HAVE_LIBCURL=1)
  target_link_libraries(${TARGET} PRIVATE CURL::libcurl)
endif ()
if (ANDROID)
  target_link_libraries(${TARGET} PRIVATE jni)
endif ()
if (WIN32)
  target_link_libraries(${TARGET} PRIVATE winhttp)
endif ()
if (APPLE)
  find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
  target_link_libraries(${TARGET} PRIVATE ${FOUNDATION_FRAMEWORK})
  set_source_files_properties(
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinDataSource.mm
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinHttpDataSource.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(${TARGET} PROPERTIES
      OBJCXX_STANDARD 20
      OBJCXX_STANDARD_REQUIRED ON
  )
endif ()
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)

# ==================================================================================================
# Compiler flags
# ==================================================================================================
if (MSVC)
  target_compile_options(${TARGET} PRIVATE $<$<CONFIG:Release>:/fp:fast>)
else ()
  target_compile_options(${TARGET} PRIVATE $<$<CONFIG:Release>:-ffast-math -fno-finite-math-only>)
  target_compile_options(${TARGET} PRIVATE -Wno-deprecated-register)
endif ()

# ==================================================================================================
# Installation
# ==================================================================================================


# ==================================================================================================
# Tests
# ==================================================================================================
if (CORAL_BUILD_TESTS)

  enable_testing()
  # (tests live in tests/<module> at the repository root now)

endif ()
