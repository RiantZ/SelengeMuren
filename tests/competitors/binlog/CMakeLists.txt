include(FetchContent)

# morganstanley/binlog, used as is: no release since 2021-04-16, pinned to master (2026-03-03). Its CMakeLists.txt asks
# for CMake 3.1 compatibility, which CMake 4 dropped, so its reader library is built here; SOURCE_SUBDIR points to a
# folder without a CMakeLists.txt and FetchContent only downloads.
FetchContent_Declare(
    binlog
    GIT_REPOSITORY https://github.com/morganstanley/binlog.git
    GIT_TAG        fd20f5a7592f040141ccbdcc737386235bc8b0cf
    SOURCE_SUBDIR  include
)
FetchContent_MakeAvailable(binlog)

set(BINLOG_INCLUDE ${binlog_SOURCE_DIR}/include)

# the sources of upstream's binlog target: the reader side (event stream, pretty printer)
add_library(binlog_lib STATIC
    ${BINLOG_INCLUDE}/binlog/EventStream.cpp
    ${BINLOG_INCLUDE}/binlog/Time.cpp
    ${BINLOG_INCLUDE}/binlog/ToStringVisitor.cpp
    ${BINLOG_INCLUDE}/binlog/PrettyPrinter.cpp
    ${BINLOG_INCLUDE}/binlog/EntryStream.cpp
    ${BINLOG_INCLUDE}/binlog/TextOutputStream.cpp
    ${BINLOG_INCLUDE}/binlog/detail/OstreamBuffer.cpp
)
target_include_directories(binlog_lib SYSTEM PUBLIC ${BINLOG_INCLUDE})
# third-party code: no -Wall -Werror from the project
if(MSVC)
    target_compile_options(binlog_lib PRIVATE /w)
else()
    target_compile_options(binlog_lib PRIVATE -w)
endif()
set_ide_folder(binlog_lib)

# the starting memory as for the others: half for the writer queues, half for the output stream buffer; Binlog opens
# a new, bigger queue when one is full, so this is not a limit
math(EXPR BENCH_BINLOG_QUEUE_SIZE "${BENCH_MEMORY_MB} * 1048576 / (2 * ${BENCH_THREAD_COUNT})")
math(EXPR BENCH_BINLOG_OUT_BUF_SIZE "${BENCH_MEMORY_MB} * 1048576 - ${BENCH_THREAD_COUNT} * ${BENCH_BINLOG_QUEUE_SIZE}")

add_executable(competitors_binlog_logs binlog_logs_bench.cpp)
target_compile_definitions(competitors_binlog_logs PRIVATE
    BENCH_BINLOG_QUEUE_SIZE=${BENCH_BINLOG_QUEUE_SIZE}
    BENCH_BINLOG_OUT_BUF_SIZE=${BENCH_BINLOG_OUT_BUF_SIZE}
)
target_link_libraries(competitors_binlog_logs PRIVATE competitors_common binlog_lib Threads::Threads)

set_ide_folder(competitors_binlog_logs)
install(TARGETS competitors_binlog_logs DESTINATION bin)
