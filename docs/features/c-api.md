# The C API

`include/fbmp/fbmp_c.h` is a thin layer over the C++ API (`src/capi/fbmp_c.cc`) for C, C#, Python and other languages.
fbmcp-w calls fbmp only through it, with P/Invoke.

## A complete call

```c
fbmp_context* ctx = fbmp_context_create(0);              /* 0: performance cores */
fbmp_filter* f = fbmp_filter_attribute("level", 1 /* equals */, "warn", 4, 0);
fbmp_options opts;
fbmp_options_init(&opts);
fbmp_session* s = NULL;
if (fbmp_session_create(ctx, "logfmt", NULL, 0, f, &opts, &s) != FBMP_OK) { /* ... */ }

const char* data = "ts=1 level=warn msg=hello user=bob\n"
                   "ts=2 level=info msg=quiet\n";
fbmp_results* r = fbmp_session_parse_memory(s, "m", data, strlen(data), /*source_id=*/9);
for (size_t i = 0; i < fbmp_results_count(r); ++i) {
  fbmp_record rec;
  fbmp_results_get(r, i, &rec);                 /* rec.timestamp_ns, rec.raw, rec.line_number ... */
  for (size_t a = 0; a < rec.attribute_count; ++a) {
    fbmp_str key, value;
    fbmp_results_attribute(r, i, a, &key, &value);   /* level=warn, msg=hello, user=bob */
  }
}
fbmp_results_destroy(r);
fbmp_session_destroy(s);
fbmp_filter_destroy(f);
fbmp_context_destroy(ctx);
```

This is `tests/capi_smoke.c`, which compiles as C and runs in the test suite.

## Rules

- Every object made by a `_create`, `_open` or `_parse` call is destroyed by the matching `_destroy`, `_finish` or `_abort`. A parse call returns results to destroy even when it fails.
- Strings (`fbmp_str`) are not NUL-terminated: use `data` and `size`. They stay valid until the results are destroyed.
- Parser settings are key-value pairs: `config[2*i]` is a key, `config[2*i+1]` its value.
- Status codes are `fbmp_status`; `fbmp_status_name()` gives a short name such as `"ChecksumMismatch"`.
- Structs that may grow (`fbmp_license_info`) start with a `size` the caller sets.

## What it covers

| Area | Functions |
|---|---|
| Context | `fbmp_context_create`, `fbmp_context_create_with` (`fbmp_context_options`), `fbmp_context_threads`, `_memory_budget`, `_max_cpu_percent`, `_license_info`, `fbmp_verify_license` |
| Filters | `fbmp_filter_all`, `_none`, `_time_range`, `_text`, `_attribute`, `_regex`, `_and`, `_or`, `_not`, `_destroy` |
| Session | `fbmp_session_create` (parser name, settings, filter, `fbmp_options`), `fbmp_session_create_tagged` (the same plus match tags, [filters.md](filters.md#match-tags)), `fbmp_session_tag_count`; `fbmp_session_create_explain` (tags plus probes and a record limit, [filters.md](filters.md#explain-sessions)), `fbmp_session_probe_count`, `fbmp_session_is_explain` |
| Parse | `fbmp_session_parse_file`, `_files`, `_memory`, `_ranges`, `_compressed`, `_inputs` (a mixed list) |
| Streams | `fbmp_stream_open`, `_feed`, `_finish`, `_abort` |
| Results | `fbmp_results_count`, `_get`, `_attribute`, `_batch_count`, `_batch` (zero-copy column view), `_status`, and per input `_input_count`, `_input_status`, `_input_matched`, `_input_seen`, `_input_malformed`, `_input_bytes`, `_input_bytes_skipped`, `_input_tagged`; with match tags `_batch_tags` (the mask column of a batch) and `_tag_mask` (one record's mask); in an explain session `_batch_probes` (the probe bits of a batch) |
| Parsers | `fbmp_register_parser`, `fbmp_unregister_parser`, `fbmp_parser_exists`, `fbmp_plugin_host`, `fbmp_plugin_load`, `_load_dir`, `_parser_count`, `_parser_name`, `_unload` |

## What it does not cover

The C API has collect mode only: there is no batch callback, no `CancelToken`, no `Input::Folder`, no `Input::Decoded`, no projection (`fields`) and no I/O mode.
A C caller that needs records before a whole input is parsed uses a stream.

## C# binding

`bindings/csharp/Fbmp` is the C# binding of this C API: P/Invoke declarations and safe wrappers (`FbmpContext`, `FbmpSession`, `FbmpResults`, `FbmpFilter`, `FbmpStream`).
fbmcp-w and fbmcp-ai's fbmp-mcp reference it as a project; it targets .NET 8 or later.

- It loads libfbmp from the file in `FBMP_LIBRARY`, else from `runtimes/<rid>/native/` next to the program, else with .NET's default search (`FbmpLibrary.cs`).
- The native library is not part of the project: a host builds it with CMake (`-DFBMP_BUILD_SHARED=ON`) and copies it next to the program.
- The C structs are mirrored by hand. fbmcp-w's ABI tests compare their sizes and field offsets with the C headers.
- Match tags: the `tags` argument of `FbmpSession`, `FbmpSession.TagCount`, `FbmpBatchView.TagMask(i)` and `HasTags`, `FbmpRecord.TagMask`, and `FbmpInputStats.Tagged`.
- Explain sessions: `FbmpSession.CreateExplain` (with `recordLimit`), `ProbeCount`, `IsExplain`, and `FbmpBatchView.ProbePassed(i, k)` and `ProbeWords`. The tag masks come from their own functions, so `fbmp_batch_view` and the other structs did not change.
