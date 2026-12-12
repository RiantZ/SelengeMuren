#include "p8_client_api.h"
#include "p8_config_keys.hpp"
#include "p8_core.hpp"
#include "p8_hash.hpp"
#include "p8_log.hpp"
#include "p8_protocol.h"

#include "kit/thread.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace
{
// Build a memory config sized in whole buffers so the fixture stays correct
// regardless of the compile-time buffer size.
std::string make_mem_config(size_t iz_buffers)
{
    const size_t      lz_bytes = iz_buffers * p8_test_get_buffer_size();
    const std::string ls       = std::to_string(lz_bytes);
    return std::string("{\"") + P8_CFG_KEY_MAX_MEMORY_SIZE + "\": \"" + ls + "\",\"" + P8_CFG_KEY_INITIAL_MEMORY_SIZE
           + "\": \"" + ls + "\"}";
}

// Largest single-string payload that still spans more than one buffer (when the
// buffer is smaller than the wire cap) while keeping the whole log item within
// the uint16 mu_size field (item header + length prefix + body + padding must
// stay <= UINT16_MAX). The 1 KB headroom covers the item header, extra fixed
// args, and any attribute prefix across the fragmentation tests. Keeps them
// exercising real multi-buffer splits regardless of the compile-time buffer
// size (a 32 KB buffer still fragments a ~64 KB body across buffers).
size_t frag_string_len(size_t iz_buf_sz)
{
    return std::min(iz_buf_sz * 2, static_cast<size_t>(UINT16_MAX) - 1024);
}
} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// helpers: reassemble captured buffers into a linear payload
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

// Each log item is padded so its total size (mu_size) lands on a 4-byte
// boundary; mirror that rounding when computing expected wire sizes.
static uint32_t expected_item_size(size_t iz_unpadded)
{
    return static_cast<uint16_t>((iz_unpadded + 3u) & ~static_cast<size_t>(3u));
}

