# ==================================================================================================
# The executor test suite
#
# One executable for the whole module, registered with CTest. It links `coral-media`, which carries
# the executor objects, and includes the module's private directory because the queue, the control
# block and the resource internals are white-box tested: they are where the scheduling decisions live.
# ==================================================================================================

set(CORAL_EXECUTOR_TEST_SOURCES
    tests_executor.cpp
    test_TaskQueue.cpp
    test_Cancellation.cpp
    test_ResourcePool.cpp
    test_TempWorkspace.cpp
    test_Subprocess.cpp
    test_Executor.cpp
    test_ExecutorLifecycle.cpp
    test_Stress.cpp
)

add_executable(tests_executor ${CORAL_EXECUTOR_TEST_SOURCES})

target_link_libraries(tests_executor PRIVATE coral-media gtest)
target_include_directories(tests_executor PRIVATE
    ${CORAL_MEDIA_INCLUDE_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/../../src/executor
)

if (WIN32)
    target_link_libraries(tests_executor PRIVATE advapi32)
elseif (NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(tests_executor PRIVATE Threads::Threads)
endif ()

set_target_properties(tests_executor PROPERTIES FOLDER Tests)
add_test(NAME tests_executor COMMAND tests_executor)
