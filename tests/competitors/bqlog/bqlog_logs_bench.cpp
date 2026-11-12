// BqLog through its compressed_file appender (its binary format) and the C++20 fast_info path; force_flush() writes
// everything, then the bench syncs the file.

#include "competitors_bench.hpp"

#include "bq_log/bq_log.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#if defined(_WIN32)
    #include <fcntl.h>
    #include <io.h>
#else
    #include <fcntl.h>
    #include <unistd.h>
#endif

namespace bq
{
// from bqlog_bench_null.patch: file appenders count their output here instead of writing it
extern bool                  bench_discard_output;
extern std::atomic<uint64_t> bench_bytes_out;
} // namespace bq

namespace
{
static const char *gp_lib_name = "bqlog";
static bq::log    *gp_log      = nullptr;

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// the appender names the file itself: the single .logcompr under ir_dir
static std::filesystem::path find_log_file(const std::filesystem::path &ir_dir)
{
    for(const auto &lo_entry : std::filesystem::recursive_directory_iterator(ir_dir))
    {
        if(lo_entry.path().extension() == ".logcompr")
        {
            return lo_entry.path();
        }
    }
    return std::filesystem::path();
}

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

static std::filesystem::path go_out_dir;

struct s_bqlog_lib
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
        // BqLog records the thread id but no code location: file, line and function go into the format string
        gp_log->fast_info<__FILE__ ":" BENCH_TOSTR(__LINE__) " " BENCH_EMIT_FUNC "() " BENCH_LOG_FORMAT_FMT>(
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
        gp_log->force_flush();
        if(!bq::bench_discard_output)
        {
            sync_file(find_log_file(go_out_dir));
        }
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static bool verify_log_file(const std::filesystem::path &ir_path)
{
    // the decoder prints a double with 15 decimals: below about 100 that is under the 17 digits it needs
    bench::c_seq_checker       lo_checker(1e-15);
    bq::tools::log_decoder     lo_decoder(ir_path.string().c_str());
    bq::appender_decode_result le_result = bq::appender_decode_result::success;

    while(bq::appender_decode_result::success == (le_result = lo_decoder.decode()))
    {
        const bq::string &lr_text = lo_decoder.get_last_decoded_log_entry();
        bench::check_text_record(std::string_view(lr_text.c_str(), lr_text.size()), lo_checker);
    }
    if(bq::appender_decode_result::eof != le_result)
    {
        std::fprintf(stderr,
                     "%s: decoder stopped with result %d\n",
                     ir_path.string().c_str(),
                     static_cast<int>(le_result));
        lo_checker.do_mark_foreign();
    }
    return lo_checker.do_report();
}
} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
int main(int argc, char **argv)
{
    go_out_dir                  = bench::prepare_out_dir(argc, argv, gp_lib_name);

    // one 16 MB buffer for all threads; a full buffer blocks the caller; the log has a worker thread of its own
    const std::string ls_config = std::string("appenders_config.appender_0.type=compressed_file\n"
                                              "appenders_config.appender_0.levels=[all]\n"
                                              "appenders_config.appender_0.file_name=")
                                  + (go_out_dir / "bqlog").generic_string()
                                  + "\n"
                                    "appenders_config.appender_0.enable_rolling_log_file=false\n"
                                    "appenders_config.appender_0.always_create_new_file=true\n"
                                    "log.thread_mode=independent\n"
                                    "log.buffer_policy_when_full=block\n"
                                    "log.buffer_size="
                                  + std::to_string(bench::gu_memory_mb * 1024 * 1024) + "\n";

    const bool lb_null          = bench::is_null_run(argc, argv);
    bq::bench_discard_output    = lb_null;

    static bq::log lo_log       = bq::log::create_log("bench", ls_config.c_str());
    if(!lo_log.is_valid())
    {
        std::fprintf(stderr, "failed to create the BqLog log\n");
        return EXIT_FAILURE;
    }
    gp_log                              = &lo_log;

    const bench::s_bench_times lo_times = bench::run_bench<s_bqlog_lib>();
    bench::print_report(gp_lib_name,
                        lo_times,
                        lb_null ? bq::bench_bytes_out.load() : bench::get_dir_size(go_out_dir),
                        lb_null);
    if(lb_null)
    {
        return EXIT_SUCCESS;
    }

    const std::filesystem::path lo_log_file = find_log_file(go_out_dir);
    if(lo_log_file.empty())
    {
        std::fprintf(stderr, "no .logcompr file in %s\n", go_out_dir.string().c_str());
        return EXIT_FAILURE;
    }
    return verify_log_file(lo_log_file) ? EXIT_SUCCESS : EXIT_FAILURE;
}