// a record as a reader sees it: the wire header and the optional fields its flags announce
struct s_log_item
{
    uint32_t mu_desc_index  = 0;
    uint64_t mu_hash        = 0; // of the descriptor the record's number points to, 0 when it was not sent
    uint64_t mu_timestamp   = 0;
    uint32_t mu_thread_id   = 0;
    uint16_t mu_size        = 0;
    uint8_t  mu_level       = 0;
    uint8_t  mu_flags       = 0;
    uint64_t mu_trace_id    = 0;
    uint16_t mu_mod_id      = 0;
    uint16_t mu_processor   = 0;
    uint16_t mu_args_size   = 0; // on the wire only with P8_LOG_FLAG_ATTRS
    uint8_t  mu_attrs_count = 0; // on the wire only with P8_LOG_FLAG_ATTRS
    size_t   mz_head        = 0; // header + optional fields: the args start here
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// hash of the log descriptor with number iu_index in the service buffers; 0 when no such descriptor was sent
static uint64_t get_log_desc_hash(uint32_t iu_index)
{
    for(const auto &lr_buf : p8_test_get_service_buffers())
    {
        size_t lz_off = 0;
        while(lz_off + sizeof(s_p8_svc_hdr) <= lr_buf.size())
        {
            s_p8_svc_hdr lo_hdr = {};
            memcpy(&lo_hdr, lr_buf.data() + lz_off, sizeof(lo_hdr));
            if(lo_hdr.mu_size < sizeof(s_p8_svc_hdr) || lz_off + lo_hdr.mu_size > lr_buf.size())
            {
                break;
            }

            if(P8_SVC_TYPE_LOG_DESC == lo_hdr.mu_svc_type && lo_hdr.mu_size >= sizeof(s_p8_log_item_svc))
            {
                s_p8_log_item_svc lo_desc = {};
                memcpy(&lo_desc, lr_buf.data() + lz_off, sizeof(lo_desc));
                if(lo_desc.mu_index == iu_index)
                {
                    return lo_desc.mu_hash;
                }
            }
            lz_off += lo_hdr.mu_size;
        }
    }

    return 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// false when the header or its optional fields do not fit the iz_avail bytes at ip_rec; ir_buf is the header of the
// buffer the record starts in, it gives the record its time base and thread
static bool read_item_head(const s_p8_data_buf_hdr &ir_buf,
                           const uint8_t           *ip_rec,
                           size_t                   iz_avail,
                           s_log_item              &or_item)
{
    s_p8_log_item_dat lo_hdr  = {};
    size_t            lz_off  = sizeof(lo_hdr);
    auto              ll_take = [&](void *op_dst, size_t iz_size)
    {
        if(lz_off + iz_size > iz_avail)
        {
            return false;
        }
        memcpy(op_dst, ip_rec + lz_off, iz_size);
        lz_off += iz_size;
        return true;
    };

    or_item = {};
    if(iz_avail < sizeof(lo_hdr))
    {
        return false;
    }
    memcpy(&lo_hdr, ip_rec, sizeof(lo_hdr));
    or_item.mu_desc_index = lo_hdr.mu_desc_index;
    or_item.mu_hash       = get_log_desc_hash(lo_hdr.mu_desc_index);
    or_item.mu_timestamp  = ir_buf.mu_base_ts + static_cast<int64_t>(lo_hdr.mi_ts_delta);
    or_item.mu_thread_id  = ir_buf.mu_thread_id;
    or_item.mu_size       = lo_hdr.mu_size;
    or_item.mu_level      = lo_hdr.mu_level;
    or_item.mu_flags      = lo_hdr.mu_flags;

    if((0 != (lo_hdr.mu_flags & P8_LOG_FLAG_TRACE_ID)) && !ll_take(&or_item.mu_trace_id, sizeof(uint64_t)))
    {
        return false;
    }
    if((0 != (lo_hdr.mu_flags & P8_LOG_FLAG_MODULE)) && !ll_take(&or_item.mu_mod_id, sizeof(uint16_t)))
    {
        return false;
    }
    if((0 != (lo_hdr.mu_flags & P8_LOG_FLAG_PROCESSOR)) && !ll_take(&or_item.mu_processor, sizeof(uint16_t)))
    {
        return false;
    }
    if((0 != (lo_hdr.mu_flags & P8_LOG_FLAG_ATTRS))
       && (!ll_take(&or_item.mu_args_size, sizeof(uint16_t)) || !ll_take(&or_item.mu_attrs_count, sizeof(uint8_t))))
    {
        return false;
    }
    or_item.mz_head = lz_off;
    return true;
}

struct s_log_content_parsed
{
    s_p8_data_buf_hdr    mo_buf_hdr;
    s_log_item           mo_item_hdr;
    std::vector<uint8_t> mo_args_payload;
    std::vector<uint8_t> mo_attrs_payload;

    std::vector<std::vector<uint8_t>> mo_all_captured;
};

static s_log_content_parsed parse_captured_buffers()
{
    s_log_content_parsed lo_result = {};

    // Writers now retain buffers locally; force a synchronous drain so the
    // captured set is deterministic instead of racing the worker thread.
    p8_test_drain_writers();

    const auto &lo_bufs = p8_test_get_captured_buffers();
    if(lo_bufs.empty())
    {
        return lo_result;
    }

    lo_result.mo_all_captured.assign(lo_bufs.begin(), lo_bufs.end());

    const auto &lo_first = lo_bufs[0];
    if(lo_first.size() >= sizeof(s_p8_data_buf_hdr))
    {
        memcpy(&lo_result.mo_buf_hdr, lo_first.data(), sizeof(s_p8_data_buf_hdr));
    }

    size_t lz_item_off = sizeof(s_p8_data_buf_hdr);
    if((lo_first.size() < lz_item_off)
       || !read_item_head(lo_result.mo_buf_hdr,
                          lo_first.data() + lz_item_off,
                          lo_first.size() - lz_item_off,
                          lo_result.mo_item_hdr))
    {
        return lo_result;
    }

    size_t lz_payload_start = lz_item_off + lo_result.mo_item_hdr.mz_head;
    size_t lz_first_used    = lo_result.mo_buf_hdr.mu_size;
    if(lz_first_used > lo_first.size())
    {
        lz_first_used = lo_first.size();
    }
    if(lz_first_used > lz_payload_start)
    {
        lo_result.mo_args_payload.insert(lo_result.mo_args_payload.end(),
                                         lo_first.data() + lz_payload_start,
                                         lo_first.data() + lz_first_used);
    }

    for(size_t lz_i = 1; lz_i < lo_bufs.size(); ++lz_i)
    {
        const auto       &lo_buf = lo_bufs[lz_i];
        s_p8_data_buf_hdr lo_hdr = {};
        if(lo_buf.size() >= sizeof(s_p8_data_buf_hdr))
        {
            memcpy(&lo_hdr, lo_buf.data(), sizeof(s_p8_data_buf_hdr));
        }

        size_t lz_data_start = sizeof(s_p8_data_buf_hdr);
        size_t lz_used       = lo_hdr.mu_size;
        if(lz_used > lo_buf.size())
        {
            lz_used = lo_buf.size();
        }
        if(lz_used > lz_data_start)
        {
            lo_result.mo_args_payload.insert(lo_result.mo_args_payload.end(),
                                             lo_buf.data() + lz_data_start,
                                             lo_buf.data() + lz_used);
        }
    }

    return lo_result;
}

template <typename t_val>
static t_val read_val(const std::vector<uint8_t> &io_payload, size_t &ioz_offset, size_t iz_increment_bytes)
{
    t_val lo_val = {};
    if(ioz_offset + sizeof(t_val) <= io_payload.size())
    {
        memcpy(&lo_val, io_payload.data() + ioz_offset, sizeof(t_val));
    }
    ioz_offset += iz_increment_bytes;
    return lo_val;
}

static std::string read_string(const std::vector<uint8_t> &io_payload, size_t &ioz_offset)
{
    uint16_t    lu_len = read_val<uint16_t>(io_payload, ioz_offset, sizeof(uint16_t));
    std::string lo_str;
    if(lu_len > 0 && ioz_offset + lu_len <= io_payload.size())
    {
        lo_str.assign(reinterpret_cast<const char *>(io_payload.data() + ioz_offset), lu_len);
    }
    ioz_offset += lu_len;
    return lo_str;
}

static uint16_t read_string_len(const std::vector<uint8_t> &io_payload, size_t &ioz_offset)
{
    return read_val<uint16_t>(io_payload, ioz_offset, sizeof(uint16_t));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// multi-item parser: builds linear stream from captured buffers, extracts all log items
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

struct s_parsed_item
{
    s_log_item           mo_hdr;
    std::vector<uint8_t> mo_payload;
};

static std::vector<s_parsed_item> parse_all_items()
{
    std::vector<s_parsed_item> lo_items;

    // Writers now retain buffers locally; force a synchronous drain so the
    // captured set is deterministic instead of racing the worker thread.
    p8_test_drain_writers();

    const auto &lo_bufs = p8_test_get_captured_buffers();
    if(lo_bufs.empty())
    {
        return lo_items;
    }

    std::vector<uint8_t> lo_stream;
    // where each buffer's data starts in lo_stream, with the buffer header
    std::vector<std::pair<size_t, s_p8_data_buf_hdr>> lo_starts;
    for(const auto &lo_buf : lo_bufs)
    {
        s_p8_data_buf_hdr lo_hdr = {};
        if(lo_buf.size() >= sizeof(s_p8_data_buf_hdr))
        {
            memcpy(&lo_hdr, lo_buf.data(), sizeof(s_p8_data_buf_hdr));
        }

        size_t lz_used = lo_hdr.mu_size;
        if(lz_used > lo_buf.size())
        {
            lz_used = lo_buf.size();
        }
        size_t lz_start = sizeof(s_p8_data_buf_hdr);
        if(lz_used > lz_start)
        {
            lo_starts.emplace_back(lo_stream.size(), lo_hdr);
            lo_stream.insert(lo_stream.end(), lo_buf.data() + lz_start, lo_buf.data() + lz_used);
        }
    }

    size_t            lz_pos     = 0;
    size_t            lz_next    = 0;
    s_p8_data_buf_hdr lo_cur_hdr = {};
    while(lz_pos + sizeof(s_p8_log_item_dat) <= lo_stream.size())
    {
        // the header of the buffer this record starts in
        while((lz_next < lo_starts.size()) && (lo_starts[lz_next].first <= lz_pos))
        {
            lo_cur_hdr = lo_starts[lz_next].second;
            ++lz_next;
        }

        s_parsed_item lo_item = {};
        if(!read_item_head(lo_cur_hdr, lo_stream.data() + lz_pos, lo_stream.size() - lz_pos, lo_item.mo_hdr)
           || (lo_item.mo_hdr.mu_size < lo_item.mo_hdr.mz_head))
        {
            break;
        }

        size_t lz_payload_bytes = lo_item.mo_hdr.mu_size - lo_item.mo_hdr.mz_head;
        size_t lz_payload_start = lz_pos + lo_item.mo_hdr.mz_head;
        size_t lz_payload_end   = lz_payload_start + lz_payload_bytes;
        if(lz_payload_end > lo_stream.size())
        {
            lz_payload_end = lo_stream.size();
        }

        if(lz_payload_end > lz_payload_start)
        {
            lo_item.mo_payload.assign(lo_stream.data() + lz_payload_start, lo_stream.data() + lz_payload_end);
        }

        lo_items.push_back(std::move(lo_item));
        lz_pos += lo_item.mo_hdr.mu_size;
    }

    return lo_items;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// placed parser: like parse_all_items, plus where each record starts in its buffer
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

struct s_placed_item
{
    size_t               mz_buf;     // captured buffer the record starts in
    size_t               mz_off;     // record offset in that buffer
    s_log_item           mo_hdr;
    std::vector<uint8_t> mo_payload; // args, attrs and padding, joined across buffers
};

static std::vector<s_placed_item> parse_placed_items()
{
    std::vector<s_placed_item> lo_items;
    size_t                     lz_left = 0; // bytes of the current record still to come

    p8_test_drain_writers();

    const auto &lo_bufs = p8_test_get_captured_buffers();
    for(size_t lz_buf = 0; lz_buf < lo_bufs.size(); ++lz_buf)
    {
        const auto       &lr_buf = lo_bufs[lz_buf];
        s_p8_data_buf_hdr lo_hdr = {};
        memcpy(&lo_hdr, lr_buf.data(), sizeof(s_p8_data_buf_hdr));

        const size_t lz_end = std::min<size_t>(lo_hdr.mu_size, lr_buf.size());
        size_t       lz_off = sizeof(s_p8_data_buf_hdr);
        while(lz_off < lz_end)
        {
            if(0 == lz_left)
            {
                // a record header and its optional fields are never split
                s_placed_item lo_item = {};
                if(!read_item_head(lo_hdr, lr_buf.data() + lz_off, lz_end - lz_off, lo_item.mo_hdr)
                   || (lo_item.mo_hdr.mu_size < lo_item.mo_hdr.mz_head))
                {
                    return lo_items;
                }
                lo_item.mz_buf  = lz_buf;
                lo_item.mz_off  = lz_off;
                lz_left         = lo_item.mo_hdr.mu_size - lo_item.mo_hdr.mz_head;
                lz_off         += lo_item.mo_hdr.mz_head;
                lo_items.push_back(std::move(lo_item));
                continue;
            }

            const size_t lz_take = std::min(lz_left, lz_end - lz_off);
            lo_items.back().mo_payload.insert(lo_items.back().mo_payload.end(),
                                              lr_buf.data() + lz_off,
                                              lr_buf.data() + lz_off + lz_take);
            lz_off  += lz_take;
            lz_left -= lz_take;
        }
    }

    return lo_items;
}

// Count the log descriptor entries with iu_hash in the service buffers; or_entry gets the last one.
static size_t find_log_desc(uint64_t iu_hash, std::vector<uint8_t> &or_entry)
{
    size_t lz_count = 0;

    for(const auto &lr_buf : p8_test_get_service_buffers())
    {
        size_t lz_off = 0;
        while(lz_off + sizeof(s_p8_svc_hdr) <= lr_buf.size())
        {
            s_p8_svc_hdr lo_hdr = {};
            memcpy(&lo_hdr, lr_buf.data() + lz_off, sizeof(lo_hdr));
            if(lo_hdr.mu_size < sizeof(s_p8_svc_hdr) || lz_off + lo_hdr.mu_size > lr_buf.size())
            {
                break;
            }

            s_p8_log_item_svc lo_desc = {};
            if(P8_SVC_TYPE_LOG_DESC == lo_hdr.mu_svc_type && lo_hdr.mu_size >= sizeof(s_p8_log_item_svc))
            {
                memcpy(&lo_desc, lr_buf.data() + lz_off, sizeof(lo_desc));
                if(lo_desc.mu_hash == iu_hash)
                {
                    or_entry.assign(lr_buf.data() + lz_off, lr_buf.data() + lz_off + lo_hdr.mu_size);
                    ++lz_count;
                }
            }
            lz_off += lo_hdr.mu_size;
        }
    }

    return lz_count;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// helper: run p8_log_sent in a separate thread so TLS destructor releases the buffer
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

struct s_send_ctx
{
    bool        mb_result    = false;
    uint32_t    mu_line      = 0;
    const char *mp_file      = nullptr;
    uint32_t    mu_thread_id = 0;
};

static s_send_ctx run_send_in_thread(std::function<bool()> il_fn, uint32_t iu_line, const char *ip_file)
{
    s_send_ctx lo_ctx;
    lo_ctx.mu_line = iu_line;
    lo_ctx.mp_file = ip_file;

    std::thread lo_thread(
        [&lo_ctx, &il_fn]()
        {
            lo_ctx.mu_thread_id = static_cast<uint32_t>(kit::get_thread_id());
            lo_ctx.mb_result    = il_fn();
        });
    lo_thread.join();

    return lo_ctx;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// test fixture
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

class c_log_content_test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const std::string  ls_config = make_mem_config(/*buffers*/ 16);
        struct s_p8_config lo_config = {};
        lo_config.mp_json_config     = ls_config.c_str();
        ASSERT_TRUE(p8_initialize(&lo_config));
        p8_test_enable_buffer_capture();
    }

    void TearDown() override
    {
        p8_test_disable_buffer_capture();
        p8_test_clear_captured_buffers();
        p8_release();
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 1: s_p8_data_buf_hdr correctness
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, buf_hdr_packet_type)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    ASSERT_FALSE(lo_parsed.mo_all_captured.empty());
    EXPECT_EQ(lo_parsed.mo_buf_hdr.mu_packet_type, P8_PACKET_LOGS);
}

TEST_F(c_log_content_test, buf_hdr_no_fragment_on_first)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    ASSERT_FALSE(lo_parsed.mo_all_captured.empty());
    EXPECT_EQ(lo_parsed.mo_buf_hdr.mu_flags & P8_DATA_FLAG_FRAGMENT, 0u);
}

TEST_F(c_log_content_test, buf_hdr_size_valid)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    ASSERT_FALSE(lo_parsed.mo_all_captured.empty());

    size_t lz_min = sizeof(s_p8_data_buf_hdr) + sizeof(s_p8_log_item_dat) + P8_SIZE_OF_ARG(uint32_t);
    EXPECT_GE(lo_parsed.mo_buf_hdr.mu_size, static_cast<uint16_t>(lz_min));
    EXPECT_LE(lo_parsed.mo_buf_hdr.mu_size, static_cast<uint16_t>(p8_test_get_buffer_size()));
}

TEST_F(c_log_content_test, buf_hdr_ids_nonzero)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    ASSERT_FALSE(lo_parsed.mo_all_captured.empty());
    EXPECT_NE(lo_parsed.mo_buf_hdr.mu_thread_id, 0u);
    EXPECT_NE(lo_parsed.mo_buf_hdr.mu_writer_id, 0u);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 2: s_p8_log_item_hdr correctness
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, item_hdr_hash)
{
    const uint32_t lu_line   = __LINE__ + 4;
    const char    *lp_file   = __FILE__;

    uint32_t    lu_line_copy = lu_line;
    const char *lp_file_copy = lp_file;

    auto lo_ctx              = run_send_in_thread(
        [lu_line_copy, lp_file_copy]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               lu_line_copy,
                               lp_file_copy,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        lu_line,
        lp_file);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto     lo_parsed   = parse_captured_buffers();
    uint64_t lu_expected = get_log_site_hash(lp_file, strlen(lp_file), lu_line, "%d", sizeof("%d") - 1);
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_hash, lu_expected);
}

