#include "p8_sink_file.hpp"
#include "p8_config_keys.hpp"
#include "p8_protocol.h"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#if defined(P8_ENABLE_ZSTD)
    #include <zstd.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
// one batch = its data buffers, each starts with s_p8_data_buf_hdr
typedef std::vector<std::vector<uint8_t>> h_batch;

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
std::filesystem::path make_scratch_dir()
{
    const auto lo_root = std::filesystem::temp_directory_path()
                         / ("p8_sink_file_zstd_test_" + std::to_string(static_cast<uint64_t>(std::rand())));
    std::filesystem::create_directories(lo_root);
    return lo_root;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
nlohmann::json make_config(const std::filesystem::path &ir_out_dir, const char *ip_compression)
{
    nlohmann::json lo_json;
    lo_json[P8_CFG_KEY_FILE_BIN][P8_CFG_KEY_FILE_OUT_DIR] = ir_out_dir.string();
    if(ip_compression)
    {
        lo_json[P8_CFG_KEY_FILE_BIN][P8_CFG_KEY_FILE_COMPRESSION] = ip_compression;
    }
    return lo_json;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// the single file under ir_dir whose name ends with ip_suffix, or an empty path
std::filesystem::path find_file(const std::filesystem::path &ir_dir, const char *ip_suffix)
{
    std::filesystem::path lo_found;
    size_t                lz_count = 0;
    for(const auto &lo_entry : std::filesystem::recursive_directory_iterator(ir_dir))
    {
        if(lo_entry.is_regular_file() && lo_entry.path().filename().string().ends_with(ip_suffix))
        {
            lo_found = lo_entry.path();
            ++lz_count;
        }
    }
    return (1 == lz_count) ? lo_found : std::filesystem::path();
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ib_noise: pseudo-random payload zstd cannot shrink; otherwise a repeating pattern
h_batch make_batch_buffers(size_t iz_buffers, size_t iz_payload, bool ib_noise, uint32_t iu_seed)
{
    h_batch  lo_batch;
    uint32_t lu_x = iu_seed;
    for(size_t lz_b = 0; lz_b < iz_buffers; ++lz_b)
    {
        std::vector<uint8_t> lo_buf(sizeof(s_p8_data_buf_hdr) + iz_payload);
        s_p8_data_buf_hdr    lo_hdr = {};
        lo_hdr.mu_packet_type       = P8_PACKET_LOGS;
        lo_hdr.mu_size              = static_cast<uint16_t>(lo_buf.size());
        lo_hdr.mu_writer_id         = 1;
        lo_hdr.mu_buf_seq           = static_cast<uint32_t>(lz_b);
        std::memcpy(lo_buf.data(), &lo_hdr, sizeof(lo_hdr));

        for(size_t lz_i = sizeof(lo_hdr); lz_i < lo_buf.size(); ++lz_i)
        {
            lu_x         ^= lu_x << 13;
            lu_x         ^= lu_x >> 17;
            lu_x         ^= lu_x << 5;
            lo_buf[lz_i]  = ib_noise ? static_cast<uint8_t>(lu_x) : static_cast<uint8_t>(lz_i % 7);
        }
        lo_batch.push_back(std::move(lo_buf));
    }
    return lo_batch;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void write_session(cp8_sink_file &ir_sink, const std::vector<h_batch> &ir_batches)
{
    s_p8_hdr lo_hello       = {};
    lo_hello.mu_packet_type = P8_PACKET_MAIN;
    lo_hello.mu_size        = sizeof(lo_hello);
    ASSERT_TRUE(ir_sink.write_hello(lo_hello));

    for(const auto &lo_batch : ir_batches)
    {
        s_p8_batch lo_packet     = {};
        lo_packet.mu_packet_type = P8_PACKET_BATCH;
        lo_packet.mu_count       = static_cast<uint32_t>(lo_batch.size());

        kit::c_lst<uint8_t *> lo_list;
        for(const auto &lo_buf : lo_batch)
        {
            lo_list.push_last(const_cast<uint8_t *>(lo_buf.data()));
        }
        ASSERT_TRUE(ir_sink.write_data(lo_packet, lo_list));
    }
}

#if defined(P8_ENABLE_ZSTD)
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
std::vector<uint8_t> read_file_bytes(const std::filesystem::path &ir_path)
{
    std::ifstream lo_in(ir_path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(lo_in)), std::istreambuf_iterator<char>());
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ob_complete: the frame was closed with ZSTD_e_end
std::vector<uint8_t> decompress_file(const std::filesystem::path &ir_path, bool &ob_complete)
{
    const std::vector<uint8_t> lo_src = read_file_bytes(ir_path);
    std::vector<uint8_t>       lo_dst;
    std::vector<uint8_t>       lo_chunk(ZSTD_DStreamOutSize());
    ZSTD_DCtx                 *lp_dctx = ZSTD_createDCtx();
    ZSTD_inBuffer              lo_in   = { lo_src.data(), lo_src.size(), 0 };
    size_t                     lz_ret  = 1;

    for(;;)
    {
        ZSTD_outBuffer lo_out = { lo_chunk.data(), lo_chunk.size(), 0 };
        lz_ret                = ZSTD_decompressStream(lp_dctx, &lo_out, &lo_in);
        if(ZSTD_isError(lz_ret))
        {
            break;
        }
        lo_dst.insert(lo_dst.end(), lo_chunk.data(), lo_chunk.data() + lo_out.pos);
        if((lo_in.pos == lo_in.size) && (lo_out.pos < lo_out.size))
        {
            break;
        }
    }
    ZSTD_freeDCtx(lp_dctx);

    ob_complete = !ZSTD_isError(lz_ret) && (0 == lz_ret);
    return lo_dst;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ir_batches through a plain and a zstd sink with ii_threads zstd threads: the unpacked zstd file equals the plain one
void check_zstd_equals_plain(const std::filesystem::path &ir_dir,
                             const std::vector<h_batch>  &ir_batches,
                             int                          ii_threads)
{
    auto lo_zstd_config = make_config(ir_dir / "zstd", P8_CFG_VAL_COMPRESSION_ZSTD);
    lo_zstd_config[P8_CFG_KEY_FILE_BIN][P8_CFG_KEY_FILE_COMPRESSION_THREADS] = ii_threads;

    cp8_sink_file lo_plain(make_config(ir_dir / "plain", nullptr));
    cp8_sink_file lo_zstd(lo_zstd_config);
    ASSERT_TRUE(lo_plain.open());
    ASSERT_TRUE(lo_zstd.open());
    write_session(lo_plain, ir_batches);
    write_session(lo_zstd, ir_batches);
    lo_plain.close();
    lo_zstd.close();

    const auto lo_plain_path = find_file(ir_dir / "plain", ".p8dat");
    const auto lo_zstd_path  = find_file(ir_dir / "zstd", ".p8dat.zst");
    ASSERT_FALSE(lo_plain_path.empty());
    ASSERT_FALSE(lo_zstd_path.empty());
    EXPECT_TRUE(find_file(ir_dir / "zstd", ".p8dat").empty());
    EXPECT_FALSE(find_file(ir_dir / "zstd", ".p8svc").empty());

    bool       lb_complete = false;
    const auto lo_unpacked = decompress_file(lo_zstd_path, lb_complete);
    EXPECT_TRUE(lb_complete);
    EXPECT_EQ(lo_unpacked, read_file_bytes(lo_plain_path));

    #ifdef P8_TESTING
    EXPECT_EQ(lo_zstd.get_bytes_written(), std::filesystem::file_size(lo_zstd_path));
    EXPECT_EQ(lo_zstd.get_bytes_dropped(), 0u);
    EXPECT_EQ(lo_zstd.get_write_error_count(), 0u);
    #endif
}
#endif
} // namespace

class c_p8_sink_file_zstd_test : public ::testing::Test
{
protected:
    std::filesystem::path mo_tmp_dir;

    void SetUp() override
    {
        mo_tmp_dir = make_scratch_dir();
    }

    void TearDown() override
    {
        std::error_code lo_ec;
        std::filesystem::remove_all(mo_tmp_dir, lo_ec);
    }
};

TEST_F(c_p8_sink_file_zstd_test, unknown_compression_fails_open)
{
    cp8_sink_file lo_sink(make_config(mo_tmp_dir, "lz4"));
    EXPECT_FALSE(lo_sink.open());
}

TEST_F(c_p8_sink_file_zstd_test, compression_level_out_of_range_fails_open)
{
    for(int li_level : { 0, 20 })
    {
        auto lo_json = make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD);
        lo_json[P8_CFG_KEY_FILE_BIN][P8_CFG_KEY_FILE_COMPRESSION_LEVEL] = li_level;
        cp8_sink_file lo_sink(lo_json);
        EXPECT_FALSE(lo_sink.open()) << "level " << li_level;
    }
}

TEST_F(c_p8_sink_file_zstd_test, compression_level_not_integer_fails_open)
{
    auto lo_json = make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD);
    lo_json[P8_CFG_KEY_FILE_BIN][P8_CFG_KEY_FILE_COMPRESSION_LEVEL] = "3";
    cp8_sink_file lo_sink(lo_json);
    EXPECT_FALSE(lo_sink.open());
}

TEST_F(c_p8_sink_file_zstd_test, compression_threads_out_of_range_or_not_integer_fails_open)
{
    for(const nlohmann::json &lo_threads : { nlohmann::json(-1), nlohmann::json(65), nlohmann::json("4") })
    {
        auto lo_json = make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD);
        lo_json[P8_CFG_KEY_FILE_BIN][P8_CFG_KEY_FILE_COMPRESSION_THREADS] = lo_threads;
        cp8_sink_file lo_sink(lo_json);
        EXPECT_FALSE(lo_sink.open()) << "threads " << lo_threads.dump();
    }
}

TEST_F(c_p8_sink_file_zstd_test, compression_none_writes_plain_file)
{
    cp8_sink_file lo_sink(make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_NONE));
    ASSERT_TRUE(lo_sink.open());
    lo_sink.close();
    EXPECT_FALSE(find_file(mo_tmp_dir, ".p8dat").empty());
    EXPECT_TRUE(find_file(mo_tmp_dir, ".p8dat.zst").empty());
}

