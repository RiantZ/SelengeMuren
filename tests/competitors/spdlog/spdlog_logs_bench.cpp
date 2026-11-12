// spdlog in async mode, used as is: the caller formats the args, the single thread-pool thread formats the line (time,
// thread id, code location) and writes it to the file; a full queue blocks the caller.

#include "competitors_bench.hpp"

#include "spdlog/async_logger.h"
#include "spdlog/details/thread_pool.h"
#include "spdlog/sinks/base_sink.h"
#include "spdlog/sinks/basic_file_sink.h"
#include "spdlog/spdlog.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>

#if defined(_WIN32)
    #include <fcntl.h>
    #include <io.h>
#else
    #include <fcntl.h>
    #include <unistd.h>
#endif

namespace
{
static const char                                   *gp_lib_name = "spdlog";
static std::shared_ptr<spdlog::details::thread_pool> go_pool;
static std::shared_ptr<spdlog::async_logger>         go_logger;
static bool                                          gb_null = false;
static std::filesystem::path                         go_log_file;
static std::atomic<uint64_t>                         gu_null_bytes { 0 };

// null: formats every line as basic_file_sink does and counts it instead of writing
class c_spdlog_null_sink final : public spdlog::sinks::base_sink<std::mutex>
{
protected:
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    void sink_it_(const spdlog::details::log_msg &ir_msg) override
    {
        spdlog::memory_buf_t lo_line;
        formatter_->format(ir_msg, lo_line);
        gu_null_bytes.fetch_add(lo_line.size(), std::memory_order_relaxed);
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    void flush_() override
    {
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// fsync works on the file, so a second descriptor is enough
static void sync_file(const std::filesystem::path &ir_path)
{
#if defined(_WIN32)
    const int li_fd = _open(ir_path.string().c_str(), _O_RDWR);
    if(li_fd >= 0)
    {
        _commit(li_fd);
        _close(li_fd);
    }
#else
    const int li_fd = open(ir_path.string().c_str(), O_RDONLY);
    if(li_fd >= 0)
    {
        fsync(li_fd);
        close(li_fd);
    }
#endif
}

struct s_spdlog_lib
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void begin_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void emit(uint32_t iu_thread, uint32_t iu_seq)
    {
        (void)iu_thread;
        go_logger->log(spdlog::source_loc { __FILE__, __LINE__, static_cast<const char *>(__FUNCTION__) },
                       spdlog::level::info,
                       BENCH_LOG_FORMAT_FMT,
                       bench::get_record_value(iu_seq),
                       bench::get_record_counter(iu_seq));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void end_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // async flush() does not wait: the pool's destructor drains the queue, the last message closes the file
    static void flush()
    {
        go_logger.reset();
        go_pool.reset();
        if(!gb_null)
        {
            sync_file(go_log_file);
        }
    }
};
} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
int main(int argc, char **argv)
{
    const std::filesystem::path lo_out_dir = bench::prepare_out_dir(argc, argv, gp_lib_name);
    go_log_file                            = lo_out_dir / "spdlog.log";
    gb_null                                = bench::is_null_run(argc, argv);

    // the memory budget: the queue's slots are preallocated, each holds a message with its formatted args
    const size_t lz_slots = (static_cast<size_t>(bench::gu_memory_mb) << 20) / sizeof(spdlog::details::async_msg);
    std::printf("  queue      : %zu slots x %zu bytes\n", lz_slots, sizeof(spdlog::details::async_msg));
    go_pool = std::make_shared<spdlog::details::thread_pool>(lz_slots, 1);

    spdlog::sink_ptr lo_sink;
    if(gb_null)
    {
        lo_sink = std::make_shared<c_spdlog_null_sink>();
    }
    else
    {
        lo_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(go_log_file.string(), true);
    }
    go_logger = std::make_shared<spdlog::async_logger>("root",
                                                       std::move(lo_sink),
                                                       go_pool,
                                                       spdlog::async_overflow_policy::block);
    // time, thread id, file:line, function, level, message
    go_logger->set_pattern("[%H:%M:%S.%F] [%t] [%s:%#] [%!] [%l] %v");

    const bench::s_bench_times lo_times = bench::run_bench<s_spdlog_lib>();
    bench::print_report(gp_lib_name,
                        lo_times,
                        gb_null ? gu_null_bytes.load() : bench::get_dir_size(lo_out_dir),
                        gb_null);

    if(gb_null)
    {
        return EXIT_SUCCESS;
    }
    return bench::verify_text_log(go_log_file) ? EXIT_SUCCESS : EXIT_FAILURE;
}