TEST_F(c_log_content_test, item_hdr_trace_id)
{
    const uint64_t lu_trace = 0xDEADBEEFCAFEBABEULL;

    uint64_t lu_trace_copy  = lu_trace;

    auto lo_ctx             = run_send_in_thread(
        [lu_trace_copy]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               lu_trace_copy,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_trace_id, lu_trace);
}

TEST_F(c_log_content_test, item_hdr_level)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_info0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_level, static_cast<uint8_t>(e_p8_info0));
}

TEST_F(c_log_content_test, item_hdr_thread_id)
{
    s_send_ctx lo_ctx;

    auto lo_fn = [&lo_ctx]()
    {
        lo_ctx.mu_thread_id = static_cast<uint32_t>(kit::get_thread_id());
        return p8_log_sent(e_p8_trace0,
                           nullptr,
                           0,
                           static_cast<uint32_t>(__LINE__),
                           __FILE__,
                           __FUNCTION__,
                           0,
                           nullptr,
                           sizeof("%d") - 1,
                           "%d",
                           1);
    };

    bool        lb_result = false;
    std::thread lo_thread([&lb_result, &lo_fn]() { lb_result = lo_fn(); });
    lo_thread.join();
    ASSERT_TRUE(lb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_thread_id, lo_ctx.mu_thread_id);
}

TEST_F(c_log_content_test, item_hdr_args_size_no_args)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("hello") - 1,
                               "hello");
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    // no args: the record is its header
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_size, expected_item_size(lo_parsed.mo_item_hdr.mz_head));
}

TEST_F(c_log_content_test, item_hdr_args_size_single_int)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    // without attributes the record has no args size: the one arg fills it up to the padding
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_size,
              expected_item_size(lo_parsed.mo_item_hdr.mz_head + P8_SIZE_OF_ARG(uint32_t)));
}

TEST_F(c_log_content_test, item_hdr_total_size_no_attrs)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();

    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_size,
              expected_item_size(lo_parsed.mo_item_hdr.mz_head + P8_SIZE_OF_ARG(uint32_t)));
}

TEST_F(c_log_content_test, item_hdr_attrs_count_zero)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_attrs_count, 0u);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 3: argument payload — single buffer (no fragmentation)
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, payload_int32)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               42);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint32_t lu_val  = read_val<uint32_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
    EXPECT_EQ(lu_val, 42u);
}

TEST_F(c_log_content_test, payload_int64)
{
    const int64_t li_expected = 0x0102030405060708LL;

    int64_t li_expected_copy  = li_expected;

    auto lo_ctx               = run_send_in_thread(
        [li_expected_copy]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%lld") - 1,
                               "%lld",
                               static_cast<long long>(li_expected_copy));
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint64_t lu_val  = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
    EXPECT_EQ(lu_val, static_cast<uint64_t>(li_expected));
}

TEST_F(c_log_content_test, payload_double)
{
    const double ld_expected = 3.14;

    auto lo_ctx              = run_send_in_thread(
        [ld_expected]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%f") - 1,
                               "%f",
                               ld_expected);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    double ld_val    = read_val<double>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(double));
    EXPECT_EQ(memcmp(&ld_val, &ld_expected, sizeof(double)), 0);
}

TEST_F(c_log_content_test, payload_string_short)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               "hello");
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto        lo_parsed = parse_captured_buffers();
    size_t      lz_off    = 0;
    std::string lo_str    = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_str, "hello");
}

TEST_F(c_log_content_test, payload_string_empty)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               "");
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint16_t lu_len  = read_string_len(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lu_len, 0u);
}

TEST_F(c_log_content_test, payload_string_null)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               static_cast<const char *>(nullptr));
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint16_t lu_len  = read_string_len(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lu_len, 0u);
}

TEST_F(c_log_content_test, payload_multi_args)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d %s %lld") - 1,
                               "%d %s %lld",
                               42,
                               "test",
                               static_cast<long long>(99LL));
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint32_t lu_int1 = read_val<uint32_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
    EXPECT_EQ(lu_int1, 42u);

    std::string lo_str = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_str, "test");

    uint64_t lu_int2 = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
    EXPECT_EQ(lu_int2, 99u);
}

TEST_F(c_log_content_test, payload_pointer)
{
    const void *lp_addr = reinterpret_cast<const void *>(static_cast<uintptr_t>(0xCAFEBABE));

    auto lo_ctx         = run_send_in_thread(
        [lp_addr]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%p") - 1,
                               "%p",
                               lp_addr);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint64_t lu_val  = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(void *));
    EXPECT_EQ(lu_val, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(lp_addr)));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 4: fragmented argument payload
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, fragment_flag_on_continuation)
{
    size_t lz_buf_sz = p8_test_get_buffer_size();

    std::string lo_large(lz_buf_sz * 2, 'A');

    auto lo_ctx = run_send_in_thread(
        [&lo_large]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               lo_large.c_str());
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    ASSERT_GE(lo_parsed.mo_all_captured.size(), 2u);

    size_t lz_last = lo_parsed.mo_all_captured.size() - 1;

    for(size_t lz_i = 0; lz_i < lz_last; ++lz_i)
    {
        s_p8_data_buf_hdr lo_hdr = {};
        memcpy(&lo_hdr, lo_parsed.mo_all_captured[lz_i].data(), sizeof(s_p8_data_buf_hdr));
        EXPECT_NE(lo_hdr.mu_flags & P8_DATA_FLAG_FRAGMENT, 0u) << "buffer " << lz_i << " missing FRAGMENT flag";
    }

    s_p8_data_buf_hdr lo_last_hdr = {};
    memcpy(&lo_last_hdr, lo_parsed.mo_all_captured[lz_last].data(), sizeof(s_p8_data_buf_hdr));
    EXPECT_EQ(lo_last_hdr.mu_flags & P8_DATA_FLAG_FRAGMENT, 0u) << "last buffer should NOT have FRAGMENT";
}

TEST_F(c_log_content_test, fragment_string_content)
{
    size_t lz_buf_sz    = p8_test_get_buffer_size();

    const size_t lz_len = frag_string_len(lz_buf_sz);
    std::string  lo_pattern;
    lo_pattern.reserve(lz_len);
    for(size_t lz_i = 0; lz_i < lz_len; ++lz_i)
    {
        lo_pattern.push_back(static_cast<char>('A' + (lz_i % 26)));
    }

    auto lo_ctx = run_send_in_thread(
        [&lo_pattern]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               lo_pattern.c_str());
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed      = parse_captured_buffers();
    size_t lz_off         = 0;

    std::string lo_result = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_result.size(), lo_pattern.size());
    EXPECT_EQ(lo_result, lo_pattern);
}

TEST_F(c_log_content_test, fragment_args_size_spans_buffers)
{
    size_t lz_buf_sz    = p8_test_get_buffer_size();

    // A single wire string is length-prefixed with a uint16 and mu_size is
    // itself a uint16, so cap the payload so (prefix + body) stays representable.
    // Whenever the buffer is smaller than this cap the string still spans >1
    // buffer; when it is larger the record simply stays within one buffer.
    const size_t lz_len = std::min(lz_buf_sz * 2, static_cast<size_t>(UINT16_MAX) - sizeof(uint16_t));
    std::string  lo_large(lz_len, 'X');

    auto lo_ctx = run_send_in_thread(
        [&lo_large]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               lo_large.c_str());
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed       = parse_captured_buffers();

    uint16_t lu_expected = static_cast<uint16_t>(sizeof(uint16_t) + lo_large.size());
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_size, expected_item_size(lo_parsed.mo_item_hdr.mz_head + lu_expected));
}

TEST_F(c_log_content_test, fragment_multi_string)
{
    size_t lz_buf_sz = p8_test_get_buffer_size();

    std::string lo_s1(lz_buf_sz / 2, 'X');
    std::string lo_s2(lz_buf_sz / 2, 'Y');

    auto lo_ctx = run_send_in_thread(
        [&lo_s1, &lo_s2]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s %s") - 1,
                               "%s %s",
                               lo_s1.c_str(),
                               lo_s2.c_str());
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed  = parse_captured_buffers();
    size_t lz_off     = 0;

    std::string lo_r1 = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_r1, lo_s1);

    std::string lo_r2 = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_r2, lo_s2);
}

TEST_F(c_log_content_test, fragment_fixed_then_string)
{
    size_t lz_buf_sz = p8_test_get_buffer_size();

    std::string lo_large(frag_string_len(lz_buf_sz), 'C');

    auto lo_ctx = run_send_in_thread(
        [&lo_large]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d %s") - 1,
                               "%d %s",
                               777,
                               lo_large.c_str());
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = 0;

    uint32_t lu_int  = (uint32_t)read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
    EXPECT_EQ(lu_int, 777u);

    std::string lo_str = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_str, lo_large);
}

TEST_F(c_log_content_test, fragment_many_buffers)
{
    size_t lz_buf_sz = p8_test_get_buffer_size();
    // A single wire string is capped at UINT16_MAX, so it can only span as many
    // buffers as that cap allows for the current buffer size.
    size_t lz_str_sz = std::min(lz_buf_sz * 7, static_cast<size_t>(UINT16_MAX));

    std::string lo_huge;
    lo_huge.reserve(lz_str_sz);
    for(size_t lz_i = 0; lz_i < lz_str_sz; ++lz_i)
    {
        lo_huge.push_back(static_cast<char>('0' + (lz_i % 10)));
    }

    auto lo_ctx = run_send_in_thread(
        [&lo_huge]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%s") - 1,
                               "%s",
                               lo_huge.c_str());
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed      = parse_captured_buffers();
    size_t lz_off         = 0;

    std::string lo_result = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_result.size(), lo_huge.size());
    EXPECT_EQ(lo_result, lo_huge);

    // Each buffer holds less than a full buffer of payload (headers take space),
    // so the body occupies at least this many buffers. Derived from the buffer
    // size so the expectation tracks the compile-time geometry (7 at 8 KB).
    const size_t lz_expected_bufs = std::max<size_t>(1, lz_str_sz / lz_buf_sz);
    EXPECT_GE(lo_parsed.mo_all_captured.size(), lz_expected_bufs);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 5: attribute payload
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, attr_numeric_i64)
{
    p8_attr_id li_attr = p8_attr_register("test_i64", e_p8_attr_i64);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    struct s_p8_attr_val lo_av = {};
    lo_av.m_id                 = li_attr;
    lo_av.mi_i64               = 12345LL;

    auto lo_ctx                = run_send_in_thread(
        [&lo_av]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               1,
                               &lo_av,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_attrs_count, 1u);

    size_t lz_args_end = lo_parsed.mo_item_hdr.mu_args_size;
    ASSERT_GE(lo_parsed.mo_args_payload.size(), lz_args_end + sizeof(p8_attr_id) + sizeof(uint64_t));

    size_t lz_off    = lz_args_end;

    p8_attr_id li_id = read_val<p8_attr_id>(lo_parsed.mo_args_payload, lz_off, sizeof(p8_attr_id));
    EXPECT_EQ(li_id, li_attr);

    uint64_t lu_val = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
    int64_t  li_val = 0;
    memcpy(&li_val, &lu_val, sizeof(int64_t));
    EXPECT_EQ(li_val, 12345LL);
}

