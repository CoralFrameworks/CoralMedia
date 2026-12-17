cmake_minimum_required(VERSION 3.19)
set(TARGET muxer)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/muxer/Muxer.h
    ${PUBLIC_HDR_DIR}/coral/muxer/MuxerAdapter.h
    ${PUBLIC_HDR_DIR}/coral/muxer/MuxerFactory.h
    ${PUBLIC_HDR_DIR}/coral/muxer/MuxerTypes.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/AacMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/BoxWriter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FileMuxerOutput.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Muxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MuxerAdapter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MuxerFactory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/WavMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/AiffMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/CafMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/mp4/FragmentedMp4Muxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/mp4/Mp4Boxes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/mp4/Mp4Metadata.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/mp4/Mp4Muxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/mp4/Mp4SampleEntry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/mp4/SampleTable.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ogg/OggMuxer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/webm/Ebml.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/webm/WebmMuxer.cpp
)

include_directories(${PUBLIC_HDR_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(${TARGET} OBJECT ${PUBLIC_HDRS} ${SRCS})
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
target_link_libraries(${TARGET} PUBLIC codec media coral-core minilog)
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)

if (MSVC)
  target_compile_options(${TARGET} PRIVATE /utf-8)
endif ()



if (CORAL_BUILD_TESTS)
  enable_testing()
  # (tests live in tests/<module> at the repository root now)
endif ()
