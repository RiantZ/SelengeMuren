# Сжатие zstd в файловом sink: план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Цель:** опционально сжимать `.p8dat` файлового sink через zstd (уровень 3 по умолчанию) в worker-нити.

**Архитектура:** модуль `cp8_zstd_stream` (`engine/p8_zstd.{hpp,cpp}`) прячет zstd: один `ZSTD_CCtx`, входные
iovec без копии, выходной буфер 1 МБ. `cp8_sink_file` при `"Compression": "zstd"` отдаёт ему iovec данных вместо
`write_v`. Ядро и `cp8_sink_iface` не меняются. Дизайн: `doc/zstd_compression_design.md`.

**Технологии:** C++20, zstd v1.5.7 (FetchContent, `build/cmake`), GoogleTest, nlohmann_json.

> **После реализации (2026-11-10):** план выполнен, затем изменён по замеру (`doc/zstd_compression_design.md`):
> многопоточный zstd (`ZSTD_MULTITHREAD_SUPPORT ON`, `open(file, level, threads)`, задача 1 МБ), ключ
> `"CompressionThreads"` (0..64, по умолчанию 4), flush zstd по правилу 16 МБ / 1 с (`flush_zstd_if_due`),
> разбор целых ключей — `read_int_key`. Код ниже — первая версия; актуальный — в репозитории.

## Общие ограничения

- CMake-опция `P8_ENABLE_ZSTD`, OFF по умолчанию; OFF — zstd не скачивается и не линкуется.
- zstd: v1.5.7, только `libzstd_static`, без программ, тестов, многопоточности, legacy, dictbuilder; `-w` (`/w`).
- Ключи: `"FileBin": { "Compression": "zstd" | "none", "CompressionLevel": 1..19 }`, уровень по умолчанию 3.
- Файл данных со сжатием: `<base>.p8dat.zst`, один zstd-кадр, внутри байт в байт `.p8dat`; `.p8svc` без сжатия.
- Память zstd и выходной буфер 1 МБ — сверх `max_memory_size`.
- Стиль: `doc/code_style.md` (префиксы, разделитель из 120 `/` перед каждым определением функции), формат —
  `scripts/code_format.py`. Коммиты делает пользователь, в плане их нет.
- Сборка с локальным kit: пресеты `*-local-kit` из `CMakeUserPresets.json`.

## Файлы

- Изменить: `CMakeLists.txt` — опция `P8_ENABLE_ZSTD`.
- Изменить: `dep/CMakeLists.txt` — zstd и цель `p8::zstd`.
- Изменить: `CMakePresets.json` — `P8_ENABLE_ZSTD` в `*-competitors`.
- Создать: `engine/p8_zstd.hpp`, `engine/p8_zstd.cpp` — `cp8_zstd_stream`.
- Изменить: `engine/CMakeLists.txt` — новые файлы, линк `p8::zstd`.
- Изменить: `engine/p8_config_keys.hpp` — ключи сжатия.
- Изменить: `engine/p8_sink_file.hpp`, `engine/p8_sink_file.cpp` — сжатие данных.
- Создать: `tests/regression/p8_zstd_test.cpp`, `tests/regression/p8_sink_file_zstd_test.cpp`.
- Изменить: `tests/regression/CMakeLists.txt`.
- Изменить: `tests/competitors/p8/CMakeLists.txt`, `tests/competitors/p8/p8_logs_bench.cpp`,
  `tests/competitors/README.md`, `doc/config_example.json`.

Команды сборки (рабочий каталог — корень репозитория):

```bash
# регрессия без zstd (как сейчас)
cmake --preset macos-local-kit && cmake --build _Build_mac -j && (cd _Build_mac && ctest)
# регрессия с zstd
cmake --preset macos-local-kit -B _Build_mac_zstd -DP8_ENABLE_ZSTD=ON && cmake --build _Build_mac_zstd -j && (cd _Build_mac_zstd && ctest)
# бенчи
cmake --preset macos-competitors-local-kit && cmake --build _Build_mac_competitors -j
```

---

### Задача 1: зависимость zstd и опция сборки

**Файлы:** `CMakeLists.txt`, `dep/CMakeLists.txt`, `CMakePresets.json`.

**Интерфейсы:**
- Даёт: INTERFACE-цель `p8::zstd`, всегда существует; при `P8_ENABLE_ZSTD=ON` линкует `libzstd_static` и задаёт
  определение `P8_ENABLE_ZSTD` всем, кто её линкует.

- [ ] **Шаг 1: опция в `CMakeLists.txt`** сразу после `option(P8_ENABLE_TRACY ...)`:

