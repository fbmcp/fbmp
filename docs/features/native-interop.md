# C ABI and C# Bindings

`fbmp` exposes a C11 ABI in `include/fbmp/fbmp_c.h` (implemented in `src/capi/fbmp_c.cc`) and NativeAOT-compatible .NET 8 C# bindings in `bindings/csharp/Fbmp/`.

## C11 ABI (`include/fbmp/fbmp_c.h`, `include/fbmp/types_c.h`)

All C functions are exported with `FBMP_API` (`__declspec(dllexport)`/`dllimport` on Windows, `visibility("default")` on POSIX) and use opaque handle types:

- `fbmp_context`: `fbmp_context_create`, `fbmp_context_options_init`, `fbmp_context_create_with`, `fbmp_context_threads`, `fbmp_context_memory_budget`, `fbmp_context_max_cpu_percent`, `fbmp_context_license_info`, `fbmp_context_destroy`.
- `fbmp_filter`: `fbmp_filter_all`, `fbmp_filter_none`, `fbmp_filter_time_range`, `fbmp_filter_text`, `fbmp_filter_attribute`, `fbmp_filter_regex`, `fbmp_filter_and`, `fbmp_filter_or`, `fbmp_filter_not`, `fbmp_filter_destroy`.
- `fbmp_session`: `fbmp_session_create`, `fbmp_session_create_tagged`, `fbmp_session_create_explain`, `fbmp_session_is_explain`, `fbmp_session_tag_count`, `fbmp_session_probe_count`, `fbmp_session_destroy`.
- Parsing: `fbmp_session_parse_file`, `fbmp_session_parse_files`, `fbmp_session_parse_memory`, `fbmp_session_parse_ranges`, `fbmp_session_parse_compressed`, `fbmp_session_parse_inputs`.
- Streaming: `fbmp_stream_open`, `fbmp_stream_feed`, `fbmp_stream_finish`, `fbmp_stream_abort`.
- Plugins & parsers: `fbmp_register_parser`, `fbmp_unregister_parser`, `fbmp_parser_exists`, `fbmp_plugin_host`, `fbmp_plugin_load`, `fbmp_plugin_load_dir`, `fbmp_plugin_parser_count`, `fbmp_plugin_parser_name`, `fbmp_plugin_unload`.
- Version, status, license, attestation: `fbmp_version`, `fbmp_status_name`, `fbmp_verify_license`, `fbmp_attest`.

### Zero-Copy Columnar Batch View

In addition to per-record access (`fbmp_results_count`, `fbmp_results_get`, `fbmp_results_attribute`), callers can read entire batches directly without copying strings:

- `fbmp_results_batch_count(r)` returns the number of batches.
- `fbmp_results_batch(r, batch_index, &view)` fills `fbmp_batch_view`:
  - `count` (`<= 4096`), `input_index`
  - Column pointers: `timestamps_ns`, `time_flags`, `record_flags`, `raw`, `byte_offsets`, `line_numbers`, `attr_begin`, `attr_count`, `attributes`, `attribute_total`
  - String buffers: `base` (unowned input bytes) and `heap` (batch-owned bytes)
  - Each `fbmp_span{offset, length}` resolves into `heap + (offset & 0x7FFFFFFFu)` if bit 31 is set, or `base + offset` otherwise.
- `fbmp_results_batch_tags(r, batch_index)` returns `const uint64_t*` tag masks (or `NULL` if the session has no tags).
- `fbmp_results_batch_probes(r, batch_index, &words)` returns `const uint64_t*` probe bits for explain sessions.
- Per-input counters: `fbmp_results_input_count`, `fbmp_results_input_status`, `fbmp_results_input_bytes`, `fbmp_results_input_seen`, `fbmp_results_input_matched`, `fbmp_results_input_tagged`, `fbmp_results_input_malformed`, `fbmp_results_input_bytes_skipped`.

Strings returned in `fbmp_str` and `fbmp_batch_view` are not NUL-terminated; callers must use `size`/`length`.

## C# Bindings (`bindings/csharp/Fbmp/`)

`bindings/csharp/Fbmp/Fbmp.csproj` targets `net8.0` with `<AllowUnsafeBlocks>true</AllowUnsafeBlocks>` and `<IsAotCompatible>true</IsAotCompatible>`. It does not bundle the native binary.

### Main Types

- `FbmpLibrary`: Registers a `NativeLibrary.SetDllImportResolver` for `"fbmp"`. Resolution order:
  1. `FBMP_LIBRARY` environment variable (fails immediately if set and unloadable, rather than silently falling back).
  2. `<AppContext.BaseDirectory>/runtimes/<rid>/native/<file>` where `<rid>` is `win-x64`, `osx-arm64`, `linux-x64`, `linux-arm64`, etc., and `<file>` is `fbmp.dll`, `libfbmp.dylib`, or `libfbmp.so`.
  3. Standard .NET native library search paths.
- `FbmpContext` / `FbmpContextOptions`: Safe wrapper over `fbmp_context*`, exposing resolved `Threads`, `MemoryBudget`, `MaxCpuPercent`, and `LicenseInfo`.
- `FbmpFilter`: Managed builder over `fbmp_filter*`.
- `FbmpSession` / `FbmpOptions`: Creates standard, tagged, and explain sessions and executes file, memory, range, compressed, and mixed-input parses.
- `FbmpStream`: Incremental `Feed`, `Finish`, and `Abort` wrapper over `fbmp_stream*`.
- `FbmpResults`: Wraps `fbmp_results*` with zero-copy batch/span reading and per-input counters.
- `FbmpPlugin` & `FbmpPluginRegistry`: Loads/unloads plugin files (`Load`, `LoadDirectory`) and registers/unregisters in-process parsers.
- `FbmpLicenseInfo`, `FbmpEnums`, `FbmpException`, `FbmpHandles`, `FbmpInterop`, `Utf8Arena`.

`Fbmp.csproj` grants `InternalsVisibleTo` to `Fbmcp.Native.Tests` so `fbmcp-w` can run ABI struct-layout verification tests against `fbmp_c.h`.

## Examples

- `examples/csharp/`: Standalone C# demo (`FbmpCSharpDemo.csproj`) showing P/Invoke interop and registering a C#-implemented line parser (`LineParser.cs`, `Interop.cs`, `Program.cs`).
- `examples/plugin_colon/`: Standalone C++20 CMake plugin (`fbmp_colon`) linking only `fbmp::plugin_sdk` and exporting a multiline `"colon"` parser.
