cmake_minimum_required(VERSION 3.19)
set(TARGET ffcodec)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})
# The module's private headers live beside its sources (`private/ffcodec/...`) and the sources include
# them by that relative path, so the module directory is an include root of its own.
set(PRIVATE_HDR_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# ==================================================================================================
# Sources and headers
# ==================================================================================================

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegAudioCodecFactory.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegAudioDecoder.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegAudioEncoder.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegAudioFileReader.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegExtractor.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegMetadataRetriever.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegMuxer.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegPlatformVideoCodecFactory.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegVideoCodecFactory.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegVideoDecoder.h
    ${PUBLIC_HDR_DIR}/coral/ffcodec/FfmpegVideoEncoder.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegCodecSupport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegAudioCodecFactory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegAudioDecoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegAudioEncoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegAudioFileReader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegMetadataRetriever.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegPlatformVideoCodecFactory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegVideoCodecFactory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegVideoDecoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FfmpegVideoEncoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SimpleAudioDecoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SimpleVideoDecoder.cpp
)

set(PRIVATE_HDRS
    ${PRIVATE_HDR_DIR}/private/ffcodec/FfmpegCodecSupport.h
    ${PRIVATE_HDR_DIR}/private/ffcodec/FfmpegUtils.h
    ${PRIVATE_HDR_DIR}/private/ffcodec/SimpleAudioDecoder.h
    ${PRIVATE_HDR_DIR}/private/ffcodec/SimpleDecoder.h
    ${PRIVATE_HDR_DIR}/private/ffcodec/SimpleVideoDecoder.h
)

# ==================================================================================================
# Includes & target definition
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(${TARGET} OBJECT ${PRIVATE_HDRS} ${PUBLIC_HDRS} ${SRCS})

# A public ffcodec header includes `private/ffcodec/FfmpegUtils.h`, so the module directory is part of
# the public header closure: a consumer (media-registry, the tests) needs it on its include path.
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)

target_link_libraries(${TARGET} PUBLIC codec)
target_link_libraries(${TARGET} PRIVATE minilog)

# FFmpeg and libyuv are resolved by cmake/CoralMediaDependencies.cmake before this module is added;
# naming them here is what puts them in the link line. libyuv converts between the planar formats FFmpeg
# produces and the NV12/I420 buffers the framework's video path uses. The definition is PUBLIC because
# media-registry's framework factories compile their FFmpeg branch from it.
if (CORAL_SUPPORTS_FFMPEG)
  target_link_libraries(${TARGET} PUBLIC FFmpeg::ffmpeg)
  target_link_libraries(${TARGET} PRIVATE yuv)
  target_compile_definitions(${TARGET} PUBLIC CORAL_SUPPORTS_FFMPEG)
endif ()

# ==================================================================================================
# Installation
# ==================================================================================================


# ==================================================================================================
# Test
# ==================================================================================================
