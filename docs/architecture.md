# Internal Architecture

`fbmp` is structured as a layered C++20 library compiled without exceptions or RTTI (`-fno-exceptions -fno-rtti` on Unix; `/EHs-c- /GR-` on MSVC). All object files are compiled once into an `OBJECT` target (`fbmp_objects`) and linked into both the static library (`fbmp` / `fbmp_static` on Windows) and the shared library (`fbmp_shared`, output name `fbmp`, version `4.0.0`, SOVERSION `4`).

## High-Level Pipeline

```
Client (C++ / C ABI / C# P/Invoke)
  │
  ├── Context (ThreadPool + CpuGovernor + SIMD dispatch + cached License)
  │
  └── Session (immutable Parser + CompiledFilter + Tag/Probe filters + LiteralSearcher)
        │
        ├── Parse(inputs) ──▶ Windowed execution (up to 1024 inputs, window_bytes budget)
        │     1. Parallel input load (mmap / read / gather ranges / libdeflate / Decoder)
        │     2. Encoding detection & transcoding to UTF-8 + Parser::BeginInput
        │     3. Deterministic slicing at record boundaries (MakeSlices)
        │     4. Parallel slice execution: SIMD prefilter -> Parser::ParseBlock -> SinkCore
        │     5. Sequenced ordered delivery (line number fixup, max_records, record_limit, callback)
        │
        ├── ParseBytes(data) ──▶ Single-threaded parse on caller thread
        │
        └── OpenStream() ──▶ Incremental chunked buffer + encoding + prefilter + Parser::ParseBlock
```

## Core Components

### Context and Resource Management (`src/engine/session.cc`, `src/platform/`)

`fbmp::Context` owns `internal::ContextCore`, which initializes:

1. **Hardware and limit resolution (`ResolveContext`)**: Reads performance core count, logical CPU count, and physical RAM (`src/platform/cpu.cc`). Resolves `threads` (default: performance cores, clamped to `[1, kMaxThreads]`), `memory_budget` (default: 75% of RAM capped at 16 GB, or 1 GB fallback), `window_bytes` (half of `memory_budget`, clamped to `[64 MB, 1 GB]`), and `max_cpu_percent`.
2. **Thread pool and CPU governor (`src/platform/thread_pool.cc`, `src/platform/cpu_governor.cc`)**: When `max_cpu_percent < 100`, `ResolveContext` lowers the thread count to `min(threads, ceil(logical * percent / 100))` and configures `CpuGovernor` with `busy_cores = logical * percent / 100.0`. `CpuGovernor` maintains a steady-clock credit bucket (default 100 ms window) that paces workers before each job (`Wait`) and charges wall-clock execution time after (`Charge`).
3. **SIMD runtime dispatch (`src/simd/simd_dispatch.cc`)**: Picks `kNeon` (ARM64), `kAvx2` (x86-64 with AVX2), or `kScalar` once per `Context` and binds the `CountByte` function pointer.
4. **libdeflate warmup (`WarmLibdeflate`)**: Runs a one-time `std::call_once` CRC-32 and empty-block inflate so libdeflate's internal CPU feature dispatch initializes before worker threads start.
5. **License verification (`src/license/license.cc`)**: Resolves and verifies the `FBM1` license once at `Context` creation and caches `VerifiedLicense` for O(1) checks in `Session::Create`, `Parse`, and `OpenStream`.

### Parser Registry and Extensibility (`src/parsers/`, `src/plugin/`)

`fbmp::Registry` maps parser names to `std::shared_ptr<const ParserProvider>` behind a `std::mutex`. `Registry::Global()` is lazily allocated and never destroyed.

- **Built-in parsers (`src/parsers/builtin_list.cc`)**: An explicit `constexpr` array (`kBuiltinParsers`) registers `lines`, `pattern`, `jsonl`, `syslog`, `logfmt`, `csv`, and `xml`. Explicit registration prevents linkers from stripping unreferenced translation units from static libraries.
- **Compile-time extra parsers (`cmake/ExtraParsers.cmake`)**: Setting `-DFBMP_EXTRA_PARSERS=<folder1;folder2>` includes each folder's `parser.cmake`, which calls `fbmp_add_parser(NAME ... FACTORY ... HEADER ... SOURCES ...)`. CMake appends the sources to `FBMP_SOURCES` and generates `${PROJECT_BINARY_DIR}/generated/fbmp_extra_parser_headers.inc` and `fbmp_extra_parser_entries.inc`, which `src/parsers/builtin_list.cc` includes directly.
- **Runtime plugins (`src/plugin/plugin_loader.cc`, `src/plugin/c_parser.cc`)**: `Registry::LoadPlugin` opens a shared library via `DynamicLibrary` (`dlopen` on POSIX, `LoadLibraryW` on Windows), resolves `fbmp_plugin_init` and optional `fbmp_plugin_abi_version` (checking `FBMP_PLUGIN_ABI_VERSION == 1`), and passes a `fbmp_host_api` table (`register_parser`, `parse_time`, `parse_uint64`) and a staging `fbmp_registrar`. Registration is all-or-nothing via `Registry::RegisterAll`. Each registered `CParserType` holds a `std::shared_ptr<const void>` reference to the `DynamicLibrary`, keeping the shared object loaded until the parser is unregistered and all active sessions using it are destroyed.