```cmake
# zstd compression of the file.bin sink data. OFF by default: zstd is not fetched, compiled or linked.
option(P8_ENABLE_ZSTD "Enable zstd compression of the file.bin sink" OFF)
```

- [ ] **Шаг 2: zstd в `dep/CMakeLists.txt`** перед блоком `if(NOT IS_SYMLINK "${CMAKE_CURRENT_SOURCE_DIR}/kit")`:

```cmake
# zstd -- optional compression of the file.bin sink, controlled by P8_ENABLE_ZSTD (OFF by default).
# p8_zstd always exists; when OFF it is empty and zstd is not fetched, compiled or linked.
add_library(p8_zstd INTERFACE)
add_library(p8::zstd ALIAS p8_zstd)

if(P8_ENABLE_ZSTD)
    set(ZSTD_BUILD_PROGRAMS      OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS         OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED        OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC        ON  CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_DICTBUILDER   OFF CACHE BOOL "" FORCE)
    set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
    set(ZSTD_LEGACY_SUPPORT      OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        zstd
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG        v1.5.7
        SOURCE_SUBDIR  build/cmake
        SYSTEM
    )
    FetchContent_MakeAvailable(zstd)

    # third-party sources: no -Wall -Werror (or /W4 /WX) from the project
    if(MSVC)
        target_compile_options(libzstd_static PRIVATE /w)
    else()
        target_compile_options(libzstd_static PRIVATE -w)
    endif()

    target_link_libraries(p8_zstd INTERFACE libzstd_static)
    target_compile_definitions(p8_zstd INTERFACE P8_ENABLE_ZSTD)
    message(STATUS "p8: zstd compression ENABLED (v1.5.7)")
else()
    message(STATUS "p8: zstd compression disabled (default)")
endif()
```

- [ ] **Шаг 3: пресеты.** В `CMakePresets.json` в `cacheVariables` обоих `macos-competitors` и `linux-competitors`
  добавить `"P8_ENABLE_ZSTD": "ON"`.

- [ ] **Шаг 4: проверка.**
  Run: `cmake --preset macos-local-kit -B _Build_mac_zstd -DP8_ENABLE_ZSTD=ON 2>&1 | grep "p8: zstd"`
  Expected: `p8: zstd compression ENABLED (v1.5.7)`.
  Run: `cmake --build _Build_mac_zstd --target libzstd_static -j`
  Expected: сборка без ошибок.
  Run: `cmake --preset macos-local-kit 2>&1 | grep "p8: zstd"`
  Expected: `p8: zstd compression disabled (default)`.

### Задача 2: модуль `cp8_zstd_stream`

**Файлы:** создать `engine/p8_zstd.hpp`, `engine/p8_zstd.cpp`, `tests/regression/p8_zstd_test.cpp`;
изменить `engine/CMakeLists.txt`, `tests/regression/CMakeLists.txt`.

**Интерфейсы:**
- Использует: `p8::zstd` (задача 1), `kit::c_file`, `kit::s_iovec` (`kit/file.hpp`).
- Даёт (задаче 3):

```cpp
class cp8_zstd_stream
{
public:
    static constexpr size_t mz_out_size = 1024 * 1024;
    bool     open(kit::c_file *ip_file, int ii_level); // false: no zstd in the build or zstd failed
    bool     write(const kit::s_iovec *ip_iov, size_t iz_count);
    bool     flush();
    bool     end();
    void     close();
    bool     is_open() const;
    uint64_t get_bytes_out() const; // compressed bytes the file got
};
```

- [ ] **Шаг 1: тест `tests/regression/p8_zstd_test.cpp`**

