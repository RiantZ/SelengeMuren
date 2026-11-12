include(FetchContent)

# odygrd/quill, header-only; v13.1.0 supports arm64 (cntvct_el0) as is
FetchContent_Declare(
    quill
    GIT_REPOSITORY https://github.com/odygrd/quill.git
    GIT_TAG        v13.1.0
    SYSTEM
)
FetchContent_MakeAvailable(quill)

# the memory budget: half for the queues of all threads, the rest for the file write buffer
math(EXPR BENCH_QUILL_QUEUE_SIZE "${BENCH_MEMORY_MB} * 1048576 / (2 * ${BENCH_THREAD_COUNT})")
math(EXPR BENCH_QUILL_WRITE_BUFFER_SIZE "${BENCH_MEMORY_MB} * 1048576 - ${BENCH_THREAD_COUNT} * ${BENCH_QUILL_QUEUE_SIZE}")

add_executable(competitors_quill_logs quill_logs_bench.cpp)
target_compile_definitions(competitors_quill_logs PRIVATE
    BENCH_QUILL_QUEUE_SIZE=${BENCH_QUILL_QUEUE_SIZE}
    BENCH_QUILL_WRITE_BUFFER_SIZE=${BENCH_QUILL_WRITE_BUFFER_SIZE}
)
target_link_libraries(competitors_quill_logs PRIVATE competitors_common quill::quill)

set_ide_folder(competitors_quill_logs)
install(TARGETS competitors_quill_logs DESTINATION bin)
