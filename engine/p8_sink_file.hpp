#pragma once

#include "p8_sink.hpp"
#include "p8_zstd.hpp"

#include "kit/file.hpp"

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>

struct s_p8_hdr;

// Binary file sink: writes two append-only binary files under the
// configured "FileBin"."OutDir" directory - one for service descriptors
// (*.p8svc, fed by write_service) and one for the hello header plus
// log / trace / metric data (*.p8dat, or *.p8dat.zst with "Compression": "zstd":
// write_hello's s_p8_hdr first, then every write_data batch packet followed by its
// buffers). Rotation keys documented in examples/config.json ("Roll", "MaxFiles",
// "MaxSizeMB") are reserved for a future change.
// "Compression" / "CompressionLevel" turn on zstd for the data file (P8_ENABLE_ZSTD builds).
class cp8_sink_file final : public cp8_sink_iface
{
public:
    explicit cp8_sink_file(const nlohmann::json &ir_config);
    ~cp8_sink_file() override;

    bool open() override;
    bool write_hello(const struct s_p8_hdr &ir_hdr) override;
    bool write_data(const struct s_p8_batch &ir_batch, const kit::c_lst<uint8_t *> &ip_buffers) override;
    bool write_service(const kit::c_lst<s_p8_svc_buf> &ip_buffers) override;
    void flush() override;
    void close() override;

#ifdef P8_TESTING
    uint64_t get_bytes_written() const
    {
        return mu_bytes_written.load();
    }
    uint64_t get_bytes_dropped() const
    {
        return mu_bytes_dropped.load();
    }
    uint64_t get_write_error_count() const
    {
        return mu_write_errors.load();
    }
#endif

private:
    // Sends up to mz_max_iov entries per underlying write_v() call (POSIX
    // IOV_MAX guard - kit::c_file::write_v rejects a larger count outright).
    bool write_entries(kit::c_file &ir_file, const kit::s_iovec *ip_iov, size_t iz_count, size_t iz_total_size);

    // Grows mp_iov (realloc) so it can hold at least iz_needed entries.
    // Never shrinks. Returns false on allocation failure.
    bool grow_iov(size_t iz_needed);

    // Accounts iz_total_size bytes as dropped (with ip_reason logged once) and
    // returns false. Used whenever a whole batch cannot be sent.
    bool drop_batch(size_t iz_total_size, const char *ip_reason);

    // Feeds the data entries to the zstd stream; the counters see the compressed bytes. Returns false on error.
    bool write_compressed(const kit::s_iovec *ip_iov, size_t iz_count, size_t iz_total_size);

    // Stops compression after an error, logged once: later data counts as dropped.
    void set_zstd_broken(const char *ip_reason);

    // A zstd flush ends the jobs of its threads early, so it runs only after enough new data or time.
    // Returns true when the flush ran and the data file needs a sync.
    bool flush_zstd_if_due();

    static constexpr int      mi_zstd_min_level       = 1;
    static constexpr int      mi_zstd_max_level       = 19;
    static constexpr int      mi_zstd_default_level   = 3;
    static constexpr int      mi_zstd_max_threads     = 64;
    static constexpr int      mi_zstd_default_threads = 4;
    static constexpr size_t   mz_zstd_flush_bytes     = 16 * 1024 * 1024; // flush after this much new data
    static constexpr uint64_t mu_zstd_flush_period_ms = 1000;             // or this long after the last flush

    static constexpr size_t mz_max_iov                = 1024;

    bool                  mb_configured               = false;
    std::filesystem::path mo_out_dir;

    kit::c_file mo_svc_file;
    kit::c_file mo_data_file;

    bool            mb_compress          = false; // "Compression": "zstd" in a build with zstd
    bool            mb_zstd_broken       = false; // a zstd or write error: the rest of the data is dropped
    int             mi_zstd_level        = mi_zstd_default_level;
    int             mi_zstd_threads      = mi_zstd_default_threads; // 0: compress in the worker thread
    size_t          mz_zstd_unflushed    = 0;                       // data bytes given to zstd since its last flush
    uint64_t        mu_zstd_flush_ticks  = 0;                       // kit hires ticks of the last zstd flush
    uint64_t        mu_zstd_period_ticks = 0;                       // mu_zstd_flush_period_ms in kit hires ticks
    cp8_zstd_stream mo_zstd;

    // scatter/gather scratch buffer: allocated on first use and grown
    // (realloc, never shrunk) as larger batches arrive, so steady-state
    // operation performs no further allocation. Reused across
    // write_data/write_service since the core only ever calls this sink
    // from a single worker thread, never concurrently.
    kit::s_iovec *mp_iov     = nullptr;
    size_t        mz_iov_cap = 0;

    std::atomic<uint64_t> mu_bytes_written { 0 };
    std::atomic<uint64_t> mu_bytes_dropped { 0 };
    std::atomic<uint64_t> mu_write_errors { 0 };
};