```cpp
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

#if defined(P8_ENABLE_ZSTD)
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
    const auto                 lo_path = make_scratch_file();
    const std::vector<uint8_t> lo_a(5000, 'a');
    const auto                 lo_b = make_noise(3 * cp8_zstd_stream::mz_out_size, 7);

    kit::c_file lo_file;
    ASSERT_TRUE(lo_file.open(lo_path, kit::e_fom_create_new, kit::e_ff_write));

    cp8_zstd_stream lo_stream;
    ASSERT_TRUE(lo_stream.open(&lo_file, 3));
    const kit::s_iovec la_iov[2] = {
        { const_cast<uint8_t *>(lo_a.data()), lo_a.size() },
        { const_cast<uint8_t *>(lo_b.data()), lo_b.size() },
    };
    ASSERT_TRUE(lo_stream.write(la_iov, 2));
    ASSERT_TRUE(lo_stream.end());
    const uint64_t lu_out = lo_stream.get_bytes_out();
    lo_stream.close();
    lo_file.close(true);

    EXPECT_EQ(lu_out, std::filesystem::file_size(lo_path));

    bool       lb_complete = false;
    const auto lo_plain    = decompress(read_file_bytes(lo_path), lb_complete);
    EXPECT_TRUE(lb_complete);

    std::vector<uint8_t> lo_expected = lo_a;
    lo_expected.insert(lo_expected.end(), lo_b.begin(), lo_b.end());
    EXPECT_EQ(lo_plain, lo_expected);

    std::filesystem::remove_all(lo_path.parent_path());
}

TEST(c_p8_zstd_test, flush_makes_written_data_readable)
{
    const auto                 lo_path = make_scratch_file();
    const std::vector<uint8_t> lo_a(100'000, 'x');

    kit::c_file lo_file;
    ASSERT_TRUE(lo_file.open(lo_path, kit::e_fom_create_new, kit::e_ff_write));

    cp8_zstd_stream lo_stream;
    ASSERT_TRUE(lo_stream.open(&lo_file, 3));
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
    ASSERT_TRUE(lo_stream.open(&lo_file, 1));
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
    EXPECT_FALSE(lo_stream.open(&lo_file, 3));
    EXPECT_FALSE(lo_stream.is_open());

    lo_file.close(false);
    std::filesystem::remove_all(lo_path.parent_path());
}
#endif
```

- [ ] **Шаг 2: подключить тест.** В `tests/regression/CMakeLists.txt` добавить `p8_zstd_test.cpp` в список
  `add_executable(${PROJECT_NAME} ...)` и `p8::zstd` в `target_link_libraries(${PROJECT_NAME} ...)`.

- [ ] **Шаг 3: убедиться, что тест не собирается.**
  Run: `cmake --build _Build_mac_zstd -j 2>&1 | grep -m1 error`
  Expected: `fatal error: 'p8_zstd.hpp' file not found`.

- [ ] **Шаг 4: `engine/p8_zstd.hpp`**

```cpp
#pragma once

#include "kit/file.hpp"

#include <cstddef>
#include <cstdint>

struct ZSTD_CCtx_s;

// One zstd frame written into a file. Used by the single worker thread, not thread-safe.
// A build without P8_ENABLE_ZSTD keeps the class, open() fails.
class cp8_zstd_stream
{
public:
    static constexpr size_t mz_out_size = 1024 * 1024; // compressed bytes collected before one file write

    cp8_zstd_stream() = default;
    ~cp8_zstd_stream();

    // starts a frame into ip_file at compression level ii_level; the file stays owned by the caller
    bool     open(kit::c_file *ip_file, int ii_level);
    // compresses every entry; output goes to the file when the buffer is full
    bool     write(const kit::s_iovec *ip_iov, size_t iz_count);
    // everything written so far reaches the file and can be decoded
    bool     flush();
    // closes the frame
    bool     end();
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
```

- [ ] **Шаг 5: `engine/p8_zstd.cpp`**

```cpp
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
bool cp8_zstd_stream::open(kit::c_file *ip_file, int ii_level)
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

        // not done: the output buffer is full
        if(!write_out())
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

#else // P8_ENABLE_ZSTD

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_zstd_stream::open(kit::c_file *ip_file, int ii_level)
{
    (void)ip_file;
    (void)ii_level;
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
```

- [ ] **Шаг 6: `engine/CMakeLists.txt`.** Добавить `p8_zstd.hpp` и `p8_zstd.cpp` в `add_library(p8 STATIC ...)`
  после `p8_sink_file.cpp`; в `target_link_libraries(p8 PRIVATE ...)` добавить `p8::zstd`.

- [ ] **Шаг 7: тесты проходят в обеих сборках.**
  Run: `cmake --build _Build_mac_zstd -j && _Build_mac_zstd/tests/regression/P8_RegressionTests --gtest_filter='c_p8_zstd_test.*'`
  Expected: 3 теста PASSED.
  Run: `cmake --build _Build_mac -j && _Build_mac/tests/regression/P8_RegressionTests --gtest_filter='c_p8_zstd_test.*'`
  Expected: 1 тест PASSED (`open_fails_without_zstd_build`).

### Задача 3: сжатие в `cp8_sink_file`

**Файлы:** изменить `engine/p8_config_keys.hpp`, `engine/p8_sink_file.hpp`, `engine/p8_sink_file.cpp`,
`tests/regression/CMakeLists.txt`, `doc/config_example.json`; создать `tests/regression/p8_sink_file_zstd_test.cpp`.

**Интерфейсы:**
- Использует: `cp8_zstd_stream` (задача 2).
- Даёт: ключи `P8_CFG_KEY_FILE_COMPRESSION`, `P8_CFG_KEY_FILE_COMPRESSION_LEVEL`, `P8_CFG_VAL_COMPRESSION_NONE`,
  `P8_CFG_VAL_COMPRESSION_ZSTD`; файл `<base>.p8dat.zst` при сжатии.

