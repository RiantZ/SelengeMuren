// fmtlog (patched, see CMakeLists.txt): its background thread formats text lines into the log file; the bench flushes
// the last lines with poll(true) and syncs the file.

#include "competitors_bench.hpp"

#include "fmtlog.h"

#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
    #include <io.h>
#else
    #include <unistd.h>
#endif

static_assert(bench::gu_thread_count * FMTLOG_QUEUE_SIZE + BENCH_FMTLOG_FLUSH_BUF_SIZE
                  == bench::gu_memory_mb * 1024 * 1024,
              "queues of all threads + the output buffer make the memory budget");

namespace
{
static const char *gp_lib_name   = "fmtlog";
static FILE       *gp_file       = nullptr;
static const int   gi_poll_ns    = 1000; // the background thread sleeps 1 us without work, as NanoLog does
static bool        gb_null       = false;
static uint64_t    gu_null_bytes = 0;    // written by the polling thread, read after it stopped

#if defined(__APPLE__)
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static int count_written(void *ip_cookie, const char *ip_buf, int ii_size)
{
    (void)ip_cookie;
    (void)ip_buf;
    gu_null_bytes += static_cast<uint64_t>(ii_size);
    return ii_size;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ftell support: fmtlog reads the position once when it takes the file
static fpos_t tell_written(void *ip_cookie, fpos_t ii_offset, int ii_whence)
{
    (void)ip_cookie;
    (void)ii_offset;
    (void)ii_whence;
    return static_cast<fpos_t>(gu_null_bytes);
}
#elif defined(__linux__)
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static ssize_t count_written(void *ip_cookie, const char *ip_buf, size_t iz_size)
{
    (void)ip_cookie;
    (void)ip_buf;
    gu_null_bytes += iz_size;
    return static_cast<ssize_t>(iz_size);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ftell support: fmtlog reads the position once when it takes the file
static int tell_written(void *ip_cookie, off64_t *op_offset, int ii_whence)
{
    (void)ip_cookie;
    (void)ii_whence;
    *op_offset = static_cast<off64_t>(gu_null_bytes);
    return 0;
}
#endif

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// null: a stdio stream that counts what fmtlog fwrite()s into it; nullptr where the platform has no such stream
static FILE *open_counting_file()
{
#if defined(__APPLE__)
    return funopen(nullptr, nullptr, count_written, tell_written, nullptr);
#elif defined(__linux__)
    cookie_io_functions_t lo_io = {};
    lo_io.write                 = count_written;
    lo_io.seek                  = tell_written;
    return fopencookie(nullptr, "w", lo_io);
#else
    return nullptr;
#endif
}

struct s_fmtlog_lib
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void begin_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
        fmtlog::preallocate();
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void emit(uint32_t iu_thread, uint32_t iu_seq)
    {
        (void)iu_thread;
        // the header has file:line ({s}) and the thread id ({t}); fmtlog records no function
        logi(BENCH_EMIT_FUNC "() " BENCH_LOG_FORMAT_FMT,
             bench::get_record_value(iu_seq),
             bench::get_record_counter(iu_seq));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void end_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void flush()
    {
        // the polling thread runs poll(true) once more before it ends
        fmtlog::stopPollingThread();
        fmtlog::poll(true);
        std::fflush(gp_file);
        if(gb_null)
        {
            return;
        }
#if defined(_WIN32)
        _commit(_fileno(gp_file));
#else
        fsync(fileno(gp_file));
#endif
    }
};

} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
int main(int argc, char **argv)
{
    const std::filesystem::path lo_out_dir  = bench::prepare_out_dir(argc, argv, gp_lib_name);
    const std::filesystem::path lo_log_file = lo_out_dir / "fmtlog.log";

    gb_null                                 = bench::is_null_run(argc, argv);
    gp_file = gb_null ? open_counting_file() : std::fopen(lo_log_file.string().c_str(), "w");
    if(!gp_file)
    {
        std::fprintf(stderr, "failed to open the output (%s)\n", gb_null ? "null" : lo_log_file.string().c_str());
        return EXIT_FAILURE;
    }

    // fmtlog owns the file (unbuffered stdio) and writes it whenever its output buffer is full
    fmtlog::setLogFile(gp_file, true);
    fmtlog::setFlushBufSize(BENCH_FMTLOG_FLUSH_BUF_SIZE);
    fmtlog::startPollingThread(gi_poll_ns);

    const bench::s_bench_times lo_times = bench::run_bench<s_fmtlog_lib>();
    fmtlog::closeLogFile();
    bench::print_report(gp_lib_name, lo_times, gb_null ? gu_null_bytes : bench::get_dir_size(lo_out_dir), gb_null);

    if(gb_null)
    {
        return EXIT_SUCCESS;
    }
    return bench::verify_text_log(lo_log_file) ? EXIT_SUCCESS : EXIT_FAILURE;
}