TEST_F(c_log_content_test, attr_numeric_f64)
{
    p8_attr_id li_attr = p8_attr_register("test_f64", e_p8_attr_f64);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    struct s_p8_attr_val lo_av = {};
    lo_av.m_id                 = li_attr;
    lo_av.md_f64               = 2.718;

    auto lo_ctx                = run_send_in_thread(
        [&lo_av]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               1,
                               &lo_av,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed      = parse_captured_buffers();
    size_t lz_off         = lo_parsed.mo_item_hdr.mu_args_size;

    lz_off               += sizeof(p8_attr_id);

    double   ld_expected  = 2.718;
    uint64_t lu_raw       = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
    double   ld_actual    = 0;
    memcpy(&ld_actual, &lu_raw, sizeof(double));
    EXPECT_EQ(memcmp(&ld_actual, &ld_expected, sizeof(double)), 0);
}

TEST_F(c_log_content_test, attr_string)
{
    p8_attr_id li_attr = p8_attr_register("test_str", e_p8_attr_str);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    struct s_p8_attr_val lo_av = {};
    lo_av.m_id                 = li_attr;
    lo_av.mp_str               = "my_value";

    auto lo_ctx                = run_send_in_thread(
        [&lo_av]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               1,
                               &lo_av,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = lo_parsed.mo_item_hdr.mu_args_size;
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_attrs_count, 1u);

    p8_attr_id li_id = read_val<p8_attr_id>(lo_parsed.mo_args_payload, lz_off, sizeof(p8_attr_id));
    EXPECT_EQ(li_id, li_attr);

    std::string lo_str = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_str, "my_value");
}

TEST_F(c_log_content_test, attr_count_multiple)
{
    p8_attr_id li_a1 = p8_attr_register("multi_i1", e_p8_attr_i64);
    p8_attr_id li_a2 = p8_attr_register("multi_u1", e_p8_attr_u64);
    p8_attr_id li_a3 = p8_attr_register("multi_s1", e_p8_attr_str);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_a1));
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_a2));
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_a3));

    struct s_p8_attr_val la_av[3] = {};
    la_av[0].m_id                 = li_a1;
    la_av[0].mi_i64               = 100;
    la_av[1].m_id                 = li_a2;
    la_av[1].mu_u64               = 200;
    la_av[2].m_id                 = li_a3;
    la_av[2].mp_str               = "attr3";

    auto lo_ctx                   = run_send_in_thread(
        [&la_av]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               3,
                               la_av,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_attrs_count, 3u);

    size_t lz_off     = lo_parsed.mo_item_hdr.mu_args_size;

    p8_attr_id li_id1 = read_val<p8_attr_id>(lo_parsed.mo_args_payload, lz_off, sizeof(p8_attr_id));
    EXPECT_EQ(li_id1, li_a1);
    uint64_t lu_v1 = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
    EXPECT_EQ(static_cast<int64_t>(lu_v1), 100);

    p8_attr_id li_id2 = read_val<p8_attr_id>(lo_parsed.mo_args_payload, lz_off, sizeof(p8_attr_id));
    EXPECT_EQ(li_id2, li_a2);
    uint64_t lu_v2 = read_val<uint64_t>(lo_parsed.mo_args_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
    EXPECT_EQ(lu_v2, 200u);

    p8_attr_id li_id3 = read_val<p8_attr_id>(lo_parsed.mo_args_payload, lz_off, sizeof(p8_attr_id));
    EXPECT_EQ(li_id3, li_a3);
    std::string lo_str = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_str, "attr3");
}

TEST_F(c_log_content_test, item_size_with_attrs)
{
    p8_attr_id li_attr = p8_attr_register("size_check", e_p8_attr_u64);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    struct s_p8_attr_val lo_av = {};
    lo_av.m_id                 = li_attr;
    lo_av.mu_u64               = 42;

    auto lo_ctx                = run_send_in_thread(
        [&lo_av]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               1,
                               &lo_av,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed        = parse_captured_buffers();

    size_t lz_attrs_bytes = sizeof(p8_attr_id) + sizeof(uint64_t);
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_size,
              expected_item_size(lo_parsed.mo_item_hdr.mz_head + lo_parsed.mo_item_hdr.mu_args_size + lz_attrs_bytes));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 6: fragmented attribute
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, attr_string_fragments)
{
    size_t lz_buf_sz   = p8_test_get_buffer_size();

    p8_attr_id li_attr = p8_attr_register("big_attr_str", e_p8_attr_str);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    std::string lo_big_val(frag_string_len(lz_buf_sz), 'V');

    struct s_p8_attr_val lo_av = {};
    lo_av.m_id                 = li_attr;
    lo_av.mp_str               = lo_big_val.c_str();

    auto lo_ctx                = run_send_in_thread(
        [&lo_av]()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               1,
                               &lo_av,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto   lo_parsed = parse_captured_buffers();
    size_t lz_off    = lo_parsed.mo_item_hdr.mu_args_size;
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_attrs_count, 1u);

    p8_attr_id li_id = read_val<p8_attr_id>(lo_parsed.mo_args_payload, lz_off, sizeof(p8_attr_id));
    EXPECT_EQ(li_id, li_attr);

    std::string lo_result = read_string(lo_parsed.mo_args_payload, lz_off);
    EXPECT_EQ(lo_result.size(), lo_big_val.size());
    EXPECT_EQ(lo_result, lo_big_val);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 7: edge cases
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, no_args_no_attrs)
{
    auto lo_ctx = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("plain text") - 1,
                               "plain text");
        },
        __LINE__,
        __FILE__);
    ASSERT_TRUE(lo_ctx.mb_result);

    auto lo_parsed = parse_captured_buffers();
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_flags, 0u);
    EXPECT_EQ(lo_parsed.mo_item_hdr.mu_size, expected_item_size(sizeof(s_p8_log_item_dat)));
}

TEST_F(c_log_content_test, string_arg_is_cut_to_fit_its_record)
{
    const std::string lo_huge(static_cast<size_t>(UINT16_MAX) + 1000, 'T');

    std::thread lo_thread(
        [&lo_huge]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        400,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%s") - 1,
                        "%s",
                        lo_huge.c_str());
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        401,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("next %d") - 1,
                        "next %d",
                        5);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 2u);

    // the 16-bit mu_size holds the record: the string takes the room left by the header and its length
    const size_t lz_max = P8_MAX_RECORD_SIZE;
    EXPECT_EQ(lo_items[0].mo_hdr.mu_size, lz_max);
    size_t lz_off = 0;
    EXPECT_EQ(read_string_len(lo_items[0].mo_payload, lz_off), lz_max - lo_items[0].mo_hdr.mz_head - sizeof(uint16_t));

    // the stream stays in step: the next record is found right after the cut one
    EXPECT_EQ(lo_items[1].mo_hdr.mu_hash,
              get_log_site_hash(__FILE__, P8_FILE_LEN, 401, "next %d", sizeof("next %d") - 1));
}

TEST_F(c_log_content_test, string_args_leave_room_for_the_fixed_args)
{
    const std::string lo_a(static_cast<size_t>(UINT16_MAX), 'a');
    const std::string lo_b(static_cast<size_t>(UINT16_MAX), 'b');

    std::thread lo_thread(
        [&]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        402,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%s %d %s") - 1,
                        "%s %d %s",
                        lo_a.c_str(),
                        42,
                        lo_b.c_str());
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_LE(lo_items[0].mo_hdr.mu_size, P8_MAX_RECORD_SIZE);

    // the first string takes all the room the int and both length fields leave; the second one is empty
    size_t         lz_off = 0;
    const uint16_t lu_a   = read_string_len(lo_items[0].mo_payload, lz_off);
    EXPECT_EQ(lu_a, P8_MAX_RECORD_SIZE - lo_items[0].mo_hdr.mz_head - P8_SIZE_OF_ARG(int) - 2 * sizeof(uint16_t));
    lz_off += lu_a;
    EXPECT_EQ(read_val<uint32_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(int)), 42u);
    EXPECT_EQ(read_string_len(lo_items[0].mo_payload, lz_off), 0u);
}

TEST_F(c_log_content_test, utf8_string_arg_is_cut_on_a_character_boundary)
{
    std::string lo_euros;
    for(size_t lz_i = 0; lz_i < 30000; ++lz_i)
    {
        lo_euros += "\xE2\x82\xAC"; // U+20AC, 3 bytes
    }

    std::thread lo_thread(
        [&lo_euros]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        403,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%s") - 1,
                        "%s",
                        lo_euros.c_str());
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    const size_t lz_room = P8_MAX_RECORD_SIZE - lo_items[0].mo_hdr.mz_head - sizeof(uint16_t);
    size_t       lz_off  = 0;
    const size_t lz_len  = read_string_len(lo_items[0].mo_payload, lz_off);
    EXPECT_EQ(lz_len % 3, 0u);
    EXPECT_LE(lz_len, lz_room);
    EXPECT_GT(lz_len + 3, lz_room);
}

#if !defined(G_OS_WINDOWS)
TEST_F(c_log_content_test, wide_string_arg_is_cut_on_a_whole_character)
{
    const std::wstring lo_wide(30000, L'w');

    std::thread lo_thread(
        [&lo_wide]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        404,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%ls") - 1,
                        "%ls",
                        lo_wide.c_str());
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    const size_t lz_room = P8_MAX_RECORD_SIZE - lo_items[0].mo_hdr.mz_head - sizeof(uint16_t);
    size_t       lz_off  = 0;
    const size_t lz_len  = read_string_len(lo_items[0].mo_payload, lz_off);
    EXPECT_EQ(lz_len % sizeof(wchar_t), 0u);
    EXPECT_LE(lz_len, lz_room);
    EXPECT_GT(lz_len + sizeof(wchar_t), lz_room);
}
#endif

