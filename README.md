<!-- Author: Ioannis Brant-Ioannidis -->

# fbmp

fbmp is a fast bare metal parser for log files. It is a C++20 library (with a C API) that reads logs of any format and returns every record in one unified shape. On the way, it filters with predicates that you combine.

## Features

- **Parsers:** `lines`, `pattern` (grok-like templates, multi-line stack traces), `jsonl`, `syslog` (RFC 5424 and 3164), `logfmt`, `csv` (TSV too, with `delimiter=tab`).
- **Inputs:** plain files and folders, bytes in memory, byte ranges in an archive, deflate-compressed ranges, a caller's decoder, and streams fed piece by piece. Together these cover every output mode of [fbme](../fbme).
- **Encodings:** UTF-8 and UTF-16 (LE/BE), detected from the BOM or the bytes. UTF-16 is turned into UTF-8 before parsing. See [Text encodings](docs/quickstart.md#text-encodings-utf-8-and-utf-16).
- **Your own format:** write a parser with the `LineParser<T>` helper, in three ways: in your own C++ code, compiled into the fbmp library from a folder of its own (`FBMP_EXTRA_PARSERS`), or as a plugin file (`.dll` / `.dylib` / `.so`) loaded next to a released fbmp. Plugins use a stable C ABI, so any compiler or language can build them. A parser can also be written in C# (or another language) and registered from a running application ([example](examples/csharp)). See [docs/writing-parsers.md](docs/writing-parsers.md).
- **Limits:** a CPU limit (`max_cpu_percent`) and a RAM-aware memory budget on the `Context`. See [CPU and memory limits](docs/quickstart.md#cpu-and-memory-limits).

The Windows code paths (file mapping, AVX2 kernels) have not been compiled or run yet.

```cpp
fbmp::Context ctx;
auto session = fbmp::Session::Create(ctx, {
    .parser_name = "pattern",
    .parser_config = {{"pattern", "%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}"}},
    .filter = (fbmp::Filter::AttrEquals("level", "WARN") ||
               fbmp::Filter::AttrEquals("level", "ERROR")) &&
              fbmp::Filter::Contains("timeout"),
});
fbmp::Results results = session->Parse({fbmp::Input::File("app.log")});
for (fbmp::RecordView r : results) {
  // r.timestamp_ns(), r.attribute("level"), r.attribute("msg"),
  // r.attributes(), r.raw(), r.line_number(), r.input().inner_path ...
}
```

## The unified record

Every record has the same shape: a timestamp, plus a key-value list built by the parser. The timestamp is fixed because ordering and time ranges need it in every format. fbmp defines no other fields. Each parser decides which keys it writes, and the client receives them as the record's key-value list.

| Part | Meaning |
|---|---|
| `timestamp_ns` + flags | Nanoseconds since 1970 (UTC). Flags say whether there is a time, a zone, or an inferred year. |
| `attributes` | The key-value list the parser built, for example `level`, `msg`, `Owner`, `FunctionName`. Each parser documents its keys in [`include/fbmp/parsers.h`](include/fbmp/parsers.h). |
| `raw`, `byte_offset`, `line_number`, `input` | The record as written, and where it is. |
| flags | Whether the record was malformed or truncated. |

Read the list with `r.attributes()`, or look up one key with `r.attribute(key)`, which gives `""` if the parser did not write that key.

## Speed

These are `fbmp_bench 128` numbers on an Apple M4, 128 MB of generated log per format, read from the page cache.

| Workload | 1 core | 4 P-cores |
|---|---|---|
| Newline-count kernel (in memory) | 54 GB/s | |
| Selective filter `Contains("deadlock")` (0.5% match) | **10.0 GB/s** | 19.1 GB/s |
| `rg -c -F deadlock` on the same file | 7.1 GB/s | |
| Level filter `AttrEquals("level", "ERROR")` (17% match) | 2.96 GB/s | 8.4 GB/s |
| `pattern`, full parse, keep all | 1.38 GB/s (12.5 M rec/s) | 4.2 GB/s |
| `logfmt`, full parse | 1.23 GB/s | 4.0 GB/s |
| `jsonl`, full parse | 1.28 GB/s | 4.3 GB/s |
| `syslog`, full parse | 1.62 GB/s | 4.8 GB/s |
| `csv`, full parse | 1.56 GB/s | 4.6 GB/s |
| `lines`, build each record then drop it | 6.9 GB/s | 15.4 GB/s |

The selective filter is fast because fbmp searches the raw bytes with SIMD first. Only the records around a hit are parsed. [docs/architecture.md](docs/architecture.md) explains this and the other techniques, and where they come from (llama.cpp/ggml, simdjson, ripgrep, Hyperscan).

## Build

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

You need CMake 3.24+ and a C++20 compiler (Apple clang 15+, MSVC 2022, or clang-cl). GoogleTest is downloaded at configure time, for tests only. PCRE2 is optional, for `Filter::Regex` (`brew install pcre2`). When fbme's sources are next to this folder (`../fbme`), the fbme bridge examples and tests are built too.

Other presets: `debug`, `asan`, `tsan`, `fuzz`, `pgo-gen` / `pgo-use`.

## Docs

- [docs/quickstart.md](docs/quickstart.md): parsers and their settings, filters, every input kind, streams, callbacks, using fbmp with fbme, writing your own parser, the C API.
- [docs/writing-parsers.md](docs/writing-parsers.md): your own parser, in your code, compiled into fbmp, or as a plugin file.
- [docs/configuration.md](docs/configuration.md): what a parsed record looks like, and a worked example for every setting (log file → config → records returned) for each parser, filters, inputs, streams and the C API.
- [docs/architecture.md](docs/architecture.md): how fbmp works inside, and which tricks were taken from which library.

## License

MIT, see [LICENSE](LICENSE). It bundles [simdjson](https://github.com/simdjson/simdjson) (Apache-2.0, `third_party/simdjson/LICENSE`) and [libdeflate](https://github.com/ebiggers/libdeflate) (MIT, `third_party/libdeflate/COPYING`).
