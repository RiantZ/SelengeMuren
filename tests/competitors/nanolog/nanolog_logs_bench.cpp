// NanoLog (C++17 runtime, patched) into its binary log file; NanoLog::sync() returns once all is on disk.

#include "competitors_bench.hpp"

#include "Config.h"
#include "Log.h"
#include "NanoLogCpp17.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static_assert(bench::gu_thread_count * NanoLogConfig::STAGING_BUFFER_SIZE + 2 * NanoLogConfig::OUTPUT_BUFFER_SIZE
                  == bench::gu_memory_mb * 1024 * 1024,
              "staging buffers of all threads + two output buffers make the memory budget");

namespace
{
static const char *gp_lib_name      = "nanolog";
static const char *gp_emit_function = " emit() "; // __func__ of s_nanolog_lib::emit, as printed

struct s_nanolog_lib
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void begin_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
        NanoLog::preallocate();
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void emit(uint32_t iu_thread, uint32_t iu_seq)
    {
        (void)iu_thread;
        NANO_LOG(NOTICE, BENCH_LOG_FORMAT, bench::get_record_value(iu_seq), bench::get_record_counter(iu_seq));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void end_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void flush()
    {
        NanoLog::sync();
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// the first record as text: the patched decoder prints the function name of its call site
static bool print_first_record(NanoLogInternal::Log::Decoder &ir_decoder, NanoLogInternal::Log::LogMessage &or_msg)
{
    char  *lp_text = nullptr;
    size_t lz_size = 0;
    FILE  *lp_mem  = open_memstream(&lp_text, &lz_size);
    bool   lb_ok   = false;

    if(!lp_mem)
    {
        std::fprintf(stderr, "open_memstream failed\n");
        goto lbl_exit;
    }

    if(!ir_decoder.getNextLogStatement(or_msg, lp_mem))
    {
        std::fprintf(stderr, "no records in the log file\n");
        goto lbl_exit;
    }
    std::fflush(lp_mem);

    std::printf("  first      : %s\n", lp_text);
    lb_ok = (nullptr != std::strstr(lp_text, gp_emit_function));
    if(!lb_ok)
    {
        std::fprintf(stderr, "function name \"%s\" is not in the printed record\n", gp_emit_function);
    }

lbl_exit:
    if(lp_mem)
    {
        std::fclose(lp_mem);
    }
    std::free(lp_text);
    return lb_ok;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static void mark_record(NanoLogInternal::Log::LogMessage &ir_msg, bench::c_seq_checker &ir_checker)
{
    if(2 == ir_msg.getNumArgs())
    {
        ir_checker.do_mark(ir_msg.get<double>(0), ir_msg.get<uint64_t>(1));
    }
    else
    {
        ir_checker.do_mark_foreign();
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static bool verify_log_file(const std::filesystem::path &ir_path)
{
    NanoLogInternal::Log::Decoder    lo_decoder;
    NanoLogInternal::Log::LogMessage lo_msg;
    bench::c_seq_checker             lo_checker;
    bool                             lb_func_ok = false;

    if(!lo_decoder.open(ir_path.string().c_str()))
    {
        std::fprintf(stderr, "failed to open %s\n", ir_path.string().c_str());
        return false;
    }

    lb_func_ok = print_first_record(lo_decoder, lo_msg);
    mark_record(lo_msg, lo_checker);

    while(lo_decoder.getNextLogStatement(lo_msg, nullptr))
    {
        mark_record(lo_msg, lo_checker);
    }
    return lo_checker.do_report() && lb_func_ok;
}
} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
int main(int argc, char **argv)
{
    const std::filesystem::path lo_out_dir  = bench::prepare_out_dir(argc, argv, gp_lib_name);
    const std::filesystem::path lo_log_file = lo_out_dir / "nanolog.bin";
    const bool                  lb_null     = bench::is_null_run(argc, argv);

    // null: the patched runtime encodes and counts the output but skips aio_write
    NanoLog::setDiscardOutput(lb_null);
    NanoLog::setLogFile(lb_null ? "/dev/null" : lo_log_file.string().c_str());

    const bench::s_bench_times lo_times = bench::run_bench<s_nanolog_lib>();
    bench::print_report(gp_lib_name,
                        lo_times,
                        lb_null ? NanoLog::getBytesWritten() : bench::get_dir_size(lo_out_dir),
                        lb_null);

    if(lb_null)
    {
        return EXIT_SUCCESS;
    }
    return verify_log_file(lo_log_file) ? EXIT_SUCCESS : EXIT_FAILURE;
}
