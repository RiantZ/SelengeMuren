#include "p8_zstd.hpp"

#if defined(P8_ENABLE_ZSTD)
    #include <zstd.h>
#endif

#include <cstdio>
#include <cstdlib>

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
cp8_zstd_stream::~cp8_zstd_stream()
{
    close();
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::is_open() const
{
    return nullptr != mp_cctx;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t cp8_zstd_stream::get_bytes_out() const
{
    return mu_bytes_out;
}

#if defined(P8_ENABLE_ZSTD)

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::open(kit::c_file *ip_file, int ii_level, int ii_threads)
{
    bool   lb_ok = false;
    size_t lz_rc = 0;

    close();

    if(!ip_file)
    {
        std::fprintf(stderr, "cp8_zstd_stream::open: no file\n");
        goto lbl_exit;
    }

    mp_cctx = ZSTD_createCCtx();
    if(!mp_cctx)
    {
        std::fprintf(stderr, "cp8_zstd_stream::open: ZSTD_createCCtx failed\n");
        goto lbl_exit;
    }

    // frame checksum stays off (the default): it is checked only at the end of the single frame
    lz_rc = ZSTD_CCtx_setParameter(mp_cctx, ZSTD_c_compressionLevel, ii_level);
    if(ZSTD_isError(lz_rc))
    {
        std::fprintf(stderr, "cp8_zstd_stream::open: level %d: %s\n", ii_level, ZSTD_getErrorName(lz_rc));
        goto lbl_exit;
    }

    if(ii_threads > 0)
    {
        lz_rc = ZSTD_CCtx_setParameter(mp_cctx, ZSTD_c_nbWorkers, ii_threads);
        if(!ZSTD_isError(lz_rc))
        {
            // small jobs: less memory per thread, and frequent flushes still run in parallel
            lz_rc = ZSTD_CCtx_setParameter(mp_cctx, ZSTD_c_jobSize, static_cast<int>(mz_job_size));
        }
        if(ZSTD_isError(lz_rc))
        {
            std::fprintf(stderr, "cp8_zstd_stream::open: %d threads: %s\n", ii_threads, ZSTD_getErrorName(lz_rc));
            goto lbl_exit;
        }
    }

    mp_out = static_cast<uint8_t *>(std::malloc(mz_out_size));
    if(!mp_out)
    {
        std::fprintf(stderr, "cp8_zstd_stream::open: output buffer allocation failed\n");
        goto lbl_exit;
    }

    mp_file      = ip_file;
    mz_out_used  = 0;
    mu_bytes_out = 0;
    lb_ok        = true;

lbl_exit:
    if(!lb_ok)
    {
        close();
    }
    return lb_ok;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::write(const kit::s_iovec *ip_iov, size_t iz_count)
{
    for(size_t lz_i = 0; lz_i < iz_count; ++lz_i)
    {
        if(!compress_chunk(ip_iov[lz_i].mp_data, ip_iov[lz_i].mz_size, ZSTD_e_continue))
        {
            return false;
        }
    }
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::flush()
{
    return compress_chunk(nullptr, 0, ZSTD_e_flush);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::end()
{
    return compress_chunk(nullptr, 0, ZSTD_e_end);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_zstd_stream::close()
{
    if(mp_cctx)
    {
        ZSTD_freeCCtx(mp_cctx);
        mp_cctx = nullptr;
    }
    std::free(mp_out);
    mp_out      = nullptr;
    mp_file     = nullptr;
    mz_out_used = 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// continue: until zstd took all input; flush / end: until zstd has nothing left, then the buffer goes to the file
bool cp8_zstd_stream::compress_chunk(const void *ip_data, size_t iz_size, int ii_directive)
{
    const ZSTD_EndDirective le_mode = static_cast<ZSTD_EndDirective>(ii_directive);
    ZSTD_inBuffer           lo_in   = { ip_data, iz_size, 0 };
    size_t                  lz_left = 0;
    bool                    lb_done = false;

    if(!mp_cctx)
    {
        return false;
    }

    for(;;)
    {
        ZSTD_outBuffer lo_out = { mp_out, mz_out_size, mz_out_used };
        lz_left               = ZSTD_compressStream2(mp_cctx, &lo_out, &lo_in, le_mode);
        mz_out_used           = lo_out.pos;
        if(ZSTD_isError(lz_left))
        {
            std::fprintf(stderr, "cp8_zstd_stream: %s\n", ZSTD_getErrorName(lz_left));
            return false;
        }

        lb_done = (ZSTD_e_continue == le_mode) ? (lo_in.pos == lo_in.size) : (0 == lz_left);
        if(lb_done)
        {
            break;
        }

        // not done: the output buffer is full, or zstd threads still work and the next call waits for them
        if((mz_out_used == mz_out_size) && !write_out())
        {
            return false;
        }
    }

    return (ZSTD_e_continue == le_mode) ? true : write_out();
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::write_out()
{
    if(0 == mz_out_used)
    {
        return true;
    }

    const size_t lz_written  = mp_file->write(mp_out, mz_out_used, false);
    mu_bytes_out            += lz_written;

    const bool lb_ok         = (lz_written == mz_out_used);
    if(!lb_ok)
    {
        std::fprintf(stderr,
                     "cp8_zstd_stream: short write (%zu/%zu bytes, err=%d)\n",
                     lz_written,
                     mz_out_used,
                     mp_file->get_last_error());
    }
    mz_out_used = 0;
    return lb_ok;
}

#else  // P8_ENABLE_ZSTD

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::open(kit::c_file *ip_file, int ii_level, int ii_threads)
{
    (void)ip_file;
    (void)ii_level;
    (void)ii_threads;
    std::fprintf(stderr, "cp8_zstd_stream::open: built without zstd (P8_ENABLE_ZSTD)\n");
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::write(const kit::s_iovec *ip_iov, size_t iz_count)
{
    (void)ip_iov;
    (void)iz_count;
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::flush()
{
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::end()
{
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_zstd_stream::close()
{
    mp_file     = nullptr;
    mp_out      = nullptr;
    mz_out_used = 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::compress_chunk(const void *ip_data, size_t iz_size, int ii_directive)
{
    (void)ip_data;
    (void)iz_size;
    (void)ii_directive;
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::write_out()
{
    return false;
}

#endif // P8_ENABLE_ZSTD
