#pragma once

#include "p8_tls_writer.hpp"

#include "kit/list.hpp"
#include "kit/spin_lock.hpp"

#include <mutex>
#include <unordered_map>

// open spans of p8_trc_begin the writer keeps in its array; deeper ones go to a list
#define P8_TRC_OPEN_SPANS_IN_ARRAY 64

class cp8_trc : public cp8_tls_writer
{
public:
    cp8_trc();

    uint64_t begin(const char                 *ip_name,
                   uint32_t                    iu_line,
                   const char                 *ip_file,
                   size_t                      iz_file_len,
                   const char                 *ip_function,
                   size_t                      iz_attrs,
                   const struct s_p8_attr_val *ip_attrs);

    uint64_t begin_async(uint64_t                    iu_parent_id,
                         const char                 *ip_name,
                         uint32_t                    iu_line,
                         const char                 *ip_file,
                         size_t                      iz_file_len,
                         const char                 *ip_function,
                         size_t                      iz_attrs,
                         const struct s_p8_attr_val *ip_attrs);

    void end(uint64_t iu_span_id);

private:
    uint64_t write_begin(uint8_t                     iu_type,
                         uint64_t                    iu_parent_id,
                         const char                 *ip_name,
                         uint32_t                    iu_line,
                         const char                 *ip_file,
                         size_t                      iz_file_len,
                         const char                 *ip_function,
                         size_t                      iz_attrs,
                         const struct s_p8_attr_val *ip_attrs);

    void write_end(uint64_t iu_span_id);

    // a buffer with iz_needed free bytes; may unlock io_guard while it waits for one
    bool ensure_buffer(std::unique_lock<kit::c_spin_lock> &io_guard, size_t iz_needed);

    void pop_span(uint64_t iu_span_id);

    // the open spans of p8_trc_begin fill ma_open_spans first; mo_deeper_spans gets spans only while the array is
    // full, so it is empty whenever the array has room
    kit::c_spin_lock                       mo_lock;
    std::unordered_map<uint64_t, uint32_t> mo_descs;            // call sites the core has serialized: their numbers
    kit::c_lst<uint64_t>                   mo_deeper_spans;     // open spans past a full ma_open_spans, innermost last
    uint64_t                               mu_next_span_id = 0; // next free ID of the reserved block
    uint64_t                               mu_end_span_id  = 0; // first ID after the reserved block
    size_t                                 mz_open_count   = 0; // spans in ma_open_spans
    uint64_t ma_open_spans[P8_TRC_OPEN_SPANS_IN_ARRAY]     = {}; // open spans of p8_trc_begin, innermost last
};
