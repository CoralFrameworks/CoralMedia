cmake_minimum_required(VERSION 3.19)
set(TARGET codec)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})

# ==================================================================================================
# Sources and headers
# ==================================================================================================
set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/codec/AudioFileReader.h
    ${PUBLIC_HDR_DIR}/coral/codec/AudioFileWriter.h
    ${PUBLIC_HDR_DIR}/coral/codec/CodecTypes.h
    ${PUBLIC_HDR_DIR}/coral/codec/Error.h
    ${PUBLIC_HDR_DIR}/coral/codec/HardwareVideo.h
    ${PUBLIC_HDR_DIR}/coral/codec/CryptoConfig.h
    ${PUBLIC_HDR_DIR}/coral/codec/MediaCodec.h
    ${PUBLIC_HDR_DIR}/coral/codec/MediaCodecFactory.h
    ${PUBLIC_HDR_DIR}/coral/codec/MediaExtractor.h
    ${PUBLIC_HDR_DIR}/coral/codec/MediaMetadataRetriever.h
    ${PUBLIC_HDR_DIR}/coral/codec/MediaMuxer.h
    ${PUBLIC_HDR_DIR}/coral/codec/Utilities.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/common/AudioFileReader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/AudioFileWriter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/AudioMuxFileWriter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/AudioMuxFileWriter.h
    ${CMAKE_CURRENT_SOURCE_DIR}/common/ExtractorMetadataRetriever.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/ExtractorMetadataRetriever.h
    ${CMAKE_CURRENT_SOURCE_DIR}/common/WaveFileReader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/WaveFileReader.h
    ${CMAKE_CURRENT_SOURCE_DIR}/common/WaveFileWriter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/WaveFileWriter.h
    ${CMAKE_CURRENT_SOURCE_DIR}/AudioCodec.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/CodecTypes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaMetadataRetriever.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PcmAudioDecoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PcmAudioDecoder.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Utilities.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/VideoCodec.cpp
)

if (NOT CORAL_SUPPORTS_FFMPEG)
  # ProgressiveMediaSource asks for the FFmpeg extractor of an MPEG program stream even in a build
  # without ffcodec; the stub keeps the symbol resolvable and reports "unavailable".
  list(APPEND SRCS ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegExtractorFallback.cpp)
endif ()

# ==================================================================================================
# Platform code sources
# ==================================================================================================

if (ANDROID)
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecAudioDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecAudioDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecAudioEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecAudioEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecBuffer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecSurface.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecUtils.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecUtils.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecVideoDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecVideoDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecVideoEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaCodecVideoEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaExtractor.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaExtractor.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaMuxer.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/MediaMuxer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeAudioDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeAudioDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeAudioEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeAudioEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeExtractor.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeExtractor.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeMuxer.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeMuxer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeSurface.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeSurface.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeVideoDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeVideoDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeVideoEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NativeVideoEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NdkAudioFileReader.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/android/NdkAudioFileReader.h
  )
endif ()


if (APPLE)
  # The Darwin platform layer. The audio codecs and the audio files are AudioToolbox based and
  # plain C++; the video codecs are VideoToolbox based and plain C++; the extractor and the muxer
  # are AVFoundation based and Objective-C++ because those classes only exist as Objective-C.
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioFileReader.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioFileReader.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioFileWriter.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinAudioFileWriter.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinHardwarePixelBuffer.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinHardwarePixelBuffer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaUtils.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaUtils.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinVideoDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinVideoDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinVideoEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinVideoEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaExtractor.mm
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaExtractor.h
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaMuxer.mm
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaMuxer.h
  )
endif ()

if (WIN32)
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/win/D3D11VAHardwarePixelBuffer.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/D3D11VAHardwarePixelBuffer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/D3D11VAVideoDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/D3D11VAVideoDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/H264DxvaParser.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/H264DxvaParser.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioFileReader.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioFileReader.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioFileWriter.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfAudioFileWriter.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfExtractorByteStream.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfExtractorByteStream.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfMediaExtractor.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfMediaExtractor.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfMediaMuxer.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfMediaMuxer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfMediaUtils.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfMediaUtils.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfTransform.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfTransform.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfHardwarePixelBuffer.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfHardwarePixelBuffer.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfHardwareVideoEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfHardwareVideoEncoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfVideoDecoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfVideoDecoder.h
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfVideoEncoder.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/win/WmfVideoEncoder.h
  )