TEST_F(c_log_content_test, wide_non_bmp_string_arg_is_cut_on_a_whole_character)
{
    // U+1F600 is one UTF-32 unit on Linux and macOS and a surrogate pair on Windows: 4 bytes either way
    std::wstring lo_wide;
    for(size_t lz_i = 0; lz_i < 30000; ++lz_i)
    {
        lo_wide += L"\U0001F600";
    }

    std::thread lo_thread(
        [&lo_wide]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        405,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%ls") - 1,
                        "%ls",
                        lo_wide.c_str());
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    const size_t lz_room = P8_MAX_RECORD_SIZE - lo_items[0].mo_hdr.mz_head - sizeof(uint16_t);
    size_t       lz_off  = 0;
    const size_t lz_len  = read_string_len(lo_items[0].mo_payload, lz_off);
    EXPECT_EQ(lz_len % 4, 0u);
    EXPECT_LE(lz_len, lz_room);
    EXPECT_GT(lz_len + 4, lz_room);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group 8: multiple p8_log_sent calls in a single thread
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, multi_send_three_items)
{
    bool lb_r1 = false, lb_r2 = false, lb_r3 = false;

    std::thread lo_thread(
        [&lb_r1, &lb_r2, &lb_r3]()
        {
            lb_r1 = p8_log_sent(e_p8_trace0,
                                nullptr,
                                1,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%d") - 1,
                                "%d",
                                100);
            lb_r2 = p8_log_sent(e_p8_trace1,
                                nullptr,
                                2,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%s") - 1,
                                "%s",
                                "hello world");
            lb_r3 = p8_log_sent(e_p8_trace2,
                                nullptr,
                                3,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%d %f") - 1,
                                "%d %f",
                                42,
                                3.14);
        });
    lo_thread.join();

    ASSERT_TRUE(lb_r1);
    ASSERT_TRUE(lb_r2);
    ASSERT_TRUE(lb_r3);

    auto lo_items = parse_all_items();
    ASSERT_EQ(lo_items.size(), 3u);

    EXPECT_EQ(lo_items[0].mo_hdr.mu_thread_id, lo_items[1].mo_hdr.mu_thread_id);
    EXPECT_EQ(lo_items[1].mo_hdr.mu_thread_id, lo_items[2].mo_hdr.mu_thread_id);

    EXPECT_LE(lo_items[0].mo_hdr.mu_timestamp, lo_items[1].mo_hdr.mu_timestamp);
    EXPECT_LE(lo_items[1].mo_hdr.mu_timestamp, lo_items[2].mo_hdr.mu_timestamp);

    // item 0: %d 100, level=trace0, trace=1
    EXPECT_EQ(lo_items[0].mo_hdr.mu_trace_id, 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_level, static_cast<uint8_t>(e_p8_trace0));
    EXPECT_EQ(lo_items[0].mo_hdr.mu_attrs_count, 0u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_size, expected_item_size(lo_items[0].mo_hdr.mz_head + P8_SIZE_OF_ARG(uint32_t)));
    {
        size_t   lz_off = 0;
        uint32_t lu_val = read_val<uint32_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
        EXPECT_EQ(lu_val, 100u);
    }

    // item 1: %s "hello world", level=trace1, trace=2
    EXPECT_EQ(lo_items[1].mo_hdr.mu_trace_id, 2u);
    EXPECT_EQ(lo_items[1].mo_hdr.mu_level, static_cast<uint8_t>(e_p8_trace1));
    EXPECT_EQ(lo_items[1].mo_hdr.mu_attrs_count, 0u);
    EXPECT_EQ(lo_items[1].mo_hdr.mu_size,
              expected_item_size(lo_items[1].mo_hdr.mz_head + sizeof(uint16_t) + std::strlen("hello world")));
    {
        size_t      lz_off = 0;
        std::string lo_str = read_string(lo_items[1].mo_payload, lz_off);
        EXPECT_EQ(lo_str, "hello world");
    }

    // item 2: %d %f 42 3.14, level=trace2, trace=3
    EXPECT_EQ(lo_items[2].mo_hdr.mu_trace_id, 3u);
    EXPECT_EQ(lo_items[2].mo_hdr.mu_level, static_cast<uint8_t>(e_p8_trace2));
    EXPECT_EQ(lo_items[2].mo_hdr.mu_attrs_count, 0u);
    {
        size_t   lz_off = 0;
        uint32_t lu_val = read_val<uint32_t>(lo_items[2].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
        EXPECT_EQ(lu_val, 42u);

        double ld_val      = read_val<double>(lo_items[2].mo_payload, lz_off, P8_SIZE_OF_ARG(double));
        double ld_expected = 3.14;
        EXPECT_EQ(memcmp(&ld_val, &ld_expected, sizeof(double)), 0);
    }
}

TEST_F(c_log_content_test, item_size_4_byte_aligned)
{
    std::thread lo_thread(
        []()
        {
            // records whose unpadded sizes are deliberately not multiples of 8
            // (string args of differing length) so the padding path is exercised
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        static_cast<uint32_t>(__LINE__),
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%s") - 1,
                        "%s",
                        "abc");
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        static_cast<uint32_t>(__LINE__),
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%s") - 1,
                        "%s",
                        "hello world");
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        static_cast<uint32_t>(__LINE__),
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%d %s") - 1,
                        "%d %s",
                        7,
                        "tail");
        });
    lo_thread.join();

    auto lo_items = parse_all_items();
    ASSERT_EQ(lo_items.size(), 3u);

    for(const auto &lo_item : lo_items)
    {
        EXPECT_EQ(lo_item.mo_hdr.mu_size % 4u, 0u) << "item size must be 4-byte aligned";
        EXPECT_EQ(lo_item.mo_payload.size(), lo_item.mo_hdr.mu_size - lo_item.mo_hdr.mz_head);
    }
}

