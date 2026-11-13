# Competitor benchmarks

Log throughput of p8 against other logging libraries, under one load and one delivery check.

| Library | Executable                 | Output                         |
|---------|----------------------------|--------------------------------|
| p8      | `competitors_p8_logs`      | `file.bin` sink: `.p8dat` + `.p8svc` |
| p8 + zstd | `competitors_p8_zstd_logs` | the same, `"Compression": "zstd"`, level 3, 8 threads: `.p8dat.zst` + `.p8svc` |
| NanoLog | `competitors_nanolog_logs` | NanoLog binary log `nanolog.bin` |
| fmtlog  | `competitors_fmtlog_logs`  | text log `fmtlog.log`, formatted by its background thread |
| Quill   | `competitors_quill_logs`   | text log `quill.log`, formatted by its backend thread |
| BqLog   | `competitors_bqlog_logs`   | BqLog compressed binary log `bqlog_*.logcompr` |
| Binlog  | `competitors_binlog_logs`  | Binlog binary log `binlog.blog` |
| spdlog  | `competitors_spdlog_logs`  | text log `spdlog.log`, async logger, formatted by its thread pool thread |

## Scenario

- 8 threads in parallel (`BENCH_THREAD_COUNT`), each writes a 10 000 record warmup and then 1 000 000 measured
  records (`BENCH_RECORDS_PER_THREAD`: a small value gives a quick check of the output files).
- The comparison runs every library 10 times in a row (`--null`, see below), with a minute of pause between the
  libraries.
- Every record: `"value %f counter %" PRIu64`, two 8-byte args for the record sequence number `seq` of its thread
  (warmup included): `seq / 7.0` (a double with a full mantissa) and a per-thread counter `UINT64_MAX - seq`.
- Every library gets the same 1 MB for all the buffers that hold log data (`BENCH_MEMORY_MB` in
  `CMakeLists.txt`); where a library splits it, half goes to the per-thread buffers and half to the output:
  - p8: `max_memory_size` and `initial_memory_size`, one pool of 8 KB buffers shared by all threads;
  - NanoLog: 8 x 64 KB staging buffers + 2 x 256 KB output buffers (with one thread: 256 KB + 2 x 384 KB,
    a staging buffer may not be larger than an output buffer);
  - fmtlog: 8 x 64 KB queues + a 512 KB output buffer (`setFlushBufSize`);
  - Quill: 8 x 64 KB bounded queues + a 512 KB file write buffer (`set_write_buffer_size`); its transit events
    (up to 8192 decoded records in the backend) cannot be bounded in bytes and are not counted;
  - BqLog: one 1 MB `log.buffer_size` shared by all threads; its appender's write cache (64 KB to 4 MB, fixed in
    its code) is not counted;
  - Binlog: 8 x 64 KB writer queues + a 512 KB output stream buffer to start with; Binlog opens a new, bigger queue
    when one is full, so it is not bounded (used as is, its memory is measured);
  - spdlog: 1 MB of preallocated queue slots (`sizeof(async_msg)` = 408 bytes, 2570 slots), the file is a `FILE*`
    with its default stdio buffer;
  - p8 + zstd: the zstd memory (about 30 MB with 8 threads) is compression work memory, not counted.
- Every report also prints the process memory: the peak RSS and its growth over the start of `main` (taken in
  `prepare_out_dir`, before the library starts). It covers the library, its threads and the 8 bench threads.
- And the CPU time of the process from the start to the last flush: user and sys of every thread, the library's
  own threads included; the file check after the run is not in it.
- Every record carries the code location (file, function, line) and the thread id:

  | Library | File and line | Function | Thread id |
  |---------|---------------|----------|-----------|
  | p8      | log descriptor, once per call site | log descriptor | OS thread id in each record |
  | NanoLog | its dictionary, once per call site | its dictionary (the nanolog patch) | its own thread number per buffer extent |
  | fmtlog  | header `{s}` | `emit()` in the format string, once per call site | header `{t}`, OS thread id (the fmtlog patch fixes macOS) |
  | Quill   | `%(short_source_location)` | `%(caller_function)` | `%(thread_id)` |
  | BqLog   | `__FILE__:__LINE__` in the format string, once per call site | `emit()` in the format string | thread id in each record |
  | Binlog  | its event source, once per call site | its event source | writer id = OS thread id, per queue |
  | spdlog  | `%s:%#` (`source_loc`) | `%!` | `%t` |

  NanoLog, fmtlog and BqLog do not record some of it themselves; the format string holds it then, stored once per
  call site as the others store their descriptors.
