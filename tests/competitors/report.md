# p8 logs against six C/C++ loggers

## About this document

**Goal.** p8 is the telemetry library in this repository. We compare its log path with six fast C/C++ loggers
(NanoLog, fmtlog, Quill, BqLog, Binlog, spdlog) under one load, with 1, 4, 8, 12 and 16 writer threads. For each library
we measure how fast all records reach the output, how much CPU the whole process uses for that, how much memory it
holds and how many bytes it writes.

**Two words used everywhere.** A *writer thread* is a benchmark thread that does nothing but write log records. A
*background thread* is the library's own thread that takes the records from the writers and writes the output; each
library has its own name for it (worker, backend, consumer, pool thread).

**Two outputs.**

- *Null sink*: the library does everything except the file write and only counts the bytes it would write. This is
  the speed of the library itself.
- *File*: the library writes its normal file. After each run the benchmark reads the file back and checks every
  record: all present, no duplicates, the right values.

**What we measured.** For every library, thread count and output:

- *throughput*: the 8 million measured records divided by the total time, in millions of records per second (M/s);
- *total time*: from the moment all writer threads finished their warmup until the library has written and synced
  all records (its flush or close call returned; the call of each library is in [The loggers](#the-loggers)); with
  the null sink, until all records are counted;
- *CPU per run*: user + system CPU time of all threads of the process during the total time, the writers and the
  background threads. A thread that spins or yields while it waits uses CPU; a thread that sleeps does not;
- *CPU per record*: CPU per run divided by the 8 million measured records;
- *cores busy on average*: CPU per run divided by the total time;
- *data*: the bytes written to the file, or counted by the null sink, including the warmup records; *bytes per
  record* is data divided by all records, warmup included. 1 MB = 2^20 bytes;
- *peak RSS*: the largest resident memory of the process.

**How we measured.** One small benchmark per library in `tests/competitors`, all on the same harness: the same
record, the same threads, the same timing and the same memory budget. Each case (library × thread count × output) ran
10 times in a row; then the machine stayed idle for 30 s before the next case. p8 with a file is the exception: its
runs alternate between the thread counts ([Machine and conditions](#machine-and-conditions)). The summary tables give
medians; [Every case in full](#every-case-in-full) adds the best and the worst run.

**How to read the numbers.**

- Compare medians. A wide gap between the best and the worst run means the library is not stable under this load.
- Throughput and CPU are two different costs. A library can be fast and still take most of the machine: 15 cores
  busy on a 16-core machine leaves almost nothing to the rest of the application. CPU per record is what every log
  call costs the process, the waiting included.
- The writer threads produce records faster than the libraries write them out. With 1 MB of buffers, the buffers fill
  early in a run, and the writers then wait for space. What a writer does while it waits decides a large part of the
  CPU numbers ([How the loggers spend CPU](#how-the-loggers-spend-cpu)).
- fmtlog and Quill format the text lines on their background thread; spdlog formats the message on the writer and the
  line on its background thread. p8, NanoLog, BqLog and Binlog write binary records and leave the formatting to the
  reader of the file, outside the process. The tables show only what the process pays.
- Bytes per record count only what a library writes. How much each record carries is in
  [What every record carries](#what-every-record-carries).

**Where to look.** The conclusions are in [Main results](#main-results); why the CPU numbers differ is in
[How the loggers spend CPU](#how-the-loggers-spend-cpu); all numbers are in the tables at the end.

## Main results

- **One writer thread.** With the null sink NanoLog is the fastest: 204 M/s, 3.9 times p8, at 10 ns of CPU per record
  against p8's 21 ns. With one writer there is little competition, so these numbers are the lowest cost of each
  library: the log call plus its background thread. With a file NanoLog's runs split in two: 3 of 10 took 0.041 to
  0.042 s (about 190 M/s), the others up to 0.131 s, so its median is 110 M/s. p8 writes a file almost as fast as it
  fills the null sink (50 against 52 M/s): with one writer its limit is the log call itself.
- **Null sink, 4 to 16 threads.** p8 is the fastest at 8, 12 and 16 threads (316, 308 and 275 M/s) and uses the least
  CPU per record from 4 threads up (22, 25, 30 and 38 ns). At 4 threads NanoLog is slightly ahead (202 against 194 M/s).
  NanoLog stays near 200 M/s up to 8 threads, runs at 179 M/s at 12 and drops to 138 M/s at 16.
- **File, 4 to 16 threads.** p8 is the fastest: 157, 184, 180 and 185 M/s at 4, 8, 12 and 16 threads (NanoLog 146,
  152, 57 and 34; Binlog 80 at 16), at 24 to 43 ns of CPU per record and 3.9 to 8.0 cores busy. From 8 threads up its
  throughput stays flat. p8 writes 28 bytes per record, NanoLog 20.
- **p8 with a file, 10 runs in a row.** Run like the other libraries, p8's file medians depended on the series: on
  2026-11-15 they were 125, 196 and 123 M/s at 4, 8 and 16 threads, on 2026-11-19 85 M/s at 12 threads, where 6 of the
  10 runs took 0.091 to 0.126 s and 4 took 0.038 to 0.050 s. The same 12-thread case run the same way 12 minutes later
  gave 193 M/s. So the tables give p8 with a file from runs that alternate between the thread counts: a slow period of
  the machine then hits every thread count alike instead of one case.
- **p8 since 2026-11-12.** With a file p8's median is 1.4, 2.0, 1.9 and 2.0 times its earlier one at 1, 4, 8 and 16
  threads (the earlier runs were 10 in a row, so part of the gain from 4 threads up may come from the alternating runs);
  with the null sink 1.0, 1.25, 1.5 and 1.3 times. Three changes did it: the file sink syncs only when it closes, not on
  every cycle of the background thread; free buffers sit in a lock-free ring; a record takes 28 bytes instead of 40. The
  other libraries are within about 20% of their earlier numbers, except NanoLog with a file at one thread.
- **Stability.** With the null sink p8 is stable (0.028 to 0.038 s at 16 threads). With a file its worst run is 1.6
  to 2.8 times its best from 4 threads up (0.038 to 0.067 s at 16 threads). At 16 threads its worst run is still
  faster than the best run of any other library (Binlog 0.084 s, NanoLog 0.085 s). The cause of the spread is how its
  writers wait ([How the loggers spend CPU](#how-the-loggers-spend-cpu)).
- **Memory.** p8, NanoLog and spdlog stay at or below 3.4 MB of peak RSS in every case. BqLog grows with the threads
  up to 20 MB, Binlog up to 23 MB; Quill stays between 7 and 14 MB.
- **The others.** BqLog stays at 49 to 62 M/s with any thread count, apparently the limit of its single background
  thread. The text loggers run at 0.4 to 4.5 M/s.

Not explained yet: Binlog is slower with the null sink than with a file at every thread count (25 against 80 M/s at
16), and its null sink counts more bytes than its file holds at every thread count.

## Machine and conditions

- Apple M4 Max, 16 cores (12 performance + 4 efficiency), 64 GB, macOS 26.6.2, internal SSD.
- Apple clang 17, `-O2`; p8 is built with `P8_TESTING` off.
- Branch `lau/competitors`, commit `420ba27`. Measured on 2026-11-15; the 12-thread cases on 2026-11-19, 18:39 to
  18:57, with the same p8 code (commit `8ccc942` changes only documents), the same kit (`1615736`, the commit checked
  out on 2026-11-15) and the same sources of the other libraries, built in a build directory of their own. The Mac was
  in use then, with desktop applications open.
- p8 changed since the previous run (2026-11-12, commit `1ee0748`): the file sink syncs the files only when it closes
  them, free buffers sit in a lock-free ring, and a record takes 28 bytes instead of 40 (the thread id moved to the
  buffer header, the time is a 32-bit delta, the descriptor is a 32-bit number).
- p8 with a file: the tables give runs of 2026-11-19, 19:06, with the same build setup as the 12-thread cases: 30 s
  idle, then 10 rounds, each running the 1, 4, 8, 12 and 16-thread benchmarks once, in random order. They replace
  p8's file runs of 2026-11-15 and its 12-thread file runs of 2026-11-19, which ran 10 in a row
  ([Main results](#main-results)).
- The file runs were made in two parts: the Mac slept from 19:04 to 20:08 with its lid closed, and every case that
  overlapped the sleep was run again. The power log shows no sleep during the runs in the tables.
- 8 million measured records in every run, spread over the writer threads: 1 × 8M, 4 × 2M, 8 × 1M, 16 × 500K
  (M = million, K = thousand); 12 × 666,666 = 7,999,992 at 12 threads. Before the clock starts, every writer thread
  writes 10,000 warmup records.
- Every record: the format `value %f counter %llu` (`value {} counter {}` for the five libraries with `{}`
  placeholders) with a double and a 64-bit counter, the code location (file, line, function), the level INFO, the
  thread and the time.
- Memory: 1 MB for all buffers that hold log data, wherever the library lets us set it. Where a library has
  per-thread buffers and an output buffer, the per-thread buffers share 512 KB (512 KB divided by the thread count
  each) and the output gets the other 512 KB. The exceptions:
  - Binlog cannot be bounded: when a writer's queue is full, Binlog opens another queue instead of waiting;
  - BqLog: the write cache of its appender (64 KB to 4 MB, fixed in its code) is not counted;
  - Quill: the decoded records its background thread keeps (up to 8,192) cannot be bounded in bytes;
  - spdlog: 2,570 queue slots of 408 bytes (1 MB), plus the standard stdio buffer of its file;
  - NanoLog with one thread: a 256 KB staging buffer and two 384 KB output buffers, because NanoLog does not allow a
    staging buffer larger than an output buffer.
- p8 with zstd compression is not part of this report.

## The loggers

Every library is used as it is, unless a patch is named below. Waiting is chosen over dropping: a writer that finds
no free space waits, so every record reaches the file and the check can count them (Binlog is the exception: it does
not wait, it opens another queue). Where a background thread sleeps between polls, it sleeps 1 µs, as NanoLog does
by default, so no library loses time to a long idle sleep; p8's background thread waits for an event and is woken
early instead.

### p8

This repository. A C API (`api/p8_client_api.h`) for the logs, metrics and traces of one process. A log call writes a
binary record into a buffer of its thread; the file, line, function and format are sent once, as a log descriptor.
The background thread (worker) collects full buffers and passes them to the sink.

- `max_memory_size` and `initial_memory_size` of 1 MB: one pool of 128 buffers of 8 KB, shared by all threads.
- File: the `file.bin` sink (`.p8dat` with the records, `.p8svc` with the descriptors). It syncs the files only when
  it closes them.
- Null sink: the standard `"sink": "null"`, which gets the same buffers as the file sink and counts them.
- A writer with no free buffer waits for one (`acquire_buffer(true)`); it never drops a record.
- End of a run: `p8_release()`, which writes all buffers and syncs the file when it closes it.

### NanoLog

[PlatformLab/NanoLog](https://github.com/PlatformLab/NanoLog), commit `2a94d70` (the latest on 2026-11-12), C++17
runtime. A research logger from Stanford built for nanosecond log calls. It analyses the format string at compile
time, copies the arguments into a staging buffer of the writer's thread, and its background thread packs them and
writes the file with asynchronous I/O.

- Buffers by the rule above: 64 KB staging buffer per thread with 8 threads, and two 256 KB output buffers.
- `nanolog/nanolog_darwin_arm64.patch`, because NanoLog supports only Linux x86-64: the arm64 timer and memory
  fences, guards for Linux-only calls, macros for the buffer sizes, the function name kept once per call site (so it
  stores the same fields as the others), and a switch that skips the file write for the null sink.
- Everything else is NanoLog's default, including its `O_DSYNC` output file.
- End of a run: `NanoLog::sync()`.

### fmtlog

[MengRao/fmtlog](https://github.com/MengRao/fmtlog), commit `308b231` (the latest on 2026-11-12), fmt 11.1.3. A
low-latency logger on top of fmt: a writer puts the arguments into its own queue, and one background thread (the
polling thread) formats the text lines.

- `FMTLOG_BLOCK=1`: a full queue makes the writer retry instead of dropping the record.
- The background thread polls every 1 µs (fmtlog's default is 1 s).
- Buffers by the rule above: a 64 KB queue per thread with 8 threads, and a 512 KB output buffer.
- `fmtlog/fmtlog_darwin_arm64.patch`: the arm64 timer, and the thread id from `pthread_threadid_np` (without it every
  thread printed 4294967295 on macOS).
- Null sink: its `FILE*` is a stream that counts the bytes; nothing is patched.
- End of a run: the last `poll(true)`, then `fsync`.

### Quill

[odygrd/quill](https://github.com/odygrd/quill) v13.1.0, header-only, unpatched. An asynchronous logger with a queue
per thread and one background thread (the backend) that formats the text lines.

- `QueueType::BoundedBlocking`: the queue never grows; a full queue makes the writer wait.
- Buffers by the rule above: a 64 KB queue per thread with 8 threads, and a 512 KB file write buffer. Quill rounds a
  queue up to a power of two, so at 12 threads the 43,690-byte share becomes 64 KB and its buffers take 1.25 MB.
- The backend sleeps 1 µs without work (Quill's default is 100 µs).
- The pattern adds the caller function to the default one.
- Null sink: a sink that formats every line as its file sink would and counts it.
- End of a run: `flush_log()`, then `fsync`.

### BqLog

[Tencent/BqLog](https://github.com/Tencent/BqLog) Release_2.7.3, unpatched for the file runs. A binary logger from
Tencent, in its fastest setup:

- the `compressed_file` appender (its binary format) and the C++20 `fast_info<"...">(args...)` call;
- `log.thread_mode=independent` (a background thread of its own) and `log.buffer_policy_when_full=block`;
- one 1 MB `log.buffer_size` for all threads;
- BqLog records no code location, so file, line and function are part of the format string, stored once per call
  site;
- null sink: `bqlog/bqlog_bench_null.patch` counts the records instead of writing them (null runs only);
- end of a run: `force_flush()`, then `fsync`.

### Binlog

[morganstanley/binlog](https://github.com/morganstanley/binlog), master `fd20f5a` (2026-03-03; the last release is
from 2021). A binary logger from Morgan Stanley: every writer has its own queue, and a background thread (the
consumer) copies the records from the queues to the output.

- Every writer thread has a `SessionWriter` with its own queue (64 KB with 8 threads), the OS thread id and the name
  `worker_N`.
- The consumer calls `Session::consume()` in a loop and sleeps 1 µs without work.
- Binlog records file, line and function itself. Its time comes from `system_clock`.
- Its memory is not bounded ([How the loggers spend CPU](#how-the-loggers-spend-cpu)); its peak RSS is measured as it
  is.
- Null sink: `Session::consume()` writes to a stream that counts the bytes; nothing is patched.
- End of a run: a last `consume()`, then the file is flushed and synced.

### spdlog

[gabime/spdlog](https://github.com/gabime/spdlog) v1.17.0, the compiled library, unpatched. The most widely used C++
logger, here in its asynchronous mode.

- `async_logger` with a thread pool of one thread (its background thread) and `async_overflow_policy::block`; the
  file is a `basic_file_sink_mt`.
- The queue has 2,570 slots of 408 bytes, 1 MB. The writer formats the message into its slot; the pool thread formats
  the line and writes it.
- The pattern `[%H:%M:%S.%F] [%t] [%s:%#] [%!] [%l] %v`: time, thread, file:line, function, level, message.
- Null sink: a sink that formats every line as its file sink would and counts it.
- End of a run: the logger and the pool are destroyed (the pool writes its queue out first), then `fsync`.

## What every record carries

Checked by reading real output files: with each library's own decoder for NanoLog, BqLog and Binlog, with a parser of
`api/p8_protocol.h` for p8, and from the line patterns for the text loggers.

| | File, line, function | Level | Thread | Time |
|---|---|---|---|---|
| p8 | in the log descriptor, once per call site | in every record | 32-bit `std::hash` of `std::thread::id`, in the header of every 8 KB buffer | 24 MHz ticks (about 42 ns, Apple HW clock, best resolution), a 32-bit delta to the time of its buffer |
| NanoLog | in its dictionary, once per call site (the function only with the patch) | once per call site | its own thread number, per buffer block | 24 MHz counter (Apple HW clock, best resolution) |
| BqLog | inside the format string, once per call site | in every record | `pthread_self()` | milliseconds |
| Binlog | in the event source, once per call site | once per call site | OS thread id and name, once per writer | microseconds (`system_clock` on macOS) |
| fmtlog | text: `file:line`; the function is in the format string | text | text: OS thread id | text |
| Quill | text: short source location and caller function | text | text: thread id | text |
| spdlog | text: `file:line` and function | text | text: thread id | text |

The libraries carry the same information, with two differences. BqLog keeps time only to the millisecond; the others
keep it to the microsecond or better. Among the binary loggers only Binlog keeps the OS thread id; p8, BqLog and
NanoLog keep a value that tells threads apart but does not match system tools.

## How the loggers spend CPU

The writer threads produce records faster than the libraries write them out, so with 1 MB of buffers the writers
spend a large part of every run waiting for space. What a writer does while it waits explains most of the CPU numbers.
We read it from each library's code:

| | A writer that finds no free space | The background thread with no work |
|---|---|---|
| p8 | **sleeps** in the kernel, in a first-in first-out queue of waiters; the background thread hands a freed buffer to the oldest waiter and wakes it | waits for an event, up to 50 ms; writers wake it early when less than 75% of the pool is free |
| NanoLog | **busy loop**: rereads the background thread's position with no pause and no yield; the core stays at 100% | waits 1 µs on a condition variable |
| fmtlog | **busy loop**: retries the allocation at once (`FMTLOG_BLOCK`) | sleeps 1 µs |
| Quill | **sleeps 800 ns** between retries, with a system call each time | sleeps 1 µs |
| BqLog | **loop with `sched_yield()`**: a system call on every turn; the thread never sleeps | not checked |
| Binlog | **does not wait**: opens another queue (the same size, or twice the record size if the record is larger) and keeps writing, so memory grows | sleeps 1 µs |
| spdlog | **sleeps** on a condition variable; one mutex guards the queue for all writers and the background thread | waits on a condition variable under the same mutex |

What follows from it:

- **A busy loop wins while there are spare cores.** With 1 to 8 writers, NanoLog's spinning writers take no core away
  from its background thread, and NanoLog is the fastest logger with a file at one thread. At 12 writers it keeps
  12.9 cores busy with a file and runs at 57 M/s. At 16 writers on 16 cores they take all of them: with a file NanoLog
  keeps 15 cores busy and its throughput falls below a quarter of the 8-thread result.
- **A yield loop turns into system time.** In an earlier 16-thread file run on the same machine (not in these tables),
  BqLog spent 2.11 s of its 2.45 s of CPU in the kernel, in `sched_yield()`.
- **Sleeping spares the cores.** p8 has the lowest CPU per record from 4 threads up and keeps only 1.2 to 8.0 cores
  busy with a file. The price is latency: every sleep and every wake goes through the OS scheduler, so a writer wakes
  up some microseconds after its buffer is free.
- **Why p8 is slower with a file than with the null sink.** With one writer the two are almost equal (50 and 52 M/s).
  From 4 threads up, p8 with a file reaches 81%, 58%, 58% and 67% of its null-sink speed at 4, 8, 12 and 16 threads. The
  null sink hands every buffer back at once. With a file, the background thread hands a buffer back only after it has
  written it, so the writers run out of buffers more often and wait. The SSD is not the limit: p8's best file run at 8
  threads writes 216 MB in 0.033 s, about 6.4 GB/s. Until 2026-11-12 the background thread also synced the files on
  every cycle; in a separate experiment (2026-11-15, 10M records, not in these tables) dropping that sync gave p8 39% to
  49% more throughput with a file at 4 to 16 threads; the smaller records added 55% at 8 threads and 28% at 16, the
  lock-free ring little.
- **How p8's writers wait decides its slow and uneven runs.** In a separate experiment on the build of 2026-11-12 (not
  in these tables; 8 threads, file, 10 runs per build, reverted afterwards) p8's writers spun instead of sleeping:

  | p8, 8 threads, file | median | best | worst | CPU per run |
  |---|---|---|---|---|
  | writers sleep (as released) | 0.119 s | 0.072 s | 0.248 s | 0.32 s |
  | writers spin (experiment) | 0.076 s | 0.070 s | 0.109 s | 0.65 s |

  The CPU in this experiment was measured for the whole process, including the file check, so it is higher than in
  the tables below. Spinning removed the slow runs and doubled the CPU; the best run did not change. Even spinning,
  p8 with a file stays at about twice its null-sink time: that part is the time the buffers spend with the background
  thread during the write. With 32 threads on 16 cores, p8's regression test for waiting writers ran 8 to 14 times
  slower with spinning (7 to 13 s against 0.9 s).
- **Text costs CPU.** fmtlog, Quill and spdlog pay 440 to 9,200 ns of CPU per record for formatting and waiting.
  spdlog's single mutex makes it slower as threads are added up to 8, then flat (null sink: 4.5 M/s with one thread,
  0.5 M/s with 8 or 16).

## All measured numbers: 1, 4, 8, 12 and 16 threads

Every cell: 10 runs, 8 million measured records from all threads together. Each column is one thread count, first
with the null sink, then with a file.

### Throughput, median, M records/s

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 51.8 | 194.3 | 315.9 | 308.1 | 275.0 | 49.7 | 157.2 | 184.2 | 180.0 | 184.6 |
| NanoLog | 204.2 | 201.9 | 196.1 | 179.2 | 138.4 | 109.7 | 145.5 | 152.2 | 57.4 | 34.2 |
| fmtlog | 3.9 | 3.6 | 3.4 | 3.0 | 2.4 | 3.7 | 3.4 | 3.2 | 2.9 | 2.5 |
| Quill | 2.6 | 2.3 | 2.3 | 2.0 | 2.1 | 2.4 | 2.1 | 2.1 | 1.9 | 1.9 |
| BqLog | 61.9 | 61.0 | 60.1 | 59.8 | 59.5 | 52.2 | 50.2 | 49.5 | 49.5 | 48.8 |
| Binlog | 39.5 | 48.7 | 58.3 | 19.1 | 24.6 | 44.9 | 65.5 | 61.8 | 30.0 | 80.0 |
| spdlog | 4.5 | 1.3 | 0.5 | 0.4 | 0.5 | 3.4 | 1.0 | 0.4 | 0.4 | 0.4 |

### Total time, median, s

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 0.155 | 0.041 | 0.026 | 0.026 | 0.029 | 0.161 | 0.051 | 0.043 | 0.044 | 0.043 |
| NanoLog | 0.039 | 0.040 | 0.041 | 0.044 | 0.058 | 0.074 | 0.055 | 0.052 | 0.140 | 0.235 |
| fmtlog | 2.069 | 2.223 | 2.355 | 2.663 | 3.295 | 2.173 | 2.353 | 2.463 | 2.720 | 3.263 |
| Quill | 3.062 | 3.429 | 3.524 | 3.970 | 3.758 | 3.343 | 3.728 | 3.875 | 4.330 | 4.246 |
| BqLog | 0.129 | 0.131 | 0.133 | 0.134 | 0.134 | 0.153 | 0.160 | 0.162 | 0.162 | 0.164 |
| Binlog | 0.203 | 0.165 | 0.138 | 0.420 | 0.325 | 0.178 | 0.123 | 0.130 | 0.269 | 0.100 |
| spdlog | 1.797 | 6.236 | 17.873 | 18.004 | 17.846 | 2.380 | 8.082 | 18.536 | 19.078 | 19.187 |

### CPU per run, median, s

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 0.165 | 0.173 | 0.200 | 0.243 | 0.305 | 0.189 | 0.195 | 0.236 | 0.286 | 0.342 |
| NanoLog | 0.078 | 0.198 | 0.365 | 0.578 | 0.857 | 0.140 | 0.289 | 0.489 | 1.798 | 3.534 |
| fmtlog | 4.111 | 11.095 | 21.137 | 34.407 | 49.719 | 4.313 | 11.685 | 22.018 | 35.129 | 48.415 |
| Quill | 4.630 | 10.747 | 18.452 | 29.645 | 36.910 | 4.762 | 11.529 | 20.187 | 32.300 | 41.487 |
| BqLog | 0.258 | 0.550 | 1.060 | 1.537 | 1.851 | 0.302 | 0.660 | 1.319 | 1.868 | 2.321 |
| Binlog | 0.333 | 0.711 | 1.010 | 5.220 | 4.750 | 0.286 | 0.559 | 0.810 | 3.005 | 0.849 |
| spdlog | 3.542 | 19.253 | 67.383 | 74.396 | 73.652 | 4.085 | 22.944 | 66.175 | 72.820 | 72.769 |

### CPU per record, ns (median CPU / 8M)

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 21 | 22 | 25 | 30 | 38 | 24 | 24 | 29 | 36 | 43 |
| NanoLog | 10 | 25 | 46 | 72 | 107 | 17 | 36 | 61 | 225 | 442 |
| fmtlog | 514 | 1,387 | 2,642 | 4,301 | 6,215 | 539 | 1,461 | 2,752 | 4,391 | 6,052 |
| Quill | 579 | 1,343 | 2,306 | 3,706 | 4,614 | 595 | 1,441 | 2,523 | 4,038 | 5,186 |
| BqLog | 32 | 69 | 132 | 192 | 231 | 38 | 82 | 165 | 233 | 290 |
| Binlog | 42 | 89 | 126 | 652 | 594 | 36 | 70 | 101 | 376 | 106 |
| spdlog | 443 | 2,407 | 8,423 | 9,300 | 9,206 | 511 | 2,868 | 8,272 | 9,102 | 9,096 |

### Cores busy on average, median of the per-run values

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 1.1 | 4.1 | 7.8 | 9.2 | 10.7 | 1.2 | 3.9 | 5.8 | 6.6 | 8.0 |
| NanoLog | 2.0 | 5.0 | 8.9 | 12.9 | 14.9 | 1.9 | 5.2 | 9.3 | 12.9 | 15.0 |
| fmtlog | 2.0 | 5.0 | 9.0 | 12.9 | 15.1 | 2.0 | 5.0 | 8.9 | 12.9 | 14.9 |
| Quill | 1.5 | 3.1 | 5.2 | 7.5 | 9.8 | 1.4 | 3.1 | 5.2 | 7.5 | 9.8 |
| BqLog | 2.0 | 4.2 | 7.9 | 11.6 | 13.5 | 2.0 | 4.1 | 7.8 | 11.2 | 14.2 |
| Binlog | 1.6 | 4.5 | 7.4 | 12.4 | 14.7 | 1.6 | 4.5 | 6.7 | 11.2 | 8.3 |
| spdlog | 2.0 | 3.1 | 3.8 | 4.1 | 4.1 | 1.7 | 2.8 | 3.6 | 3.8 | 3.8 |

### Data, bytes per record

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 28.1 | 28.1 | 28.1 | 28.1 | 28.1 | 28.1 | 28.1 | 28.1 | 28.1 | 28.1 |
| NanoLog | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 |
| fmtlog | 112.8 | 113.9 | 113.7 | 113.5 | 113.6 | 113.8 | 113.9 | 113.7 | 113.5 | 113.6 |
| Quill | 140.8 | 141.9 | 141.7 | 141.5 | 141.6 | 141.8 | 141.9 | 141.7 | 141.5 | 141.6 |
| BqLog | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 |
| Binlog | 40.1 | 42.3 | 39.5 | 43.5 | 38.8 | 37.6 | 40.1 | 38.5 | 39.3 | 36.7 |
| spdlog | 122.8 | 123.9 | 123.7 | 123.5 | 123.6 | 123.8 | 123.9 | 123.7 | 123.5 | 123.6 |

### Peak RSS, largest of 10 runs, MB

| | null sink 1 | null sink 4 | null sink 8 | null sink 12 | null sink 16 | file 1 | file 4 | file 8 | file 12 | file 16 |
|---|---|---|---|---|---|---|---|---|---|---|
| p8 | 3.0 | 3.1 | 3.1 | 3.3 | 3.4 | 3.0 | 3.1 | 3.2 | 3.3 | 3.4 |
| NanoLog | 2.0 | 2.7 | 2.8 | 2.8 | 3.1 | 2.6 | 2.7 | 2.8 | 2.8 | 3.2 |
| fmtlog | 3.8 | 3.9 | 4.0 | 4.0 | 4.3 | 3.8 | 3.9 | 4.0 | 4.0 | 4.3 |
| Quill | 6.8 | 9.4 | 9.4 | 12.8 | 10.0 | 11.1 | 9.7 | 10.1 | 13.9 | 10.6 |
| BqLog | 4.7 | 7.8 | 11.8 | 15.8 | 19.8 | 4.7 | 7.7 | 11.8 | 15.8 | 19.9 |
| Binlog | 3.8 | 2.8 | 5.9 | 10.1 | 23.2 | 4.8 | 3.8 | 9.1 | 14.0 | 20.1 |
| spdlog | 2.9 | 2.9 | 3.0 | 3.1 | 3.1 | 2.9 | 3.0 | 3.0 | 3.1 | 3.2 |

### Every case in full

#### Null sink, 1 thread (1 × 8,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 51.8 M/s | 204.2 M/s | 3.9 M/s | 2.6 M/s | 61.9 M/s | 39.5 M/s | 4.5 M/s |
| total time, median | 0.155 s | 0.039 s | 2.069 s | 3.062 s | 0.129 s | 0.203 s | 1.797 s |
| total time, best / worst, s | 0.149 / 0.188 | 0.038 / 0.040 | 2.033 / 2.132 | 3.020 / 3.107 | 0.128 / 0.145 | 0.152 / 0.222 | 1.725 / 1.845 |
| CPU per run, median | 0.165 s | 0.078 s | 4.111 s | 4.630 s | 0.258 s | 0.333 s | 3.542 s |
| CPU per run, best / worst, s | 0.154 / 0.240 | 0.076 / 0.079 | 4.047 / 4.244 | 4.564 / 4.703 | 0.255 / 0.288 | 0.221 / 0.376 | 3.421 / 3.612 |
| CPU per record | 21 ns | 10 ns | 514 ns | 579 ns | 32 ns | 42 ns | 443 ns |
| cores busy on average, median | 1.1 | 2.0 | 2.0 | 1.5 | 2.0 | 1.6 | 2.0 |
| data, median | 214.6 MB | 152.8 MB | 861.3 MB | 1075.2 MB | 183.3 MB | 306.0 MB | 937.7 MB |
| bytes per record | 28.1 | 20.0 | 112.8 | 140.8 | 24.0 | 40.1 | 122.8 |
| peak RSS, lowest–highest of 10 runs | 2.9–3.0 MB | 2.0–2.0 MB | 3.8–3.8 MB | 6.8–6.8 MB | 4.6–4.7 MB | 2.7–3.8 MB | 2.9–2.9 MB |

#### Null sink, 4 threads (4 × 2,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 194.3 M/s | 201.9 M/s | 3.6 M/s | 2.3 M/s | 61.0 M/s | 48.7 M/s | 1.3 M/s |
| total time, median | 0.041 s | 0.040 s | 2.223 s | 3.429 s | 0.131 s | 0.165 s | 6.236 s |
| total time, best / worst, s | 0.040 / 0.050 | 0.039 / 0.045 | 2.210 / 2.233 | 3.408 / 3.465 | 0.129 / 0.147 | 0.125 / 0.223 | 6.142 / 6.312 |
| CPU per run, median | 0.173 s | 0.198 s | 11.095 s | 10.747 s | 0.550 s | 0.711 s | 19.253 s |
| CPU per run, best / worst, s | 0.166 / 0.207 | 0.195 / 0.224 | 11.030 / 11.143 | 10.660 / 10.868 | 0.534 / 0.630 | 0.532 / 1.020 | 19.021 / 19.454 |
| CPU per record | 22 ns | 25 ns | 1,387 ns | 1,343 ns | 69 ns | 89 ns | 2,407 ns |
| cores busy on average, median | 4.1 | 5.0 | 5.0 | 3.1 | 4.2 | 4.5 | 3.1 |
| data, median | 215.4 MB | 153.4 MB | 873.0 MB | 1087.7 MB | 184.0 MB | 324.2 MB | 949.7 MB |
| bytes per record | 28.1 | 20.0 | 113.9 | 141.9 | 24.0 | 42.3 | 123.9 |
| peak RSS, lowest–highest of 10 runs | 3.0–3.1 MB | 2.5–2.7 MB | 3.9–3.9 MB | 8.2–9.4 MB | 7.7–7.8 MB | 2.8–2.8 MB | 2.9–2.9 MB |

#### Null sink, 8 threads (8 × 1,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 315.9 M/s | 196.1 M/s | 3.4 M/s | 2.3 M/s | 60.1 M/s | 58.3 M/s | 0.5 M/s |
| total time, median | 0.026 s | 0.041 s | 2.355 s | 3.524 s | 0.133 s | 0.138 s | 17.873 s |
| total time, best / worst, s | 0.024 / 0.040 | 0.040 / 0.056 | 2.346 / 2.368 | 3.475 / 3.548 | 0.131 / 0.149 | 0.097 / 0.276 | 17.604 / 17.983 |
| CPU per run, median | 0.200 s | 0.365 s | 21.137 s | 18.452 s | 1.060 s | 1.010 s | 67.383 s |
| CPU per run, best / worst, s | 0.190 / 0.263 | 0.361 / 0.474 | 21.004 / 21.271 | 18.231 / 18.578 | 1.040 / 1.185 | 0.661 / 2.281 | 66.665 / 67.876 |
| CPU per record | 25 ns | 46 ns | 2,642 ns | 2,306 ns | 132 ns | 126 ns | 8,423 ns |
| cores busy on average, median | 7.8 | 8.9 | 9.0 | 5.2 | 7.9 | 7.4 | 3.8 |
| data, median | 216.4 MB | 154.2 MB | 876.3 MB | 1092.1 MB | 184.9 MB | 304.6 MB | 953.4 MB |
| bytes per record | 28.1 | 20.0 | 113.7 | 141.7 | 24.0 | 39.5 | 123.7 |
| peak RSS, lowest–highest of 10 runs | 3.1–3.1 MB | 2.8–2.8 MB | 4.0–4.0 MB | 8.9–9.4 MB | 11.7–11.8 MB | 2.9–5.9 MB | 3.0–3.0 MB |

#### Null sink, 12 threads (12 × 666,666 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 308.1 M/s | 179.2 M/s | 3.0 M/s | 2.0 M/s | 59.8 M/s | 19.1 M/s | 0.4 M/s |
| total time, median | 0.026 s | 0.044 s | 2.663 s | 3.970 s | 0.134 s | 0.420 s | 18.004 s |
| total time, best / worst, s | 0.025 / 0.043 | 0.042 / 0.056 | 2.524 / 2.781 | 3.883 / 4.025 | 0.131 / 0.141 | 0.371 / 0.517 | 17.669 / 18.298 |
| CPU per run, median | 0.243 s | 0.578 s | 34.407 s | 29.645 s | 1.537 s | 5.220 s | 74.396 s |
| CPU per run, best / worst, s | 0.235 / 0.343 | 0.548 / 0.684 | 32.443 / 35.611 | 28.949 / 29.997 | 1.415 / 1.709 | 4.496 / 6.587 | 72.568 / 75.864 |
| CPU per record | 30 ns | 72 ns | 4,301 ns | 3,706 ns | 192 ns | 652 ns | 9,300 ns |
| cores busy on average, median | 9.2 | 12.9 | 12.9 | 7.5 | 11.6 | 12.4 | 4.1 |
| data, median | 217.5 MB | 155.1 MB | 879.1 MB | 1095.9 MB | 185.9 MB | 337.2 MB | 956.5 MB |
| bytes per record | 28.1 | 20.0 | 113.5 | 141.5 | 24.0 | 43.5 | 123.5 |
| peak RSS, lowest–highest of 10 runs | 3.2–3.3 MB | 2.8–2.8 MB | 3.8–4.0 MB | 12.1–12.8 MB | 15.7–15.8 MB | 3.4–10.1 MB | 3.1–3.1 MB |

#### Null sink, 16 threads (16 × 500,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 275.0 M/s | 138.4 M/s | 2.4 M/s | 2.1 M/s | 59.5 M/s | 24.6 M/s | 0.5 M/s |
| total time, median | 0.029 s | 0.058 s | 3.295 s | 3.758 s | 0.134 s | 0.325 s | 17.846 s |
| total time, best / worst, s | 0.028 / 0.038 | 0.044 / 0.073 | 3.064 / 3.531 | 3.606 / 3.972 | 0.133 / 0.141 | 0.280 / 0.353 | 17.588 / 18.266 |
| CPU per run, median | 0.305 s | 0.857 s | 49.719 s | 36.910 s | 1.851 s | 4.750 s | 73.652 s |
| CPU per run, best / worst, s | 0.299 / 0.426 | 0.655 / 1.079 | 46.153 / 53.055 | 35.443 / 39.068 | 1.689 / 1.993 | 3.574 / 5.320 | 71.941 / 75.334 |
| CPU per record | 38 ns | 107 ns | 6,215 ns | 4,614 ns | 231 ns | 594 ns | 9,206 ns |
| cores busy on average, median | 10.7 | 14.9 | 15.1 | 9.8 | 13.5 | 14.7 | 4.1 |
| data, median | 218.6 MB | 155.9 MB | 884.0 MB | 1101.9 MB | 186.8 MB | 302.0 MB | 961.8 MB |
| bytes per record | 28.1 | 20.0 | 113.6 | 141.6 | 24.0 | 38.8 | 123.6 |
| peak RSS, lowest–highest of 10 runs | 3.2–3.4 MB | 3.0–3.1 MB | 3.8–4.3 MB | 9.0–10.0 MB | 19.7–19.8 MB | 10.9–23.2 MB | 3.1–3.1 MB |

#### File, 1 thread (1 × 8,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 49.7 M/s | 109.7 M/s | 3.7 M/s | 2.4 M/s | 52.2 M/s | 44.9 M/s | 3.4 M/s |
| total time, median | 0.161 s | 0.074 s | 2.173 s | 3.343 s | 0.153 s | 0.178 s | 2.380 s |
| total time, best / worst, s | 0.147 / 0.174 | 0.041 / 0.131 | 2.160 / 2.382 | 3.309 / 3.400 | 0.151 / 0.173 | 0.170 / 0.197 | 2.337 / 2.424 |
| CPU per run, median | 0.189 s | 0.140 s | 4.313 s | 4.762 s | 0.302 s | 0.286 s | 4.085 s |
| CPU per run, best / worst, s | 0.170 / 0.225 | 0.100 / 0.192 | 4.283 / 4.603 | 4.684 / 4.977 | 0.297 / 0.326 | 0.278 / 0.302 | 4.015 / 4.150 |
| CPU per record | 24 ns | 17 ns | 539 ns | 595 ns | 38 ns | 36 ns | 511 ns |
| cores busy on average, median | 1.2 | 1.9 | 2.0 | 1.4 | 2.0 | 1.6 | 1.7 |
| data, median | 214.6 MB | 152.8 MB | 869.0 MB | 1082.9 MB | 183.3 MB | 287.1 MB | 945.4 MB |
| bytes per record | 28.1 | 20.0 | 113.8 | 141.8 | 24.0 | 37.6 | 123.8 |
| peak RSS, lowest–highest of 10 runs | 2.9–3.0 MB | 2.5–2.6 MB | 3.8–3.8 MB | 7.3–11.1 MB | 4.6–4.7 MB | 3.2–4.8 MB | 2.9–2.9 MB |

#### File, 4 threads (4 × 2,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 157.2 M/s | 145.5 M/s | 3.4 M/s | 2.1 M/s | 50.2 M/s | 65.5 M/s | 1.0 M/s |
| total time, median | 0.051 s | 0.055 s | 2.353 s | 3.728 s | 0.160 s | 0.123 s | 8.082 s |
| total time, best / worst, s | 0.043 / 0.093 | 0.050 / 0.206 | 2.331 / 2.373 | 3.708 / 3.773 | 0.157 / 0.170 | 0.081 / 0.191 | 7.940 / 8.364 |
| CPU per run, median | 0.195 s | 0.289 s | 11.685 s | 11.529 s | 0.660 s | 0.559 s | 22.944 s |
| CPU per run, best / worst, s | 0.175 / 0.349 | 0.266 / 0.901 | 11.584 / 11.782 | 11.476 / 11.701 | 0.650 / 0.751 | 0.367 / 0.732 | 22.672 / 23.612 |
| CPU per record | 24 ns | 36 ns | 1,461 ns | 1,441 ns | 82 ns | 70 ns | 2,868 ns |
| cores busy on average, median | 3.9 | 5.2 | 5.0 | 3.1 | 4.1 | 4.5 | 2.8 |
| data, median | 215.4 MB | 153.4 MB | 873.0 MB | 1087.7 MB | 184.0 MB | 307.6 MB | 949.7 MB |
| bytes per record | 28.1 | 20.0 | 113.9 | 141.9 | 24.0 | 40.1 | 123.9 |
| peak RSS, lowest–highest of 10 runs | 3.0–3.1 MB | 2.6–2.7 MB | 3.9–3.9 MB | 8.7–9.7 MB | 7.7–7.7 MB | 3.4–3.8 MB | 3.0–3.0 MB |

#### File, 8 threads (8 × 1,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 184.2 M/s | 152.2 M/s | 3.2 M/s | 2.1 M/s | 49.5 M/s | 61.8 M/s | 0.4 M/s |
| total time, median | 0.043 s | 0.052 s | 2.463 s | 3.875 s | 0.162 s | 0.130 s | 18.536 s |
| total time, best / worst, s | 0.033 / 0.093 | 0.050 / 0.060 | 2.442 / 2.504 | 3.847 / 4.054 | 0.159 / 0.177 | 0.090 / 0.174 | 18.039 / 19.118 |
| CPU per run, median | 0.236 s | 0.489 s | 22.018 s | 20.187 s | 1.319 s | 0.810 s | 66.175 s |
| CPU per run, best / worst, s | 0.216 / 0.348 | 0.465 / 0.551 | 21.829 / 22.331 | 20.050 / 21.072 | 1.248 / 1.391 | 0.423 / 1.379 | 61.476 / 68.549 |
| CPU per record | 29 ns | 61 ns | 2,752 ns | 2,523 ns | 165 ns | 101 ns | 8,272 ns |
| cores busy on average, median | 5.8 | 9.3 | 8.9 | 5.2 | 7.8 | 6.7 | 3.6 |
| data, median | 216.4 MB | 154.2 MB | 876.3 MB | 1092.1 MB | 184.9 MB | 297.1 MB | 953.4 MB |
| bytes per record | 28.1 | 20.0 | 113.7 | 141.7 | 24.0 | 38.5 | 123.7 |
| peak RSS, lowest–highest of 10 runs | 3.1–3.2 MB | 2.8–2.8 MB | 3.9–4.0 MB | 9.4–10.1 MB | 11.7–11.8 MB | 3.8–9.1 MB | 3.0–3.0 MB |

#### File, 12 threads (12 × 666,666 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 180.0 M/s | 57.4 M/s | 2.9 M/s | 1.9 M/s | 49.5 M/s | 30.0 M/s | 0.4 M/s |
| total time, median | 0.044 s | 0.140 s | 2.720 s | 4.330 s | 0.162 s | 0.269 s | 19.078 s |
| total time, best / worst, s | 0.039 / 0.064 | 0.115 / 0.240 | 2.632 / 3.084 | 4.276 / 4.504 | 0.156 / 0.176 | 0.147 / 0.336 | 18.651 / 19.230 |
| CPU per run, median | 0.286 s | 1.798 s | 35.129 s | 32.300 s | 1.868 s | 3.005 s | 72.820 s |
| CPU per run, best / worst, s | 0.269 / 0.465 | 1.509 / 2.470 | 33.949 / 39.030 | 31.616 / 33.697 | 1.511 / 1.955 | 1.303 / 4.088 | 70.294 / 74.004 |
| CPU per record | 36 ns | 225 ns | 4,391 ns | 4,038 ns | 233 ns | 376 ns | 9,102 ns |
| cores busy on average, median | 6.6 | 12.9 | 12.9 | 7.5 | 11.2 | 11.2 | 3.8 |
| data, median | 217.5 MB | 155.1 MB | 879.1 MB | 1095.9 MB | 185.9 MB | 304.6 MB | 956.5 MB |
| bytes per record | 28.1 | 20.0 | 113.5 | 141.5 | 24.0 | 39.3 | 123.5 |
| peak RSS, lowest–highest of 10 runs | 3.2–3.3 MB | 2.8–2.8 MB | 3.8–4.0 MB | 12.3–13.9 MB | 15.7–15.8 MB | 4.3–14.0 MB | 3.1–3.1 MB |

#### File, 16 threads (16 × 500,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 184.6 M/s | 34.2 M/s | 2.5 M/s | 1.9 M/s | 48.8 M/s | 80.0 M/s | 0.4 M/s |
| total time, median | 0.043 s | 0.235 s | 3.263 s | 4.246 s | 0.164 s | 0.100 s | 19.187 s |
| total time, best / worst, s | 0.038 / 0.067 | 0.085 / 0.382 | 3.089 / 3.405 | 4.034 / 4.409 | 0.161 / 0.174 | 0.084 / 0.127 | 18.901 / 19.438 |
| CPU per run, median | 0.342 s | 3.534 s | 48.415 s | 41.487 s | 2.321 s | 0.849 s | 72.769 s |
| CPU per run, best / worst, s | 0.331 / 0.357 | 1.219 / 5.738 | 45.236 / 50.622 | 39.283 / 43.232 | 2.025 / 2.397 | 0.594 / 1.040 | 69.827 / 73.296 |
| CPU per record | 43 ns | 442 ns | 6,052 ns | 5,186 ns | 290 ns | 106 ns | 9,096 ns |
| cores busy on average, median | 8.0 | 15.0 | 14.9 | 9.8 | 14.2 | 8.3 | 3.8 |
| data, median | 218.6 MB | 155.9 MB | 884.0 MB | 1101.9 MB | 186.8 MB | 285.2 MB | 961.8 MB |
| bytes per record | 28.1 | 20.0 | 113.6 | 141.6 | 24.0 | 36.7 | 123.6 |
| peak RSS, lowest–highest of 10 runs | 3.3–3.4 MB | 3.1–3.2 MB | 4.0–4.3 MB | 9.6–10.6 MB | 19.7–19.9 MB | 7.0–20.1 MB | 3.2–3.2 MB |

700 runs in all, none failed or timed out. All 350 file runs passed the delivery check; the null-sink runs have no
check.
