// p8 logs into the file.bin sink (zstd-compressed with BENCH_P8_ZSTD); p8_release() drains every buffer and syncs
// the files.

#include "competitors_bench.hpp"

#include "p8_client_api.h"
#include "p8_protocol.h"

#if defined(P8_ENABLE_ZSTD)
    #include <zstd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
#if defined(BENCH_P8_ZSTD)
static const char *gp_lib_name    = "p8_zstd";
static const char *gp_compression = R"(, "Compression": "zstd", "CompressionLevel": 3, "CompressionThreads": 8)";
#else
static const char *gp_lib_name    = "p8";
static const char *gp_compression = "";
#endif

struct s_p8_lib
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
        p8_log_sent(e_p8_info0,
                    nullptr,
                    0,
                    static_cast<uint32_t>(__LINE__),
                    __FILE__,
                    __FUNCTION__,
                    0,
                    nullptr,
                    BENCH_LOG_FORMAT,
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
        p8_release();
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static std::filesystem::path find_data_file(const std::filesystem::path &ir_dir)
{
    for(const auto &lo_entry : std::filesystem::recursive_directory_iterator(ir_dir))
    {
        const std::string ls_name = lo_entry.path().filename().string();
        if(ls_name.ends_with(".p8dat") || ls_name.ends_with(".p8dat.zst"))
        {
            return lo_entry.path();
        }
    }
    return std::filesystem::path();
}

// the data file as a byte stream: as is, or through the zstd decoder for .p8dat.zst
class c_data_reader
{
    std::ifstream mo_in;
    bool          mb_zstd   = false;
    bool          mb_failed = false;
#if defined(P8_ENABLE_ZSTD)
    ZSTD_DCtx           *mp_dctx     = nullptr;
    std::vector<uint8_t> mo_src      = std::vector<uint8_t>(ZSTD_DStreamInSize());
    std::vector<uint8_t> mo_dst      = std::vector<uint8_t>(ZSTD_DStreamOutSize());
    ZSTD_inBuffer        ms_in       = {};
    size_t               mz_dst_pos  = 0;
    size_t               mz_dst_end  = 0;
    size_t               mz_last_ret = 1; // 0 once the frame is closed

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // decodes the next piece into mo_dst; false at the end of the data
    bool refill()
    {
        for(;;)
        {
            if(ms_in.pos == ms_in.size)
            {
                mo_in.read(reinterpret_cast<char *>(mo_src.data()), static_cast<std::streamsize>(mo_src.size()));
                ms_in = { mo_src.data(), static_cast<size_t>(mo_in.gcount()), 0 };
            }

            ZSTD_outBuffer lo_out = { mo_dst.data(), mo_dst.size(), 0 };
            const size_t   lz_ret = ZSTD_decompressStream(mp_dctx, &lo_out, &ms_in);
            if(ZSTD_isError(lz_ret))
            {
                std::fprintf(stderr, "zstd: %s\n", ZSTD_getErrorName(lz_ret));
                mb_failed = true;
                return false;
            }
            // a call on empty input past the frame returns the next frame's hint, not the frame state
            if((0 != ms_in.size) || (0 != lo_out.pos))
            {
                mz_last_ret = lz_ret;
            }
            mz_dst_pos = 0;
            mz_dst_end = lo_out.pos;
            if(0 != mz_dst_end)
            {
                return true;
            }
            if(0 == ms_in.size)
            {
                return false; // end of file, nothing left in the decoder
            }
        }
    }
#endif

public:
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ~c_data_reader()
    {
#if defined(P8_ENABLE_ZSTD)
        ZSTD_freeDCtx(mp_dctx);
#endif
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    bool open(const std::filesystem::path &ir_path)
    {
        mo_in.open(ir_path, std::ios::binary);
        mb_zstd = (ir_path.extension() == ".zst");
#if defined(P8_ENABLE_ZSTD)
        if(mb_zstd)
        {
            mp_dctx = ZSTD_createDCtx();
        }
        return mo_in.is_open() && (!mb_zstd || mp_dctx);
#else
        return mo_in.is_open() && !mb_zstd;
#endif
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // bytes read, fewer than iz_size only at the end of the data
    size_t read(void *op_dst, size_t iz_size)
    {
        if(!mb_zstd)
        {
            mo_in.read(static_cast<char *>(op_dst), static_cast<std::streamsize>(iz_size));
            return static_cast<size_t>(mo_in.gcount());
        }

        size_t lz_done = 0;
#if defined(P8_ENABLE_ZSTD)
        uint8_t *lp_dst = static_cast<uint8_t *>(op_dst);
        while(lz_done < iz_size)
        {
            if((mz_dst_pos == mz_dst_end) && !refill())
            {
                break;
            }
            const size_t lz_n = std::min(iz_size - lz_done, mz_dst_end - mz_dst_pos);
            std::memcpy(lp_dst + lz_done, mo_dst.data() + mz_dst_pos, lz_n);
            mz_dst_pos += lz_n;
            lz_done    += lz_n;
        }
#endif
        return lz_done;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // after the last read: no decode error and, for zstd, the frame was closed
    bool is_complete() const
    {
#if defined(P8_ENABLE_ZSTD)
        return !mb_failed && (!mb_zstd || (0 == mz_last_ret));
#else
        return !mb_failed;
#endif
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// one data buffer: every record must carry the two bench args
static void verify_buffer(const uint8_t *ip_buf, size_t iz_size, bench::c_seq_checker &ir_checker, uint64_t &ior_bad)
{
    size_t lz_rec = sizeof(s_p8_data_buf_hdr);
    while(lz_rec < iz_size)
    {
        s_p8_log_item_dat lo_item;
        if(lz_rec + sizeof(lo_item) > iz_size)
        {
            ++ior_bad;
            return;
        }
        std::memcpy(&lo_item, ip_buf + lz_rec, sizeof(lo_item));
        if((lo_item.mu_size < sizeof(lo_item)) || (lz_rec + lo_item.mu_size > iz_size))
        {
            ++ior_bad;
            return;
        }

        // no optional fields: the double, then the counter, 8 bytes each, fill the 8-aligned record
        uint64_t la_args[2] = {};
        if((0 == lo_item.mu_flags) && (sizeof(lo_item) + sizeof(la_args) == lo_item.mu_size))
        {
            double ld_value = 0.0;
            std::memcpy(la_args, ip_buf + lz_rec + sizeof(lo_item), sizeof(la_args));
            std::memcpy(&ld_value, &la_args[0], sizeof(ld_value));
            ir_checker.do_mark(ld_value, la_args[1]);
        }
        else
        {
            ir_checker.do_mark_foreign();
        }
        lz_rec += lo_item.mu_size;
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// records are far smaller than a buffer and never split, so a fragment flag counts as an error
static bool verify_data_file(const std::filesystem::path &ir_dir)
{
    const std::filesystem::path lo_path = find_data_file(ir_dir);
    if(lo_path.empty())
    {
        std::fprintf(stderr, "no .p8dat or .p8dat.zst file in %s\n", ir_dir.string().c_str());
        return false;
    }

    c_data_reader lo_in;
    s_p8_hdr      lo_hello = {};
    if(!lo_in.open(lo_path) || (sizeof(lo_hello) != lo_in.read(&lo_hello, sizeof(lo_hello)))
       || (P8_PACKET_MAIN != lo_hello.mu_packet_type))
    {
        std::fprintf(stderr, "%s: no hello header\n", lo_path.string().c_str());
        return false;
    }

    bench::c_seq_checker                   lo_checker;
    std::unordered_map<uint32_t, uint32_t> lo_next_seq; // writer id -> next buffer number
    std::vector<uint8_t>                   lo_buf(P8_PACKET_MAX_SIZE);
    uint64_t                               lu_bad   = 0;
    s_p8_batch                             lo_batch = {};
    size_t                                 lz_got   = 0;

    while(sizeof(lo_batch) == (lz_got = lo_in.read(&lo_batch, sizeof(lo_batch))))
    {
        if(P8_PACKET_BATCH != lo_batch.mu_packet_type)
        {
            std::fprintf(stderr, "batch packet expected, got type %u\n", lo_batch.mu_packet_type);
            return false;
        }

        for(uint32_t lu_b = 0; lu_b < lo_batch.mu_count; ++lu_b)
        {
            s_p8_data_buf_hdr lo_hdr;
            if((sizeof(lo_hdr) != lo_in.read(&lo_hdr, sizeof(lo_hdr))) || (lo_hdr.mu_size < sizeof(lo_hdr)))
            {
                std::fprintf(stderr, "truncated or bad buffer header\n");
                return false;
            }
            std::memcpy(lo_buf.data(), &lo_hdr, sizeof(lo_hdr));
            const size_t lz_body = lo_hdr.mu_size - sizeof(lo_hdr);
            if(lz_body != lo_in.read(lo_buf.data() + sizeof(lo_hdr), lz_body))
            {
                std::fprintf(stderr, "truncated buffer\n");
                return false;
            }

            auto lo_it = lo_next_seq.find(lo_hdr.mu_writer_id);
            if((lo_it != lo_next_seq.end()) && (lo_it->second != lo_hdr.mu_buf_seq))
            {
                ++lu_bad; // lost or reordered buffer
            }
            lo_next_seq[lo_hdr.mu_writer_id] = lo_hdr.mu_buf_seq + 1;

            if((P8_PACKET_LOGS != lo_hdr.mu_packet_type) || (lo_hdr.mu_flags & P8_DATA_FLAG_FRAGMENT))
            {
                ++lu_bad;
                continue;
            }
            verify_buffer(lo_buf.data(), lo_hdr.mu_size, lo_checker, lu_bad);
        }
    }

    if(0 != lz_got)
    {
        std::fprintf(stderr, "%zu trailing bytes after the last batch\n", lz_got);
        ++lu_bad;
    }
    if(!lo_in.is_complete())
    {
        std::fprintf(stderr, "the data stream is not complete (decode error or unclosed zstd frame)\n");
        ++lu_bad;
    }
    if(0 != lu_bad)
    {
        std::printf("  bad buffers or records : %llu\n", static_cast<unsigned long long>(lu_bad));
    }

    const bool lb_ok = lo_checker.do_report();
    return lb_ok && (0 == lu_bad);
}
} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
int main(int argc, char **argv)
{
    const std::filesystem::path lo_out_dir = bench::prepare_out_dir(argc, argv, gp_lib_name);
    const bool                  lb_null    = bench::is_null_run(argc, argv);

    // the standard null sink gets the same buffers as the file sink and counts them; it has no compression
    if(lb_null && ('\0' != gp_compression[0]))
    {
        std::fprintf(stderr, "p8 has no null sink with zstd\n");
        return EXIT_FAILURE;
    }

    // json escaping of the path is skipped: the bench output dir has no quotes or backslashes
    const std::string ls_memory = std::to_string(bench::gu_memory_mb) + "MB";
    const std::string ls_head = R"({ "max_memory_size": ")" + ls_memory + R"(", "initial_memory_size": ")" + ls_memory;
    const std::string ls_config  = lb_null ? ls_head + R"(", "sink": "null" })"
                                           : ls_head + R"(", "sink": "file.bin", "FileBin": { "OutDir": ")"
                                                 + lo_out_dir.generic_string() + R"(")" + gp_compression + R"( } })";

    struct s_p8_config lo_config = {};
    lo_config.mp_json_config     = ls_config.c_str();
    if(!p8_initialize(&lo_config))
    {
        std::fprintf(stderr, "failed to initialize p8\n");
        return EXIT_FAILURE;
    }

    // the null sink prints its byte count itself in p8_release
    const bench::s_bench_times lo_times = bench::run_bench<s_p8_lib>();
    bench::print_report(gp_lib_name,
                        lo_times,
                        lb_null ? bench::gu_bytes_unknown : bench::get_dir_size(lo_out_dir),
                        lb_null);

    if(lb_null)
    {
        return EXIT_SUCCESS;
    }
    return verify_data_file(lo_out_dir) ? EXIT_SUCCESS : EXIT_FAILURE;
}