### Columnar Record Storage and Sink (`include/fbmp/record.h`, `src/engine/sink.cc`)

Records are stored in structure-of-arrays `RecordBatch` containers with capacity `RecordBatch::kCapacity = 4096`:

- Fixed columns: `timestamp_ns_`, `time_flags_`, `flags_`, `raw_`, `offset_`, `line_`, `attr_begin_`, `attr_count_`.
- Optional columns: `tags_` (populated when `SessionSpec::tags` is non-empty or in explain sessions) and `probes_` (`size() * probe_words_` `uint64_t` words, explain sessions only).
- Text storage: `Span{offset, length}` references either the unowned input buffer (`base_`) when bit 31 (`kOwnedBit = 0x80000000u`) is clear, or the batch's owned byte buffer (`heap_`) when bit 31 is set. `copy_strings = true` (always on for streams) rebases all spans into `heap_` on commit. `RecordSink::AddAttributeFixedKey` caches up to 64 repeated literal keys per batch in `SinkCore::keys_` by pointer address so each key is copied at most once per batch.
- In callback mode (`SessionSpec::on_batch`), `BatchPool` recycles `RecordBatch` allocations across workers.

### Filter Compilation and SIMD Prefiltering (`src/engine/filter_compile.cc`, `src/simd/`)

When a `Session` is created, `CompiledFilter::Compile` transforms the `Filter` AST into a flat `std::vector<CNode>`:

1. Pushes `NOT` nodes down to leaf predicates (negation normal form).
2. Orders `AND` / `OR` children by evaluation cost (time range before text, text before regex).
3. Computes `needed_fields()` (`kWantTimestamp`, `kWantAttributes`) for parser field projection.
4. Extracts a top-level time range `[time_from, time_to)` when present (used by `assume_sorted` slice skipping).
5. Extracts required literal sets (`required_literals()`, up to 64 literals). For attribute equality predicates, if `ParserCaps::raw_field_text` is true, the compiler asks `Parser::RequiredContext(attr, value)` for surrounding format literals (such as `<T>...</T>` in `pattern`). For regex predicates, `RequiredRegexLiteral` extracts the longest required literal substring.

`LiteralSearcher` compiles the required literals into a SIMD kernel:

- **Single literal**: Packed-pair search selecting the two rarest bytes (`Commonness()` table) and scanning with NEON, AVX2, or scalar code.
- **2 to 64 literals**: Teddy multi-substring search using 1-to-3-byte nibble shuffle masks (`lo`/`hi` 16-byte tables) grouped into up to 8 buckets, followed by exact verification (`VerifyTeddy`).

During slice or stream execution, when `searcher.valid()` and `caps.splittable` are true (and not in an explain session), the engine scans raw bytes for literal hits, expands each hit back to the enclosing record start and forward to the record end, skips non-matching bytes (counting newlines via `CountByte` if `line_numbers` is enabled), and calls `Parser::ParseBlock` only on candidate records. If hit density exceeds 1/3 of scanned bytes after 64 hits, the prefilter disables itself for the remainder of the slice/chunk.

### Streaming and Buffering (`src/engine/stream.cc`)

`fbmp::Stream` processes a single input fed incrementally in order (`Feed(data, offset, last)`).

- Incoming bytes are staged in `first_bytes` until `kDetectBytes` (or `last = true`) to detect encoding. If UTF-16 or single-byte, streaming converters (`Utf16Converter`, `SingleByteConverter`) transcode into UTF-8 before appending to `buf`.
- `buf` always maintains `kPadding` (64) zero bytes after valid data so parsers (including `simdjson`) and SIMD line scanners can read past the end safely.
- On each `Feed`, `Stream` parses complete records at the front of `buf` (up to the last complete line, or for multiline parsers up to the start of the last record start line) and advances `start`, compacting with `memmove` only when capacity is needed.
- `Stream` always enables `copy_strings = true` so emitted `RecordBatch`es remain valid after `buf` is compacted or reused.
- `Finish()` flushes any remaining buffered record and returns `Results`; `Abort()` discards buffered data and makes `Finish()` return `kAborted`.

### Vendored and Optional Third-Party Libraries

