# ==================================================================================================
# CoralMedia
# ==================================================================================================
# The media framework: the `media` data model plus the datasource, extractor, codec, muxer, media-registry
# and (optionally) ffcodec modules. The modules live under modules/; this root resolves the framework's
# dependencies and gives a standalone checkout the same entry point as the application.
#
# Two ways this repository is built, both through this file:
#
#   standalone, as its own project
#     git -c submodule.third_party/libz.update=checkout \
#         -c submodule.third_party/libyuv.update=checkout \
#         -c submodule.third_party/libgtest.update=checkout \
#         -c submodule.external/CoralCore.update=checkout \
#         submodule update --init --recursive
#     cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#     cmake --build build
#     ctest --test-dir build --output-on-failure
#
#   as frameworks/CoralMedia inside the application
#     The application's cmake/Dependencies.cmake adds CoralCore, libz, libyuv and libgtest before
#     CoralMedia, so cmake/CoralMediaDependencies.cmake finds every target already defined and adds
#     nothing: the sibling frameworks/CoralCore is the one that is built, and no submodule of this
#     repository is downloaded into the application tree. Every entry in .gitmodules carries
#     `update = none` for exactly that reason, which is also why the standalone bootstrap above
#     overrides the strategy per submodule.
#
# FFmpeg is optional. It is the platform codec backend on Linux, so it defaults on there; on the
# platforms with their own codec API (Windows Media Foundation, Apple VideoToolbox) it stays off by
# default. -DCORAL_SUPPORTS_FFMPEG=ON adds the ffcodec module, which needs the prebuilt package
# under third_party/ffmpeg.

cmake_minimum_required(VERSION 3.19)
project(CoralMedia LANGUAGES CXX)

# The Apple platform layer of the codec module is Objective-C++: the AVFoundation extractor and
# muxer are written against the Objective-C classes of the framework. The language has to be
# enabled before the module is added, otherwise CMake has no rule for its `.mm` sources.
if (APPLE)
  enable_language(OBJCXX)
endif ()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ==================================================================================================
# Library type
#
# `CORAL_BUILD_LIBRARY_SHARED=ON` builds the framework as one shared object, `libcoral-media.so` /
# `coral-media.dll` / `libcoral-media.dylib`, instead of one archive. The option has the same name,
# default and meaning in every Coral framework, and a top-level project sets it once.
# ==================================================================================================
option(CORAL_BUILD_LIBRARY_SHARED
    "Build the CoralMedia library as a shared library (libcoral-media.so / coral-media.dll)" OFF)

if (CORAL_BUILD_LIBRARY_SHARED AND MSVC)
  # A shared library needs *one* heap: with the static CRT every module gets its own, and a string built
  # in the library and destroyed in the program trips the debug heap (`__acrt_first_block == header`).
  set(USE_STATIC_CRT OFF CACHE BOOL "Link against the static runtime libraries." FORCE)
  message(STATUS "CoralMedia: shared build; using the dynamic CRT (USE_STATIC_CRT forced OFF)")
endif ()

set(CORAL_MEDIA_LIBRARY_TYPE STATIC)
if (CORAL_BUILD_LIBRARY_SHARED)
  set(CORAL_MEDIA_LIBRARY_TYPE SHARED)
  # Everything inside a shared object has to be position independent, including the static archives
  # merged into it.
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  # Library artifacts go to `lib`, the programs that link them to `bin`.
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endif ()

# Installs the framework library: every library artifact goes to `lib`, including the Windows DLL, so
# the installed layout is one `bin` for programs and one `lib` for everything they load.
function(coral_media_install target)
  if (CORAL_BUILD_LIBRARY_SHARED)
    if (DEFINED CORAL_VERSION AND NOT CORAL_VERSION STREQUAL "")
      string(REGEX MATCH "^[0-9]+" major "${CORAL_VERSION}")
      if (NOT major STREQUAL "")
        set_target_properties(${target} PROPERTIES VERSION "${CORAL_VERSION}" SOVERSION "${major}")
      endif ()
    endif ()
  endif ()
  install(TARGETS ${target} ${ARGN}
      RUNTIME DESTINATION bin
      LIBRARY DESTINATION lib
      ARCHIVE DESTINATION lib)
endfunction()

include(cmake/CoralBuild.cmake)
coral_media_global_build_settings()

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(CORAL_MEDIA_TOP_LEVEL ON)
else ()
  set(CORAL_MEDIA_TOP_LEVEL OFF)
endif ()

if (CORAL_MEDIA_TOP_LEVEL)
  if (NOT DEFINED IS_HOST_PLATFORM)
    set(IS_HOST_PLATFORM TRUE)
  endif ()
  # The public switch: a caller's -DCORAL_BUILD_TESTS=OFF must win over the standalone default of ON.
  if (NOT DEFINED CORAL_BUILD_TESTS)
    set(CORAL_BUILD_TESTS ON CACHE BOOL "Build the CoralMedia tests")
  endif ()
else ()
  if (NOT DEFINED CORAL_BUILD_TESTS)
    set(CORAL_BUILD_TESTS OFF CACHE BOOL "Build the CoralMedia tests")
  endif ()
endif ()
# The module-level name mirrors the public one, and is forced so that changing the public switch in an
# existing build tree takes effect on the next configure rather than being masked by the old cache entry.
set(CORAL_MEDIA_BUILD_TESTS ${CORAL_BUILD_TESTS} CACHE BOOL "Build the CoralMedia tests" FORCE)
set(CORAL_BUILD_TESTS ${CORAL_MEDIA_BUILD_TESTS})
if (CORAL_BUILD_TESTS)
  enable_testing()
