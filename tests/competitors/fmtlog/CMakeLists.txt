include(FetchContent)
find_package(Git REQUIRED)

# MengRao/fmtlog has no releases; pinned to the last master commit (2025-02-13), fmt 11.1.3 comes as its submodule.
# The patch reads cntvct_el0 on arm64, where fmtlog falls back to system_clock (like the NanoLog port), and takes the
# thread id with pthread_threadid_np on macOS, which has no SYS_gettid.
# SOURCE_SUBDIR fmt: only fmt's CMake project is added, fmtlog's own one builds tests and a shared library.
set(FMT_TEST    OFF CACHE BOOL "" FORCE)
set(FMT_DOC     OFF CACHE BOOL "" FORCE)
set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    fmtlog
    GIT_REPOSITORY https://github.com/MengRao/fmtlog.git
    GIT_TAG        308b2317d4e9c21d3b203d104007fde127dcdbfa
    GIT_SUBMODULES fmt
    PATCH_COMMAND  ${GIT_EXECUTABLE} apply --whitespace=nowarn ${CMAKE_CURRENT_SOURCE_DIR}/fmtlog_darwin_arm64.patch
    UPDATE_DISCONNECTED ON
    SOURCE_SUBDIR  fmt
    SYSTEM
)
FetchContent_MakeAvailable(fmtlog)

# third-party code: no -Wall -Werror from the project
if(MSVC)
    target_compile_options(fmt PRIVATE /w)
else()
    target_compile_options(fmt PRIVATE -w)
endif()

# the memory budget: half for the queues of all threads, the rest for the output buffer
math(EXPR BENCH_FMTLOG_QUEUE_SIZE "${BENCH_MEMORY_MB} * 1048576 / (2 * ${BENCH_THREAD_COUNT})")
math(EXPR BENCH_FMTLOG_FLUSH_BUF_SIZE "${BENCH_MEMORY_MB} * 1048576 - ${BENCH_THREAD_COUNT} * ${BENCH_FMTLOG_QUEUE_SIZE}")

add_library(fmtlog_lib STATIC ${fmtlog_SOURCE_DIR}/fmtlog.cc)
target_include_directories(fmtlog_lib SYSTEM PUBLIC ${fmtlog_SOURCE_DIR})
# PUBLIC: the queue is a header template; FMTLOG_BLOCK waits on a full queue instead of dropping the record
target_compile_definitions(fmtlog_lib PUBLIC FMTLOG_BLOCK=1 FMTLOG_QUEUE_SIZE=${BENCH_FMTLOG_QUEUE_SIZE})
if(MSVC)
    target_compile_options(fmtlog_lib PRIVATE /w)
else()
    target_compile_options(fmtlog_lib PRIVATE -w)
endif()
target_link_libraries(fmtlog_lib PUBLIC fmt::fmt Threads::Threads)
set_ide_folder(fmtlog_lib)

add_executable(competitors_fmtlog_logs fmtlog_logs_bench.cpp)
target_compile_definitions(competitors_fmtlog_logs PRIVATE BENCH_FMTLOG_FLUSH_BUF_SIZE=${BENCH_FMTLOG_FLUSH_BUF_SIZE})
target_link_libraries(competitors_fmtlog_logs PRIVATE competitors_common fmtlog_lib)

set_ide_folder(competitors_fmtlog_logs)
install(TARGETS competitors_fmtlog_logs DESTINATION bin)