- [ ] **Шаг 1: ключи в `engine/p8_config_keys.hpp`** после `P8_CFG_KEY_FILE_OUT_DIR`:

```cpp
#define P8_CFG_KEY_FILE_COMPRESSION       "Compression"
#define P8_CFG_KEY_FILE_COMPRESSION_LEVEL "CompressionLevel"

/// Recognized values for the "Compression" key.
#define P8_CFG_VAL_COMPRESSION_NONE       "none"
#define P8_CFG_VAL_COMPRESSION_ZSTD       "zstd"
```

- [ ] **Шаг 2: тест `tests/regression/p8_sink_file_zstd_test.cpp`**

```cpp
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
std::vector<uint8_t> read_file_bytes(const std::filesystem::path &ir_path)
{
    std::ifstream lo_in(ir_path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(lo_in)), std::istreambuf_iterator<char>());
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
// ir_batches through a plain and a zstd sink: the unpacked zstd file equals the plain one
void check_zstd_equals_plain(const std::filesystem::path &ir_dir, const std::vector<h_batch> &ir_batches)
{
    cp8_sink_file lo_plain(make_config(ir_dir / "plain", nullptr));
    cp8_sink_file lo_zstd(make_config(ir_dir / "zstd", P8_CFG_VAL_COMPRESSION_ZSTD));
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
    check_zstd_equals_plain(mo_tmp_dir, lo_batches);
}

TEST_F(c_p8_sink_file_zstd_test, zstd_batch_over_iov_max_and_output_over_buffer)
{
    // 2000 buffers > mz_max_iov (1024); about 2 MB of noise > the 1 MB output buffer
    check_zstd_equals_plain(mo_tmp_dir, { make_batch_buffers(2000, 1024, true, 42) });
}

TEST_F(c_p8_sink_file_zstd_test, zstd_flush_without_close_keeps_data_readable)
{
    const std::vector<h_batch> lo_batches = { make_batch_buffers(8, 256, false, 3) };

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

TEST_F(c_p8_sink_file_zstd_test, zstd_write_after_close_counts_as_dropped)
{
    cp8_sink_file lo_sink(make_config(mo_tmp_dir, P8_CFG_VAL_COMPRESSION_ZSTD));
    ASSERT_TRUE(lo_sink.open());
    lo_sink.close();

    const h_batch         lo_batch = make_batch_buffers(1, 16, false, 1);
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
```

- [ ] **Шаг 3: подключить тест** — `p8_sink_file_zstd_test.cpp` в список `add_executable` в
  `tests/regression/CMakeLists.txt`.

- [ ] **Шаг 4: убедиться, что тесты падают.**
  Run: `cmake --build _Build_mac_zstd -j && _Build_mac_zstd/tests/regression/P8_RegressionTests --gtest_filter='c_p8_sink_file_zstd_test.*'`
  Expected: FAILED — `unknown_compression_fails_open`, оба теста уровня, все `zstd_*` (sink ещё пишет `.p8dat`).

- [ ] **Шаг 5: `engine/p8_sink_file.hpp`.** Подключить `#include "p8_zstd.hpp"` после `#include "p8_sink.hpp"`.
  Комментарий класса: `*.p8dat` заменить на `*.p8dat, or *.p8dat.zst with "Compression": "zstd"` и дописать строку
  `// "Compression" / "CompressionLevel" turn on zstd for the data file (P8_ENABLE_ZSTD builds).`
  В `private:` после `drop_batch`:

```cpp
    // Feeds the data entries to the zstd stream; the counters see the compressed bytes. Returns false on error.
    bool write_compressed(const kit::s_iovec *ip_iov, size_t iz_count, size_t iz_total_size);

    // Stops compression after an error, logged once: later data counts as dropped.
    void set_zstd_broken(const char *ip_reason);

    static constexpr int mi_zstd_min_level     = 1;
    static constexpr int mi_zstd_max_level     = 19;
    static constexpr int mi_zstd_default_level = 3;
```

  и после `kit::c_file mo_data_file;`:

```cpp
    bool            mb_compress    = false; // "Compression": "zstd" in a build with zstd
    bool            mb_zstd_broken = false; // a zstd or write error: the rest of the data is dropped
    int             mi_zstd_level  = mi_zstd_default_level;
    cp8_zstd_stream mo_zstd;
```

- [ ] **Шаг 6: разбор конфига в конструкторе `cp8_sink_file`** (`engine/p8_sink_file.cpp`), между проверкой пустого
  `OutDir` и `mo_out_dir = ls_out_dir;`:

