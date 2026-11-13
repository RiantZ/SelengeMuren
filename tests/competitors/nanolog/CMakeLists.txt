include(FetchContent)
find_package(Git REQUIRED)

# PlatformLab NanoLog has no releases or CMake build; pinned to the last master commit (2020-12-21).
# The patch ports it to macOS / arm64: cntvct_el0 for rdtsc, dmb for fences, no Linux-only calls.
FetchContent_Declare(
    nanolog
    GIT_REPOSITORY https://github.com/PlatformLab/NanoLog.git
    GIT_TAG        2a94d70f9d1db4da416053b1b926387fa068a59b
    PATCH_COMMAND  ${GIT_EXECUTABLE} apply --whitespace=nowarn ${CMAKE_CURRENT_SOURCE_DIR}/nanolog_darwin_arm64.patch
    UPDATE_DISCONNECTED ON
)
FetchContent_MakeAvailable(nanolog)

set(NANOLOG_RUNTIME ${nanolog_SOURCE_DIR}/runtime)

# C++17 runtime: the library sources of runtime/GNUmakefile; TimeTrace is unused and x86 only
add_library(nanolog STATIC
    ${NANOLOG_RUNTIME}/Cycles.cc
    ${NANOLOG_RUNTIME}/Util.cc
    ${NANOLOG_RUNTIME}/Log.cc
    ${NANOLOG_RUNTIME}/NanoLog.cc
    ${NANOLOG_RUNTIME}/RuntimeLogger.cc
    nanolog_generated_stub.cpp
)
target_include_directories(nanolog SYSTEM PUBLIC ${NANOLOG_RUNTIME})

# the memory budget: half for the staging buffers of all threads, half for the two output buffers;
# PUBLIC, the bench sees the same struct sizes
math(EXPR NANOLOG_STAGING_BUFFER_SIZE "${BENCH_MEMORY_MB} * 1048576 / (2 * ${BENCH_THREAD_COUNT})")
math(EXPR NANOLOG_OUTPUT_BUFFER_SIZE "(${BENCH_MEMORY_MB} * 1048576 - ${BENCH_THREAD_COUNT} * ${NANOLOG_STAGING_BUFFER_SIZE}) / 2")
# NanoLog needs a staging buffer no larger than an output buffer: with one thread it gets a quarter
if(NANOLOG_STAGING_BUFFER_SIZE GREATER NANOLOG_OUTPUT_BUFFER_SIZE)
    math(EXPR NANOLOG_STAGING_BUFFER_SIZE "${BENCH_MEMORY_MB} * 1048576 / (4 * ${BENCH_THREAD_COUNT})")
    math(EXPR NANOLOG_OUTPUT_BUFFER_SIZE "(${BENCH_MEMORY_MB} * 1048576 - ${BENCH_THREAD_COUNT} * ${NANOLOG_STAGING_BUFFER_SIZE}) / 2")
endif()
target_compile_definitions(nanolog PUBLIC
    NANOLOG_STAGING_BUFFER_SIZE=${NANOLOG_STAGING_BUFFER_SIZE}
    NANOLOG_OUTPUT_BUFFER_SIZE=${NANOLOG_OUTPUT_BUFFER_SIZE}
)
# third-party code: no -Wall -Werror from the project
target_compile_options(nanolog PRIVATE -w)
target_link_libraries(nanolog PUBLIC Threads::Threads)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(nanolog PUBLIC rt)
endif()
set_ide_folder(nanolog)

add_executable(competitors_nanolog_logs nanolog_logs_bench.cpp)
target_link_libraries(competitors_nanolog_logs PRIVATE competitors_common nanolog)

set_ide_folder(competitors_nanolog_logs)
install(TARGETS competitors_nanolog_logs DESTINATION bin)
