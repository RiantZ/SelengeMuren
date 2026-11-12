#include "p8_sink_file.hpp"
#include "p8_config_keys.hpp"
#include "p8_protocol.h"

#include "kit/system.hpp"
#include "kit/time.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <system_error>

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// an absent key keeps ior_value; false (logged) when the value is not an integer in [ii_min, ii_max]
static bool read_int_key(const nlohmann::json &ir_section, const char *ip_key, int ii_min, int ii_max, int &ior_value)
{
    if(!ir_section.contains(ip_key))
    {
        return true;
    }

    const auto &lo_value = ir_section[ip_key];
    if(!lo_value.is_number_integer() || (lo_value.get<int64_t>() < ii_min) || (lo_value.get<int64_t>() > ii_max))
    {
        std::fprintf(stderr, "cp8_sink_file: \"%s\" must be an integer from %d to %d\n", ip_key, ii_min, ii_max);
        return false;
    }
    ior_value = static_cast<int>(lo_value.get<int64_t>());
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
cp8_sink_file::cp8_sink_file(const nlohmann::json &ir_config)
{
    if(!ir_config.contains(P8_CFG_KEY_FILE_BIN))
    {
        std::fprintf(stderr, "cp8_sink_file: missing \"%s\" config section\n", P8_CFG_KEY_FILE_BIN);
        return;
    }

    const auto &lo_file_bin = ir_config[P8_CFG_KEY_FILE_BIN];

    if(!lo_file_bin.contains(P8_CFG_KEY_FILE_OUT_DIR))
    {
        std::fprintf(stderr, "cp8_sink_file: missing \"%s\" key\n", P8_CFG_KEY_FILE_OUT_DIR);
        return;
    }

    const std::string ls_out_dir = lo_file_bin[P8_CFG_KEY_FILE_OUT_DIR].get<std::string>();
    if(ls_out_dir.empty())
    {
        std::fprintf(stderr, "cp8_sink_file: \"%s\" is empty\n", P8_CFG_KEY_FILE_OUT_DIR);
        return;
    }

    if(lo_file_bin.contains(P8_CFG_KEY_FILE_COMPRESSION))
    {
        const auto       &lo_comp = lo_file_bin[P8_CFG_KEY_FILE_COMPRESSION];
        const std::string ls_comp = lo_comp.is_string() ? lo_comp.get<std::string>() : std::string();
        if(ls_comp == P8_CFG_VAL_COMPRESSION_ZSTD)
        {
            mb_compress = true;
        }
        else if(ls_comp != P8_CFG_VAL_COMPRESSION_NONE)
        {
            std::fprintf(stderr,
                         "cp8_sink_file: \"%s\" must be \"%s\" or \"%s\"\n",
                         P8_CFG_KEY_FILE_COMPRESSION,
                         P8_CFG_VAL_COMPRESSION_NONE,
                         P8_CFG_VAL_COMPRESSION_ZSTD);
            return;
        }
    }

    if(!read_int_key(lo_file_bin,
                     P8_CFG_KEY_FILE_COMPRESSION_LEVEL,
                     mi_zstd_min_level,
                     mi_zstd_max_level,
                     mi_zstd_level)
       || !read_int_key(lo_file_bin, P8_CFG_KEY_FILE_COMPRESSION_THREADS, 0, mi_zstd_max_threads, mi_zstd_threads))
    {
        return;
    }

    uint64_t lu_numer = 0;
    uint64_t lu_denom = 0;
    kit::get_hires_ticks_freq(lu_numer, lu_denom);
    mu_zstd_period_ticks = (0 != lu_numer) ? mu_zstd_flush_period_ms * 1000000ULL * lu_denom / lu_numer : 0;

#if !defined(P8_ENABLE_ZSTD)
    if(mb_compress)
    {
        std::fprintf(stderr, "cp8_sink_file: built without zstd (P8_ENABLE_ZSTD), the data file is not compressed\n");
        mb_compress = false;
    }
#endif

    mo_out_dir    = ls_out_dir;
    mb_configured = true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
cp8_sink_file::~cp8_sink_file()
{
    std::free(mp_iov);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::open()
{
    if(!mb_configured)
    {
        return false;
    }

    const std::time_t lz_now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm           lo_tm  = {};
#if defined(_WIN32)
    gmtime_s(&lo_tm, &lz_now);
#else
    gmtime_r(&lz_now, &lo_tm);
#endif

    char la_stamp[32];
    std::strftime(la_stamp, sizeof(la_stamp), "%Y%m%d_%H%M%S", &lo_tm);

    char la_proc_name[256];
    kit::get_process_name(la_proc_name, sizeof(la_proc_name));

    // per-run subdirectory: process name + pid + UTC timestamp, keeps output of
    // different processes/runs sharing one OutDir cleanly separated
    const std::string ls_run_dir
        = std::string(la_proc_name) + "_" + std::to_string(kit::get_process_id()) + "_" + la_stamp;

    const std::filesystem::path lo_run_dir = mo_out_dir / ls_run_dir;

    std::error_code lo_ec;
    std::filesystem::create_directories(lo_run_dir, lo_ec);
    if(lo_ec)
    {
        std::fprintf(stderr,
                     "cp8_sink_file::open: failed to create output directory %s: %s\n",
                     lo_run_dir.string().c_str(),
                     lo_ec.message().c_str());
        return false;
    }

    std::fprintf(stdout, "cp8_sink_file output directory %s\n", lo_run_dir.string().c_str());

    // session-unique base name: UTC timestamp guards against filename collisions
    // within the per-run subdirectory
    const std::string ls_base                = std::string("p8_") + la_stamp;

    const std::filesystem::path lo_svc_path  = lo_run_dir / (ls_base + ".p8svc");
    const std::filesystem::path lo_data_path = lo_run_dir / (ls_base + (mb_compress ? ".p8dat.zst" : ".p8dat"));

    if(!mo_svc_file.open(lo_svc_path, kit::e_fom_create_new, kit::e_ff_write))
    {
        std::fprintf(stderr,
                     "cp8_sink_file::open: failed to create %s (err=%d)\n",
                     lo_svc_path.string().c_str(),
                     mo_svc_file.get_last_error());
        return false;
    }

    if(!mo_data_file.open(lo_data_path, kit::e_fom_create_new, kit::e_ff_write))
    {
        std::fprintf(stderr,
                     "cp8_sink_file::open: failed to create %s (err=%d)\n",
                     lo_data_path.string().c_str(),
                     mo_data_file.get_last_error());
        mo_svc_file.close(false);
        return false;
    }

    mb_zstd_broken      = false;
    mz_zstd_unflushed   = 0;
    mu_zstd_flush_ticks = kit::get_hires_ticks();
    if(mb_compress && !mo_zstd.open(&mo_data_file, mi_zstd_level, mi_zstd_threads))
    {
        std::fprintf(stderr, "cp8_sink_file::open: failed to start the zstd stream\n");
        mo_data_file.close(false);
        mo_svc_file.close(false);
        return false;
    }

    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::write_hello(const struct s_p8_hdr &ir_hdr)
{
    kit::s_iovec lo_iov { const_cast<struct s_p8_hdr *>(&ir_hdr), sizeof(ir_hdr) };
    return mb_compress ? write_compressed(&lo_iov, 1, sizeof(ir_hdr))
                       : write_entries(mo_data_file, &lo_iov, 1, sizeof(ir_hdr));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::grow_iov(size_t iz_needed)
{
    if(iz_needed <= mz_iov_cap)
    {
        return true;
    }

    kit::s_iovec *lp_grown = static_cast<kit::s_iovec *>(std::realloc(mp_iov, iz_needed * sizeof(kit::s_iovec)));
    if(!lp_grown)
    {
        return false;
    }

    mp_iov     = lp_grown;
    mz_iov_cap = iz_needed;
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::drop_batch(size_t iz_total_size, const char *ip_reason)
{
    if(iz_total_size == 0)
    {
        return true;
    }

    mu_bytes_dropped += iz_total_size;
    if(mu_write_errors.fetch_add(1) == 0)
    {
        std::fprintf(stderr,
                     "cp8_sink_file: %s, dropping %llu bytes\n",
                     ip_reason,
                     static_cast<unsigned long long>(iz_total_size));
    }
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_sink_file::set_zstd_broken(const char *ip_reason)
{
    mb_zstd_broken = true;
    if(mu_write_errors.fetch_add(1) == 0)
    {
        std::fprintf(stderr, "cp8_sink_file: %s, the rest of the data is dropped\n", ip_reason);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::write_compressed(const kit::s_iovec *ip_iov, size_t iz_count, size_t iz_total_size)
{
    if(iz_total_size == 0)
    {
        return true;
    }

    if(!mo_data_file.is_open() || !mo_zstd.is_open())
    {
        return drop_batch(iz_total_size, "write attempted while sink is not open");
    }

    if(mb_zstd_broken)
    {
        mu_bytes_dropped += iz_total_size;
        return false;
    }

    const uint64_t lu_before  = mo_zstd.get_bytes_out();
    const bool     lb_ok      = mo_zstd.write(ip_iov, iz_count);
    mu_bytes_written         += mo_zstd.get_bytes_out() - lu_before;

    if(!lb_ok)
    {
        mu_bytes_dropped += iz_total_size;
        set_zstd_broken("zstd compression or write failed");
        return false;
    }
    mz_zstd_unflushed += iz_total_size;
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::flush_zstd_if_due()
{
    const uint64_t lu_now = kit::get_hires_ticks();

    if(mb_zstd_broken || !mo_zstd.is_open() || (0 == mz_zstd_unflushed))
    {
        return false;
    }
    if((mz_zstd_unflushed < mz_zstd_flush_bytes) && ((lu_now - mu_zstd_flush_ticks) < mu_zstd_period_ticks))
    {
        return false;
    }

    const uint64_t lu_before  = mo_zstd.get_bytes_out();
    const bool     lb_ok      = mo_zstd.flush();
    mu_bytes_written         += mo_zstd.get_bytes_out() - lu_before;
    mz_zstd_unflushed         = 0;
    mu_zstd_flush_ticks       = lu_now;
    if(!lb_ok)
    {
        set_zstd_broken("zstd flush failed");
    }
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Sends the [ip_iov, ip_iov + iz_count) scatter/gather batch to ir_file, in
// chunks of at most mz_max_iov entries (kit::c_file::write_v rejects a
// larger count outright on POSIX). iz_total_size is the sum of every
// mz_size in the batch, passed in by the caller since it already computed
// it while filling the array.
bool cp8_sink_file::write_entries(kit::c_file        &ir_file,
                                  const kit::s_iovec *ip_iov,
                                  size_t              iz_count,
                                  size_t              iz_total_size)
{
    if(iz_total_size == 0)
    {
        return true;
    }

    if(!ir_file.is_open())
    {
        return drop_batch(iz_total_size, "write attempted while sink is not open");
    }

    bool                lb_ok        = true;
    const kit::s_iovec *lp_chunk     = ip_iov;
    size_t              lz_remaining = iz_count;

    while(lz_remaining > 0)
    {
        const size_t lz_chunk_count       = std::min(mz_max_iov, lz_remaining);

        size_t              lz_chunk_size = 0;
        const kit::s_iovec *lp_entry      = lp_chunk;
        for(size_t lz_i = 0; lz_i < lz_chunk_count; ++lz_i, ++lp_entry)
        {
            lz_chunk_size += lp_entry->mz_size;
        }

        const size_t lz_written  = ir_file.write_v(lp_chunk, lz_chunk_count, false);
        mu_bytes_written        += lz_written;

        if(lz_written != lz_chunk_size)
        {
            const size_t lz_missing  = lz_chunk_size - lz_written;
            mu_bytes_dropped        += lz_missing;
            if(mu_write_errors.fetch_add(1) == 0)
            {
                std::fprintf(stderr,
                             "cp8_sink_file: short scatter/gather write (%llu/%llu bytes), dropping %llu bytes\n",
                             static_cast<unsigned long long>(lz_written),
                             static_cast<unsigned long long>(lz_chunk_size),
                             static_cast<unsigned long long>(lz_missing));
            }
            lb_ok = false;
        }

        lp_chunk     += lz_chunk_count;
        lz_remaining -= lz_chunk_count;
    }

    return lb_ok;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::write_data(const struct s_p8_batch &ir_batch, const kit::c_lst<uint8_t *> &ip_buffers)
{
    // the packet is the first entry, so it is written with its buffers or dropped with them
    const size_t lz_count = ip_buffers.size() + 1;

    if(!grow_iov(lz_count))
    {
        size_t lz_total = sizeof(ir_batch);
        for(const auto &lp_buf : ip_buffers)
        {
            lz_total += reinterpret_cast<const s_p8_data_buf_hdr *>(lp_buf)->mu_size;
        }
        return drop_batch(lz_total, "failed to grow scatter/gather buffer");
    }

    kit::s_iovec *lp_iov   = mp_iov;
    size_t        lz_total = sizeof(ir_batch);

    lp_iov->mp_data        = const_cast<struct s_p8_batch *>(&ir_batch);
    lp_iov->mz_size        = sizeof(ir_batch);
    ++lp_iov;

    for(const auto &lp_buf : ip_buffers)
    {
        const s_p8_data_buf_hdr *lp_hdr  = reinterpret_cast<const s_p8_data_buf_hdr *>(lp_buf);
        lp_iov->mp_data                  = lp_buf;
        lp_iov->mz_size                  = lp_hdr->mu_size;
        lz_total                        += lp_hdr->mu_size;
        ++lp_iov;
    }

    return mb_compress ? write_compressed(mp_iov, lz_count, lz_total)
                       : write_entries(mo_data_file, mp_iov, lz_count, lz_total);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::write_service(const kit::c_lst<s_p8_svc_buf> &ip_buffers)
{
    const size_t lz_count = ip_buffers.size();
    if(lz_count == 0)
    {
        return true;
    }

    if(!grow_iov(lz_count))
    {
        size_t lz_total = 0;
        for(const auto &lo_entry : ip_buffers)
        {
            lz_total += lo_entry.mz_used;
        }
        return drop_batch(lz_total, "failed to grow scatter/gather buffer");
    }

    kit::s_iovec *lp_iov   = mp_iov;
    size_t        lz_total = 0;

    for(const auto &lo_entry : ip_buffers)
    {
        lp_iov->mp_data  = lo_entry.mp_buf;
        lp_iov->mz_size  = lo_entry.mz_used;
        lz_total        += lo_entry.mz_used;
        ++lp_iov;
    }

    return write_entries(mo_svc_file, mp_iov, lz_count, lz_total);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_sink_file::flush()
{
    // a compressed data file is synced only after a zstd flush: before it the file has no new complete blocks
    const bool lb_sync_data = mb_compress ? flush_zstd_if_due() : true;

    if(mo_svc_file.is_open())
    {
        mo_svc_file.sync();
    }

    if(lb_sync_data && mo_data_file.is_open())
    {
        mo_data_file.sync();
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_sink_file::close()
{
    if(mb_compress && !mb_zstd_broken && mo_zstd.is_open())
    {
        const uint64_t lu_before  = mo_zstd.get_bytes_out();
        const bool     lb_ok      = mo_zstd.end();
        mu_bytes_written         += mo_zstd.get_bytes_out() - lu_before;
        if(!lb_ok)
        {
            set_zstd_broken("zstd frame end failed");
        }
    }
    mo_zstd.close();

    mo_svc_file.close(true);
    mo_data_file.close(true);

    std::fprintf(stderr,
                 "cp8_sink_file: %llu bytes written, %llu bytes dropped, %llu write errors\n",
                 static_cast<unsigned long long>(mu_bytes_written.load()),
                 static_cast<unsigned long long>(mu_bytes_dropped.load()),
                 static_cast<unsigned long long>(mu_write_errors.load()));
}