endif ()

# ==================================================================================================
# Feature switches
# ==================================================================================================
# The application root sets these before adding the framework; the defaults here match it so a standalone
# checkout works without a cache file.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  option(CORAL_SUPPORTS_FFMPEG "Build the FFmpeg-backed ffcodec module" ON)
else ()
  option(CORAL_SUPPORTS_FFMPEG "Build the FFmpeg-backed ffcodec module" OFF)
endif ()

# ==================================================================================================
# Test fixtures
# ==================================================================================================
# A framework checkout keeps its fixtures in testdata/; the application keeps them in assets/ at its
# root, which is two directories above frameworks/CoralMedia. Neither layout is required when a suite
# passes its fixtures as arguments, so an undefined value is left undefined.
if (NOT DEFINED CORAL_TEST_DATA_DIR)
  if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/testdata")
    set(CORAL_TEST_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/testdata")
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../assets")
    set(CORAL_TEST_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../assets")
  endif ()
endif ()


# ==================================================================================================
# Dependencies
# ==================================================================================================
# Resolves CoralCore and every third-party target the modules link, for a configure that starts here.
# The application root resolves them itself; the manifest is guarded by `NOT TARGET`, so including it
# there adds nothing.
include("${CMAKE_CURRENT_LIST_DIR}/cmake/CoralMediaDependencies.cmake")

if ((NOT TARGET coral-core AND NOT TARGET utils) OR NOT TARGET z)
  message(FATAL_ERROR
      "CoralMedia dependency targets are missing. Configure this repository standalone so that "
      "cmake/CoralMediaDependencies.cmake runs, or add CoralCore and the application's third-party "
      "targets before CoralMedia.")
endif ()

# The media-only third-party libraries now live in this repository. The application's shared
# third-party tree (libyuv/libz/libgtest) is outside it; keep EXTERNAL pointing here so the modules
# read this framework's own tree.
set(EXTERNAL "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

# The one include root of the framework: every public header lives under it.
set(CORAL_MEDIA_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")

# ==================================================================================================
# Modules
# ==================================================================================================
# CoralMedia is data-only: it must not depend on CoralGraphics. The media data model stays usable by a
# media-only consumer, which is why the modules are added one by one rather than from a list.
add_subdirectory(src/media)
add_subdirectory(src/executor)
add_subdirectory(src/datasource)
add_subdirectory(src/extractor)
add_subdirectory(src/codec)
add_subdirectory(src/muxer)

if (CORAL_SUPPORTS_FFMPEG)
  add_subdirectory(src/ffcodec)
endif ()

add_subdirectory(src/media-registry)

# ==================================================================================================
# The framework library
#
# The modules are object libraries: their objects are merged into `coral-media` (or
# `libcoral-media.so` when `CORAL_BUILD_LIBRARY_SHARED` is on), so a consumer links one name and the
# archive is self-contained. The include root is published because the public headers of every module
# live under it (`<coral/media/...>`, `<coral/codec/...>`).
# ==================================================================================================
set(CORAL_MEDIA_MODULES media executor datasource extractor codec muxer media-registry)
if (CORAL_SUPPORTS_FFMPEG)
  list(APPEND CORAL_MEDIA_MODULES ffcodec)
endif ()

add_library(coral-media ${CORAL_MEDIA_LIBRARY_TYPE} src/CoralMedia.cpp)
target_include_directories(coral-media
    PUBLIC $<BUILD_INTERFACE:${CORAL_MEDIA_INCLUDE_DIR}> $<INSTALL_INTERFACE:include>)
# The public headers include <coral/utils/...> and <coral/core/...>, so the foundation has to reach every
# consumer of this library, not only its own objects.
target_link_libraries(coral-media PUBLIC coral-core)

set_target_properties(coral-media PROPERTIES FOLDER Libs)

foreach (_module ${CORAL_MEDIA_MODULES})
  # BUILD_INTERFACE keeps the object libraries, their usage requirements and their link dependencies in
  # the build tree while leaving the install interface clean: object libraries are not installed.
  target_link_libraries(coral-media PRIVATE $<BUILD_INTERFACE:${_module}>)
endforeach ()

coral_media_install(coral-media)
install(DIRECTORY ${CORAL_MEDIA_INCLUDE_DIR}/coral DESTINATION include
    FILES_MATCHING PATTERN "*.h")

# ==================================================================================================
# Tests
#
# Each module keeps its suite next to it in tests/<module>; the root adds them because a module's
# CMakeLists is only about the library it builds.
# ==================================================================================================
if (CORAL_BUILD_TESTS)
  foreach (_module ${CORAL_MEDIA_MODULES})
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_module}/CMakeLists.txt")
      add_subdirectory(tests/${_module})
    endif ()
  endforeach ()
endif ()

# ==================================================================================================
# Examples
# ==================================================================================================
# The validation program: it encodes synthetic audio and video, muxes them, demuxes the file and
# decodes the tracks, so a standalone configure proves the four stages work in the tree that was just
# built. The project is also configurable on its own (`cmake -S examples ...`); an application that
# adds this framework as a subproject does not get example executables.
if (CORAL_MEDIA_TOP_LEVEL)
  add_subdirectory(examples)
endif ()