TEST_F(c_log_content_test, multi_send_with_fragmentation)
{
    size_t      lz_buf_sz = p8_test_get_buffer_size();
    std::string lo_large(frag_string_len(lz_buf_sz), 'X');

    bool lb_r1 = false, lb_r2 = false, lb_r3 = false;

    std::thread lo_thread(
        [&lb_r1, &lb_r2, &lb_r3, &lo_large]()
        {
            lb_r1 = p8_log_sent(e_p8_trace0,
                                nullptr,
                                10,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%d") - 1,
                                "%d",
                                1);
            lb_r2 = p8_log_sent(e_p8_trace1,
                                nullptr,
                                20,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%s") - 1,
                                "%s",
                                lo_large.c_str());
            lb_r3 = p8_log_sent(e_p8_trace2,
                                nullptr,
                                30,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%d") - 1,
                                "%d",
                                3);
        });
    lo_thread.join();

    ASSERT_TRUE(lb_r1);
    ASSERT_TRUE(lb_r2);
    ASSERT_TRUE(lb_r3);

    auto lo_items = parse_all_items();
    ASSERT_EQ(lo_items.size(), 3u);

    // item 0: small int before fragmentation
    EXPECT_EQ(lo_items[0].mo_hdr.mu_trace_id, 10u);
    {
        size_t   lz_off = 0;
        uint32_t lu_val = read_val<uint32_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
        EXPECT_EQ(lu_val, 1u);
    }

    // item 1: large string that caused fragmentation
    EXPECT_EQ(lo_items[1].mo_hdr.mu_trace_id, 20u);
    {
        size_t      lz_off = 0;
        std::string lo_str = read_string(lo_items[1].mo_payload, lz_off);
        EXPECT_EQ(lo_str.size(), lo_large.size());
        EXPECT_EQ(lo_str, lo_large);
    }

    // item 2: small int after fragmentation
    EXPECT_EQ(lo_items[2].mo_hdr.mu_trace_id, 30u);
    {
        size_t   lz_off = 0;
        uint32_t lu_val = read_val<uint32_t>(lo_items[2].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
        EXPECT_EQ(lu_val, 3u);
    }

    EXPECT_LE(lo_items[0].mo_hdr.mu_timestamp, lo_items[1].mo_hdr.mu_timestamp);
    EXPECT_LE(lo_items[1].mo_hdr.mu_timestamp, lo_items[2].mo_hdr.mu_timestamp);
}

TEST_F(c_log_content_test, multi_send_with_attrs)
{
    p8_attr_id li_attr_int = p8_attr_register("ms_count", e_p8_attr_i64);
    p8_attr_id li_attr_str = p8_attr_register("ms_label", e_p8_attr_str);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr_int));
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr_str));

    struct s_p8_attr_val lo_av1 = {};
    lo_av1.m_id                 = li_attr_int;
    lo_av1.mi_i64               = 777;

    struct s_p8_attr_val lo_av2 = {};
    lo_av2.m_id                 = li_attr_str;
    lo_av2.mp_str               = "label_value";

    bool lb_r1 = false, lb_r2 = false;

    std::thread lo_thread(
        [&lb_r1, &lb_r2, &lo_av1, &lo_av2]()
        {
            lb_r1 = p8_log_sent(e_p8_trace0,
                                nullptr,
                                1,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                1,
                                &lo_av1,
                                sizeof("%d") - 1,
                                "%d",
                                42);
            lb_r2 = p8_log_sent(e_p8_trace1,
                                nullptr,
                                2,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                1,
                                &lo_av2,
                                sizeof("%s") - 1,
                                "%s",
                                "test");
        });
    lo_thread.join();

    ASSERT_TRUE(lb_r1);
    ASSERT_TRUE(lb_r2);

    auto lo_items = parse_all_items();
    ASSERT_EQ(lo_items.size(), 2u);

    // item 0: %d 42 + attr i64 = 777
    EXPECT_EQ(lo_items[0].mo_hdr.mu_trace_id, 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_attrs_count, 1u);
    {
        size_t   lz_off = 0;
        uint32_t lu_val = read_val<uint32_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t));
        EXPECT_EQ(lu_val, 42u);

        lz_off           = lo_items[0].mo_hdr.mu_args_size;
        p8_attr_id li_id = read_val<p8_attr_id>(lo_items[0].mo_payload, lz_off, sizeof(p8_attr_id));
        EXPECT_EQ(li_id, li_attr_int);
        uint64_t lu_attr = read_val<uint64_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(uint64_t));
        EXPECT_EQ(static_cast<int64_t>(lu_attr), 777);
    }

    // item 1: %s "test" + attr str = "label_value"
    EXPECT_EQ(lo_items[1].mo_hdr.mu_trace_id, 2u);
    EXPECT_EQ(lo_items[1].mo_hdr.mu_attrs_count, 1u);
    {
        size_t      lz_off = 0;
        std::string lo_str = read_string(lo_items[1].mo_payload, lz_off);
        EXPECT_EQ(lo_str, "test");

        lz_off           = lo_items[1].mo_hdr.mu_args_size;
        p8_attr_id li_id = read_val<p8_attr_id>(lo_items[1].mo_payload, lz_off, sizeof(p8_attr_id));
        EXPECT_EQ(li_id, li_attr_str);
        std::string lo_attr = read_string(lo_items[1].mo_payload, lz_off);
        EXPECT_EQ(lo_attr, "label_value");
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group: verbosity gate in cp8_log::send()
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, verbosity_drops_below_module_threshold)
{
    p_p8_module lp_mod = P8_MODULE_INVALID_ID;
    ASSERT_TRUE(p8_log_register_module("gate", e_p8_error0, &lp_mod));
    ASSERT_NE(lp_mod, P8_MODULE_INVALID_ID);

    // below the module threshold: rejected before any buffer is touched
    auto lo_below = run_send_in_thread(
        [lp_mod]()
        {
            return p8_log_sent(e_p8_trace0,
                               lp_mod,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    EXPECT_FALSE(lo_below.mb_result);
    EXPECT_TRUE(parse_captured_buffers().mo_all_captured.empty());

    p8_test_clear_captured_buffers();

    // at the module threshold: accepted and emitted
    auto lo_at = run_send_in_thread(
        [lp_mod]()
        {
            return p8_log_sent(e_p8_error0,
                               lp_mod,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               2);
        },
        __LINE__,
        __FILE__);
    EXPECT_TRUE(lo_at.mb_result);
    EXPECT_FALSE(parse_captured_buffers().mo_all_captured.empty());
}

TEST_F(c_log_content_test, verbosity_default_gates_null_module)
{
    // a null module is gated by the whole-p8 default threshold
    p8_log_set_verbosity(nullptr, e_p8_error0);

    auto lo_below = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_trace0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               1);
        },
        __LINE__,
        __FILE__);
    EXPECT_FALSE(lo_below.mb_result);
    EXPECT_TRUE(parse_captured_buffers().mo_all_captured.empty());

    p8_test_clear_captured_buffers();

    auto lo_at = run_send_in_thread(
        []()
        {
            return p8_log_sent(e_p8_critical0,
                               nullptr,
                               0,
                               static_cast<uint32_t>(__LINE__),
                               __FILE__,
                               __FUNCTION__,
                               0,
                               nullptr,
                               sizeof("%d") - 1,
                               "%d",
                               2);
        },
        __LINE__,
        __FILE__);
    EXPECT_TRUE(lo_at.mb_result);
    EXPECT_FALSE(parse_captured_buffers().mo_all_captured.empty());
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group: split pieces, dropped records and descriptors under buffer exhaustion
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

// A piece that does not fit at the buffer end continues in the next buffer, so no buffer ends with a gap and the
// next record stays 4-aligned.
TEST_F(c_log_content_test, split_piece_keeps_next_record_4_aligned)
{
    const size_t lz_buf_sz = p8_test_get_buffer_size();
    // bytes before the first string body: buffer header, record header, string length
    const size_t lz_lead   = sizeof(s_p8_data_buf_hdr) + sizeof(s_p8_log_item_dat) + sizeof(uint16_t);

    p8_attr_id li_attr     = p8_attr_register("split_i64", e_p8_attr_i64);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    struct s_p8_attr_val lo_av = {};
    lo_av.m_id                 = li_attr;
    lo_av.mi_i64               = 0x1122334455667788LL;

    // the piece cut by the buffer end: 0 - int argument, 1 - string length, 2 - attribute
    const size_t la_piece[]    = { P8_SIZE_OF_ARG(uint32_t), sizeof(uint16_t), sizeof(p8_attr_id) + sizeof(uint64_t) };

    for(int li_kind = 0; li_kind < 3; ++li_kind)
    {
        for(size_t lz_room = 1; lz_room < la_piece[li_kind]; ++lz_room)
        {
            SCOPED_TRACE(testing::Message() << "kind " << li_kind << ", room " << lz_room);
            p8_test_clear_captured_buffers();

            // the string leaves lz_room bytes in the first buffer, too few for the next piece
            const std::string lo_str(lz_buf_sz - lz_lead - lz_room, 'S');

            std::thread lo_thread(
                [&]()
                {
                    if(0 == li_kind)
                    {
                        p8_log_sent(e_p8_trace0,
                                    nullptr,
                                    0,
                                    static_cast<uint32_t>(__LINE__),
                                    __FILE__,
                                    __FUNCTION__,
                                    0,
                                    nullptr,
                                    sizeof("%s%d") - 1,
                                    "%s%d",
                                    lo_str.c_str(),
                                    1234);
                    }
                    else if(1 == li_kind)
                    {
                        p8_log_sent(e_p8_trace0,
                                    nullptr,
                                    0,
                                    static_cast<uint32_t>(__LINE__),
                                    __FILE__,
                                    __FUNCTION__,
                                    0,
                                    nullptr,
                                    sizeof("%s%s") - 1,
                                    "%s%s",
                                    lo_str.c_str(),
                                    "tail");
                    }
                    else
                    {
                        p8_log_sent(e_p8_trace0,
                                    nullptr,
                                    0,
                                    static_cast<uint32_t>(__LINE__),
                                    __FILE__,
                                    __FUNCTION__,
                                    1,
                                    &lo_av,
                                    sizeof("%s") - 1,
                                    "%s",
                                    lo_str.c_str());
                    }

                    p8_log_sent(e_p8_trace0,
                                nullptr,
                                0,
                                static_cast<uint32_t>(__LINE__),
                                __FILE__,
                                __FUNCTION__,
                                0,
                                nullptr,
                                sizeof("%d") - 1,
                                "%d",
                                5678);
                });
            lo_thread.join();

            auto lo_items = parse_placed_items();
            ASSERT_EQ(lo_items.size(), 2u);

            for(const auto &lr_item : lo_items)
            {
                EXPECT_EQ(lr_item.mz_off % 4u, 0u) << "record in buffer " << lr_item.mz_buf << " is not 4-aligned";
            }

            for(const auto &lr_buf : p8_test_get_captured_buffers())
            {
                s_p8_data_buf_hdr lo_hdr = {};
                memcpy(&lo_hdr, lr_buf.data(), sizeof(lo_hdr));
                if(lo_hdr.mu_flags & P8_DATA_FLAG_FRAGMENT)
                {
                    EXPECT_EQ(lo_hdr.mu_size, lz_buf_sz) << "a buffer that continues in the next one has a gap";
                }
            }

            // the split piece is intact
            size_t lz_off = 0;
            if(0 == li_kind)
            {
                EXPECT_EQ(read_string(lo_items[0].mo_payload, lz_off), lo_str);
                EXPECT_EQ(read_val<uint32_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t)), 1234u);
            }
            else if(1 == li_kind)
            {
                EXPECT_EQ(read_string(lo_items[0].mo_payload, lz_off), lo_str);
                EXPECT_EQ(read_string(lo_items[0].mo_payload, lz_off), "tail");
            }
            else
            {
                lz_off = lo_items[0].mo_hdr.mu_args_size;
                EXPECT_EQ(read_val<p8_attr_id>(lo_items[0].mo_payload, lz_off, sizeof(p8_attr_id)), li_attr);
                EXPECT_EQ(read_val<int64_t>(lo_items[0].mo_payload, lz_off, sizeof(int64_t)), lo_av.mi_i64);
            }

            lz_off = 0;
            EXPECT_EQ(read_val<uint32_t>(lo_items[1].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t)), 5678u);
        }
    }
}

// A dropped record gives back the numbers of the buffers it took, so the server sees no gap in mu_buf_seq.
TEST_F(c_log_content_test, dropped_record_gives_back_buffer_numbers)
{
    const size_t lz_buf_sz = p8_test_get_buffer_size();
    // fills the first buffer to its end, so the next record starts in a new buffer
    const std::string lo_fill(lz_buf_sz - sizeof(s_p8_data_buf_hdr) - sizeof(s_p8_log_item_dat) - sizeof(uint16_t),
                              'F');
    // needs three buffers
    const std::string      lo_huge(lz_buf_sz * 2, 'H');
    std::vector<uint8_t *> lo_held;
    bool                   lb_fill  = false;
    bool                   lb_huge  = true;
    bool                   lb_after = false;

    std::thread lo_thread(
        [&]()
        {
            auto lf_send = [](const std::string &ir_str)
            {
                return p8_log_sent(e_p8_trace0,
                                   nullptr,
                                   0,
                                   static_cast<uint32_t>(__LINE__),
                                   __FILE__,
                                   __FUNCTION__,
                                   0,
                                   nullptr,
                                   sizeof("%s") - 1,
                                   "%s",
                                   ir_str.c_str());
            };

            lb_fill = lf_send(lo_fill);

            // two free buffers: the huge record takes both, then fails on the third
            while(p8_test_get_free_buffers_count() > 2)
            {
                uint8_t *lp_buf = p8_test_acquire_buffer();
                if(!lp_buf)
                {
                    break;
                }
                lo_held.push_back(lp_buf);
            }
            lb_huge = lf_send(lo_huge);

            for(uint8_t *lp_buf : lo_held)
            {
                p8_test_release_buffer(lp_buf);
            }
            lo_held.clear();

            lb_after = lf_send("after");
        });
    lo_thread.join();

    EXPECT_TRUE(lb_fill);
    EXPECT_FALSE(lb_huge);
    EXPECT_TRUE(lb_after);
    EXPECT_EQ(p8_test_get_dropped_stats().mu_logs, 1u);

    p8_test_drain_writers();
    const auto &lo_bufs = p8_test_get_captured_buffers();
    ASSERT_EQ(lo_bufs.size(), 2u);
    for(size_t lz_i = 0; lz_i < lo_bufs.size(); ++lz_i)
    {
        s_p8_data_buf_hdr lo_hdr = {};
        memcpy(&lo_hdr, lo_bufs[lz_i].data(), sizeof(lo_hdr));
        EXPECT_EQ(lo_hdr.mu_buf_seq, lz_i) << "gap in the buffer numbers of the writer";
    }
}