```cpp
    if(lo_file_bin.contains(P8_CFG_KEY_FILE_COMPRESSION))
    {
        const auto       &lo_comp = lo_file_bin[P8_CFG_KEY_FILE_COMPRESSION];
        const std::string ls_comp = lo_comp.is_string() ? lo_comp.get<std::string>() : std::string();
        if(ls_comp == P8_CFG_VAL_COMPRESSION_ZSTD)
        {
            mb_compress = true;
        }
        else if(ls_comp != P8_CFG_VAL_COMPRESSION_NONE)
        {
            std::fprintf(stderr,
                         "cp8_sink_file: \"%s\" must be \"%s\" or \"%s\"\n",
                         P8_CFG_KEY_FILE_COMPRESSION,
                         P8_CFG_VAL_COMPRESSION_NONE,
                         P8_CFG_VAL_COMPRESSION_ZSTD);
            return;
        }
    }

    if(lo_file_bin.contains(P8_CFG_KEY_FILE_COMPRESSION_LEVEL))
    {
        const auto &lo_level = lo_file_bin[P8_CFG_KEY_FILE_COMPRESSION_LEVEL];
        if(!lo_level.is_number_integer() || (lo_level.get<int64_t>() < mi_zstd_min_level)
           || (lo_level.get<int64_t>() > mi_zstd_max_level))
        {
            std::fprintf(stderr,
                         "cp8_sink_file: \"%s\" must be an integer from %d to %d\n",
                         P8_CFG_KEY_FILE_COMPRESSION_LEVEL,
                         mi_zstd_min_level,
                         mi_zstd_max_level);
            return;
        }
        mi_zstd_level = static_cast<int>(lo_level.get<int64_t>());
    }

#if !defined(P8_ENABLE_ZSTD)
    if(mb_compress)
    {
        std::fprintf(stderr, "cp8_sink_file: built without zstd (P8_ENABLE_ZSTD), the data file is not compressed\n");
        mb_compress = false;
    }
#endif
```

- [ ] **Шаг 7: `open()`.** Имя файла данных:

```cpp
    const std::filesystem::path lo_data_path = lo_run_dir / (ls_base + (mb_compress ? ".p8dat.zst" : ".p8dat"));
```

  после успешного `mo_data_file.open(...)`, перед `return true;`:

```cpp
    mb_zstd_broken = false;
    if(mb_compress && !mo_zstd.open(&mo_data_file, mi_zstd_level))
    {
        std::fprintf(stderr, "cp8_sink_file::open: failed to start the zstd stream\n");
        mo_data_file.close(false);
        mo_svc_file.close(false);
        return false;
    }
```

- [ ] **Шаг 8: запись данных.** В `write_hello` последнюю строку заменить на

```cpp
    return mb_compress ? write_compressed(&lo_iov, 1, sizeof(ir_hdr))
                       : write_entries(mo_data_file, &lo_iov, 1, sizeof(ir_hdr));
```

  В `write_data` последнюю строку заменить на

```cpp
    return mb_compress ? write_compressed(mp_iov, lz_count, lz_total)
                       : write_entries(mo_data_file, mp_iov, lz_count, lz_total);
```

  Новые методы после `drop_batch`:

```cpp
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
void cp8_sink_file::set_zstd_broken(const char *ip_reason)
{
    mb_zstd_broken = true;
    if(mu_write_errors.fetch_add(1) == 0)
    {
        std::fprintf(stderr, "cp8_sink_file: %s, the rest of the data is dropped\n", ip_reason);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
bool cp8_sink_file::write_compressed(const kit::s_iovec *ip_iov, size_t iz_count, size_t iz_total_size)
{
    if(iz_total_size == 0)
    {
        return true;
    }

    if(!mo_data_file.is_open() || !mo_zstd.is_open())
    {
        return drop_batch(iz_total_size, "write attempted while sink is not open");
    }

    if(mb_zstd_broken)
    {
        mu_bytes_dropped += iz_total_size;
        return false;
    }

    const uint64_t lu_before  = mo_zstd.get_bytes_out();
    const bool     lb_ok      = mo_zstd.write(ip_iov, iz_count);
    mu_bytes_written         += mo_zstd.get_bytes_out() - lu_before;

    if(!lb_ok)
    {
        mu_bytes_dropped += iz_total_size;
        set_zstd_broken("zstd compression or write failed");
    }
    return lb_ok;
}
```

- [ ] **Шаг 9: `flush()` и `close()`.** В начало `flush()`:

