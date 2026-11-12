// Quill: its backend thread formats text lines into the log file; flush_log() waits until they are written, then the
// bench syncs the file.

#include "competitors_bench.hpp"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/Logger.h"
#include "quill/sinks/FileSink.h"
#include "quill/sinks/Sink.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

#if defined(_WIN32)
    #include <fcntl.h>
    #include <io.h>
#else
    #include <fcntl.h>
    #include <unistd.h>
#endif

static_assert(bench::gu_thread_count * BENCH_QUILL_QUEUE_SIZE + BENCH_QUILL_WRITE_BUFFER_SIZE
                  == bench::gu_memory_mb * 1024 * 1024,
              "queues of all threads + the file write buffer make the memory budget");

namespace
{
// a bounded queue that blocks when full: no record is dropped and the memory stays in the budget
struct s_quill_frontend_options : quill::FrontendOptions
{
    static constexpr quill::QueueType queue_type             = quill::QueueType::BoundedBlocking;
    static constexpr size_t           initial_queue_capacity = BENCH_QUILL_QUEUE_SIZE;
};

typedef quill::FrontendImpl<s_quill_frontend_options> h_quill_frontend;
typedef quill::LoggerImpl<s_quill_frontend_options>   h_quill_logger;

static const char           *gp_lib_name = "quill";
static h_quill_logger       *gp_logger   = nullptr;
static std::filesystem::path go_log_file;
static bool                  gb_null = false;

// null: gets the formatted lines a FileSink would fwrite() and counts them
class c_quill_null_sink final : public quill::Sink
{
    std::atomic<uint64_t> mu_bytes { 0 };

public:
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    uint64_t get_bytes() const
    {
        return mu_bytes.load(std::memory_order_relaxed);
    }

protected:
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    void write_log(quill::MacroMetadata const *,
                   uint64_t,
                   std::string_view,
                   std::string_view,
                   std::string const &,
                   std::string_view,
                   quill::LogLevel,
                   std::string_view,
                   std::string_view,
                   std::vector<std::pair<std::string, std::string>> const *,
                   std::string_view,
                   std::string_view io_statement) override
    {
        mu_bytes.fetch_add(io_statement.size(), std::memory_order_relaxed);
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    void flush_sink() override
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

struct s_quill_lib
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void begin_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
        h_quill_frontend::preallocate();
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void emit(uint32_t iu_thread, uint32_t iu_seq)
    {
        (void)iu_thread;
        LOG_INFO(gp_logger, BENCH_LOG_FORMAT_FMT, bench::get_record_value(iu_seq), bench::get_record_counter(iu_seq));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void end_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void flush()
    {
        gp_logger->flush_log();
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
    go_log_file                            = lo_out_dir / "quill.log";

    // the backend sleeps 1 us without work, as NanoLog does (Quill's default is 100 us)
    quill::BackendOptions lo_backend_options;
    lo_backend_options.sleep_duration = std::chrono::microseconds { 1 };
    quill::Backend::start(lo_backend_options);

    gb_null = bench::is_null_run(argc, argv);
    std::shared_ptr<quill::Sink> lo_sink;
    if(gb_null)
    {
        lo_sink = h_quill_frontend::create_or_get_sink<c_quill_null_sink>("null");
    }
    else
    {
        quill::FileSinkConfig lo_sink_config;
        lo_sink_config.set_open_mode('w');
        lo_sink_config.set_write_buffer_size(BENCH_QUILL_WRITE_BUFFER_SIZE);
        lo_sink = h_quill_frontend::create_or_get_sink<quill::FileSink>(go_log_file.string(),
                                                                        lo_sink_config,
                                                                        quill::FileEventNotifier {});
    }
    const c_quill_null_sink *lp_null_sink = gb_null ? static_cast<const c_quill_null_sink *>(lo_sink.get()) : nullptr;
    // the default pattern plus the function: file:line, function and thread id on every line
    quill::PatternFormatterOptions lo_pattern;
    lo_pattern.format_pattern = "%(time) [%(thread_id)] %(short_source_location:<28) %(caller_function) "
                                "LOG_%(log_level:<9) %(logger:<12) %(message)";
    gp_logger                 = h_quill_frontend::create_or_get_logger("root", std::move(lo_sink), lo_pattern);

    const bench::s_bench_times lo_times = bench::run_bench<s_quill_lib>();
    quill::Backend::stop();
    bench::print_report(gp_lib_name,
                        lo_times,
                        gb_null ? lp_null_sink->get_bytes() : bench::get_dir_size(lo_out_dir),
                        gb_null);

    if(gb_null)
    {
        return EXIT_SUCCESS;
    }
    return bench::verify_text_log(go_log_file) ? EXIT_SUCCESS : EXIT_FAILURE;
}
