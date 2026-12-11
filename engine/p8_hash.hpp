#pragma once

#define XXH_INLINE_ALL
#include "xxhash.h"

#include <stddef.h>
#include <stdint.h>

/// @brief Hash of a log call site by its text: the format and the file, both seeded by the line
/// @param ip_file       [in] source code file name
/// @param iz_file_len   [in] length of ip_file in bytes
/// @param iu_line       [in] source code line index
/// @param ip_format     [in] format string
/// @param iz_format_len [in] length of ip_format in bytes
/// @return the hash; the file part is rotated, so the same text as file and format does not cancel out
inline uint64_t get_log_site_hash(const char *ip_file,
                                  size_t      iz_file_len,
                                  uint32_t    iu_line,
                                  const char *ip_format,
                                  size_t      iz_format_len)
{
    const uint64_t lu_file_hash = XXH3_64bits_withSeed(ip_file, iz_file_len, iu_line);
    return XXH3_64bits_withSeed(ip_format, iz_format_len, iu_line) ^ ((lu_file_hash << 1) | (lu_file_hash >> 63));
}

/// @brief Hash of a span call site by its text: the file, seeded by the line; one span per line keeps the name out
/// @param ip_file     [in] source code file name
/// @param iz_file_len [in] length of ip_file in bytes
/// @param iu_line     [in] source code line index
/// @return the hash
inline uint64_t get_trc_site_hash(const char *ip_file, size_t iz_file_len, uint32_t iu_line)
{
    return XXH3_64bits_withSeed(ip_file, iz_file_len, iu_line);
}