```cpp
    if(mb_compress && !mb_zstd_broken && mo_zstd.is_open())
    {
        const uint64_t lu_before  = mo_zstd.get_bytes_out();
        const bool     lb_ok      = mo_zstd.flush();
        mu_bytes_written         += mo_zstd.get_bytes_out() - lu_before;
        if(!lb_ok)
        {
            set_zstd_broken("zstd flush failed");
        }
    }
```

  В начало `close()`:

```cpp
    if(mb_compress && !mb_zstd_broken && mo_zstd.is_open())
    {
        const uint64_t lu_before  = mo_zstd.get_bytes_out();
        const bool     lb_ok      = mo_zstd.end();
        mu_bytes_written         += mo_zstd.get_bytes_out() - lu_before;
        if(!lb_ok)
        {
            set_zstd_broken("zstd frame end failed");
        }
    }
    mo_zstd.close();
```

- [ ] **Шаг 10: `doc/config_example.json`.** В секцию `"FileBin"` после `"OutDir"`:

```json
        //Compression of the data file (*.p8dat -> *.p8dat.zst), needs a build with P8_ENABLE_ZSTD:
        //* none - default
        //* zstd - one zstd frame, `zstd -d` gives the plain *.p8dat
        "Compression": "none",
        //zstd level 1..19, default 3
        "CompressionLevel": 3,
```

- [ ] **Шаг 11: все тесты проходят в обеих сборках.**
  Run: `cmake --build _Build_mac_zstd -j && (cd _Build_mac_zstd && ctest --output-on-failure)`
  Expected: `100% tests passed`.
  Run: `cmake --build _Build_mac -j && (cd _Build_mac && ctest --output-on-failure)`
  Expected: `100% tests passed`.

### Задача 4: бенч `competitors_p8_zstd_logs`

**Файлы:** изменить `tests/competitors/p8/CMakeLists.txt`, `tests/competitors/p8/p8_logs_bench.cpp`,
`tests/competitors/README.md`.

**Интерфейсы:**
- Использует: ключи сжатия (задача 3), `p8::zstd`.
- Даёт: бинарник `competitors_p8_zstd_logs`, вывод в `<root>/p8_zstd`.

- [ ] **Шаг 1: `tests/competitors/p8/CMakeLists.txt`** целиком:

```cmake
function(add_p8_logs_bench it_name)
    add_executable(${it_name} p8_logs_bench.cpp)
    target_include_directories(${it_name} PRIVATE ${P8_API})
    # p8::zstd: the reader decodes .p8dat.zst
    target_link_libraries(${it_name} PRIVATE competitors_common p8 kit::kit p8::zstd)
    set_ide_folder(${it_name})
    install(TARGETS ${it_name} DESTINATION bin)
endfunction()

add_p8_logs_bench(competitors_p8_logs)

if(P8_ENABLE_ZSTD)
    add_p8_logs_bench(competitors_p8_zstd_logs)
    target_compile_definitions(competitors_p8_zstd_logs PRIVATE BENCH_P8_ZSTD)
endif()
```

- [ ] **Шаг 2: `p8_logs_bench.cpp` — имя и конфиг.** Заменить `static const char *gp_lib_name = "p8";` на

```cpp
#if defined(BENCH_P8_ZSTD)
static const char *gp_lib_name    = "p8_zstd";
static const char *gp_compression = R"(, "Compression": "zstd", "CompressionLevel": 3)";
#else
static const char *gp_lib_name    = "p8";
static const char *gp_compression = "";
#endif
```

  в `main` строку конфига:

```cpp
    const std::string ls_config = R"({ "max_memory_size": ")" + ls_memory + R"(", "initial_memory_size": ")" + ls_memory
                                  + R"(", "sink": "file.bin", "FileBin": { "OutDir": ")" + lo_out_dir.generic_string()
                                  + R"(")" + gp_compression + R"( } })";
```

  и комментарий в начале файла: `// p8 logs into the file.bin sink (zstd-compressed with BENCH_P8_ZSTD); p8_release()
  drains every buffer and syncs the files.`

- [ ] **Шаг 3: чтение `.p8dat` и `.p8dat.zst`.** Добавить `#include <algorithm>` и

```cpp
#if defined(P8_ENABLE_ZSTD)
    #include <zstd.h>
#endif
```

  Заменить `find_data_file` и `read_exact` на:

