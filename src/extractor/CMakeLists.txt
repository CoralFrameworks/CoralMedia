cmake_minimum_required(VERSION 3.19)
set(TARGET extractor)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})

# ==================================================================================================
# Sources and headers
# ==================================================================================================
# The module builds a single library: it holds the interfaces, the readers, the helper classes, the
# audio only containers, the audio/video containers and the still image containers.

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/extractor/DataBuffer.h
    ${PUBLIC_HDR_DIR}/coral/extractor/DefaultExtractorInput.h
    ${PUBLIC_HDR_DIR}/coral/extractor/DefaultExtractorsFactory.h
    ${PUBLIC_HDR_DIR}/coral/extractor/Extractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/ExtractorInput.h
    ${PUBLIC_HDR_DIR}/coral/extractor/MediaExtractorInput.h
    ${PUBLIC_HDR_DIR}/coral/extractor/Reader.h
    ${PUBLIC_HDR_DIR}/coral/extractor/Utility.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/AdtsExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/AdtsReader.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/AmrExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/FlacExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/Mp3Extractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/MpegAudio.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/WavExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/AiffExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/audio/CafExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/AviExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/FlvExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/MatroskaExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/MpegPsExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/Mp4Extractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/OggExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/container/TsExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/AvifExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/BmpExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/HeifExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/JpegExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/PngExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/SingleSampleExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/image/WebpExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/metadata/Id3Parser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/metadata/MetadataDecoder.h
    ${PUBLIC_HDR_DIR}/coral/extractor/metadata/VorbisCommentParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/Cue.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/CueGroup.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/CueTimeline.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/CuesWithTiming.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/DefaultSubtitleParserFactory.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/SubtitleParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/ssa/SsaParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/subrip/SubripParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/tx3g/Tx3gParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/ttml/TtmlParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/pgs/PgsParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/vobsub/VobSubParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/dvbsub/DvbSubParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/cea608/Cea608Parser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/cea708/Cea708Parser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/cea708/Cea708Sei.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/SubtitleExtractor.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/webvtt/Mp4WebvttParser.h
    ${PUBLIC_HDR_DIR}/coral/extractor/text/webvtt/WebvttParser.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/DefaultExtractorInput.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/DefaultExtractorsFactory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Reader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Utility.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/AdtsExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/AdtsReader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/AmrExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/FlacExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/Mp3Extractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/MpegAudio.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/WavExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/AiffExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/audio/CafExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/AviExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/FlvExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/MatroskaExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/MpegPsExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/Mp4Extractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/OggExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/container/TsExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/image/ImageExtractors.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/image/SingleSampleExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/metadata/Id3Parser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/metadata/MetadataDecoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/metadata/VorbisCommentParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/Cue.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/CueGroup.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/CuesWithTiming.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/CueTimeline.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/DefaultSubtitleParserFactory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/SubtitleParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/SubtitleTextUtil.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/SubtitleTextUtil.h
    ${CMAKE_CURRENT_SOURCE_DIR}/text/ssa/SsaParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/subrip/SubripParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/tx3g/Tx3gParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/ttml/TtmlParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/pgs/PgsParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/vobsub/VobSubParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/dvbsub/DvbSubParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/cea608/Cea608Parser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/cea708/Cea708Parser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/cea708/Cea708Sei.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/SubtitleExtractor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/webvtt/Mp4WebvttParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/webvtt/WebvttCss.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/webvtt/WebvttCss.h
    ${CMAKE_CURRENT_SOURCE_DIR}/text/webvtt/WebvttCueParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/text/webvtt/WebvttCueParser.h
    ${CMAKE_CURRENT_SOURCE_DIR}/text/webvtt/WebvttParser.cpp
)

# ==================================================================================================
# Include and target definitions
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(${TARGET} OBJECT ${PUBLIC_HDRS} ${SRCS})
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
target_link_libraries(${TARGET} PUBLIC datasource media minilog coral-core z)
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
target_compile_features(${TARGET} PRIVATE cxx_strong_enums)

# ==================================================================================================
# Installation
# ==================================================================================================


# ==================================================================================================
# Tests and demo
# ==================================================================================================
if (CORAL_BUILD_TESTS)

  enable_testing()
  # (tests live in tests/<module> at the repository root now)
  # (the demo lives in examples/extractor now)

endif ()
