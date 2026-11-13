#include "competitors_bench.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string_view>

#if defined(_WIN32)
    #include <windows.h>
    #include <psapi.h>
#elif defined(__APPLE__)
    #include <mach/mach.h>
    #include <sys/resource.h>
#else
    #include <sys/resource.h>
    #include <unistd.h>
#endif
#include <system_error>

namespace bench
{
static uint64_t                   gu_start_rss   = 0; // taken in prepare_out_dir, before the library starts
static constexpr std::string_view go_value_tag   = "value ";
static constexpr std::string_view go_counter_tag = " counter ";

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
c_seq_checker::c_seq_checker(double id_value_tolerance)
    : mo_counts(gu_total_per_thread, 0)
    , md_value_tolerance(id_value_tolerance)
{
    static_assert(gu_thread_count < UINT8_MAX, "a sequence number count must fit in uint8_t");
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void c_seq_checker::do_mark(double id_value, uint64_t iu_counter)
{
    const uint64_t lu_seq = UINT64_MAX - iu_counter;
    if(lu_seq >= gu_total_per_thread)
    {
        ++mu_foreign;
        return;
    }

    // the record is still counted as seen: a wrong value is its own error
    if(std::fabs(get_record_value(static_cast<uint32_t>(lu_seq)) - id_value) > md_value_tolerance)
    {
        ++mu_bad_value;
    }

    uint8_t &lr_count = mo_counts[lu_seq];
    if(lr_count == gu_thread_count)
    {
        ++mu_duplicate;
        return;
    }
    ++lr_count;
    ++mu_seen;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void c_seq_checker::do_mark_foreign()
{
    ++mu_foreign;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool c_seq_checker::do_report() const
{
    const uint64_t lu_expected = static_cast<uint64_t>(gu_thread_count) * gu_total_per_thread;
    const uint64_t lu_missing  = lu_expected - mu_seen;

    std::printf("  --- delivery check (warmup included) ---\n");
    std::printf("  expected   : %llu\n", static_cast<unsigned long long>(lu_expected));
    std::printf("  found      : %llu\n", static_cast<unsigned long long>(mu_seen));
    std::printf("  missing    : %llu\n", static_cast<unsigned long long>(lu_missing));
    std::printf("  duplicates : %llu\n", static_cast<unsigned long long>(mu_duplicate));
    std::printf("  foreign    : %llu\n", static_cast<unsigned long long>(mu_foreign));
    std::printf("  bad values : %llu\n", static_cast<unsigned long long>(mu_bad_value));

    const bool lb_ok = (0 == lu_missing) && (0 == mu_duplicate) && (0 == mu_foreign) && (0 == mu_bad_value);
    std::printf("  result     : %s\n\n", lb_ok ? "OK" : "FAILED");
    return lb_ok;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
std::filesystem::path prepare_out_dir(int argc, char **argv, const char *ip_lib_name)
{
    gu_start_rss = get_rss_bytes();

    std::filesystem::path lo_root("./competitors_out");
    for(int li_i = 1; li_i < argc; ++li_i)
    {
        if(0 != std::strncmp(argv[li_i], "--", 2))
        {
            lo_root = argv[li_i];
            break;
        }
    }
    const std::filesystem::path lo_dir = lo_root / ip_lib_name;

    std::error_code lo_err;
    std::filesystem::remove_all(lo_dir, lo_err);
    std::filesystem::create_directories(lo_dir, lo_err);
    return lo_dir;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t get_rss_bytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS lo_pmc = {};
    GetProcessMemoryInfo(GetCurrentProcess(), &lo_pmc, sizeof(lo_pmc));
    return static_cast<uint64_t>(lo_pmc.WorkingSetSize);
#elif defined(__APPLE__)
    mach_task_basic_info_data_t lo_info  = {};
    mach_msg_type_number_t      lu_count = MACH_TASK_BASIC_INFO_COUNT;
    if(KERN_SUCCESS
       != task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&lo_info), &lu_count))
    {
        return 0;
    }
    return static_cast<uint64_t>(lo_info.resident_size);
#else
    unsigned long lu_pages = 0;
    unsigned long lu_rss   = 0;
    FILE         *lp_statm = std::fopen("/proc/self/statm", "r");
    if(lp_statm)
    {
        if(2 != std::fscanf(lp_statm, "%lu %lu", &lu_pages, &lu_rss))
        {
            lu_rss = 0;
        }
        std::fclose(lp_statm);
    }
    return static_cast<uint64_t>(lu_rss) * static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t get_peak_rss_bytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS lo_pmc = {};
    GetProcessMemoryInfo(GetCurrentProcess(), &lo_pmc, sizeof(lo_pmc));
    return static_cast<uint64_t>(lo_pmc.PeakWorkingSetSize);
#else
    struct rusage lo_usage = {};
    getrusage(RUSAGE_SELF, &lo_usage);
    #if defined(__APPLE__)
    return static_cast<uint64_t>(lo_usage.ru_maxrss); // bytes on macOS
    #else
    return static_cast<uint64_t>(lo_usage.ru_maxrss) * 1024u; // kilobytes on Linux
    #endif
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void get_cpu_times(double &or_user_sec, double &or_sys_sec)
{
#if defined(_WIN32)
    FILETIME lo_create = {};
    FILETIME lo_exit   = {};
    FILETIME lo_kernel = {};
    FILETIME lo_user   = {};
    GetProcessTimes(GetCurrentProcess(), &lo_create, &lo_exit, &lo_kernel, &lo_user);
    // FILETIME counts 100 ns
    auto ll_sec = [](const FILETIME &ir_time)
    {
        return static_cast<double>((static_cast<uint64_t>(ir_time.dwHighDateTime) << 32) | ir_time.dwLowDateTime)
               * 1e-7;
    };
    or_user_sec = ll_sec(lo_user);
    or_sys_sec  = ll_sec(lo_kernel);
#else
    struct rusage lo_usage = {};
    getrusage(RUSAGE_SELF, &lo_usage);
    or_user_sec
        = static_cast<double>(lo_usage.ru_utime.tv_sec) + static_cast<double>(lo_usage.ru_utime.tv_usec) * 1e-6;
    or_sys_sec = static_cast<double>(lo_usage.ru_stime.tv_sec) + static_cast<double>(lo_usage.ru_stime.tv_usec) * 1e-6;
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool is_null_run(int argc, char **argv)
{
    for(int li_i = 1; li_i < argc; ++li_i)
    {
        if(0 == std::strcmp(argv[li_i], "--null"))
        {
            return true;
        }
    }
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t get_dir_size(const std::filesystem::path &ir_dir)
{
    uint64_t lu_size = 0;
    for(const auto &lo_entry : std::filesystem::recursive_directory_iterator(ir_dir))
    {
        if(lo_entry.is_regular_file())
        {
            lu_size += lo_entry.file_size();
        }
    }
    return lu_size;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void print_report(const char *ip_lib_name, const s_bench_times &ir_times, uint64_t iu_bytes, bool ib_null)
{
    const double ld_records = static_cast<double>(gu_thread_count) * gu_records_per_thread;

    std::printf("\n");
    std::printf("  library    : %s%s\n", ip_lib_name, ib_null ? " (null: output counted, not written)" : "");
    std::printf("  threads    : %u x %u records (warmup %u per thread)\n",
                gu_thread_count,
                gu_records_per_thread,
                gu_warmup_per_thread);
    const uint64_t lu_peak = get_peak_rss_bytes();
    std::printf("  budget     : %u MB for the log buffers\n", gu_memory_mb);
    std::printf("  memory     : peak RSS %.1f MB, +%.1f MB over the start (library, its threads, the bench threads)\n",
                static_cast<double>(lu_peak) / (1024.0 * 1024.0),
                static_cast<double>(lu_peak - std::min(lu_peak, gu_start_rss)) / (1024.0 * 1024.0));
    std::printf("  produce    : %.3f s  (%.1f ns per call per thread)\n",
                ir_times.md_produce_sec,
                ir_times.md_produce_sec * 1e9 / gu_records_per_thread);
    std::printf("  total      : %.3f s  (incl. the last flush)\n", ir_times.md_total_sec);
    std::printf("  cpu        : %.3f s user + %.3f s sys, start -> last flush (%.1f cores busy on average)\n",
                ir_times.md_cpu_user_sec,
                ir_times.md_cpu_sys_sec,
                (ir_times.md_cpu_user_sec + ir_times.md_cpu_sys_sec) / ir_times.md_total_sec);
    std::printf("  throughput : %.2f M records/s\n", ld_records / ir_times.md_total_sec / 1e6);
    if(gu_bytes_unknown == iu_bytes)
    {
        std::printf("  output     : printed by the library when it closes\n");
    }
    else
    {
        std::printf("  %s : %.1f MB  (%.1f bytes per record)\n",
                    ib_null ? "output    " : "files size",
                    static_cast<double>(iu_bytes) / (1024.0 * 1024.0),
                    static_cast<double>(iu_bytes) / (static_cast<double>(gu_thread_count) * gu_total_per_thread));
    }
    std::printf("\n");
}
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// one text line: "<library header> value <double> counter <uint64>"; the last "value " starts the message
void check_text_record(const std::string_view &ir_line, c_seq_checker &ir_checker)
{
    double   ld_value     = 0.0;
    uint64_t lu_counter   = 0;

    const size_t lz_value = ir_line.rfind(go_value_tag);
    if(std::string_view::npos == lz_value)
    {
        ir_checker.do_mark_foreign();
        return;
    }

    const char *lp_pos = ir_line.data() + lz_value + go_value_tag.size();
    const char *lp_end = ir_line.data() + ir_line.size();
    const auto  lo_d   = std::from_chars(lp_pos, lp_end, ld_value);
    if((std::errc() != lo_d.ec) || (0 != std::string_view(lo_d.ptr, lp_end - lo_d.ptr).rfind(go_counter_tag, 0)))
    {
        ir_checker.do_mark_foreign();
        return;
    }

    lp_pos          = lo_d.ptr + go_counter_tag.size();
    const auto lo_u = std::from_chars(lp_pos, lp_end, lu_counter);
    if((std::errc() != lo_u.ec) || (lo_u.ptr != lp_end))
    {
        ir_checker.do_mark_foreign();
        return;
    }
    ir_checker.do_mark(ld_value, lu_counter);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool verify_text_log(const std::filesystem::path &ir_path)
{
    std::ifstream     lo_in(ir_path, std::ios::binary);
    std::vector<char> lo_buf(16 * 1024 * 1024);
    c_seq_checker     lo_checker;
    size_t            lz_keep = 0; // an unfinished line moved to the buffer start

    if(!lo_in.is_open())
    {
        std::fprintf(stderr, "failed to open %s\n", ir_path.string().c_str());
        return false;
    }

    for(;;)
    {
        lo_in.read(lo_buf.data() + lz_keep, static_cast<std::streamsize>(lo_buf.size() - lz_keep));
        const size_t lz_got = static_cast<size_t>(lo_in.gcount());
        if(0 == lz_got)
        {
            break;
        }

        const char *lp_pos = lo_buf.data();
        const char *lp_end = lo_buf.data() + lz_keep + lz_got;
        for(;;)
        {
            const char *lp_nl = static_cast<const char *>(std::memchr(lp_pos, '\n', lp_end - lp_pos));
            if(!lp_nl)
            {
                break;
            }
            check_text_record(std::string_view(lp_pos, lp_nl - lp_pos), lo_checker);
            lp_pos = lp_nl + 1;
        }

        lz_keep = static_cast<size_t>(lp_end - lp_pos);
        std::memmove(lo_buf.data(), lp_pos, lz_keep);
    }

    if(0 != lz_keep)
    {
        std::fprintf(stderr, "%zu bytes after the last line\n", lz_keep);
        lo_checker.do_mark_foreign();
    }
    return lo_checker.do_report();
}
} // namespace bench