```cpp
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
static std::filesystem::path find_data_file(const std::filesystem::path &ir_dir)
{
    for(const auto &lo_entry : std::filesystem::recursive_directory_iterator(ir_dir))
    {
        const std::string ls_name = lo_entry.path().filename().string();
        if(ls_name.ends_with(".p8dat") || ls_name.ends_with(".p8dat.zst"))
        {
            return lo_entry.path();
        }
    }
    return std::filesystem::path();
}

// the data file as a byte stream: as is, or through the zstd decoder for .p8dat.zst
class c_data_reader
{
    std::ifstream mo_in;
    bool          mb_zstd   = false;
    bool          mb_failed = false;
#if defined(P8_ENABLE_ZSTD)
    ZSTD_DCtx           *mp_dctx     = nullptr;
    std::vector<uint8_t> mo_src      = std::vector<uint8_t>(ZSTD_DStreamInSize());
    std::vector<uint8_t> mo_dst      = std::vector<uint8_t>(ZSTD_DStreamOutSize());
    ZSTD_inBuffer        ms_in       = {};
    size_t               mz_dst_pos  = 0;
    size_t               mz_dst_end  = 0;
    size_t               mz_last_ret = 1; // 0 once the frame is closed

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // decodes the next piece into mo_dst; false at the end of the data
    bool refill()
    {
        for(;;)
        {
            if(ms_in.pos == ms_in.size)
            {
                mo_in.read(reinterpret_cast<char *>(mo_src.data()), static_cast<std::streamsize>(mo_src.size()));
                ms_in = { mo_src.data(), static_cast<size_t>(mo_in.gcount()), 0 };
            }

            ZSTD_outBuffer lo_out = { mo_dst.data(), mo_dst.size(), 0 };
            const size_t   lz_ret = ZSTD_decompressStream(mp_dctx, &lo_out, &ms_in);
            if(ZSTD_isError(lz_ret))
            {
                std::fprintf(stderr, "zstd: %s\n", ZSTD_getErrorName(lz_ret));
                mb_failed = true;
                return false;
            }
            mz_last_ret = lz_ret;
            mz_dst_pos  = 0;
            mz_dst_end  = lo_out.pos;
            if(0 != mz_dst_end)
            {
                return true;
            }
            if(0 == ms_in.size)
            {
                return false; // end of file, nothing left in the decoder
            }
        }
    }
#endif

public:
    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    ~c_data_reader()
    {
#if defined(P8_ENABLE_ZSTD)
        ZSTD_freeDCtx(mp_dctx);
#endif
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    bool open(const std::filesystem::path &ir_path)
    {
        mo_in.open(ir_path, std::ios::binary);
        mb_zstd = (ir_path.extension() == ".zst");
#if defined(P8_ENABLE_ZSTD)
        if(mb_zstd)
        {
            mp_dctx = ZSTD_createDCtx();
        }
        return mo_in.is_open() && (!mb_zstd || mp_dctx);
#else
        return mo_in.is_open() && !mb_zstd;
#endif
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // bytes read, fewer than iz_size only at the end of the data
    size_t read(void *op_dst, size_t iz_size)
    {
        if(!mb_zstd)
        {
            mo_in.read(static_cast<char *>(op_dst), static_cast<std::streamsize>(iz_size));
            return static_cast<size_t>(mo_in.gcount());
        }

        size_t lz_done = 0;
#if defined(P8_ENABLE_ZSTD)
        uint8_t *lp_dst = static_cast<uint8_t *>(op_dst);
        while(lz_done < iz_size)
        {
            if((mz_dst_pos == mz_dst_end) && !refill())
            {
                break;
            }
            const size_t lz_n = std::min(iz_size - lz_done, mz_dst_end - mz_dst_pos);
            std::memcpy(lp_dst + lz_done, mo_dst.data() + mz_dst_pos, lz_n);
            mz_dst_pos += lz_n;
            lz_done    += lz_n;
        }
#endif
        return lz_done;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    // after the last read: no decode error and, for zstd, the frame was closed
    bool is_complete() const
    {
#if defined(P8_ENABLE_ZSTD)
        return !mb_failed && (!mb_zstd || (0 == mz_last_ret));
#else
        return !mb_failed;
#endif
    }
};
```

- [ ] **Шаг 4: `verify_data_file` через `c_data_reader`** — функция целиком:

