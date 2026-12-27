# fbmp

`fbmp` (v4.1.0) is a C++20 log and structured text parsing library with a C11 ABI and .NET 8 C# bindings. It parses plain files, memory buffers, archive byte ranges, raw deflate-compressed ranges, custom-decoded inputs, and incremental byte streams into columnar record batches.

## What It Does

- Parses seven built-in formats: `lines`, `pattern`, `jsonl` (via vendored `simdjson`), `syslog` (RFC 5424 and RFC 3164), `logfmt`, `csv`, and `xml`.
- Supports custom parsers compiled into the library (`FBMP_EXTRA_PARSERS`), registered in-process, or loaded at runtime as shared-library plugins (`.so`, `.dylib`).
- Compiles filter trees with logical combinators (`&&`, `||`, `!`), time ranges, text predicates, and optional PCRE2 JIT regular expressions. Uses SIMD literal prefiltering (NEON, AVX2, or scalar fallback) to skip non-matching regions before parsing.
- Supports up to 63 match tags per session and explain sessions with up to 4,096 per-record filter probes.
- Transcodes UTF-16LE/BE and 13 single-byte code pages (Windows-1250 through Windows-1258, ISO-8859-1/2/7/15) to UTF-8.
- Enforces thread count, memory budget, and CPU percentage limits (`CpuGovernor`) per `Context`, and verifies offline Ed25519 `FBM1` licenses.

## Prerequisites

- CMake 3.24 or newer
- C++20 and C11 compiler (Clang or GCC)
- Optional: PCRE2 (`libpcre2-8`) for `Filter::Regex` (`FBMP_WITH_PCRE2=AUTO` by default; `brew install pcre2` on macOS, `apt install libpcre2-dev` on Debian/Ubuntu)
- Optional: .NET 8 SDK (or newer) for `bindings/csharp/Fbmp`
- Optional: `clang-tidy` for the `lint` target; `llvm-profdata` for Clang PGO; Clang with libFuzzer runtime for fuzz targets

`libdeflate` (decompression and CRC-32) and `simdjson` are vendored under `third_party/`. GoogleTest v1.17.0 is fetched automatically by CMake when `FBMP_BUILD_TESTS=ON`.

## Build and Test

Configure, build, and run tests using CMake presets:

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release
```

Tests that require an active license read the `FBMP_LICENSE` environment variable at configure time:

```bash
FBMP_LICENSE="<FBM1 token>" cmake --preset release
cmake --build --preset release
ctest --preset release
```

Other presets defined in `CMakePresets.json`:

- `debug`, `relwithdebinfo` — Debug and Release-with-debug-info builds
- `asan`, `tsan` — AddressSanitizer+UBSan and ThreadSanitizer builds
- `fuzz` — libFuzzer + ASan build (`FBMP_BUILD_FUZZERS=ON`)
- `pgo-gen`, `pgo-use` — Two-stage Profile-Guided Optimization builds

Build the C# bindings:

```bash
dotnet build bindings/csharp/Fbmp/Fbmp.csproj -c Release
```

## Format and Lint

```bash
scripts/lint.sh                        # check every source file (needs uv)
scripts/lint.sh --fix                  # fix what the tools can fix
git config core.hooksPath .githooks    # once per clone: run the check before every commit
```

## Documentation

See [index.md](./index.md) for the complete map of architecture and feature documentation.
