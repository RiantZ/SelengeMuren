# NanoLog limitations

[PlatformLab/NanoLog](https://github.com/PlatformLab/NanoLog), C++17 runtime, commit `2a94d70`, as read from its sources.
Base limitations that matter when comparing it with p8.

## Call site is a macro expansion

- `NANO_LOG` expands to a `do { ... } while(0)` block with its own `static int logId = -1`.
  Every expansion in the sources has its own variable: block scope, lifetime of the process.
- The first call registers the site under a mutex (`RuntimeLogger::registerInvocationSite`): `logId` becomes the
  index in `invocationSites`, which is the `fmtId` written into each record.
- `fmtId` depends on the order of first calls, so it differs between runs; it is meaningful only with the dictionary
  of its own log file.
- A template instantiation gets its own `logId`; two `NANO_LOG` with the same format are two sites.
- The fast path reads `logId` as a plain `int` written under the mutex by another thread: formally a data race.

## Format must be a compile-time literal

- `log()` takes the format as `const char (&format)[M]`; `countFmtParams`, `getNumNibblesNeeded` and
  `analyzeFormatString` are `constexpr` and derive the argument types and the `compress<Ts...>` function from it.
- No runtime format, no `va_list` entry point.

## No embedding into another logger

- A wrapper function cannot call `NANO_LOG(fmt, ...)`: `fmt` is not `constexpr` and C `...` cannot be forwarded.
- Even if it could, every call through the wrapper would share one `logId`, one dictionary entry and one format.
- Only a wrapper macro around `NANO_LOG` works; a fixed `"%s"` format works but formats and copies the text on the
  hot path.
- Not usable from other languages (Go through cgo, Rust, Python) without a C preprocessor and `constexpr` formats.
- p8 has `p8_log_sent_emb(..., ip_format, va_list *)`: the site is found at run time by the hash of file + line,
  the argument types are parsed once per descriptor.

## What a record carries

- In the file: packed `fmtId`, timestamp delta, argument size nibbles, packed integer arguments, raw strings
  (about 8 bytes for `"thread %u message %u"`).
- Per call site, once, in the dictionary: file, line, severity, format (and the function name with our patch;
  upstream has none).
- No OS thread ID: a thread is the internal number of its staging buffer, in each `BufferExtent` header.
- Severity is fixed per call site, not per call. No trace ID, attributes, modules or CPU.

## Packing gains only on small integers

- `BufferUtils::pack` stores only the significant bytes of an integer (little-endian: copies 8 bytes, advances the
  pointer by 1..8); the byte count goes into a 4-bit nibble, two nibbles per byte. Negative values with a smaller
  absolute value are stored negated, nibble code 9..15; a value of 2^56 or more in absolute value is stored as
  8 unsigned bytes.
- `fmtId` and the timestamp lengths share the 1-byte record header (2 + 4 bits); the timestamp is a delta from the
  previous record of the same buffer extent, so records decode only sequentially.
- A full 64-bit integer costs 8.5 bytes (9 when it is the only argument): hashes, IDs, addresses, random values gain
  nothing and a record of such values is a bit larger than its raw size.
- `double` / `float` are stored verbatim (8 / 4 bytes) plus the nibble; strings are copied byte for byte.
- Sparse records make the timestamp delta longer: seconds apart at 24 MHz take 3-4 bytes.
- The 7x smaller files than p8 in this bench come from small integers and frequent records, not from general
  compression.

## Ordering is the reader's job

- The background thread writes `BufferExtent` blocks of each thread's staging buffer in round-robin; records are in
  time order only inside one block.
- `Log::Decoder::decompressTo()` merges by timestamp, buffering 3 "stages" of blocks: a heuristic tied to the staging
  buffer implementation, not a guarantee. `getNextLogStatement()` and `decompressUnordered()` return file order.
- No batch timestamp like `s_p8_batch.mu_timestamp`: a reader cannot know that everything before time T is complete,
  so a live stream cannot be merged with a guarantee.

## Compression is on one background thread

- Producers only copy raw arguments into their staging buffer (16-byte header + arguments).
- One compression thread packs and writes everything; if it falls behind, staging buffers fill up and producers
  block. Strings are not compressed.

## Platform and build

- Linux x86-64 only upstream: `rdtsc`, `lfence`/`sfence`, `__NR_gettid`, `cpu_set_t`, `sched_getcpu`, `fdatasync`,
  `O_NOATIME`, `O_DIRECT`, `<bits/algorithmfwd.h>`. Our `nanolog_darwin_arm64.patch` ports it to macOS / arm64.
  Upstream fences are x86 semantics; on arm64 the consumer needed an extra fence.
- No Windows support (POSIX aio, pthread).
- No CMake build and no releases; the last commit is from 2020-12-21.
- Buffer sizes are compile-time constants in `Config.h` (staging per thread, two output buffers); upstream default is
  1 MB x threads + 2 x 64 MB. The patch makes them overridable by macros.
- The C++17 runtime still references `GeneratedFunctions::numLogIds` from the preprocessor build: needs a stub.
- `sync()` upstream waits on a condition variable without a predicate: a spurious wakeup ends it early.
- The log file opens with `O_APPEND`: an existing file is appended to; a static-init default file
  (`./compressedLog`) is created before `setLogFile()`.
