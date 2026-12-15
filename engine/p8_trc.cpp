#include "p8_trc.hpp"
#include "p8_hash.hpp"
#include "p8_protocol.h"

#include "kit/time.hpp"

#include <cstring>

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
cp8_trc::cp8_trc()
    : cp8_tls_writer(&mo_lock)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t cp8_trc::begin(const char                 *ip_name,
                        uint32_t                    iu_line,
                        const char                 *ip_file,
                        size_t                      iz_file_len,
                        const char                 *ip_function,
                        size_t                      iz_attrs,
                        const struct s_p8_attr_val *ip_attrs)
{
    uint64_t lu_parent_id = P8_NO_PARENT_SPAN;
    uint64_t lu_span_id   = P8_INVALID_SPAN;

    if(mz_open_count < P8_TRC_OPEN_SPANS_IN_ARRAY) [[likely]]
    {
        if(0 != mz_open_count)
        {
            lu_parent_id = ma_open_spans[mz_open_count - 1];
        }
    }
    else if(0 != mo_deeper_spans.size())
    {
        lu_parent_id = mo_deeper_spans.back();
    }
    else
    {
        lu_parent_id = ma_open_spans[P8_TRC_OPEN_SPANS_IN_ARRAY - 1];
    }

    lu_span_id = write_begin(P8_TRC_ITEM_BEGIN,
                             lu_parent_id,
                             ip_name,
                             iu_line,
                             ip_file,
                             iz_file_len,
                             ip_function,
                             iz_attrs,
                             ip_attrs);

    if(P8_INVALID_SPAN != lu_span_id) [[likely]]
    {
        if(mz_open_count < P8_TRC_OPEN_SPANS_IN_ARRAY) [[likely]]
        {
            ma_open_spans[mz_open_count++] = lu_span_id;
        }
        else
        {
            mo_deeper_spans.push_last(lu_span_id);
        }
    }

    return lu_span_id;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t cp8_trc::begin_async(uint64_t                    iu_parent_id,
                              const char                 *ip_name,
                              uint32_t                    iu_line,
                              const char                 *ip_file,
                              size_t                      iz_file_len,
                              const char                 *ip_function,
                              size_t                      iz_attrs,
                              const struct s_p8_attr_val *ip_attrs)
{
    return write_begin(P8_TRC_ITEM_BEGIN_ASYNC,
                       iu_parent_id,
                       ip_name,
                       iu_line,
                       ip_file,
                       iz_file_len,
                       ip_function,
                       iz_attrs,
                       ip_attrs);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_trc::end(uint64_t iu_span_id)
{
    if(P8_INVALID_SPAN == iu_span_id || !mp_core) [[unlikely]]
    {
        return;
    }

    // an async span is never on the stack
    if(!P8_IS_ASYNC_SPAN(iu_span_id))
    {
        pop_span(iu_span_id);
    }
    write_end(iu_span_id);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_trc::pop_span(uint64_t iu_span_id)
{
    const size_t lz_deeper = mo_deeper_spans.size();
    auto         lo_it     = mo_deeper_spans.end();

    if(mz_open_count < P8_TRC_OPEN_SPANS_IN_ARRAY && 0 != mz_open_count
       && ma_open_spans[mz_open_count - 1] == iu_span_id) [[likely]]
    {
        --mz_open_count;
        return;
    }

    // spans opened inside this one missed their end and close with it; a span of another thread is not found
    // and leaves the stack as it is
    for(size_t lz_depth = 1; lz_depth <= lz_deeper; ++lz_depth)
    {
        --lo_it;
        if(*lo_it == iu_span_id)
        {
            for(; lz_depth > 0; --lz_depth)
            {
                mo_deeper_spans.pull_last();
            }
            return;
        }
    }

    for(size_t lz_count = mz_open_count; lz_count > 0; --lz_count)
    {
        if(ma_open_spans[lz_count - 1] == iu_span_id)
        {
            // every span in the list is inside this one
            if(0 != lz_deeper)
            {
                mo_deeper_spans.clear();
            }
            mz_open_count = lz_count - 1;
            return;
        }
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_trc::ensure_buffer(std::unique_lock<kit::c_spin_lock> &io_guard, size_t iz_needed)
{
    // a buffer without room for the record is parked; the worker drains it later via pull()
    if(mp_buffer && (mz_buf_max - mz_buf_used) < iz_needed) [[unlikely]]
    {
        mo_fragments.push_last(mp_buffer);
        mp_buffer   = nullptr;
        mz_buf_used = 0;
    }

    if(!mp_buffer) [[unlikely]]
    {
        // wait without the lock, so the worker can pull and recycle buffers meanwhile
        io_guard.unlock();
        uint8_t *lp_new = mp_core->acquire_buffer(true);
        io_guard.lock();

        if(!lp_new) [[unlikely]]
        {
            // acquire_buffer(true) returns nullptr only on shutdown
            return false;
        }

        mp_buffer                     = lp_new;
        s_p8_data_buf_hdr *lp_buf_hdr = reinterpret_cast<s_p8_data_buf_hdr *>(mp_buffer);
        lp_buf_hdr->mu_packet_type    = P8_PACKET_TRACES;
        lp_buf_hdr->mu_flags          = 0;
        lp_buf_hdr->mu_size           = static_cast<uint16_t>(sizeof(s_p8_data_buf_hdr));
        lp_buf_hdr->mu_thread_id      = mu_thread_id;
        lp_buf_hdr->mu_writer_id      = mu_writer_id;
        lp_buf_hdr->mu_buf_seq        = mu_buf_seq++;
        lp_buf_hdr->mu_base_ts        = get_ticks();

        mz_buf_used                   = sizeof(s_p8_data_buf_hdr);
    }

    return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
uint64_t cp8_trc::write_begin(uint8_t                     iu_type,
                              uint64_t                    iu_parent_id,
                              const char                 *ip_name,
                              uint32_t                    iu_line,
                              const char                 *ip_file,
                              size_t                      iz_file_len,
                              const char                 *ip_function,
                              size_t                      iz_attrs,
                              const struct s_p8_attr_val *ip_attrs)
{
    const char         *lp_file        = ip_file ? ip_file : "";
    size_t              lz_file_len    = ip_file ? iz_file_len : 0;
    uint64_t            lu_hash        = 0;
    uint32_t            lu_desc_index  = 0;
    uint64_t            lu_span_id     = 0;
    s_p8_trc_begin_dat *lp_hdr         = nullptr;
    uint8_t            *lp_dst         = nullptr;
    uint8_t            *lp_buf_end     = nullptr;
    size_t              lz_frag_commit = 0;
    s_p8_attrs_result   lo_attrs       = {};

    if(!mp_core) [[unlikely]]
    {
        return P8_INVALID_SPAN;
    }

    lu_hash = get_trc_site_hash(lp_file, lz_file_len, iu_line);
    if(auto lo_it = mo_descs.find(lu_hash); lo_it != mo_descs.end()) [[likely]]
    {
        lu_desc_index = lo_it->second;
    }
    else
    {
        // the core may wait here for a service buffer, so no span goes out before its descriptor
        if(!mp_core->resolve_trc_desc(lu_hash, lp_file, iu_line, ip_function, ip_name, lu_desc_index))
        {
            mu_dropped_traces.fetch_add(1, std::memory_order_relaxed);
            return P8_INVALID_SPAN;
        }
        mo_descs.emplace(lu_hash, lu_desc_index);
    }

    if(mu_next_span_id == mu_end_span_id) [[unlikely]]
    {
        mu_next_span_id = mp_core->reserve_span_ids();
        mu_end_span_id  = mu_next_span_id + P8_CORE_SPAN_ID_BLOCK;
    }
    lu_span_id = mu_next_span_id++;
    if(P8_TRC_ITEM_BEGIN_ASYNC == iu_type)
    {
        lu_span_id |= P8_ASYNC_SPAN_BIT;
    }

    std::unique_lock<kit::c_spin_lock> lo_guard(mo_lock);

    if(!ensure_buffer(lo_guard, sizeof(s_p8_trc_begin_dat))) [[unlikely]]
    {
        mu_dropped_traces.fetch_add(1, std::memory_order_relaxed);
        return P8_INVALID_SPAN;
    }

    // a rollback of this record (lbl_discard) restores this list length
    lz_frag_commit         = mo_fragments.size();

    lp_hdr                 = reinterpret_cast<s_p8_trc_begin_dat *>(mp_buffer + mz_buf_used);
    lp_hdr->mi_ts_delta    = get_ts_delta();
    lp_hdr->mu_span_id     = lu_span_id;
    lp_hdr->mu_size        = static_cast<uint16_t>(sizeof(s_p8_trc_begin_dat));
    lp_hdr->mu_type        = iu_type;
    lp_hdr->mu_attrs_count = 0;
    lp_hdr->mu_parent_id   = iu_parent_id;
    lp_hdr->mu_desc_index  = lu_desc_index;

    lp_dst                 = mp_buffer + mz_buf_used + sizeof(s_p8_trc_begin_dat);
    lp_buf_end             = mp_buffer + mz_buf_max;

    // attributes may continue in the next buffers, as in logs; a record that finds no buffer there is dropped
    if(ip_attrs && iz_attrs)
    {
        lo_attrs = serialize_attrs(lp_dst, lp_buf_end, sizeof(s_p8_trc_begin_dat), ip_attrs, iz_attrs);
        if(!lo_attrs.mb_done) [[unlikely]]
        {
            goto lbl_discard;
        }
    }

    // without gaps the write offset stays congruent to the record size, so padding the size to 4 also starts
    // the next record 4-aligned in its buffer, and the pad never crosses the buffer end
    {
        size_t lz_size          = sizeof(s_p8_trc_begin_dat) + lo_attrs.mz_bytes;
        size_t lz_pad           = ((lz_size + 3u) & ~static_cast<size_t>(3u)) - lz_size;
        lp_dst                 += lz_pad;
        lp_hdr->mu_attrs_count  = lo_attrs.mu_count;
        lp_hdr->mu_size         = static_cast<uint16_t>(lz_size + lz_pad);
    }

    mz_buf_used                                               = static_cast<size_t>(lp_dst - mp_buffer);
    reinterpret_cast<s_p8_data_buf_hdr *>(mp_buffer)->mu_size = static_cast<uint16_t>(mz_buf_used);

    return lu_span_id;

lbl_discard:
    // rotate_fragment_buffer failed: give back the buffers taken only for this record, with their numbers, as the
    // server never saw them
    while(mo_fragments.size() > lz_frag_commit + 1)
    {
        mp_core->release_buffer(mo_fragments.pull_last());
        --mu_buf_seq;
    }

    // the record began in this buffer at lp_hdr; cut the buffer there and the earlier records stay
    mp_buffer   = mo_fragments.pull_last();
    mz_buf_used = static_cast<size_t>(reinterpret_cast<uint8_t *>(lp_hdr) - mp_buffer);
    if(sizeof(s_p8_data_buf_hdr) == mz_buf_used) [[unlikely]]
    {
        // taken for this record alone
        mp_core->release_buffer(mp_buffer);
        mp_buffer   = nullptr;
        mz_buf_used = 0;
        --mu_buf_seq;
    }
    else
    {
        s_p8_data_buf_hdr *lp_buf_hdr = reinterpret_cast<s_p8_data_buf_hdr *>(mp_buffer);
        lp_buf_hdr->mu_flags          = static_cast<uint8_t>(lp_buf_hdr->mu_flags & ~P8_DATA_FLAG_FRAGMENT);
        lp_buf_hdr->mu_size           = static_cast<uint16_t>(mz_buf_used);
    }
    mu_dropped_traces.fetch_add(1, std::memory_order_relaxed);

    return P8_INVALID_SPAN;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_trc::write_end(uint64_t iu_span_id)
{
    std::unique_lock<kit::c_spin_lock> lo_guard(mo_lock);

    if(!ensure_buffer(lo_guard, sizeof(s_p8_trc_end_dat))) [[unlikely]]
    {
        mu_dropped_traces.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    s_p8_trc_end_dat *lp_rec  = reinterpret_cast<s_p8_trc_end_dat *>(mp_buffer + mz_buf_used);
    lp_rec->mi_ts_delta       = get_ts_delta();
    lp_rec->mu_span_id        = iu_span_id;
    lp_rec->mu_size           = static_cast<uint16_t>(sizeof(s_p8_trc_end_dat));
    lp_rec->mu_type           = P8_TRC_ITEM_END;
    lp_rec->mu_padding        = 0;

    mz_buf_used              += sizeof(s_p8_trc_end_dat);
    reinterpret_cast<s_p8_data_buf_hdr *>(mp_buffer)->mu_size = static_cast<uint16_t>(mz_buf_used);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// one writer per thread serves every trace function, so begin and end share its stack of open spans
static cp8_trc &get_tls_trc()
{
    thread_local cp8_trc lo_tls_trc;
    return lo_tls_trc;
}

extern "C"
{
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    uint64_t p8_trc_begin(const char                 *ip_name,
                          uint32_t                    iu_line,
                          const char                 *ip_file,
                          size_t                      iz_file_len,
                          const char                 *ip_function,
                          size_t                      iz_attrs,
                          const struct s_p8_attr_val *ip_attrs)
    {
        return get_tls_trc().begin(ip_name, iu_line, ip_file, iz_file_len, ip_function, iz_attrs, ip_attrs);
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    uint64_t p8_trc_begin_async(uint64_t                    iu_parent_id,
                                const char                 *ip_name,
                                uint32_t                    iu_line,
                                const char                 *ip_file,
                                size_t                      iz_file_len,
                                const char                 *ip_function,
                                size_t                      iz_attrs,
                                const struct s_p8_attr_val *ip_attrs)
    {
        return get_tls_trc()
            .begin_async(iu_parent_id, ip_name, iu_line, ip_file, iz_file_len, ip_function, iz_attrs, ip_attrs);
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    void p8_trc_end(uint64_t iu_span_id)
    {
        // a failed begin; checked first, so a thread that never traced gets no writer for it
        if(P8_INVALID_SPAN != iu_span_id) [[likely]]
        {
            get_tls_trc().end(iu_span_id);
        }
    }

} // extern "C"
