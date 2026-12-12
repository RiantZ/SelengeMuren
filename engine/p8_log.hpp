#pragma once

#include "p8_tls_writer.hpp"
#include "p8_protocol.h"

#include "kit/spin_lock.hpp"

#include <unordered_map>

#define P8_LOG_MAX_ARGS         32 // Max count of log variable arguments
#define P8_LOG_MIN_BUFFER_SPACE 32 // Minimal remaining space in data buffer

struct s_p8_log_desc
{
    uint64_t      mu_hash;
    uint32_t      mu_index; // number the records carry, sent in s_p8_log_item_svc
    const char   *mp_format;
    const char   *mp_file;
    const char   *mp_function;
    uint32_t      mu_line;
    size_t        mz_args_count;
    size_t        mz_fixed_args_size;
    size_t        mz_str_args_count; // each takes a uint16_t length on the wire
    s_p8_log_varg ma_args[P8_LOG_MAX_ARGS];
};

// how send keys a call site; each log function fixes it at compile time
enum class e_p8_log_site_key
{
    e_by_file_address,
    e_by_file_text
};

// a call site in the thread's table: p8_log_sent keys it by the file address, p8_log_sent_emb by the file text
struct s_p8_log_site
{
    s_p8_log_desc *mp_desc;
    const char    *mp_file; // file address a p8_log_sent key was made from, checked on a hit; nullptr for _emb
    uint32_t       mu_line; // line the key was made from, checked on a hit
};

struct s_p8_log_mod
{
    const char *mp_name;
    uint16_t    mu_id;
    alignas(64) std::atomic<enum e_p8_level> mb_vervosity { e_p8_trace0 };
};

class cp8_log : public cp8_tls_writer
{

public:
    cp8_log();

    // iz_file_len is not read when te_site_key is e_by_file_address
    template <e_p8_log_site_key te_site_key>
    bool send(enum e_p8_level             ie_level,
              p_p8_module                 ip_module,
              uint64_t                    iu_trace_id,
              uint32_t                    iu_line,
              const char                 *ip_file,
              size_t                      iz_file_len,
              const char                 *ip_function,
              size_t                      iz_attrs,
              const struct s_p8_attr_val *ip_attrs,
              const char                 *ip_format,
              size_t                      iz_format_len,
              va_list                     io_args);

    static size_t parse_format_string(struct s_p8_log_varg *op_args, size_t iz_args_max, const char *ip_format);

private:
    kit::c_spin_lock                            mo_lock;
    std::unordered_map<uint64_t, s_p8_log_site> mo_site_map;
};