| Library | Location / Discovery | Usage | Symbol Isolation |
|---|---|---|---|
| `libdeflate` | Vendored in `third_party/libdeflate/` (`cmake/Libdeflate.cmake`) | Raw deflate decompression (`Codec::kDeflate`) and CRC-32 verification in `src/input/loader.cc`. Compressor (`fbmp_libdeflate_compress`) is only linked into tests and benchmarks. | All symbols prefixed with `fbmp_libdeflate_*` via `cmake/libdeflate_prefix.h` and hidden in `libfbmp` (`-unexported_symbol` on macOS, version script `fbmp_exports.map` on Linux). |
| `simdjson` | Vendored single-header amalgamation in `third_party/simdjson/` (`cmake/Simdjson.cmake`) | On-Demand JSON parsing in `src/parsers/jsonl.cc`, built with `SIMDJSON_EXCEPTIONS=0`, `-fno-exceptions -fno-rtti`. | Hidden visibility (`CXX_VISIBILITY_PRESET hidden`). |
| `PCRE2` | System library (`pcre2-8`) via `cmake/Pcre2.cmake` (`FBMP_WITH_PCRE2=AUTO\|ON\|OFF`) | `Filter::Regex` with `PCRE2_UTF | PCRE2_MATCH_INVALID_UTF`, best-effort `pcre2_jit_compile`, and `thread_local` match data in `src/engine/regex.cc`. | When `FBMP_PCRE2_STATIC=ON`, PCRE2 is linked statically and `_pcre2_*` symbols are hidden on macOS (`fbmp_hide_pcre2_symbols`). |

### C ABI and Language Bindings (`src/capi/fbmp_c.cc`, `bindings/csharp/Fbmp/`)

`src/capi/fbmp_c.cc` wraps `Context`, `Filter`, `Session`, `Stream`, `Results`, and `Registry` behind opaque C pointers (`fbmp_context*`, `fbmp_filter*`, `fbmp_session*`, `fbmp_stream*`, `fbmp_results*`, `fbmp_plugin*`). Zero-copy batch access is exposed via `fbmp_results_batch` returning `fbmp_batch_view` (raw pointers into the batch's columns, `base`, and `heap`), plus `fbmp_results_batch_tags` and `fbmp_results_batch_probes`.

The C# binding (`bindings/csharp/Fbmp/Fbmp.csproj`, `net8.0`, `<IsAotCompatible>true</IsAotCompatible>`) uses `LibraryImport` / P/Invoke declarations over `fbmp_c.h` with `SafeHandle` wrappers and a custom `DllImportResolver` (`FbmpLibrary`).

### Licensing and Attestation (`src/license/`)

- `src/license/ed25519_verify.cc` implements self-contained Ed25519 signature verification and SHA-512.
- `src/license/pubkeys.generated.h` holds the compiled-in production public keys (`kProductionPublicKeys`), which are XOR-masked at compile time (`BuildMaskedKeys`) using a seed derived from `FBMP_BUILD_EPOCH`.
- `src/license/license.cc` and `src/license/ed25519_verify.cc` are compiled with `FBMP_OBFUSCATE_FLAGS` (`-O3 -fomit-frame-pointer -ffunction-sections -fdata-sections` and `-fno-semantic-interposition` on Linux; `/Oi /Ob1` on MSVC).
- `fbmp_attest` runs a positive and negative Ed25519 self-test on masked test vectors, then returns `SHA-512("FBMATTEST1|fbmp|" || version || "|" || nonce[32] || pubkey[32])`.

### Build Hardening, LTO, and PGO (`cmake/`)

- **Hardening (`cmake/FbmpHardening.cmake`, `FBMP_HARDEN=ON`)**: Enabled by default outside sanitizer and fuzzer builds. Applies `-fstack-protector-strong`, `-fstack-clash-protection` (when supported), `-D_FORTIFY_SOURCE=2` and `-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack` on Linux, and `/GS /guard:cf` with `/guard:cf /DYNAMICBASE /NXCOMPAT` on MSVC.
- **LTO (`FBMP_LTO=ON`)**: Enables `INTERPROCEDURAL_OPTIMIZATION` for `Release` and `RelWithDebInfo` when supported and no sanitizer is active. Release link flags strip symbols and dead-strip unused sections (`-Wl,-s -Wl,--gc-sections` on Linux, `-Wl,-x -Wl,-S -Wl,-dead_strip` on macOS, `/DEBUG:NONE /OPT:REF /OPT:ICF` on MSVC).
- **PGO (`cmake/Pgo.cmake`)**: `FBMP_PGO=generate` instruments the library and vendored `libdeflate`, and adds the `pgo-train` custom target running `fbmp_bench 64` (merging `.profraw` via `llvm-profdata` on Clang). `FBMP_PGO=use` consumes the merged profile (`fbmp.profdata`, `.gcda`, or `.pgd`).