// With one free buffer left the descriptor takes it and the record is dropped: a record never goes out before its
// descriptor, and the descriptor is sent once.
TEST_F(c_log_content_test, record_never_sent_without_its_descriptor)
{
    std::vector<uint8_t *> lo_held;
    bool                   lb_first  = true;
    bool                   lb_second = false;

    std::thread lo_thread(
        [&]()
        {
            auto lf_send = []()
            {
                return p8_log_sent(e_p8_trace0,
                                   nullptr,
                                   0,
                                   static_cast<uint32_t>(__LINE__),
                                   __FILE__,
                                   __FUNCTION__,
                                   0,
                                   nullptr,
                                   sizeof("%d") - 1,
                                   "%d",
                                   7);
            };

            while(p8_test_get_free_buffers_count() > 1)
            {
                uint8_t *lp_buf = p8_test_acquire_buffer();
                if(!lp_buf)
                {
                    break;
                }
                lo_held.push_back(lp_buf);
            }
            lb_first = lf_send();

            for(uint8_t *lp_buf : lo_held)
            {
                p8_test_release_buffer(lp_buf);
            }
            lo_held.clear();

            lb_second = lf_send();
        });
    lo_thread.join();

    EXPECT_FALSE(lb_first);
    EXPECT_TRUE(lb_second);

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    for(const auto &lr_item : lo_items)
    {
        std::vector<uint8_t> lo_entry;
        EXPECT_EQ(find_log_desc(lr_item.mo_hdr.mu_hash, lo_entry), 1u) << "record sent without its descriptor";
    }
}

// Descriptor strings longer than P8_SVC_STR_MAX_LEN are cut to it, back to the start of a split UTF-8 character.
TEST_F(c_log_content_test, descriptor_strings_cut_at_max_len_on_utf8_boundary)
{
    const uint32_t    lu_line = 7;
    const std::string lo_exact(P8_SVC_STR_MAX_LEN, 'e');
    const std::string lo_over(P8_SVC_STR_MAX_LEN + 476, 'o');
    // a 2-byte character on bytes P8_SVC_STR_MAX_LEN - 1 and P8_SVC_STR_MAX_LEN
    const std::string lo_utf8 = std::string(P8_SVC_STR_MAX_LEN - 1, 'u') + "\xC3\xA9" + std::string(100, 'u');
    const std::string lo_func(P8_SVC_STR_MAX_LEN + 476, 'f');

    struct s_case
    {
        const std::string *mp_file;
        size_t             mz_len; // expected file length on the wire
    };
    const s_case la_cases[] = {
        { &lo_exact, P8_SVC_STR_MAX_LEN     },
        { &lo_over,  P8_SVC_STR_MAX_LEN     },
        { &lo_utf8,  P8_SVC_STR_MAX_LEN - 1 },
    };

    std::thread lo_thread(
        [&]()
        {
            for(const s_case &lr_case : la_cases)
            {
                p8_log_sent(e_p8_trace0,
                            nullptr,
                            0,
                            lu_line,
                            lr_case.mp_file->c_str(),
                            lo_func.c_str(),
                            0,
                            nullptr,
                            sizeof("%d") - 1,
                            "%d",
                            1);
            }
        });
    lo_thread.join();

    for(const s_case &lr_case : la_cases)
    {
        SCOPED_TRACE(testing::Message() << "file of " << lr_case.mp_file->size() << " bytes");

        std::vector<uint8_t> lo_entry;
        const uint64_t       lu_hash
            = get_log_site_hash(lr_case.mp_file->c_str(), lr_case.mp_file->size(), lu_line, "%d", sizeof("%d") - 1);
        ASSERT_EQ(find_log_desc(lu_hash, lo_entry), 1u);

        s_p8_log_item_svc lo_desc = {};
        memcpy(&lo_desc, lo_entry.data(), sizeof(lo_desc));
        EXPECT_EQ(lo_desc.mu_file_len, lr_case.mz_len);
        EXPECT_EQ(lo_desc.mu_function_len, P8_SVC_STR_MAX_LEN);
        ASSERT_GE(lo_entry.size(), sizeof(s_p8_log_item_svc) + lo_desc.mu_file_len + lo_desc.mu_function_len);

        const char *lp_var = reinterpret_cast<const char *>(lo_entry.data() + sizeof(s_p8_log_item_svc));
        EXPECT_EQ(std::string(lp_var, lo_desc.mu_file_len), lr_case.mp_file->substr(0, lr_case.mz_len));
        EXPECT_EQ(std::string(lp_var + lo_desc.mu_file_len, lo_desc.mu_function_len),
                  lo_func.substr(0, P8_SVC_STR_MAX_LEN));
    }
}

// two formats on one line are two call sites; with one descriptor the int of the second would be read as a string
TEST_F(c_log_content_test, two_formats_on_one_line_get_two_descriptors)
{
    std::thread lo_thread(
        []()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        300,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("s=%s") - 1,
                        "s=%s",
                        "a");
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        300,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("n=%d") - 1,
                        "n=%d",
                        7);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 2u);
    EXPECT_NE(lo_items[0].mo_hdr.mu_desc_index, lo_items[1].mo_hdr.mu_desc_index);

    std::vector<uint8_t> lo_entry;
    EXPECT_EQ(find_log_desc(get_log_site_hash(__FILE__, P8_FILE_LEN, 300, "s=%s", 4), lo_entry), 1u);
    EXPECT_EQ(find_log_desc(get_log_site_hash(__FILE__, P8_FILE_LEN, 300, "n=%d", 4), lo_entry), 1u);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static bool send_emb_at(const char *ip_file, uint32_t iu_line, const char *ip_format, ...)
{
    va_list lo_args;
    va_start(lo_args, ip_format);
    const bool lb_sent = p8_log_sent_emb(e_p8_trace0,
                                         nullptr,
                                         0,
                                         iu_line,
                                         ip_file,
                                         strlen(ip_file),
                                         __FUNCTION__,
                                         0,
                                         nullptr,
                                         ip_format,
                                         strlen(ip_format),
                                         &lo_args);
    va_end(lo_args);
    return lb_sent;
}

// a call site is its text: the same file at another address, and p8_log_sent_emb, get the first call's descriptor
TEST_F(c_log_content_test, one_descriptor_per_site_text)
{
    const std::string lo_file_a("dir/same_site.cpp");
    const std::string lo_file_b(lo_file_a); // the same text at another address

    std::thread lo_thread(
        [&]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        310,
                        lo_file_a.c_str(),
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("v=%d") - 1,
                        "v=%d",
                        1);
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        310,
                        lo_file_b.c_str(),
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("v=%d") - 1,
                        "v=%d",
                        2);
            send_emb_at(lo_file_b.c_str(), 310, "v=%d", 3);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 3u);
    EXPECT_EQ(lo_items[1].mo_hdr.mu_desc_index, lo_items[0].mo_hdr.mu_desc_index);
    EXPECT_EQ(lo_items[2].mo_hdr.mu_desc_index, lo_items[0].mo_hdr.mu_desc_index);

    std::vector<uint8_t> lo_entry;
    EXPECT_EQ(find_log_desc(get_log_site_hash(lo_file_a.c_str(), lo_file_a.size(), 310, "v=%d", 4), lo_entry), 1u);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// the record points to the descriptor of its own site, the one with this line and format
static void expect_record_points_to_site_desc(const s_placed_item &ir_item,
                                              const char          *ip_file,
                                              uint32_t             iu_line,
                                              const char          *ip_format)
{
    const uint64_t       lu_hash = get_log_site_hash(ip_file, strlen(ip_file), iu_line, ip_format, strlen(ip_format));
    std::vector<uint8_t> lo_entry;
    EXPECT_EQ(ir_item.mo_hdr.mu_hash, lu_hash);
    ASSERT_EQ(find_log_desc(lu_hash, lo_entry), 1u);

    s_p8_log_item_svc lo_desc = {};
    memcpy(&lo_desc, lo_entry.data(), sizeof(lo_desc));
    EXPECT_EQ(lo_desc.mu_line, iu_line);
    ASSERT_GE(lo_entry.size(),
              sizeof(s_p8_log_item_svc) + lo_desc.mu_file_len + lo_desc.mu_function_len + lo_desc.mu_format_len);
    const char *lp_format = reinterpret_cast<const char *>(lo_entry.data() + sizeof(s_p8_log_item_svc))
                            + lo_desc.mu_file_len + lo_desc.mu_function_len;
    EXPECT_EQ(std::string(lp_format, lo_desc.mu_format_len), ip_format);
}

