#pragma once

#include "kit/file.hpp"

#include <cstddef>
#include <cstdint>

struct ZSTD_CCtx_s;

// One zstd frame written into a file. Used by the single worker thread, not thread-safe; with threads zstd
// compresses in its own threads. A build without P8_ENABLE_ZSTD keeps the class, open() fails.
class cp8_zstd_stream
{
public:
    static constexpr size_t mz_out_size = 1024 * 1024; // compressed bytes collected before one file write
    static constexpr size_t mz_job_size = 1024 * 1024; // input of one zstd thread job

    cp8_zstd_stream()                   = default;
    ~cp8_zstd_stream();

    // starts a frame into ip_file at level ii_level, compressed by ii_threads zstd threads (0: by the caller);
    // the file stays owned by the caller
    bool open(kit::c_file *ip_file, int ii_level, int ii_threads);
    // compresses every entry; output goes to the file when the buffer is full
    bool write(const kit::s_iovec *ip_iov, size_t iz_count);
    // everything written so far reaches the file and can be decoded
    bool flush();
    // closes the frame
    bool end();
    // frees zstd memory; idempotent, writes nothing
    void     close();
    bool     is_open() const;
    uint64_t get_bytes_out() const;

    cp8_zstd_stream(const cp8_zstd_stream &)            = delete;
    cp8_zstd_stream &operator=(const cp8_zstd_stream &) = delete;
    cp8_zstd_stream(cp8_zstd_stream &&)                 = delete;
    cp8_zstd_stream &operator=(cp8_zstd_stream &&)      = delete;

private:
    // ii_directive is a ZSTD_EndDirective
    bool compress_chunk(const void *ip_data, size_t iz_size, int ii_directive);
    bool write_out();

    ZSTD_CCtx_s *mp_cctx      = nullptr;
    kit::c_file *mp_file      = nullptr;
    uint8_t     *mp_out       = nullptr;
    size_t       mz_out_used  = 0;
    uint64_t     mu_bytes_out = 0;
};