```cpp
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// records are far smaller than a buffer and never split, so a fragment flag counts as an error
static bool verify_data_file(const std::filesystem::path &ir_dir)
{
    const std::filesystem::path lo_path = find_data_file(ir_dir);
    if(lo_path.empty())
    {
        std::fprintf(stderr, "no .p8dat or .p8dat.zst file in %s\n", ir_dir.string().c_str());
        return false;
    }

    c_data_reader lo_in;
    s_p8_hdr      lo_hello = {};
    if(!lo_in.open(lo_path) || (sizeof(lo_hello) != lo_in.read(&lo_hello, sizeof(lo_hello)))
       || (P8_PACKET_MAIN != lo_hello.mu_packet_type))
    {
        std::fprintf(stderr, "%s: no hello header\n", lo_path.string().c_str());
        return false;
    }

    bench::c_seq_checker                   lo_checker;
    std::unordered_map<uint32_t, uint32_t> lo_next_seq; // writer id -> next buffer number
    std::vector<uint8_t>                   lo_buf(P8_PACKET_MAX_SIZE);
    uint64_t                               lu_bad   = 0;
    s_p8_batch                             lo_batch = {};
    size_t                                 lz_got   = 0;

    while(sizeof(lo_batch) == (lz_got = lo_in.read(&lo_batch, sizeof(lo_batch))))
    {
        if(P8_PACKET_BATCH != lo_batch.mu_packet_type)
        {
            std::fprintf(stderr, "batch packet expected, got type %u\n", lo_batch.mu_packet_type);
            return false;
        }

        for(uint32_t lu_b = 0; lu_b < lo_batch.mu_count; ++lu_b)
        {
            s_p8_data_buf_hdr lo_hdr;
            if((sizeof(lo_hdr) != lo_in.read(&lo_hdr, sizeof(lo_hdr))) || (lo_hdr.mu_size < sizeof(lo_hdr)))
            {
                std::fprintf(stderr, "truncated or bad buffer header\n");
                return false;
            }
            std::memcpy(lo_buf.data(), &lo_hdr, sizeof(lo_hdr));
            const size_t lz_body = lo_hdr.mu_size - sizeof(lo_hdr);
            if(lz_body != lo_in.read(lo_buf.data() + sizeof(lo_hdr), lz_body))
            {
                std::fprintf(stderr, "truncated buffer\n");
                return false;
            }

            auto lo_it = lo_next_seq.find(lo_hdr.mu_writer_id);
            if((lo_it != lo_next_seq.end()) && (lo_it->second != lo_hdr.mu_buf_seq))
            {
                ++lu_bad; // lost or reordered buffer
            }
            lo_next_seq[lo_hdr.mu_writer_id] = lo_hdr.mu_buf_seq + 1;

            if((P8_PACKET_LOGS != lo_hdr.mu_packet_type) || (lo_hdr.mu_flags & P8_DATA_FLAG_FRAGMENT))
            {
                ++lu_bad;
                continue;
            }
            verify_buffer(lo_buf.data(), lo_hdr.mu_size, lo_checker, lu_bad);
        }
    }

    if(0 != lz_got)
    {
        std::fprintf(stderr, "%zu trailing bytes after the last batch\n", lz_got);
        ++lu_bad;
    }
    if(!lo_in.is_complete())
    {
        std::fprintf(stderr, "the data stream is not complete (decode error or unclosed zstd frame)\n");
        ++lu_bad;
    }
    if(0 != lu_bad)
    {
        std::printf("  bad buffers or records : %llu\n", static_cast<unsigned long long>(lu_bad));
    }

    const bool lb_ok = lo_checker.do_report();
    return lb_ok && (0 == lu_bad);
}
```

- [ ] **Шаг 5: README.** В таблицу `tests/competitors/README.md` строку
  `| p8 + zstd | competitors_p8_zstd_logs | file.bin sink, "Compression": "zstd", level 3: .p8dat.zst + .p8svc |`
  и в раздел «Build and run» строку о том, что `*-competitors` включают `P8_ENABLE_ZSTD`; память zstd (около 3.5 МБ
  и 1 МБ буфера) — сверх 16 МБ.

- [ ] **Шаг 6: сборка и прогон.**
  Run: `cmake --preset macos-competitors-local-kit && cmake --build _Build_mac_competitors -j`
  Expected: без ошибок, есть `tests/competitors/p8/competitors_p8_zstd_logs`.
  Run: `_Build_mac_competitors/tests/competitors/p8/competitors_p8_zstd_logs /tmp/competitors_out`
  Expected: `result : OK`, exit 0, `files size` намного меньше 4285 МБ.
  Run: `_Build_mac_competitors/tests/competitors/p8/competitors_p8_logs /tmp/competitors_out`
  Expected: `result : OK` (несжатый путь не сломан).

### Задача 5: итоговая проверка

- [ ] **Шаг 1: формат.** Новые и изменённые `.cpp/.hpp` через функции `scripts/code_format.py`
  (`apply_formatting`, затем `check_formatting` возвращает True).
- [ ] **Шаг 2: регрессия в обеих сборках** — команды шага 11 задачи 3, обе `100% tests passed`.
- [ ] **Шаг 3: бенчи по 3 раза** — p8, p8_zstd, nanolog; у всех `result : OK`; записать время и размер файлов.
