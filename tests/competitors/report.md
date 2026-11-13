# p8 logs against six C/C++ loggers

## About this document

**Goal.** p8 is the telemetry library in this repository. We compare its log path with six fast C/C++ loggers
(NanoLog, fmtlog, Quill, BqLog, Binlog, spdlog) under one load, with 1, 4, 8 and 16 writer threads. For each library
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
10 times in a row; then the machine stayed idle for 30 s before the next case. The summary tables give medians;
[Every case in full](#every-case-in-full) adds the best and the worst run.

**How to read the numbers.**

- Compare medians. A wide gap between the best and the worst run means the library is not stable under this load.
- Throughput and CPU are two different costs. A library can be fast and still take most of the machine: 14.9 cores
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

- **One writer thread.** NanoLog is the fastest: 190 M/s with the null sink, 3.8 times p8, at 10 ns of CPU per record
  against p8's 21 ns. With one writer there is little competition, so these numbers are the lowest cost of each
  library: the log call plus its background thread.
- **Null sink, 8 and 16 threads.** p8 is the fastest (216 and 210 M/s) and uses the least CPU per record (36 and
  58 ns). NanoLog stays near 190 M/s up to 8 threads and drops to 133 M/s at 16.
- **File, 1 to 8 threads.** NanoLog is the fastest (180, 151 and 148 M/s) and writes half the bytes of p8 (20 against
  40 bytes per record). p8 reaches 99 M/s at 8 threads, half of its null-sink speed: its writers wait for buffers that
  the background thread still holds while it writes them. The SSD is not the limit.
- **File, 16 threads.** p8 is the fastest (92 M/s, 51 ns of CPU per record, 4.7 cores busy). Binlog is second
  (78 M/s), with memory that is not bounded. NanoLog drops to 36.5 M/s.
- **Stability.** With the null sink p8 is stable (0.034 to 0.041 s at 16 threads). With a file its worst run is 2 to
  3.4 times its best at every thread count (0.079 to 0.269 s at 16 threads), and at 16 threads its worst run is slower
  than Binlog's (0.156 s) and BqLog's (0.173 s). The cause is how its writers wait
  ([How the loggers spend CPU](#how-the-loggers-spend-cpu)).
- **Memory.** p8, NanoLog and spdlog stay at or below 3.3 MB of peak RSS in every case. BqLog grows with the threads
  up to 20 MB, Binlog up to 22 MB; Quill stays between 7 and 11 MB.
- **The others.** BqLog stays at 48 to 58 M/s with any thread count, apparently the limit of its single background
  thread. The text loggers run at 0.4 to 4.2 M/s.

Not explained yet: Binlog is slower with the null sink than with a file at 1, 4 and 16 threads (21 against 78 M/s at
16), and its null sink counts more bytes than its file holds at every thread count.

## Machine and conditions

- Apple M4 Max, 16 cores (12 performance + 4 efficiency), 64 GB, macOS 26.6.2, internal SSD.
- Apple clang 17, `-O2`; p8 is built with `P8_TESTING` off.
- Branch `lau/competitors`, commit `1ee0748`, plus uncommitted benchmark changes: CPU time reporting, the
  `BENCH_THREAD_COUNT` option and the NanoLog buffer sizes for one thread. Measured on 2026-11-12.
- 8 million measured records in every run, spread over the writer threads: 1 × 8M, 4 × 2M, 8 × 1M, 16 × 500K
  (M = million, K = thousand). Before the clock starts, every writer thread writes 10,000 warmup records.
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
- File: the `file.bin` sink (`.p8dat` with the records, `.p8svc` with the descriptors).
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
- Buffers by the rule above: a 64 KB queue per thread with 8 threads, and a 512 KB file write buffer.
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
| p8 | in the log descriptor, once per call site | in every record | 32-bit `std::hash` of `std::thread::id`, in every record | 24 MHz ticks (about 42 ns, Apple HW clock, best resolution) |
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
  from its background thread, and NanoLog is the fastest logger with a file. At 16 writers on 16 cores they take all
  of them: with a file NanoLog keeps 14.9 cores busy and its throughput falls to a quarter of the 8-thread result.
- **A yield loop turns into system time.** In an earlier 16-thread file run on the same machine (not in these tables),
  BqLog spent 2.11 s of its 2.45 s of CPU in the kernel, in `sched_yield()`.
- **Sleeping spares the cores.** p8 has the lowest CPU per record from 4 threads up (tied with NanoLog with the null
  sink at 4 threads) and keeps only 1.1 to 4.7 cores busy with a file. The price is latency: every sleep and every
  wake goes through the OS scheduler, so a writer wakes up some microseconds after its buffer is free.
- **Why p8 is slower with a file than with the null sink.** The null sink hands every buffer back at once. With a
  file, the background thread hands a buffer back only after it has written it, so the writers run out of buffers more
  often and wait. The SSD is not the limit: p8's best file run at 8 threads writes 309 MB in 0.074 s, about 4 GB/s.
- **How p8's writers wait decides its slow and uneven runs.** In a separate experiment (not in these tables; 8 threads,
  file, 10 runs per build, reverted afterwards) p8's writers spun instead of sleeping:

  | p8, 8 threads, file | median | best | worst | CPU per run |
  |---|---|---|---|---|
  | writers sleep (as released) | 0.119 s | 0.072 s | 0.248 s | 0.32 s |
  | writers spin (experiment) | 0.076 s | 0.070 s | 0.109 s | 0.65 s |

  The CPU in this experiment was measured for the whole process, including the file check, so it is higher than in
  the tables below. Spinning removed the slow runs and doubled the CPU; the best run did not change. Even spinning,
  p8 with a file stays at about twice its null-sink time: that part is the time the buffers spend with the background
  thread during the write. With 32 threads on 16 cores, p8's regression test for waiting writers ran 8 to 14 times
  slower with spinning (7 to 13 s against 0.9 s).
- **Text costs CPU.** fmtlog, Quill and spdlog pay 450 to 9,100 ns of CPU per record for formatting and waiting.
  spdlog's single mutex makes it slower as threads are added up to 8, then flat (null sink: 4.2 M/s with one thread,
  0.4 M/s with 8 or 16).

## All measured numbers: 1, 4, 8 and 16 threads

Every cell: 10 runs, 8 million measured records from all threads together. Each column is one thread count, first
with the null sink, then with a file.

### Throughput, median, M records/s

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 50.2 | 155.3 | 216.2 | 210.5 | 35.8 | 79.6 | 98.8 | 92.0 |
| NanoLog | 190.5 | 186.0 | 192.8 | 133.3 | 179.8 | 150.9 | 148.1 | 36.5 |
| fmtlog | 4.0 | 3.6 | 3.4 | 2.5 | 3.6 | 3.5 | 3.2 | 2.5 |
| Quill | 2.6 | 2.3 | 2.3 | 2.1 | 2.4 | 2.2 | 2.1 | 1.9 |
| BqLog | 56.5 | 57.3 | 57.6 | 57.3 | 48.5 | 47.6 | 47.8 | 48.8 |
| Binlog | 33.0 | 47.3 | 64.0 | 21.3 | 42.2 | 56.3 | 58.2 | 78.0 |
| spdlog | 4.2 | 1.3 | 0.4 | 0.4 | 3.2 | 1.0 | 0.4 | 0.4 |

### Total time, median, s

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 0.160 | 0.052 | 0.037 | 0.038 | 0.224 | 0.101 | 0.081 | 0.087 |
| NanoLog | 0.042 | 0.043 | 0.042 | 0.060 | 0.044 | 0.053 | 0.054 | 0.219 |
| fmtlog | 2.024 | 2.239 | 2.370 | 3.223 | 2.195 | 2.308 | 2.476 | 3.251 |
| Quill | 3.050 | 3.427 | 3.549 | 3.809 | 3.317 | 3.695 | 3.839 | 4.288 |
| BqLog | 0.141 | 0.140 | 0.139 | 0.140 | 0.165 | 0.168 | 0.168 | 0.164 |
| Binlog | 0.242 | 0.169 | 0.125 | 0.375 | 0.190 | 0.142 | 0.138 | 0.103 |
| spdlog | 1.884 | 6.136 | 18.035 | 17.890 | 2.500 | 8.035 | 18.468 | 18.871 |

### CPU per run, median, s

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 0.169 | 0.206 | 0.288 | 0.467 | 0.218 | 0.209 | 0.275 | 0.408 |
| NanoLog | 0.083 | 0.215 | 0.367 | 0.862 | 0.110 | 0.281 | 0.500 | 3.218 |
| fmtlog | 4.045 | 11.137 | 21.204 | 49.236 | 4.318 | 11.484 | 22.085 | 49.525 |
| Quill | 4.599 | 10.770 | 18.581 | 37.258 | 4.971 | 11.463 | 20.044 | 42.120 |
| BqLog | 0.281 | 0.585 | 1.109 | 1.979 | 0.327 | 0.697 | 1.325 | 2.427 |
| Binlog | 0.414 | 0.776 | 0.795 | 5.667 | 0.307 | 0.570 | 0.998 | 0.797 |
| spdlog | 3.609 | 18.968 | 68.037 | 72.477 | 4.256 | 22.807 | 66.417 | 70.432 |

### CPU per record, ns (median CPU / 8M)

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 21 | 26 | 36 | 58 | 27 | 26 | 34 | 51 |
| NanoLog | 10 | 27 | 46 | 108 | 14 | 35 | 62 | 402 |
| fmtlog | 506 | 1,392 | 2,650 | 6,154 | 540 | 1,436 | 2,761 | 6,191 |
| Quill | 575 | 1,346 | 2,323 | 4,657 | 621 | 1,433 | 2,506 | 5,265 |
| BqLog | 35 | 73 | 139 | 247 | 41 | 87 | 166 | 303 |
| Binlog | 52 | 97 | 99 | 708 | 38 | 71 | 125 | 100 |
| spdlog | 451 | 2,371 | 8,505 | 9,060 | 532 | 2,851 | 8,302 | 8,804 |

### Cores busy on average, median of the per-run values

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 1.1 | 4.0 | 7.8 | 12.5 | 1.1 | 2.0 | 3.4 | 4.7 |
| NanoLog | 2.0 | 5.0 | 8.9 | 14.7 | 2.5 | 5.3 | 9.3 | 14.9 |
| fmtlog | 2.0 | 5.0 | 9.0 | 15.2 | 2.0 | 5.0 | 8.9 | 15.3 |
| Quill | 1.5 | 3.1 | 5.2 | 9.8 | 1.5 | 3.1 | 5.2 | 9.8 |
| BqLog | 2.0 | 4.2 | 7.9 | 14.3 | 2.0 | 4.1 | 7.9 | 14.8 |
| Binlog | 1.7 | 4.5 | 7.0 | 15.1 | 1.6 | 4.2 | 7.1 | 7.7 |
| spdlog | 1.9 | 3.1 | 3.8 | 4.0 | 1.7 | 2.8 | 3.6 | 3.8 |

### Data, bytes per record

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 40.1 | 40.1 | 40.1 | 40.1 | 40.1 | 40.1 | 40.1 | 40.1 |
| NanoLog | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 | 20.0 |
| fmtlog | 113.8 | 113.9 | 113.7 | 113.6 | 113.8 | 113.9 | 113.7 | 113.6 |
| Quill | 141.8 | 141.9 | 141.7 | 141.6 | 141.8 | 141.9 | 141.7 | 141.6 |
| BqLog | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 | 24.0 |
| Binlog | 44.4 | 43.8 | 39.0 | 38.2 | 37.5 | 40.5 | 38.2 | 36.6 |
| spdlog | 123.8 | 123.9 | 123.7 | 123.6 | 123.8 | 123.9 | 123.7 | 123.6 |

### Peak RSS, largest of 10 runs, MB

| | null sink 1 | null sink 4 | null sink 8 | null sink 16 | file 1 | file 4 | file 8 | file 16 |
|---|---|---|---|---|---|---|---|---|
| p8 | 2.9 | 3.0 | 3.1 | 3.2 | 3.0 | 3.1 | 3.2 | 3.3 |
| NanoLog | 2.0 | 2.7 | 2.8 | 3.2 | 2.6 | 2.7 | 2.8 | 3.2 |
| fmtlog | 3.8 | 3.9 | 4.0 | 4.3 | 3.8 | 3.9 | 4.0 | 4.4 |
| Quill | 10.6 | 9.3 | 9.5 | 10.0 | 11.1 | 9.7 | 9.8 | 10.4 |
| BqLog | 4.8 | 7.8 | 11.8 | 19.8 | 4.6 | 7.8 | 11.8 | 19.9 |
| Binlog | 2.7 | 4.9 | 8.6 | 18.1 | 3.8 | 4.1 | 4.7 | 22.0 |
| spdlog | 2.9 | 2.9 | 3.0 | 3.1 | 2.9 | 3.0 | 3.0 | 3.2 |

### Every case in full

#### Null sink, 1 thread (1 × 8,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 50.2 M/s | 190.5 M/s | 4.0 M/s | 2.6 M/s | 56.5 M/s | 33.0 M/s | 4.2 M/s |
| total time, median | 0.160 s | 0.042 s | 2.024 s | 3.050 s | 0.141 s | 0.242 s | 1.884 s |
| total time, best / worst, s | 0.147 / 0.188 | 0.041 / 0.046 | 2.003 / 2.092 | 3.004 / 3.233 | 0.132 / 0.148 | 0.223 / 0.259 | 1.785 / 1.953 |
| CPU per run, median | 0.169 s | 0.083 s | 4.045 s | 4.599 s | 0.281 s | 0.414 s | 3.609 s |
| CPU per run, best / worst, s | 0.152 / 0.219 | 0.082 / 0.091 | 4.001 / 4.179 | 4.447 / 4.869 | 0.259 / 0.294 | 0.369 / 0.444 | 3.461 / 3.702 |
| CPU per record | 21 ns | 10 ns | 506 ns | 575 ns | 35 ns | 52 ns | 451 ns |
| cores busy on average, median | 1.1 | 2.0 | 2.0 | 1.5 | 2.0 | 1.7 | 1.9 |
| data, median | 306.2 MB | 152.8 MB | 869.0 MB | 1082.9 MB | 183.3 MB | 339.4 MB | 945.4 MB |
| bytes per record | 40.1 | 20.0 | 113.8 | 141.8 | 24.0 | 44.4 | 123.8 |
| peak RSS, lowest–highest of 10 runs | 2.8–2.9 MB | 2.0–2.0 MB | 3.8–3.8 MB | 6.8–10.6 MB | 4.6–4.8 MB | 2.7–2.7 MB | 2.9–2.9 MB |

#### Null sink, 4 threads (4 × 2,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 155.3 M/s | 186.0 M/s | 3.6 M/s | 2.3 M/s | 57.3 M/s | 47.3 M/s | 1.3 M/s |
| total time, median | 0.052 s | 0.043 s | 2.239 s | 3.427 s | 0.140 s | 0.169 s | 6.136 s |
| total time, best / worst, s | 0.047 / 0.058 | 0.041 / 0.045 | 2.172 / 2.274 | 3.353 / 3.490 | 0.132 / 0.145 | 0.112 / 0.252 | 6.037 / 6.690 |
| CPU per run, median | 0.206 s | 0.215 s | 11.137 s | 10.770 s | 0.585 s | 0.776 s | 18.968 s |
| CPU per run, best / worst, s | 0.189 / 0.228 | 0.205 / 0.225 | 10.840 / 11.310 | 10.481 / 10.969 | 0.548 / 0.618 | 0.511 / 1.109 | 18.718 / 20.354 |
| CPU per record | 26 ns | 27 ns | 1,392 ns | 1,346 ns | 73 ns | 97 ns | 2,371 ns |
| cores busy on average, median | 4.0 | 5.0 | 5.0 | 3.1 | 4.2 | 4.5 | 3.1 |
| data, median | 307.4 MB | 153.4 MB | 873.0 MB | 1087.7 MB | 184.0 MB | 335.6 MB | 949.7 MB |
| bytes per record | 40.1 | 20.0 | 113.9 | 141.9 | 24.0 | 43.8 | 123.9 |
| peak RSS, lowest–highest of 10 runs | 3.0–3.0 MB | 2.6–2.7 MB | 3.8–3.9 MB | 8.2–9.3 MB | 7.7–7.8 MB | 2.8–4.9 MB | 2.9–2.9 MB |

#### Null sink, 8 threads (8 × 1,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 216.2 M/s | 192.8 M/s | 3.4 M/s | 2.3 M/s | 57.6 M/s | 64.0 M/s | 0.4 M/s |
| total time, median | 0.037 s | 0.042 s | 2.370 s | 3.549 s | 0.139 s | 0.125 s | 18.035 s |
| total time, best / worst, s | 0.031 / 0.057 | 0.041 / 0.044 | 2.352 / 2.455 | 3.502 / 3.600 | 0.134 / 0.145 | 0.081 / 0.171 | 17.640 / 18.319 |
| CPU per run, median | 0.288 s | 0.367 s | 21.204 s | 18.581 s | 1.109 s | 0.795 s | 68.037 s |
| CPU per run, best / worst, s | 0.251 / 0.412 | 0.355 / 0.394 | 21.096 / 22.015 | 18.294 / 18.823 | 0.991 / 1.229 | 0.582 / 1.353 | 66.999 / 69.328 |
| CPU per record | 36 ns | 46 ns | 2,650 ns | 2,323 ns | 139 ns | 99 ns | 8,505 ns |
| cores busy on average, median | 7.8 | 8.9 | 9.0 | 5.2 | 7.9 | 7.0 | 3.8 |
| data, median | 308.9 MB | 154.2 MB | 876.3 MB | 1092.1 MB | 184.9 MB | 300.7 MB | 953.4 MB |
| bytes per record | 40.1 | 20.0 | 113.7 | 141.7 | 24.0 | 39.0 | 123.7 |
| peak RSS, lowest–highest of 10 runs | 3.0–3.1 MB | 2.8–2.8 MB | 4.0–4.0 MB | 8.9–9.5 MB | 11.7–11.8 MB | 3.0–8.6 MB | 3.0–3.0 MB |

#### Null sink, 16 threads (16 × 500,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) | 10 (no check) |
| throughput, median | 210.5 M/s | 133.3 M/s | 2.5 M/s | 2.1 M/s | 57.3 M/s | 21.3 M/s | 0.4 M/s |
| total time, median | 0.038 s | 0.060 s | 3.223 s | 3.809 s | 0.140 s | 0.375 s | 17.890 s |
| total time, best / worst, s | 0.034 / 0.041 | 0.047 / 0.095 | 2.992 / 3.402 | 3.689 / 3.971 | 0.133 / 0.143 | 0.357 / 0.431 | 17.728 / 18.244 |
| CPU per run, median | 0.467 s | 0.862 s | 49.236 s | 37.258 s | 1.979 s | 5.667 s | 72.477 s |
| CPU per run, best / worst, s | 0.439 / 0.523 | 0.689 / 1.401 | 44.959 / 51.413 | 36.178 / 38.921 | 1.734 / 2.131 | 5.349 / 6.519 | 70.869 / 73.622 |
| CPU per record | 58 ns | 108 ns | 6,154 ns | 4,657 ns | 247 ns | 708 ns | 9,060 ns |
| cores busy on average, median | 12.5 | 14.7 | 15.2 | 9.8 | 14.3 | 15.1 | 4.0 |
| data, median | 311.9 MB | 155.9 MB | 884.0 MB | 1101.9 MB | 186.8 MB | 297.6 MB | 961.8 MB |
| bytes per record | 40.1 | 20.0 | 113.6 | 141.6 | 24.0 | 38.2 | 123.6 |
| peak RSS, lowest–highest of 10 runs | 3.2–3.2 MB | 3.1–3.2 MB | 4.0–4.3 MB | 8.9–10.0 MB | 19.7–19.8 MB | 8.1–18.1 MB | 3.1–3.1 MB |

#### File, 1 thread (1 × 8,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 35.8 M/s | 179.8 M/s | 3.6 M/s | 2.4 M/s | 48.5 M/s | 42.2 M/s | 3.2 M/s |
| total time, median | 0.224 s | 0.044 s | 2.195 s | 3.317 s | 0.165 s | 0.190 s | 2.500 s |
| total time, best / worst, s | 0.154 / 0.406 | 0.042 / 0.059 | 2.139 / 2.259 | 3.290 / 3.336 | 0.162 / 0.178 | 0.178 / 0.202 | 2.409 / 2.600 |
| CPU per run, median | 0.218 s | 0.110 s | 4.318 s | 4.971 s | 0.327 s | 0.307 s | 4.256 s |
| CPU per run, best / worst, s | 0.208 / 0.246 | 0.104 / 0.123 | 4.188 / 4.460 | 4.933 / 5.005 | 0.319 / 0.339 | 0.291 / 0.327 | 4.102 / 4.318 |
| CPU per record | 27 ns | 14 ns | 540 ns | 621 ns | 41 ns | 38 ns | 532 ns |
| cores busy on average, median | 1.1 | 2.5 | 2.0 | 1.5 | 2.0 | 1.6 | 1.7 |
| data, median | 306.2 MB | 152.8 MB | 869.0 MB | 1082.9 MB | 183.3 MB | 286.6 MB | 945.4 MB |
| bytes per record | 40.1 | 20.0 | 113.8 | 141.8 | 24.0 | 37.5 | 123.8 |
| peak RSS, lowest–highest of 10 runs | 2.9–3.0 MB | 2.5–2.6 MB | 3.7–3.8 MB | 7.3–11.1 MB | 4.6–4.6 MB | 2.7–3.8 MB | 2.9–2.9 MB |

#### File, 4 threads (4 × 2,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 79.6 M/s | 150.9 M/s | 3.5 M/s | 2.2 M/s | 47.6 M/s | 56.3 M/s | 1.0 M/s |
| total time, median | 0.101 s | 0.053 s | 2.308 s | 3.695 s | 0.168 s | 0.142 s | 8.035 s |
| total time, best / worst, s | 0.072 / 0.235 | 0.049 / 0.070 | 2.287 / 2.351 | 3.640 / 3.812 | 0.161 / 0.177 | 0.077 / 0.208 | 7.717 / 8.946 |
| CPU per run, median | 0.209 s | 0.281 s | 11.484 s | 11.463 s | 0.697 s | 0.570 s | 22.807 s |
| CPU per run, best / worst, s | 0.200 / 0.220 | 0.265 / 0.350 | 11.382 / 11.655 | 11.202 / 11.916 | 0.634 / 0.733 | 0.351 / 0.792 | 22.074 / 24.534 |
| CPU per record | 26 ns | 35 ns | 1,436 ns | 1,433 ns | 87 ns | 71 ns | 2,851 ns |
| cores busy on average, median | 2.0 | 5.3 | 5.0 | 3.1 | 4.1 | 4.2 | 2.8 |
| data, median | 307.3 MB | 153.4 MB | 873.0 MB | 1087.7 MB | 184.0 MB | 310.5 MB | 949.7 MB |
| bytes per record | 40.1 | 20.0 | 113.9 | 141.9 | 24.0 | 40.5 | 123.9 |
| peak RSS, lowest–highest of 10 runs | 3.0–3.1 MB | 2.6–2.7 MB | 3.8–3.9 MB | 8.7–9.7 MB | 7.6–7.8 MB | 3.4–4.1 MB | 3.0–3.0 MB |

#### File, 8 threads (8 × 1,000,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 98.8 M/s | 148.1 M/s | 3.2 M/s | 2.1 M/s | 47.8 M/s | 58.2 M/s | 0.4 M/s |
| total time, median | 0.081 s | 0.054 s | 2.476 s | 3.839 s | 0.168 s | 0.138 s | 18.468 s |
| total time, best / worst, s | 0.074 / 0.153 | 0.052 / 0.056 | 2.463 / 2.571 | 3.791 / 3.897 | 0.160 / 0.179 | 0.097 / 0.245 | 18.228 / 18.768 |
| CPU per run, median | 0.275 s | 0.500 s | 22.085 s | 20.044 s | 1.325 s | 0.998 s | 66.417 s |
| CPU per run, best / worst, s | 0.252 / 0.283 | 0.487 / 0.523 | 21.971 / 22.478 | 19.847 / 20.372 | 1.253 / 1.446 | 0.631 / 1.938 | 65.459 / 67.458 |
| CPU per record | 34 ns | 62 ns | 2,761 ns | 2,506 ns | 166 ns | 125 ns | 8,302 ns |
| cores busy on average, median | 3.4 | 9.3 | 8.9 | 5.2 | 7.9 | 7.1 | 3.6 |
| data, median | 308.8 MB | 154.2 MB | 876.3 MB | 1092.1 MB | 184.9 MB | 294.4 MB | 953.4 MB |
| bytes per record | 40.1 | 20.0 | 113.7 | 141.7 | 24.0 | 38.2 | 123.7 |
| peak RSS, lowest–highest of 10 runs | 3.1–3.2 MB | 2.8–2.8 MB | 3.5–4.0 MB | 9.4–9.8 MB | 11.7–11.8 MB | 3.8–4.7 MB | 3.0–3.0 MB |

#### File, 16 threads (16 × 500,000 records)

| | p8 | NanoLog | fmtlog | Quill | BqLog | Binlog | spdlog |
|---|---|---|---|---|---|---|---|
| runs (delivery check) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) | 10 (all OK) |
| throughput, median | 92.0 M/s | 36.5 M/s | 2.5 M/s | 1.9 M/s | 48.8 M/s | 78.0 M/s | 0.4 M/s |
| total time, median | 0.087 s | 0.219 s | 3.251 s | 4.288 s | 0.164 s | 0.103 s | 18.871 s |
| total time, best / worst, s | 0.079 / 0.269 | 0.105 / 0.446 | 3.066 / 3.452 | 3.954 / 4.351 | 0.162 / 0.173 | 0.082 / 0.156 | 18.643 / 19.186 |
| CPU per run, median | 0.408 s | 3.218 s | 49.525 s | 42.120 s | 2.427 s | 0.797 s | 70.432 s |
| CPU per run, best / worst, s | 0.399 / 0.469 | 1.502 / 6.684 | 46.908 / 51.141 | 38.762 / 42.692 | 2.318 / 2.555 | 0.571 / 1.236 | 66.920 / 72.245 |
| CPU per record | 51 ns | 402 ns | 6,191 ns | 5,265 ns | 303 ns | 100 ns | 8,804 ns |
| cores busy on average, median | 4.7 | 14.9 | 15.3 | 9.8 | 14.8 | 7.7 | 3.8 |
| data, median | 311.9 MB | 155.9 MB | 884.0 MB | 1101.9 MB | 186.8 MB | 284.5 MB | 961.8 MB |
| bytes per record | 40.1 | 20.0 | 113.6 | 141.6 | 24.0 | 36.6 | 123.6 |
| peak RSS, lowest–highest of 10 runs | 3.2–3.3 MB | 3.1–3.2 MB | 4.0–4.4 MB | 9.6–10.4 MB | 19.7–19.9 MB | 8.5–22.0 MB | 3.1–3.2 MB |

560 runs in all, none failed or timed out. All 280 file runs passed the delivery check; the null-sink runs have no
check.
