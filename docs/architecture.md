<!-- Author: Ioannis Brant-Ioannidis -->

# Architecture

This page explains how fbmp works inside, and which techniques it takes from other high-speed libraries.

## The idea in one paragraph

A client builds a Session: a parser, a filter and options, compiled once. fbmp then reads the inputs and cuts big ones into slices at record starts. It parses the slices on a few fast cores and delivers the matching records in input order. Each slice is read in **one pass**: finding lines, the SIMD prefilter, parsing and filtering all run while the bytes are in the CPU cache. Text is not copied: a record's attribute values point into the input bytes, which stay memory-mapped or owned by the results.

## Source layout

| Path | What it holds |
|---|---|
| `include/fbmp/` | Public API: `fbmp.h` (Context, Session, Input, Stream, Results), `record.h` (the unified record and batches), `filter.h`, `parser.h` (the extension contract and the registry), `plugin.h` (the C plugin ABI), `plugin_sdk.h` (the header-only C++ SDK for plugins), `types_c.h` (C types shared by both C headers), `parsers.h` (built-in parsers), `lines.h` (SIMD line framing for parser authors), `text_util.h` (time and number helpers), `status.h`, `fbmp_c.h` |
| `src/core/` | Time parsing, names |
| `src/simd/` | SIMD kernels with runtime dispatch: `simd_neon.cc`, `simd_avx2.cc`, scalar versions in `simd_dispatch.cc` |
| `src/platform/` | Files and memory maps, loading shared libraries, virtual memory, CPU detection, thread pool and CPU governor (adapted from fbme) |
| `src/input/` | Loading inputs: files, ranges, deflate (libdeflate), decoders, folder walks and globs |
| `src/engine/` | Sessions, slicing, prefilter, sequencer, the record sink, streams, filter compiler, regex |
| `src/parsers/` | The built-in parsers, their list (`builtin_list.cc`) and the registry |
| `src/plugin/` | The plugin ABI: the adapter from C function tables to `Parser` (`c_parser.cc`) and plugin loading (`plugin_loader.cc`) |
| `parsers/contrib/` | Parsers compiled in with `FBMP_EXTRA_PARSERS` (an example: `example_kv`) |
| `src/capi/` | The C API |
| `third_party/` | simdjson v5.2.0 (Apache-2.0), libdeflate v1.26 (MIT), both unmodified |
| `examples/` | The fbme bridge (`fbme_bridge.h`), a demo and an end-to-end test; `plugin_colon/`, a parser plugin built on its own; `csharp/`, a parser written in C# |
| `tests/`, `bench/`, `fuzz/` | GoogleTest tests, the benchmark harness, libFuzzer targets |

## How a Parse() runs (`src/engine/session.cc`)

1. **Window.** Inputs are processed in windows: at most 1024 inputs, and at most half the Context's `memory_budget` of decoded or gathered data held at once (between 64 MB and 1 GB). The budget defaults to `memory_budget_percent` of RAM (75%), at most `max_memory_budget` (16 GB), the same rule as fbme.
2. **Load in parallel** (`src/input/loader.cc`):
   - **Files:** big local files are memory-mapped with `MADV_SEQUENTIAL` and `MADV_WILLNEED`; small ones are read.
   - **Ranges:** one range is parsed in place from a map of the archive. Several extents are gathered into one buffer.
   - **Deflate:** decoded with libdeflate into a padded buffer, and the CRC-32 is checked if given.
   - **Decoders:** the caller's `Decoder` fills a buffer.
   - **Every input:** the encoding is detected (`src/core/encoding.cc`). UTF-16 is converted to UTF-8 in two passes (count, then write), with a fast path for four ASCII code units at a time. A UTF-8 BOM is skipped, and `Parser::BeginInput()` may consume a header (CSV).
   - **Streams** hold their first 256 bytes until the encoding is known, then convert each piece. A code unit or surrogate pair cut between pieces is kept for the next one.
3. **Slice.** An input bigger than `slice_bytes` (16 MB) is cut into slices:
   - A cut point moves forward to the next line start, then to the next line where `IsRecordStart()` is true. So a multi-line record never splits.
   - Cut points depend only on the bytes, so the result is the same for any thread count. A test checks this for 1–8 threads and several slice sizes.
   - Formats that are not splittable (CSV with newlines in quotes) stay one slice.
