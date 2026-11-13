// Shared harness for the competitor log benchmarks: same load, same timing, same delivery check for every library.
// Details: tests/competitors/README.md

#pragma once

#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <filesystem>
#include <latch>
#include <string_view>
#include <thread>
#include <vector>

// every library logs this format; args: get_record_value(seq), get_record_counter(seq) for the record sequence number
// seq of its thread (warmup included)
#define BENCH_LOG_FORMAT     "value %f counter %" PRIu64
// the same args in fmt syntax, for fmt-based libraries
#define BENCH_LOG_FORMAT_FMT "value {} counter {}"

#define BENCH_STR_HELPER(x)  #x
#define BENCH_TOSTR(x)       BENCH_STR_HELPER(x)
// __func__ of every bench's emit(): a library that does not record the function gets it in its format string,
// stored once per call site, as the others store it
#define BENCH_EMIT_FUNC      "emit"

namespace bench
{
static constexpr uint32_t gu_thread_count       = BENCH_THREAD_COUNT;
static constexpr uint32_t gu_memory_mb          = BENCH_MEMORY_MB;
static constexpr uint32_t gu_warmup_per_thread  = 10'000;
static constexpr uint32_t gu_records_per_thread = BENCH_RECORDS_PER_THREAD;
static constexpr uint32_t gu_total_per_thread   = gu_warmup_per_thread + gu_records_per_thread;

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// a double with a full mantissa: 1/7 has no finite binary fraction
inline double get_record_value(uint32_t iu_seq)
{
    return static_cast<double>(iu_seq) / 7.0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// a per-thread 64-bit counter going down from UINT64_MAX
inline uint64_t get_record_counter(uint32_t iu_seq)
{
    return UINT64_MAX - iu_seq;
}

struct s_bench_times
{
    double md_produce_sec  = 0.0; // start -> last producer thread done
    double md_total_sec    = 0.0; // start -> last flush to file returned
    double md_cpu_user_sec = 0.0; // CPU of every thread of the process, start -> last flush
    double md_cpu_sys_sec  = 0.0;
};

// Records carry no thread index: the counter gives the sequence number, and every sequence number must be seen
// once per thread, with its double.
class c_seq_checker
{
    std::vector<uint8_t> mo_counts; // records seen per sequence number
    uint64_t             mu_seen      = 0;
    uint64_t             mu_duplicate = 0;
    uint64_t             mu_foreign   = 0;
    uint64_t             mu_bad_value = 0;
    double               md_value_tolerance;

public:
    // id_value_tolerance: the largest difference of the double allowed for a library that prints it rounded
    explicit c_seq_checker(double id_value_tolerance = 0.0);
    void do_mark(double id_value, uint64_t iu_counter);
    void do_mark_foreign();
    // prints the result; true when every record is there exactly once
    bool do_report() const;
};

// the bytes of a null run that only the library itself prints
static constexpr uint64_t gu_bytes_unknown = UINT64_MAX;

// output directory of one library, emptied before the run: the first argument that is not an option. Every bench
// calls it first, before the library starts, so it also takes the memory baseline for print_report
std::filesystem::path prepare_out_dir(int argc, char **argv, const char *ip_lib_name);
// resident memory of the process: now, and the peak so far, in bytes
uint64_t get_rss_bytes();
uint64_t get_peak_rss_bytes();
// CPU time of the process so far, all its threads
void get_cpu_times(double &or_user_sec, double &or_sys_sec);
// "--null": everything up to the file write runs, the output is only counted; no files, no delivery check
bool     is_null_run(int argc, char **argv);
uint64_t get_dir_size(const std::filesystem::path &ir_dir);
// iu_bytes: the files size, or the counted output of a null run
void print_report(const char *ip_lib_name, const s_bench_times &ir_times, uint64_t iu_bytes, bool ib_null);
// one BENCH_LOG_FORMAT_FMT record as text, after the library's header
void check_text_record(const std::string_view &ir_line, c_seq_checker &ir_checker);
// a text log of such records, one per line; prints the check result
bool verify_text_log(const std::filesystem::path &ir_path);

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// t_lib provides: static void begin_thread(uint32_t), emit(uint32_t thread, uint32_t seq), end_thread(uint32_t),
// flush(); flush() returns only when every record is written to the file
template <typename t_lib> s_bench_times run_bench()
{
    using t_clock = std::chrono::steady_clock;

    std::latch                       lo_warm(gu_thread_count);
    std::latch                       lo_go(1);
    std::vector<t_clock::time_point> lo_done(gu_thread_count);
    std::vector<std::thread>         lo_threads;
    lo_threads.reserve(gu_thread_count);

    for(uint32_t lu_t = 0; lu_t < gu_thread_count; ++lu_t)
    {
        lo_threads.emplace_back(
            [&, lu_t]()
            {
                t_lib::begin_thread(lu_t);
                for(uint32_t lu_i = 0; lu_i < gu_warmup_per_thread; ++lu_i)
                {
                    t_lib::emit(lu_t, lu_i);
                }

                lo_warm.count_down();
                lo_go.wait();

                for(uint32_t lu_i = gu_warmup_per_thread; lu_i < gu_total_per_thread; ++lu_i)
                {
                    t_lib::emit(lu_t, lu_i);
                }
                lo_done[lu_t] = t_clock::now();
                t_lib::end_thread(lu_t);
            });
    }

    lo_warm.wait();
    double ld_user_start = 0.0;
    double ld_sys_start  = 0.0;
    get_cpu_times(ld_user_start, ld_sys_start);
    const t_clock::time_point lo_start = t_clock::now();
    lo_go.count_down();

    for(auto &lo_t : lo_threads)
    {
        lo_t.join();
    }

    t_lib::flush();
    const t_clock::time_point lo_end      = t_clock::now();
    double                    ld_user_end = 0.0;
    double                    ld_sys_end  = 0.0;
    get_cpu_times(ld_user_end, ld_sys_end);

    t_clock::time_point lo_produced = lo_start;
    for(const auto &lo_t : lo_done)
    {
        lo_produced = (lo_t > lo_produced) ? lo_t : lo_produced;
    }

    s_bench_times lo_times;
    lo_times.md_produce_sec  = std::chrono::duration<double>(lo_produced - lo_start).count();
    lo_times.md_total_sec    = std::chrono::duration<double>(lo_end - lo_start).count();
    lo_times.md_cpu_user_sec = ld_user_end - ld_user_start;
    lo_times.md_cpu_sys_sec  = ld_sys_end - ld_sys_start;
    return lo_times;
}
} // namespace bench
