cmake_minimum_required(VERSION 3.19)
set(TARGET media)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})

# ==================================================================================================
# Sources and headers
# ==================================================================================================

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/media/BlockBuffer.h
    ${PUBLIC_HDR_DIR}/coral/media/Buffer.h
    ${PUBLIC_HDR_DIR}/coral/media/ColorInfo.h
    ${PUBLIC_HDR_DIR}/coral/media/Configuration.h
    ${PUBLIC_HDR_DIR}/coral/media/CryptoInfo.h
    ${PUBLIC_HDR_DIR}/coral/media/CryptoDecryptor.h
    ${PUBLIC_HDR_DIR}/coral/media/Definitions.h
    ${PUBLIC_HDR_DIR}/coral/media/Format.h
    ${PUBLIC_HDR_DIR}/coral/media/Metadata.h
    ${PUBLIC_HDR_DIR}/coral/media/MetadataEntries.h
    ${PUBLIC_HDR_DIR}/coral/media/PacketBuffer.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBuffer.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBufferCpu.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBufferLockGuard.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBufferPool.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBufferD3D11.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBufferAndroid.h
    ${PUBLIC_HDR_DIR}/coral/media/PixelBufferIOSurface.h
    ${PUBLIC_HDR_DIR}/coral/media/SyncToken.h
    ${PUBLIC_HDR_DIR}/coral/media/SyncTokenD3D11.h
    ${PUBLIC_HDR_DIR}/coral/media/SurfaceFrameSource.h
    ${PUBLIC_HDR_DIR}/coral/media/SampleBuffer.h
    ${PUBLIC_HDR_DIR}/coral/media/Time.h
    ${PUBLIC_HDR_DIR}/coral/media/TimeRange.h
    ${PUBLIC_HDR_DIR}/coral/media/Types.h
    ${PUBLIC_HDR_DIR}/coral/media/Utilities.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/CryptoDecryptor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Format.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FrameBuffer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ostream.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PacketBuffer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PathUtils.h
    ${CMAKE_CURRENT_SOURCE_DIR}/PixelBufferHandle.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PixelBufferCpu.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/PixelBufferPool.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SampleBuffer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/TimeRange.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Types.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Utilities.cpp
)

if(WIN32)
    list(APPEND SRCS ${CMAKE_CURRENT_SOURCE_DIR}/PixelBufferD3D11.cpp ${CMAKE_CURRENT_SOURCE_DIR}/SyncTokenD3D11.cpp)
endif()

if(ANDROID)
    list(APPEND SRCS ${CMAKE_CURRENT_SOURCE_DIR}/PixelBufferAndroid.cpp)
endif()

if(APPLE)
    list(APPEND SRCS ${CMAKE_CURRENT_SOURCE_DIR}/PixelBufferIOSurface.cpp)
endif()

# ==================================================================================================
# Includes & target definition
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})


add_library(${TARGET} OBJECT ${PUBLIC_HDRS} ${SRCS})
target_compile_options(${TARGET} PRIVATE ${OPTIMIZATION_FLAGS})
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)


# ==================================================================================================
# Dependencies
# ==================================================================================================
target_link_libraries(${TARGET} PUBLIC coral-core)
if(WIN32)
    target_link_libraries(${TARGET} PUBLIC d3d11 dxgi)
endif()
if(ANDROID)
    target_link_libraries(${TARGET} PUBLIC android)
endif()

if(APPLE)
    # The IOSurface pixel buffer wraps CVPixelBuffer, which comes from CoreVideo.
    find_library(COREVIDEO_FRAMEWORK CoreVideo REQUIRED)
    find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
    target_link_libraries(${TARGET} PUBLIC ${COREVIDEO_FRAMEWORK} ${COREFOUNDATION_FRAMEWORK})
endif()

# ==================================================================================================
# Installation
# ==================================================================================================


# ==================================================================================================
# Test
# ==================================================================================================