// XXH3 of 1-3 bytes adds the line linearly, so "x%s" on line 84 and "x%d" on line 93 share a format hash; with one
// descriptor the int of the second would be read as a string
TEST_F(c_log_content_test, formats_sharing_a_hash_on_near_lines_get_own_descriptors)
{
    const char *const lp_file = __FILE__; // one file address for both sites, as two log lines of one file

    std::thread lo_thread(
        [lp_file]()
        {
            p8_log_sent(e_p8_trace0, nullptr, 0, 84, lp_file, __FUNCTION__, 0, nullptr, sizeof("x%s") - 1, "x%s", "a");
            p8_log_sent(e_p8_trace0, nullptr, 0, 93, lp_file, __FUNCTION__, 0, nullptr, sizeof("x%d") - 1, "x%d", 7);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 2u);
    expect_record_points_to_site_desc(lo_items[0], lp_file, 84, "x%s");
    expect_record_points_to_site_desc(lo_items[1], lp_file, 93, "x%d");
}

// "%d" on line 4666 and "%d\n" on line 4896 share a format hash too; with one descriptor the second record would
// show the line and format of the first
TEST_F(c_log_content_test, formats_of_two_lengths_sharing_a_hash_get_own_descriptors)
{
    const char *const lp_file = __FILE__; // one file address for both sites, as two log lines of one file

    std::thread lo_thread(
        [lp_file]()
        {
            p8_log_sent(e_p8_trace0, nullptr, 0, 4666, lp_file, __FUNCTION__, 0, nullptr, sizeof("%d") - 1, "%d", 1);
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        4896,
                        lp_file,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%d\n") - 1,
                        "%d\n",
                        2);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 2u);
    expect_record_points_to_site_desc(lo_items[0], lp_file, 4666, "%d");
    expect_record_points_to_site_desc(lo_items[1], lp_file, 4896, "%d\n");
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group: attributes keep the record within its 16-bit size
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, record_is_cut_to_fit_its_16_bit_size)
{
    p8_attr_id li_attr = p8_attr_register("big_label", e_p8_attr_str);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    const std::string lo_arg(65000, 'a');
    const std::string lo_attr(65000, 'b');

    std::thread lo_thread(
        [&]()
        {
            struct s_p8_attr_val lo_av = {};
            lo_av.m_id                 = li_attr;
            lo_av.mp_str               = lo_attr.c_str();
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        200,
                        __FILE__,
                        __FUNCTION__,
                        1,
                        &lo_av,
                        sizeof("%s") - 1,
                        "%s",
                        lo_arg.c_str());
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        201,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("next %d") - 1,
                        "next %d",
                        5);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 2u);

    // the largest record whose size padded to 8 fits mu_size; the argument fits whole, the attribute takes the rest
    const size_t lz_max  = UINT16_MAX & ~static_cast<size_t>(7u);
    const size_t lz_args = sizeof(uint16_t) + lo_arg.size();
    EXPECT_EQ(lo_items[0].mo_hdr.mu_size, lz_max);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_args_size, lz_args);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_attrs_count, 1u);

    size_t lz_off = lz_args + sizeof(p8_attr_id);
    EXPECT_EQ(read_string_len(lo_items[0].mo_payload, lz_off),
              lz_max - lo_items[0].mo_hdr.mz_head - lz_args - sizeof(p8_attr_id) - sizeof(uint16_t));

    // the stream stays in step: the next record is found right after the cut one
    EXPECT_EQ(lo_items[1].mo_hdr.mu_hash,
              get_log_site_hash(__FILE__, P8_FILE_LEN, 201, "next %d", sizeof("next %d") - 1));
}

TEST_F(c_log_content_test, attribute_count_stops_at_255)
{
    p8_attr_id li_attr = p8_attr_register("many_u64", e_p8_attr_u64);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    std::vector<struct s_p8_attr_val> lo_attrs(300);
    for(struct s_p8_attr_val &lr_attr : lo_attrs)
    {
        lr_attr.m_id   = li_attr;
        lr_attr.mu_u64 = 1;
    }

    std::thread lo_thread(
        [&]()
        {
            p8_log_sent(e_p8_trace0,
                        nullptr,
                        0,
                        400,
                        __FILE__,
                        __FUNCTION__,
                        lo_attrs.size(),
                        lo_attrs.data(),
                        sizeof("n") - 1,
                        "n");
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_attrs_count, 255u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_size,
              expected_item_size(lo_items[0].mo_hdr.mz_head + 255 * (sizeof(p8_attr_id) + sizeof(uint64_t))));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group: one writer per thread for every log function
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static bool send_emb(const char *ip_format, ...)
{
    va_list lo_args;
    va_start(lo_args, ip_format);
    const bool lb_sent = p8_log_sent_emb(e_p8_trace0,
                                         nullptr,
                                         0,
                                         500,
                                         __FILE__,
                                         P8_FILE_LEN,
                                         __FUNCTION__,
                                         0,
                                         nullptr,
                                         ip_format,
                                         strlen(ip_format),
                                         &lo_args);
    va_end(lo_args);
    return lb_sent;
}

TEST_F(c_log_content_test, log_functions_share_one_writer_per_thread)
{
    size_t      lz_before = 0;
    size_t      lz_after  = 0;
    std::thread lo_thread(
        [&]()
        {
            lz_before = p8_test_get_writer_count();
            p8_log_sent(e_p8_trace0, nullptr, 0, 501, __FILE__, __FUNCTION__, 0, nullptr, sizeof("sent") - 1, "sent");
            send_emb("emb");
            lz_after = p8_test_get_writer_count();
        });
    lo_thread.join();

    EXPECT_EQ(lz_after, lz_before + 1);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Group: a user clock given to p8_initialize stamps the records
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// a user clock that stands still, so every stamp it gives is known
static uint64_t get_still_ticks(void *)
{
    return 0x0123456789ABCDEFull;
}

TEST_F(c_log_content_test, log_records_take_the_user_clock)
{
    // the fixture core has no user clock: start one that has
    p8_release();
    const std::string  ls_config = make_mem_config(/*buffers*/ 16);
    struct s_p8_config lo_config = {};
    lo_config.mp_json_config     = ls_config.c_str();
    lo_config.ml_timer_value     = get_still_ticks;
    lo_config.mu_timer_numer     = 1000; // a tick is 1 microsecond
    lo_config.mu_timer_denom     = 1;
    ASSERT_TRUE(p8_initialize(&lo_config));
    p8_test_enable_buffer_capture();

    std::thread lo_thread(
        []() { p8_log_sent(e_p8_trace0, nullptr, 0, 600, __FILE__, __FUNCTION__, 0, nullptr, sizeof("x") - 1, "x"); });
    lo_thread.join();

    auto lo_items = parse_all_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_timestamp, get_still_ticks(nullptr));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// optional fields: present only when the record has them, in P8_LOG_FLAG_* order
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(c_log_content_test, record_without_optional_fields_is_its_header_and_args)
{
    std::thread lo_thread(
        []()
        { p8_log_sent(e_p8_info0, nullptr, 0, 300, __FILE__, __FUNCTION__, 0, nullptr, sizeof("%d") - 1, "%d", 7); });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_flags, 0u);
    EXPECT_EQ(lo_items[0].mo_hdr.mz_head, sizeof(s_p8_log_item_dat));
    EXPECT_EQ(lo_items[0].mo_hdr.mu_size, expected_item_size(sizeof(s_p8_log_item_dat) + P8_SIZE_OF_ARG(uint32_t)));
}

TEST_F(c_log_content_test, trace_id_follows_the_header)
{
    uint64_t    lu_trace = 0x1122334455667788ull;
    std::thread lo_thread(
        [lu_trace]()
        {
            p8_log_sent(e_p8_info0,
                        nullptr,
                        lu_trace,
                        301,
                        __FILE__,
                        __FUNCTION__,
                        0,
                        nullptr,
                        sizeof("%d") - 1,
                        "%d",
                        7);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_flags, P8_LOG_FLAG_TRACE_ID);
    EXPECT_EQ(lo_items[0].mo_hdr.mz_head, sizeof(s_p8_log_item_dat) + sizeof(uint64_t));
    EXPECT_EQ(lo_items[0].mo_hdr.mu_trace_id, lu_trace);
    size_t lz_off = 0;
    EXPECT_EQ(read_val<uint32_t>(lo_items[0].mo_payload, lz_off, P8_SIZE_OF_ARG(uint32_t)), 7u);
}

TEST_F(c_log_content_test, module_id_follows_the_header)
{
    p_p8_module lp_mod = P8_MODULE_INVALID_ID;
    ASSERT_TRUE(p8_log_register_module("opt_fields", e_p8_trace0, &lp_mod));

    std::thread lo_thread(
        [lp_mod]()
        { p8_log_sent(e_p8_info0, lp_mod, 0, 302, __FILE__, __FUNCTION__, 0, nullptr, sizeof("%d") - 1, "%d", 7); });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_flags, P8_LOG_FLAG_MODULE);
    EXPECT_EQ(lo_items[0].mo_hdr.mz_head, sizeof(s_p8_log_item_dat) + sizeof(uint16_t));
    EXPECT_EQ(lo_items[0].mo_hdr.mu_mod_id, reinterpret_cast<const s_p8_log_mod *>(lp_mod)->mu_id);
}

TEST_F(c_log_content_test, attrs_head_follows_the_trace_id)
{
    p8_attr_id li_attr = p8_attr_register("opt_u64", e_p8_attr_u64);
    ASSERT_TRUE(P8_IS_ATTR_VALID(li_attr));

    std::thread lo_thread(
        [li_attr]()
        {
            struct s_p8_attr_val lo_av = {};
            lo_av.m_id                 = li_attr;
            lo_av.mu_u64               = 99;
            p8_log_sent(e_p8_info0, nullptr, 5, 303, __FILE__, __FUNCTION__, 1, &lo_av, sizeof("%d") - 1, "%d", 7);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    const s_log_item &lr_item = lo_items[0].mo_hdr;
    EXPECT_EQ(lr_item.mu_flags, P8_LOG_FLAG_TRACE_ID | P8_LOG_FLAG_ATTRS);
    EXPECT_EQ(lr_item.mz_head, sizeof(s_p8_log_item_dat) + sizeof(uint64_t) + sizeof(uint16_t) + sizeof(uint8_t));
    EXPECT_EQ(lr_item.mu_trace_id, 5u);
    EXPECT_EQ(lr_item.mu_args_size, P8_SIZE_OF_ARG(uint32_t));
    EXPECT_EQ(lr_item.mu_attrs_count, 1u);

    size_t lz_off = lr_item.mu_args_size;
    EXPECT_EQ(read_val<p8_attr_id>(lo_items[0].mo_payload, lz_off, sizeof(p8_attr_id)), li_attr);
    EXPECT_EQ(read_val<uint64_t>(lo_items[0].mo_payload, lz_off, sizeof(uint64_t)), 99u);
    EXPECT_EQ(lr_item.mu_size, expected_item_size(lr_item.mz_head + lz_off));
}

TEST_F(c_log_content_test, skipped_attrs_keep_the_attrs_head_with_count_zero)
{
    std::thread lo_thread(
        []()
        {
            struct s_p8_attr_val lo_av = {};
            lo_av.m_id                 = static_cast<p8_attr_id>(-1); // invalid: serialize_attrs skips it
            p8_log_sent(e_p8_info0, nullptr, 0, 304, __FILE__, __FUNCTION__, 1, &lo_av, sizeof("%d") - 1, "%d", 7);
        });
    lo_thread.join();

    auto lo_items = parse_placed_items();
    ASSERT_EQ(lo_items.size(), 1u);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_flags, P8_LOG_FLAG_ATTRS);
    EXPECT_EQ(lo_items[0].mo_hdr.mu_args_size, P8_SIZE_OF_ARG(uint32_t));
    EXPECT_EQ(lo_items[0].mo_hdr.mu_attrs_count, 0u);
}