- The clock starts when all threads finished the warmup and stops when the last flush to the file returns:
  `p8_release()` (drains all buffers, fsync on close) for p8, `NanoLog::sync()` for NanoLog, the polling thread's
  last `poll(true)` plus `fsync` for fmtlog, `flush_log()` plus `fsync` for Quill,
  `force_flush()` plus `fsync` for BqLog.
  The warmup data is not flushed before the start, the same way for every library.
- `produce` is the time until the last thread wrote its last record; `total` includes the final flush.
- After the run the bench reads its own files back: the counter gives `seq`, every `seq` must be there once per
  thread (8 times) with its double, 8 x 1 010 000 records in all. Exit code 1 if anything is missing, duplicated,
  unknown or has a wrong value. BqLog's decoder prints a double with 15 decimals, so its check allows a 1e-15
  difference (values under about 100 need more digits). Records have no thread index, so a record lost by one thread and duplicated by
  another with the same `seq` is not seen.

## Build and run

Everything is built with `-O2` (`CMAKE_<LANG>_FLAGS_RELEASE`), the p8 library without `P8_TESTING`:
the `*-competitors` presets build the benchmarks instead of the regression tests and turn on `P8_ENABLE_ZSTD`.
zstd memory (about 30 MB with the bench's 8 threads, plus a 1 MB output buffer) is outside the 1 MB budget, see
`doc/zstd_compression_design.md`.

```bash
cmake --preset macos-competitors          # or linux-competitors; macos-competitors-local-kit for a local kit
cmake --build _Build_mac_competitors -j
_Build_mac_competitors/tests/competitors/p8/competitors_p8_logs /tmp/competitors_out
_Build_mac_competitors/tests/competitors/p8/competitors_p8_zstd_logs /tmp/competitors_out
_Build_mac_competitors/tests/competitors/nanolog/competitors_nanolog_logs /tmp/competitors_out
_Build_mac_competitors/tests/competitors/nanolog/competitors_nanolog_logs /tmp/competitors_out --null
```

The argument is the output root (default `./competitors_out`); each bench empties its own `<root>/<library>`
subdirectory first. p8 writes about 310 MB per run.

## Null runs (`--null`)

Every bench takes `--null`: the library does all its work up to the file write (formatting, encoding, compression,
buffering), but the last step only counts the bytes. Nothing big reaches the disk and the delivery check is skipped
(the file runs above already checked the data). The report shows the counted output instead of the files size.

| Library | What replaces the file write |
|---------|------------------------------|
| p8      | the standard `"sink": "null"`: it gets the same buffers as the file sink and prints their byte count in `p8_release` |
| p8 + zstd | no null run: p8's null sink has no compression |
| NanoLog | `NanoLog::setDiscardOutput(true)` (nanolog patch): encodes as usual, skips `aio_write`, `getBytesWritten()` |
| fmtlog  | its `FILE*` is a counting stream (`funopen` / `fopencookie`), nothing is patched |
| Quill   | a sink that counts the formatted lines a `FileSink` would `fwrite()`, nothing is patched |
| Binlog  | `Session::consume()` writes to a stream that counts, nothing is patched |
| spdlog  | a sink that formats every line as `basic_file_sink` does and counts it, nothing is patched |
| BqLog   | `bq::bench_discard_output` (`bqlog/bqlog_bench_null.patch`): the record cache is counted, not written; file and segment headers (a few hundred bytes) are still written, its appender reads them back |

## NanoLog

[PlatformLab/NanoLog](https://github.com/PlatformLab/NanoLog), C++17 runtime, pinned to `2a94d70` (the last commit).
It targets Linux x86-64 only, so `nanolog/nanolog_darwin_arm64.patch` ports it:

- `rdtsc` reads `cntvct_el0` on arm64, `lfence`/`sfence` become `dmb ish`;
- a fence after the consumer reads `producerPos`: arm64 may reorder the later data loads before it;
- `sync()` waits with a predicate, so a spurious wakeup cannot end it before the data is on disk;
- Linux-only calls (`gettid` syscall, affinity, `sched_getcpu`, `fdatasync`, `O_NOATIME`, `O_DIRECT`) are guarded;
- the default log file before `setLogFile()` is `/dev/null`, not `./compressedLog`;
- `NANOLOG_STAGING_BUFFER_SIZE` / `NANOLOG_OUTPUT_BUFFER_SIZE` macros override the buffer sizes of `Config.h`;
- the function name (`__func__`) is kept once per call site, like p8 does: `NANO_LOG` passes it to `StaticLogInfo`,
  the file dictionary stores it after the format string, the decoder prints `file:line function() LEVEL[id]: ...`.
  The records themselves do not change. The bench prints the first record and fails if the name is missing;
- `NanoLog::setDiscardOutput()` / `getBytesWritten()` for the null run: the background thread skips `aio_write`.

Everything else is NanoLog default, its `O_DSYNC` output file included.

## fmtlog

[MengRao/fmtlog](https://github.com/MengRao/fmtlog), pinned to `308b231` (the last commit), fmt 11.1.3 from its
submodule. The bench logs `BENCH_LOG_FORMAT_FMT`, the same args in fmt syntax. Settings:

- `FMTLOG_BLOCK=1`: a full queue makes the caller wait (spin) instead of dropping the record;
- the polling thread sleeps 1 us without work, as NanoLog does (fmtlog's default is 1 s);
- `fmtlog/fmtlog_darwin_arm64.patch`: `rdtsc` reads `cntvct_el0` on arm64 instead of `system_clock`, and the
  thread id comes from `pthread_threadid_np` on macOS (its `SYS_gettid` call failed, every thread printed 4294967295).

fmtlog writes text: its single background thread formats every line (header, double, counter), about 3 M lines/s
on an M4 Max with any number of writer threads (measured with 16 MB of buffers).

## Quill

[odygrd/quill](https://github.com/odygrd/quill) v13.1.0, header-only, used as is (it reads `cntvct_el0` on arm64).
The bench logs `BENCH_LOG_FORMAT_FMT` with `LOG_INFO` and the default pattern. Settings:

- `QueueType::BoundedBlocking` with 64 KB per thread: a full queue makes the caller wait (it sleeps 800 ns per retry,
  a lot of system time) instead of growing the queue or dropping the record;
- the backend sleeps 1 us without work, as NanoLog does (Quill's default is 100 us).

Like fmtlog, Quill writes text: its single backend thread formats every line, about 2.2 M lines/s on an M4 Max with
any number of writer threads. fmtlog and Quill are checked by the same text parser (`bench::verify_text_log`).

## BqLog

[Tencent/BqLog](https://github.com/Tencent/BqLog) Release_2.7.3, used as is (only `src/`, the library). Its fastest
binary setup, the way the bench uses it:

- the `compressed_file` appender, BqLog's binary format (`raw_file` was removed in 2.x);
- the C++20 `fast_info<"...">(args...)` call, the format string is a template argument;
- `log.thread_mode=independent`: the log has a worker thread of its own; `log.buffer_policy_when_full=block`.

`async` mode, `log.worker_interval_ms=0` and plain `info(...)` give the same time (1.52-1.61 s): one worker thread
encodes and writes about 49.5 M records/s with 1, 2, 4 or 8 writer threads, so it sets the pace. The check reads the
file back with `bq::tools::log_decoder`, which gives every record as text.

## Binlog

[morganstanley/binlog](https://github.com/morganstanley/binlog), master `fd20f5a` (2026-03-03; the last release is
2021-04-16), used as is. Its CMakeLists.txt needs CMake 3.1 compatibility that CMake 4 removed, so
`binlog/CMakeLists.txt` builds its reader library from the same sources.

- every bench thread has its own `SessionWriter` with a 64 KB queue, id = the OS thread id, name `worker_N`;
- a consumer thread calls `Session::consume()` in a loop and sleeps 1 us without work, as NanoLog does;
- Binlog records file, function and line in the event source; time comes from `system_clock` (microseconds on
  macOS, nanoseconds on Linux);
- its pretty printer writes a double with `%.16g`, one digit short of an exact round trip, so the check allows 1e-9.

## spdlog

[gabime/spdlog](https://github.com/gabime/spdlog) v1.17.0, the compiled library with its bundled fmt, used as is:
`async_logger` with one thread-pool thread, `async_overflow_policy::block`, `basic_file_sink_mt`, the pattern
`[%H:%M:%S.%F] [%t] [%s:%#] [%!] [%l] %v` and `logger->log(source_loc{...}, ...)`. The caller formats the args into
the queue slot, the pool thread formats the line and writes it. An async `flush()` does not wait, so the bench ends
by destroying the logger and the pool: the pool's destructor drains the queue.

## Adding a library

Add `tests/competitors/<library>/` with a struct of static `begin_thread`, `emit`, `end_thread`, `flush`, run it with
`bench::run_bench<>()`, print with `bench::print_report()` and check the files with `bench::c_seq_checker`.
