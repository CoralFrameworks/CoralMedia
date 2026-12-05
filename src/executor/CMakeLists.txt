cmake_minimum_required(VERSION 3.19)
set(TARGET executor)
set(PUBLIC_HDR_DIR ${CORAL_MEDIA_INCLUDE_DIR})
# The module's private headers live beside its sources (`private/executor/...`) and the sources include
# them by that relative path, so the module directory is an include root of its own.
set(PRIVATE_HDR_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# ==================================================================================================
# Sources and headers
# ==================================================================================================
# The executor is the asynchronous task framework of the media tree: the bounded priority/tenant-fair
# queue, the four-lane pool, the resource quota, the child-process wrapper, the task-scoped temp
# workspace and the observability/configuration plumbing. It depends on CoralCore's `task/` primitives
# (Mutex, ConditionVariable, EventCounter, LockFreeMpscQueue, ThreadUtils) and on Minilog; it does not
# depend on any other CoralMedia module, so a codec or an application can use it without pulling in the
# container parsers.

set(PUBLIC_HDRS
    ${PUBLIC_HDR_DIR}/coral/executor/MediaCancellation.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaExecutor.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaExecutorConfig.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaExecutorMetrics.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaResourcePool.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaSubprocess.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaTask.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaTaskHandle.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaTaskJournal.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaTaskTypes.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaTempWorkspace.h
    ${PUBLIC_HDR_DIR}/coral/executor/MediaThreadPoolExecutor.h
)

set(PRIVATE_HDRS
    ${PRIVATE_HDR_DIR}/private/executor/MediaCircuitBreaker.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaEventDispatcher.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaLatencyHistogram.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaRateLimiter.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaTaskContextInternal.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaTaskControl.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaTaskHandleAccess.h
    ${PRIVATE_HDR_DIR}/private/executor/MediaTaskQueue.h
)

set(SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaCancellation.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaCircuitBreaker.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaEventDispatcher.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaExecutorConfig.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaExecutorMetrics.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaLatencyHistogram.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaRateLimiter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaResourcePool.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaSubprocess.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTask.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTaskControl.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTaskHandle.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTaskJournal.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTaskQueue.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTaskTypes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaTempWorkspace.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/MediaThreadPoolExecutor.cpp
)

# ==================================================================================================
# Includes & target definition
# ==================================================================================================
include_directories(${PUBLIC_HDR_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_library(${TARGET} OBJECT ${PRIVATE_HDRS} ${PUBLIC_HDRS} ${SRCS})
target_compile_options(${TARGET} PRIVATE ${OPTIMIZATION_FLAGS})
target_include_directories(${TARGET} PUBLIC ${PUBLIC_HDR_DIR})
set_target_properties(${TARGET} PROPERTIES FOLDER Libs)

# ==================================================================================================
# Dependencies
# ==================================================================================================
target_link_libraries(${TARGET} PUBLIC coral-core)
target_link_libraries(${TARGET} PRIVATE minilog)

if(WIN32)
    target_link_libraries(${TARGET} PRIVATE advapi32)
endif()
