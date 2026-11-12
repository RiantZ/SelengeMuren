// Binlog (Morgan Stanley), used as is: every writer thread has its own queue, a consumer thread moves them to the
// binary file. A full queue makes the writer open a new, bigger one: its memory is measured, not bounded.

#include "competitors_bench.hpp"

#include <binlog/Entries.hpp>
#include <binlog/EntryStream.hpp>
#include <binlog/EventStream.hpp>
#include <binlog/PrettyPrinter.hpp>
#include <binlog/Session.hpp>
#include <binlog/SessionWriter.hpp>
#include <binlog/advanced_log_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
    #include <fcntl.h>
    #include <io.h>
    #include <windows.h>
#else
    #include <fcntl.h>
    #include <pthread.h>
    #include <sys/syscall.h>
    #include <unistd.h>
#endif

namespace
{
// null: counts what Session::consume() writes
struct s_count_stream
{
    uint64_t mu_bytes = 0;

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    s_count_stream &write(const char *ip_data, std::streamsize ii_size)
    {
        (void)ip_data;
        mu_bytes += static_cast<uint64_t>(ii_size);
        return *this;
    }
};

static const char                         *gp_lib_name = "binlog";
static binlog::Session                     go_session;
static thread_local binlog::SessionWriter *gp_writer = nullptr;
static std::atomic<bool>                   gb_consume { true };
static std::thread                         go_consumer;
static bool                                gb_null = false;
static std::ofstream                       go_file;
static std::vector<char>                   go_file_buffer(BENCH_BINLOG_OUT_BUF_SIZE);
static s_count_stream                      go_count;
static std::filesystem::path               go_log_file;

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static uint64_t get_os_thread_id()
{
#if defined(_WIN32)
    return static_cast<uint64_t>(GetCurrentThreadId());
#elif defined(__APPLE__)
    uint64_t lu_tid = 0;
    pthread_threadid_np(nullptr, &lu_tid);
    return lu_tid;
#else
    return static_cast<uint64_t>(syscall(SYS_gettid));
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// one consume pass to the file or to the counter; returns the bytes it moved
static size_t consume_once()
{
    return gb_null ? go_session.consume(go_count).bytesConsumed : go_session.consume(go_file).bytesConsumed;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// the consumer sleeps 1 us without work, as NanoLog does
static void run_consumer()
{
    while(gb_consume.load(std::memory_order_acquire))
    {
        if(0 == consume_once())
        {
            std::this_thread::sleep_for(std::chrono::microseconds(1));
        }
    }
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

struct s_binlog_lib
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // the writer carries the OS thread id; Binlog records file, function and line itself
    static void begin_thread(uint32_t iu_thread)
    {
        gp_writer = new binlog::SessionWriter(go_session,
                                              BENCH_BINLOG_QUEUE_SIZE,
                                              get_os_thread_id(),
                                              "worker_" + std::to_string(iu_thread));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void emit(uint32_t iu_thread, uint32_t iu_seq)
    {
        (void)iu_thread;
        // the macro pastes the writer expression unparenthesized
        binlog::SessionWriter &lr_writer = *gp_writer;
        BINLOG_INFO_W(lr_writer,
                      BENCH_LOG_FORMAT_FMT,
                      bench::get_record_value(iu_seq),
                      bench::get_record_counter(iu_seq));
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // the queue outlives the writer: the session drains it, then drops it
    static void end_thread(uint32_t iu_thread)
    {
        (void)iu_thread;
        delete gp_writer;
        gp_writer = nullptr;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    static void flush()
    {
        gb_consume.store(false, std::memory_order_release);
        go_consumer.join();
        while(0 != consume_once())
        {
        }
        if(!gb_null)
        {
            go_file.flush();
            sync_file(go_log_file);
        }
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static bool verify_log_file(const std::filesystem::path &ir_path)
{
    std::ifstream              lo_in(ir_path, std::ios::binary);
    binlog::IstreamEntryStream lo_entries(lo_in);
    binlog::EventStream        lo_events;
    binlog::PrettyPrinter      lo_printer("%t %G:%L %M %m", "%Y-%m-%d %H:%M:%S.%N");
    // the printer writes a double with %.16g, one digit short of an exact round trip
    bench::c_seq_checker lo_checker(1e-9);
    std::ostringstream   lo_text;
    bool                 lb_first = true;

    while(const binlog::Event *lp_event = lo_events.nextEvent(lo_entries))
    {
        lo_text.str(std::string());
        lo_printer.printEvent(lo_text, *lp_event, lo_events.writerProp(), lo_events.clockSync());
        const std::string ls_text = lo_text.str();
        if(lb_first)
        {
            std::printf("  first      : %s\n", ls_text.c_str());
            lb_first = false;
        }
        bench::check_text_record(std::string_view(ls_text), lo_checker);
    }
    return lo_checker.do_report();
}
} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
int main(int argc, char **argv)
{
    const std::filesystem::path lo_out_dir = bench::prepare_out_dir(argc, argv, gp_lib_name);
    go_log_file                            = lo_out_dir / "binlog.blog";
    gb_null                                = bench::is_null_run(argc, argv);

    if(!gb_null)
    {
        go_file.rdbuf()->pubsetbuf(go_file_buffer.data(), static_cast<std::streamsize>(go_file_buffer.size()));
        go_file.open(go_log_file, std::ios::binary | std::ios::trunc);
        if(!go_file.is_open())
        {
            std::fprintf(stderr, "failed to create %s\n", go_log_file.string().c_str());
            return EXIT_FAILURE;
        }
    }
    go_consumer                         = std::thread(run_consumer);

    const bench::s_bench_times lo_times = bench::run_bench<s_binlog_lib>();
    bench::print_report(gp_lib_name, lo_times, gb_null ? go_count.mu_bytes : bench::get_dir_size(lo_out_dir), gb_null);

    if(gb_null)
    {
        return EXIT_SUCCESS;
    }
    go_file.close();
    return verify_log_file(go_log_file) ? EXIT_SUCCESS : EXIT_FAILURE;
}
