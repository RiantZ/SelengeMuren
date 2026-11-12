#include "p8_zstd.hpp"

#include <gtest/gtest.h>

#if defined(P8_ENABLE_ZSTD)
    #include <zstd.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
std::filesystem::path make_scratch_file()
{
    const auto lo_dir = std::filesystem::temp_directory_path()
                        / ("p8_zstd_test_" + std::to_string(static_cast<uint64_t>(std::rand())));
    std::filesystem::create_directories(lo_dir);
    return lo_dir / "stream.zst";
}

#if defined(P8_ENABLE_ZSTD)
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
std::vector<uint8_t> read_file_bytes(const std::filesystem::path &ir_path)
{
    std::ifstream lo_in(ir_path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(lo_in)), std::istreambuf_iterator<char>());
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// pseudo-random bytes: zstd cannot shrink them, so the output outgrows the 1 MB buffer
std::vector<uint8_t> make_noise(size_t iz_size, uint32_t iu_seed)
{
    std::vector<uint8_t> lo_out(iz_size);
    uint32_t             lu_x = iu_seed;
    for(auto &lr_b : lo_out)
    {
        lu_x ^= lu_x << 13;
        lu_x ^= lu_x >> 17;
        lu_x ^= lu_x << 5;
        lr_b  = static_cast<uint8_t>(lu_x);
    }
    return lo_out;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// ob_complete: the frame was closed with ZSTD_e_end
std::vector<uint8_t> decompress(const std::vector<uint8_t> &ir_src, bool &ob_complete)
{
    std::vector<uint8_t> lo_dst;
    std::vector<uint8_t> lo_chunk(ZSTD_DStreamOutSize());
    ZSTD_DCtx           *lp_dctx = ZSTD_createDCtx();
    ZSTD_inBuffer        lo_in   = { ir_src.data(), ir_src.size(), 0 };
    size_t               lz_ret  = 1;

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
#endif
} // namespace

#if defined(P8_ENABLE_ZSTD)
TEST(c_p8_zstd_test, frame_decompresses_to_input)
{
    const std::vector<uint8_t> lo_a(5000, 'a');
    const auto                 lo_b = make_noise(3 * cp8_zstd_stream::mz_out_size, 7);

    for(int li_threads : { 0, 4 })
    {
        const auto  lo_path = make_scratch_file();
        kit::c_file lo_file;
        ASSERT_TRUE(lo_file.open(lo_path, kit::e_fom_create_new, kit::e_ff_write));

        cp8_zstd_stream lo_stream;
        ASSERT_TRUE(lo_stream.open(&lo_file, 3, li_threads));
        const kit::s_iovec la_iov[2] = {
            { const_cast<uint8_t *>(lo_a.data()), lo_a.size() },
            { const_cast<uint8_t *>(lo_b.data()), lo_b.size() },
        };
        ASSERT_TRUE(lo_stream.write(la_iov, 2));
        ASSERT_TRUE(lo_stream.end());
        const uint64_t lu_out = lo_stream.get_bytes_out();
        lo_stream.close();
        lo_file.close(true);

        EXPECT_EQ(lu_out, std::filesystem::file_size(lo_path)) << li_threads << " threads";

        bool       lb_complete = false;
        const auto lo_plain    = decompress(read_file_bytes(lo_path), lb_complete);
        EXPECT_TRUE(lb_complete) << li_threads << " threads";

        std::vector<uint8_t> lo_expected = lo_a;
        lo_expected.insert(lo_expected.end(), lo_b.begin(), lo_b.end());
        EXPECT_EQ(lo_plain, lo_expected) << li_threads << " threads";

        std::filesystem::remove_all(lo_path.parent_path());
    }
}

TEST(c_p8_zstd_test, flush_makes_written_data_readable)
{
    const auto                 lo_path = make_scratch_file();
    const std::vector<uint8_t> lo_a(100'000, 'x');

    kit::c_file lo_file;
    ASSERT_TRUE(lo_file.open(lo_path, kit::e_fom_create_new, kit::e_ff_write));

    cp8_zstd_stream lo_stream;
    ASSERT_TRUE(lo_stream.open(&lo_file, 3, 4));
    const kit::s_iovec lo_iov = { const_cast<uint8_t *>(lo_a.data()), lo_a.size() };
    ASSERT_TRUE(lo_stream.write(&lo_iov, 1));
    ASSERT_TRUE(lo_stream.flush());

    bool       lb_complete = true;
    const auto lo_plain    = decompress(read_file_bytes(lo_path), lb_complete);
    EXPECT_FALSE(lb_complete); // the frame is still open
    EXPECT_EQ(lo_plain, lo_a);

    lo_stream.close();
    lo_file.close(true);
    std::filesystem::remove_all(lo_path.parent_path());
}

TEST(c_p8_zstd_test, close_is_idempotent_and_write_after_close_fails)
{
    const auto  lo_path = make_scratch_file();
    kit::c_file lo_file;
    ASSERT_TRUE(lo_file.open(lo_path, kit::e_fom_create_new, kit::e_ff_write));

    cp8_zstd_stream lo_stream;
    ASSERT_TRUE(lo_stream.open(&lo_file, 1, 0));
    EXPECT_TRUE(lo_stream.is_open());
    lo_stream.close();
    lo_stream.close();
    EXPECT_FALSE(lo_stream.is_open());

    const uint8_t      lu_byte = 1;
    const kit::s_iovec lo_iov  = { const_cast<uint8_t *>(&lu_byte), 1 };
    EXPECT_FALSE(lo_stream.write(&lo_iov, 1));

    lo_file.close(false);
    std::filesystem::remove_all(lo_path.parent_path());
}
#else
TEST(c_p8_zstd_test, open_fails_without_zstd_build)
{
    const auto  lo_path = make_scratch_file();
    kit::c_file lo_file;
    ASSERT_TRUE(lo_file.open(lo_path, kit::e_fom_create_new, kit::e_ff_write));

    cp8_zstd_stream lo_stream;
    EXPECT_FALSE(lo_stream.open(&lo_file, 3, 4));
    EXPECT_FALSE(lo_stream.is_open());

    lo_file.close(false);
    std::filesystem::remove_all(lo_path.parent_path());
}
#endif
