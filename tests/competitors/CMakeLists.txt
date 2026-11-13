cmake_minimum_required(VERSION 4.0)

project(P8_Competitors)

# Log benchmarks of p8 against other libraries; see README.md. Built only by the *-competitors presets.

find_package(Threads REQUIRED)

# the same telemetry memory budget for every library, in MB
set(BENCH_THREAD_COUNT 8 CACHE STRING "Writer threads")
set(BENCH_MEMORY_MB    1)
# records per thread; a small value gives a quick check of the output files
set(BENCH_RECORDS_PER_THREAD 1000000 CACHE STRING "Records per writer thread")

add_library(competitors_common STATIC
    common/competitors_bench.hpp
    common/competitors_bench.cpp
)
target_include_directories(competitors_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_compile_definitions(competitors_common PUBLIC
    BENCH_THREAD_COUNT=${BENCH_THREAD_COUNT}
    BENCH_MEMORY_MB=${BENCH_MEMORY_MB}
    BENCH_RECORDS_PER_THREAD=${BENCH_RECORDS_PER_THREAD}
)
target_link_libraries(competitors_common PUBLIC Threads::Threads)
set_ide_folder(competitors_common)

add_subdirectory(p8)

# NanoLog is POSIX only (aio, pthread)
if(NOT WIN32)
    add_subdirectory(nanolog)
endif()

add_subdirectory(fmtlog)
add_subdirectory(quill)
add_subdirectory(bqlog)
add_subdirectory(binlog)
add_subdirectory(spdlog)