#if defined(P8_ENABLE_ZSTD)
TEST_F(c_p8_sink_file_zstd_test, zstd_file_decompresses_to_plain_file)
{
    std::vector<h_batch> lo_batches;
    for(uint32_t lu_b = 0; lu_b < 4; ++lu_b)
    {
        lo_batches.push_back(make_batch_buffers(16, 512, false, lu_b + 1));
    }
    check_zstd_equals_plain(mo_tmp_dir / "t0", lo_batches, 0);
    check_zstd_equals_plain(mo_tmp_dir / "t4", lo_batches, 4);
}

TEST_F(c_p8_sink_file_zstd_test, zstd_batch_over_iov_max_and_output_over_buffer)
{
    // 2000 buffers > mz_max_iov (1024); about 2 MB of noise > the 1 MB output buffer
    const std::vector<h_batch> lo_batches = { make_batch_buffers(2000, 1024, true, 42) };
    check_zstd_equals_plain(mo_tmp_dir / "t0", lo_batches, 0);
    check_zstd_equals_plain(mo_tmp_dir / "t4", lo_batches, 4);
}

TEST_F(c_p8_sink_file_zstd_test, zstd_flush_after_enough_data_keeps_it_readable)
{
    // 300 x 60000 bytes: past the 16 MB flush threshold
    const std::vector<h_batch> lo_batches = { make_batch_buffers(300, 60000, false, 3) };

    cp8_sink_file lo_plain(make_config(mo_tmp_dir / "plain", nullptr));
    cp8_sink_file lo_zstd(make_config(mo_tmp_dir / "zstd", P8_CFG_VAL_COMPRESSION_ZSTD));
    ASSERT_TRUE(lo_plain.open());
    ASSERT_TRUE(lo_zstd.open());
    write_session(lo_plain, lo_batches);
    write_session(lo_zstd, lo_batches);
    lo_plain.close();
    lo_zstd.flush();

    bool       lb_complete = true;
    const auto lo_unpacked = decompress_file(find_file(mo_tmp_dir / "zstd", ".p8dat.zst"), lb_complete);
    EXPECT_FALSE(lb_complete); // the frame is still open, as after a crash
    EXPECT_EQ(lo_unpacked, read_file_bytes(find_file(mo_tmp_dir / "plain", ".p8dat")));

    lo_zstd.close();
}

