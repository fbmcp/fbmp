# AGENTS.md

Mandatory rules for agents working on or documenting `fbmp`.

## Documentation Rules

1. **Code is the sole source of truth.** Verify every symbol, file path, flag, option, default value, and behavior against the actual source code, headers, and CMake/csproj files before writing or editing documentation. Never guess behavior from comments alone.
2. **Document only implemented behavior.** Never include unimplemented ideas, roadmaps, speculation, or placeholders. Do not write `TODO`, `TBD`, `FIXME`, `planned`, `future`, `coming soon`, or `left for later`.
3. **Keep documentation structure consistent:**
   - `README.md` stays flat and starter-friendly (what `fbmp` does, prerequisites, build/test commands, and a direct link to `[index.md](./index.md)`). Detailed content belongs in `docs/`.
   - `index.md` maps every documentation file in the repository (`README.md`, `AGENTS.md`, `docs/architecture.md`, `docs/system-architecture.md`, and every `docs/features/*.md`) with relative links and a one-sentence description. Update `index.md` whenever a document is added, renamed, or removed.
   - `docs/architecture.md` covers internal library design and build configuration.
   - `docs/system-architecture.md` covers how `fbmp` fits into `fbmcp-suite`.
   - `docs/features/<feature>.md` has one file per concrete implemented feature.
4. **Writing style:** Use technical, simple, direct, and grounded prose. Avoid marketing language and rhetorical padding (never use "not only ... but also ...", "seamlessly", "leverages", or "empowers").
5. **No documents in code comments.** Never name, link to, or cite a documentation file (`*.md`) in a code comment, docstring, or configuration-file comment. Write the reason in the comment itself. When you edit a comment that names one, remove the reference. Files the program reads or packages at run time are not documentation files.

## Codebase Conventions

- Library core compiles as C++20 (`CMAKE_CXX_STANDARD 20`, `CMAKE_CXX_EXTENSIONS OFF`) with `-fno-exceptions -fno-rtti`. Never throw exceptions in library code; report errors via `fbmp::Status` or `fbmp::Result<T>`.
- C API headers (`include/fbmp/fbmp_c.h`, `include/fbmp/types_c.h`, `include/fbmp/plugin.h`) must stay valid C11 (`CMAKE_C_STANDARD 11`).
- Formatting follows Google C++ style (`.clang-format`, `.clang-tidy`). Vendored code under `third_party/` is excluded from formatting and linting.
- Built-in parsers are listed explicitly in `src/parsers/builtin_list.cc` (plus generated `fbmp_extra_parser_*.inc` from `FBMP_EXTRA_PARSERS`). Do not rely on static initializers inside the static library to register built-in parsers.

## Repository Layout

- `include/fbmp/` — Public C++ headers (`fbmp.h`, `parser.h`, `parsers.h`, `filter.h`, `record.h`, `status.h`, `lines.h`, `text_util.h`, `time_reader.h`, `plugin_sdk.h`, `export.h`) and C headers (`fbmp_c.h`, `types_c.h`, `plugin.h`).
- `src/capi/` — C API wrapper (`fbmp_c.cc`).
- `src/core/` — Encoding transcoding (`encoding.cc`, `single_byte_tables.inc`), status/name tables (`names.cc`), timestamp/number parsing (`text_util.cc`, `time_reader.cc`, `time_zone.cc`).
- `src/engine/` — Session/context orchestration (`session.cc`), streaming (`stream.cc`), columnar sink (`sink.cc`), filter AST and compilation (`filter.cc`, `filter_compile.cc`), PCRE2 regex wrapper (`regex.cc`).
- `src/input/` — Input loading, folder traversal, glob matching, archive mapping, and libdeflate decompression (`loader.cc`, `glob.cc`).
- `src/license/` — Offline Ed25519 `FBM1` license verification, attestation, and compiled-in public keys (`license.cc`, `ed25519_verify.cc`, `pubkeys.generated.h`).
- `src/parsers/` — Registry (`registry.cc`), built-in list (`builtin_list.cc`), key map (`keymap.cc`), and 7 built-in parsers (`lines.cc`, `pattern.cc`, `jsonl.cc`, `syslog.cc`, `logfmt.cc`, `csv.cc`, `xml.cc`).
- `src/platform/` — CPU topology (`cpu.cc`), `CpuGovernor` (`cpu_governor.cc`), `ThreadPool` (`thread_pool.cc`), and POSIX dynamic library, file, and virtual memory implementations.
- `src/plugin/` — Dynamic plugin loader (`plugin_loader.cc`) and C vtable adapter (`c_parser.cc`).
- `src/simd/` — Runtime SIMD dispatch (`simd_dispatch.cc`) and NEON/AVX2 kernels (`simd_neon.cc`, `simd_avx2.cc`).
- `parsers/contrib/example_kv/` — Example external parser compiled in via `FBMP_EXTRA_PARSERS`.
- `bindings/csharp/Fbmp/` — .NET 8 NativeAOT-compatible C# bindings (`Fbmp.csproj`).
- `examples/` — Standalone C++ plugin (`examples/plugin_colon/`) and C# demo (`examples/csharp/`).
- `tests/` — GoogleTest unit tests (`fbmp_tests`) and test plugins (`tests/plugins/`).
- `bench/` — Benchmark harness (`fbmp_bench`), also used as the PGO training workload.
- `fuzz/` — libFuzzer targets (`fbmp_parsers_fuzzer`, `fbmp_search_fuzzer`, `fbmp_explain_fuzzer`).
- `cmake/` — CMake modules for flags, hardening, PGO, PCRE2, vendored `libdeflate`/`simdjson`, `FBMP_EXTRA_PARSERS`, and style targets.
- `scripts/` — Single-byte table generator (`gen_single_byte_tables.py`) and `FBMINT1` manifest scripts (`sign-manifest.mjs`, `verify-manifest.mjs`).
- `third_party/` — Vendored `libdeflate` and `simdjson`.

## Format and Lint

- Run `scripts/lint.sh --fix` after every change; `scripts/lint.sh` must pass. The release pipeline runs it as the `lint` job, and `.githooks/pre-commit` runs it before a commit in clones where `git config core.hooksPath .githooks` is set.
- `scripts/lint.sh` uses fixed tool versions. It skips vendored and generated files.
- Run `scripts/scan.sh` before a release and after changing packages; it needs Docker and `uv`. It looks for secrets, packages with known weaknesses, and dangerous code. `.github/workflows/security.yml` runs it on pull requests, on `main`, every week and in the release pipeline. An exception (`.gitleaks.toml`, or a `nosemgrep` comment on the line) says why.

## Build, Test, and Style Commands

Commands are derived from `CMakeLists.txt` and `CMakePresets.json`:

```bash
# Release build and unit tests (set FBMP_LICENSE for license-dependent tests)
cmake --preset release
cmake --build --preset release
ctest --preset release

# Debug, ASan+UBSan, and TSan builds
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan

# Two-stage Profile-Guided Optimization
cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
cmake --preset pgo-use && cmake --build --preset pgo-use && ctest --preset pgo-use

# Fuzz targets (Clang with libFuzzer runtime)
cmake --preset fuzz && cmake --build --preset fuzz

# clang-tidy (defined in cmake/StyleTargets.cmake)
cmake --build --preset release --target fbmp-lint

# C# bindings
dotnet build bindings/csharp/Fbmp/Fbmp.csproj -c Release
```