4. **Skip (optional).** With `assume_sorted` and a `TimeRange`, the first record of each slice is parsed. Slices that cannot hold a match are skipped.
5. **Parse the slices in parallel.** Workers take the next slice with one atomic counter (ggml's dynamic chunking). Each slice runs either a full parse or the prefilter loop (below).
6. **Deliver in order.** A sequencer hands slice results over strictly in order:
   - It adds the line count of earlier slices to line numbers.
   - It applies `max_records`.
   - It calls the batch callback (from one thread at a time) or collects the batches.
   - An action from the callback (`kSkipRestOfInput`, `kStopAll`) stops the work that has not started yet.

## The CPU limit (`src/platform/cpu_governor.h`)

`ContextOptions::max_cpu_percent` works in two steps:

1. **Fewer threads.** The pool gets at most `ceil(logical cores × percent / 100)` threads, the caller included.
2. **Pacing.** The thread count alone overshoots: 90% of 4 cores is 3.6 cores, but only 3 or 4 threads can run. So the pool shares a credit of CPU time between its threads:
   - The credit grows with wall time at 3.6 core-seconds per second, up to 100 ms worth. So idle time can't be saved up for a long burst.
   - Each job's run time is taken from the credit. A thread that finds the credit below zero sleeps until it is back at zero.
   - Jobs are slices of about 16 MB, about 10 ms each. So the pauses are short and the use is smooth, with no checks inside the parsers.
   - Run time is wall time around each job, measured with a steady clock. It is the same on every OS. Time a job spends waiting (page faults, I/O) counts as busy, so the real CPU use can only be lower than the limit.

At 100% the pool has no governor at all, so the default path is unchanged. On the 1,000-archive test (Apple M4, 10 logical cores), a 36% limit (3.6 cores) gave 3.62 busy cores and 6.1 s instead of 5.7 s. A 15% limit (1.5 cores) gave 1.51 busy cores. The records were the same in every run.

## The prefilter (the biggest speedup)

When compiling the filter, fbmp finds the literals that every matching record must contain:

| Filter part | Literals it gives |
|---|---|
| AND | the most selective child's literals |
| OR | the union of its children's literals, if every child has some |
| NOT, time, none | none |
| Regex | its longest required run of plain characters |

A literal from an attribute predicate (`AttrEquals`, `AttrContains`) is used only if the parser copies attribute values as they are (`ParserCaps::raw_field_text`) and the literal has no quote, backslash or newline. JSON escapes could hide a literal, so JSON attributes never feed the prefilter. A level filter such as `AttrEquals("level", "ERROR")` is an attribute predicate, so it feeds the prefilter too.

Then, per slice (`PrefilterSlice`):
1. Search the raw bytes for the literals (SIMD).
2. On a hit, step back to the record's first line, and forward to the next record start.
3. Parse just that record, and continue after it.
4. Count newlines in the skipped gaps with the SIMD byte counter, so line numbers stay exact.

If hits are dense (the parsed bytes are more than a third of what was walked), the prefilter switches to a plain full parse of the rest of the slice. A test checks that prefilter and full parse give identical results for many filters.

## The unified record and batches (`include/fbmp/record.h`)

Records are stored in `RecordBatch`es of up to 4096, column by column: arrays of timestamps, time flags, record flags, raw spans, offsets, line numbers, and an attribute table.

The timestamp is the only fixed slot. Everything else is the key-value list the parser builds through `RecordSink::AddAttribute*()`. Each entry is a key span and a value span. The engine defines no keys of its own; it stores the list and hands it to the client.

How spans work:
- A span is 8 bytes: an offset and a length. The high bit of the offset says whether the text is in the input or in the batch's own buffer (for unescaped strings, or everything with `copy_strings`).
- The batch holds a `shared_ptr` to the input bytes, so memory maps live as long as the results.

How the sink writes a record (`src/engine/sink.cc`):
- The columns are sized for a full batch up front, so writing a record is a few indexed stores.
- Attributes are appended to one table per batch. `AddAttributeFixedKey()` copies a fixed key (like syslog's `hostname`) once per batch, not once per record.
- `Commit()` runs the compiled filter on the open row. A rejected row is simply not counted.

## SIMD kernels (`src/simd/`)

Each kernel has a scalar version and a NEON (ARM64) or AVX2 (x86-64) version. The best one is picked once per process, and called through a function pointer once per buffer, never per byte.

| Kernel | Method |
|---|---|
| Line framing (`include/fbmp/lines.h`) | 64 bytes → one 64-bit mask of `'\n'` (NEON: compare, AND with bit weights, pairwise adds; SSE2: movemask), walked with count-trailing-zeros. |
| Byte count | Compare and subtract into byte counters, widened every 63 rounds (NEON `vaddlvq`, AVX2 `vpsadbw`). |
| One literal | "Packed pair": compare the literal's two rarest bytes (picked with a byte-frequency table) at 16/32 positions at once, then verify. Case-insensitive search ORs in `0x20` only where the literal has letters. |
| 2–64 literals | Teddy: nibble lookup tables (`vqtbl1q` / `pshufb`) on the first 1–3 bytes give a bucket bitmask per position, then candidates are verified. |
| CSV quotes | simdcsv: quote, delimiter and newline masks per 64 bytes. A prefix XOR of the quote mask gives "inside quotes", which removes delimiters and newlines there. |

Differential tests compare every kernel with a naive version on random and adversarial input: block edges, every offset, case variants, an all-newline buffer for counter overflow. `fuzz/search_fuzzer.cc` does the same with random input.

## Text helpers (`src/core/text_util.cc`)

- **Timestamps:** fixed-format fast paths for ISO 8601 / RFC 3339, RFC 3164, CLF and epochs.
  - Eight-digit fractions are parsed with SWAR: three multiplies (Lemire / fast_float).
  - A per-thread **date memo** caches the last `YYYY-MM-DD` seen, so calendar math runs about once per day of log, not per line.

## Parsers

| Parser | How it works |
|---|---|
| `pattern` | The template is compiled once into steps (literal, spaces, time, field-until-literal). Each step runs once per line; there is no backtracking. |
| `jsonl` | simdjson On-Demand, one document per line, from a per-thread parser. Simdjson may read 64 bytes past a line; near the end of a buffer the line is copied to a padded scratch buffer. Keys are compared raw; only wanted values are read. |
| `syslog` | A direct scanner for RFC 5424 (with structured data) and RFC 3164. |
| `logfmt` | A table-driven scanner (one lookup per byte). |
| `csv` | The 64-byte mask method above. The header is read in `BeginInput()` and turned into a column-to-key map. |

## Parsers from outside the library

There are three ways to add a parser (see [writing-parsers.md](writing-parsers.md)). The engine sees only `Parser` in every case:

- **Registry.** `Registry` maps names to `ParserProvider`s. The built-ins and the `FBMP_EXTRA_PARSERS` folders come from one explicit list (`src/parsers/builtin_list.cc`, partly generated by `cmake/ExtraParsers.cmake`), not from static initializers that a linker could drop. `SessionSpec::registry` lets a session use a registry other than the global one.
- **C ABI adapter** (`src/plugin/c_parser.cc`). A parser from a plugin file, or from C/C#/Python in the same process, is a `fbmp_parser_vtable`. `CParser` wraps it in a `Parser`, and a static `fbmp_sink_api` table forwards the C sink calls to `RecordSink`. That is the only place where C and C++ meet. Plugin states are wrapped in a `ParserState` that calls the plugin's `destroy_state()`.
- **Lifetime.** Each parser holds a shared reference to its type, and the type holds the plugin's library. So unloading a plugin removes its names, but the file stays mapped until the last session using it is gone.
- **Loading** (`src/plugin/plugin_loader.cc`, `src/platform/dynamic_library_*.cc`). `dlopen` with `RTLD_LOCAL`, or `LoadLibraryExW` with the plugin's own folder searched first. fbmp checks the optional `fbmp_plugin_abi_version` export, calls `fbmp_plugin_init` with the host function table, and registers what it collected all at once, or nothing. Builds with AddressSanitizer keep libraries mapped, because ASan reports false errors when another library is later mapped at the same address.
- **Cost.** A plugin pays one indirect call per sink call: about 1 ns per record on the "colon" example (2.06 → 1.94 GB/s on one Apple M4 core).

## Streams (`src/engine/stream.cc`)

Pieces are appended to a buffer that keeps 64 zero bytes of padding. After each piece, the complete records at the front are parsed and dropped. A record is complete when a later complete line starts a new record. The backwards search for that line only looks at the new bytes, so a long record costs linear time, not quadratic. Formats that are not splittable are parsed once, at the end.

## Research: what fbmp takes from fast libraries, and what it does not

### llama.cpp / ggml

| Technique | Taken? | In fbmp |
|---|---|---|
| `mmap` plus `madvise` / prefetch when loading models | Yes | File and archive inputs are mapped with `MADV_SEQUENTIAL` and `MADV_WILLNEED`. Records point into the map. |
| One buffer per context, bump allocation, no `malloc` per tensor | Partly | Batch columns are sized once per batch and written by index. Decoded inputs get one padded buffer. Per-thread scratch (simdjson parser, libdeflate decompressor) is made once and reused. There is no general arena yet: batches use `std::vector`. |
| Per-ISA kernels with runtime dispatch | Yes | `src/simd/`, chosen once per process. |
| Fixed-size blocks matched to the SIMD width | Yes (the idea, not the quantization) | 64-byte blocks and masks everywhere. Columnar batches of 4096. |
| Quantization | No | Log data must be exact. |
| Persistent thread pool, spin-then-sleep, atomic chunk counter | Yes | The thread pool comes from fbme: one atomic counter hands out slices, and idle workers spin about 20–50 µs before sleeping. It uses performance cores only. |
| Barrier after every graph op | No | Slices are independent and merged by the sequencer. |
| Operator fusion | Yes | Framing, prefilter, parse and filter in one pass over each slice. |
| Backend interface + registry | Yes | `Parser` + `ParserProvider` + `Registry`, and plugin files through a C ABI. |
| GPU offload | No | Parsing is limited by memory and branches; copying to a GPU costs more than parsing. |
| GGUF-style on-disk format | No | Possible later for an index cache. |

### simdjson

- **Taken:** the two-stage idea (bit masks of structural bytes per 64-byte block, then walk the set bits) for line framing and CSV.
- **Taken:** On-Demand parsing ("only what is touched") as projection.
- **Taken:** simdjson itself, vendored, for JSONL.

### ripgrep / Rust memchr / Hyperscan

- **Taken:** search the whole buffer, then find the line around a hit.
- **Taken:** packed-pair search for one literal, and Teddy for small literal sets.
- **Not taken:** the full Hyperscan engine (too big, x86-centric).

### Lemire SWAR / fast_float

- **Taken:** eight-digit parsing with three multiplies.

### simdcsv / DuckDB

- **Taken:** prefix-XOR quote masks for CSV, and columnar result batches.

### Not used

- `std::regex` (too slow). PCRE2 with JIT is used instead, and only after a literal prefilter.
- `io_uring` (Linux only).
- Exceptions and RTTI (off in the library, as in fbme).

## Performance targets

| Target | Measured (Apple M4, one P-core) | Met? |
|---|---|---|
| Framing at memory bandwidth, at least 10 GB/s | The newline-count kernel: 54 GB/s. Framing **and** building a record per line: 6.9 GB/s (15.4 GB/s on 4 cores). | The kernel: yes. Per-record framing: **no**. Each record costs about 15 ns, framing included. Reaching 10 GB/s needs column-wise batch filtering instead of per-row work. |
| Selective literal filter, at least 8 GB/s | 10.0 GB/s (`rg -F`: 7.1 GB/s) | Yes |
| `pattern` / `logfmt` / `syslog`, at least 1 GB/s | 1.38 / 1.23 / 1.62 GB/s | Yes |
| `jsonl`, at least 0.8 GB/s | 1.28 GB/s | Yes |
| Near-linear scaling | 3.0–3.3× on 4 P-cores for full parses | Partly |

## Known limits

- **Windows:** the code paths are written but have not been compiled or run.
- **JSONL:** parsed one document per line. simdjson's `iterate_many` would be faster for dense NDJSON, but makes per-record spans and the prefilter harder.
- **Stream batching:** a Stream hands over batches when 4096 records are full, or at the end. Callbacks therefore see records later than they could.
- **Bridge decoder:** for MSZIP/LZX/nested files, the bridge's decoder runs one fbme request per file. That is simple, but slower than fbme's callback mode for many files.