TEST_F(c_p8_sink_file_zstd_test, zstd_flush_before_due_keeps_data_in_memory)
{
    cp8_sink_file lo_sink(make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD));
    ASSERT_TRUE(lo_sink.open());
    write_session(lo_sink, { make_batch_buffers(8, 256, false, 3) });
    lo_sink.flush();

    // under 16 MB and 1 s: no zstd flush, the output is below the 1 MB buffer
    EXPECT_EQ(0u, std::filesystem::file_size(find_file(mo_tmp_dir, ".p8dat.zst")));

    lo_sink.close();
    bool lb_complete = false;
    EXPECT_FALSE(decompress_file(find_file(mo_tmp_dir, ".p8dat.zst"), lb_complete).empty());
    EXPECT_TRUE(lb_complete);
}

TEST_F(c_p8_sink_file_zstd_test, zstd_write_after_close_counts_as_dropped)
{
    cp8_sink_file lo_sink(make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD));
    ASSERT_TRUE(lo_sink.open());
    lo_sink.close();

    const h_batch         lo_batch  = make_batch_buffers(1, 16, false, 1);
    s_p8_batch            lo_packet = {};
    kit::c_lst<uint8_t *> lo_list;
    lo_packet.mu_packet_type = P8_PACKET_BATCH;
    lo_packet.mu_count       = 1;
    lo_list.push_last(const_cast<uint8_t *>(lo_batch[0].data()));
    EXPECT_FALSE(lo_sink.write_data(lo_packet, lo_list));

    #ifdef P8_TESTING
    EXPECT_EQ(lo_sink.get_bytes_dropped(), sizeof(lo_packet) + lo_batch[0].size());
    #endif
}
#else
TEST_F(c_p8_sink_file_zstd_test, zstd_without_zstd_build_writes_plain_file)
{
    cp8_sink_file lo_sink(make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD));
    ASSERT_TRUE(lo_sink.open());
    write_session(lo_sink, { make_batch_buffers(2, 64, false, 1) });
    lo_sink.close();
    EXPECT_FALSE(find_file(mo_tmp_dir, ".p8dat").empty());
    EXPECT_TRUE(find_file(mo_tmp_dir, ".p8dat.zst").empty());
}
#endif