endif ()

if (LINUX)
  # Linux has no OS codec API: the platform layer asks the FFmpeg factories for the codecs,
  # containers and audio files. It lives with the codec module so the built-in factories use it
  # exactly like the Media Foundation and VideoToolbox layers of the other platforms.
  list(APPEND SRCS
      ${CMAKE_CURRENT_SOURCE_DIR}/linux/LinuxPlatformCodec.cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/linux/LinuxPlatformCodec.h)
endif ()

# ==================================================================================================
# Include and target definitions
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(${TARGET} OBJECT ${PUBLIC_HDRS} ${SRCS})

target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)

target_link_libraries(${TARGET} PUBLIC media)
# The interface of a platform extractor is the interface of the extractor module, so that the extractor of
# a platform and a built-in one are interchangeable.
target_link_libraries(${TARGET} PUBLIC extractor)
target_link_libraries(${TARGET} PRIVATE minilog)

if (ANDROID)
  target_link_libraries(${TARGET} PRIVATE android jni mediandk)
endif ()

if (WIN32)
  # The hardware output path views and shares ID3D11Texture2D, whose IIDs are in d3d11.lib.
  target_link_libraries(${TARGET} PRIVATE mfplat mfreadwrite mfuuid mf mfcore ole32 d3d11)
endif ()

if (APPLE)
  # The platform layers: AVFoundation for the containers, AudioToolbox for the audio codecs and the
  # audio files, VideoToolbox/CoreVideo for the video codecs and their zero-copy frames.
  find_library(AVFOUNDATION_FRAMEWORK AVFoundation REQUIRED)
  find_library(AUDIOTOOLBOX_FRAMEWORK AudioToolbox REQUIRED)
  find_library(VIDEOTOOLBOX_FRAMEWORK VideoToolbox REQUIRED)
  find_library(COREMEDIA_FRAMEWORK CoreMedia REQUIRED)
  find_library(COREVIDEO_FRAMEWORK CoreVideo REQUIRED)
  find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
  find_library(COREGRAPHICS_FRAMEWORK CoreGraphics REQUIRED)
  find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
  target_link_libraries(${TARGET} PRIVATE
      ${AVFOUNDATION_FRAMEWORK}
      ${AUDIOTOOLBOX_FRAMEWORK}
      ${VIDEOTOOLBOX_FRAMEWORK}
      ${COREMEDIA_FRAMEWORK}
      ${COREVIDEO_FRAMEWORK}
      ${COREFOUNDATION_FRAMEWORK}
      ${COREGRAPHICS_FRAMEWORK}
      ${FOUNDATION_FRAMEWORK}
  )
  # The AVFoundation classes are only usable under ARC; the two `.mm` translation units are the only
  # Objective-C++ the target compiles.
  set_source_files_properties(
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaExtractor.mm
      ${CMAKE_CURRENT_SOURCE_DIR}/darwin/DarwinMediaMuxer.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc"
  )
  set_target_properties(${TARGET} PROPERTIES
      OBJCXX_STANDARD 20
      OBJCXX_STANDARD_REQUIRED ON
  )
endif ()

if (WIN32)
  # The media foundation headers include windows.h which defines the min/max macros, they conflict
  # with the std::min/std::max usage of the implementation.
  add_definitions(-DNOMINMAX)
endif ()

# ==================================================================================================
# Compiler flags
# ==================================================================================================
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if (NOT CYGWIN)
  set(CMAKE_CXX_EXTENSIONS OFF)
endif ()
if (MSVC)
  target_compile_options(${TARGET} PRIVATE $<$<CONFIG:Release>:/fp:fast>)
else ()
  target_compile_options(${TARGET} PRIVATE $<$<CONFIG:Release>:-ffast-math>)
  target_compile_options(${TARGET} PRIVATE -Wno-deprecated-register)
endif ()

# ==================================================================================================
# Installation
# ==================================================================================================


# ==================================================================================================
# Samples and tests
# ==================================================================================================
if (IS_HOST_PLATFORM)
  # (the samples live in examples/codec now)
endif ()

# The suites link GoogleTest, so they follow the framework-wide test switch rather than only the
# platform one; the samples above are plain programs and need neither.
if (CORAL_BUILD_TESTS AND IS_HOST_PLATFORM)
  enable_testing()
  # (tests live in tests/<module> at the repository root now)
endif ()

