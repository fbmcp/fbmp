# Architecture of fbmp

fbmp is one library (`libfbmp`, static and shared) with a C++ API and a C API on top of it.
A client makes one `Context`, builds a `Session` from it, and parses `Input`s or a `Stream` with the session.
The engine does everything that is the same for every log format: reading, slicing, threads, the SIMD prefilter, filtering, batching and ordering.
A `Parser` only turns a block of bytes into records.

## Context

fbmp runs inside its caller's process. It has no network code.

```mermaid
flowchart LR
  app["Caller<br/>(C++, C, or .NET through bindings/csharp)"]
  subgraph proc["Caller's process"]
    api["fbmp API<br/>fbmp.h (C++), fbmp_c.h (C)"]
    lib["libfbmp"]
    plug["Parser plugins<br/>(shared libraries, C ABI)"]
    cparse["Parsers written by the caller<br/>(C function table, C#)"]
  end
  lic[("fbmp.lic<br/>or token string")]
  in[("Log input: files, folders, byte ranges<br/>of a file, deflate ranges, memory,<br/>or a stream fed piece by piece")]
  res["Results: record batches<br/>(time, raw line, attributes)<br/>or on_batch callback"]

  app --> api --> lib
  lic --> lib
  in --> lib
  plug --> lib
  cparse --> lib
  lib --> res --> app
```

## Modules

| Path | Responsibility |
|---|---|
| `include/fbmp/` | The public API. `fbmp.h`: Context, Session, Input, Stream, Results, licensing. `record.h`: the record and its batches. `filter.h`: filters. `parser.h`: the parser contract and the registry. `parsers.h`: the built-in parsers. `lines.h`: SIMD line framing for parser authors. `text_util.h`: time and number parsing. `time_reader.h`: written dates, layouts and time zones. `plugin.h`, `plugin_sdk.h`: the plugin C ABI and its C++ SDK. `fbmp_c.h`, `types_c.h`: the C API. |
| `src/engine/` | The engine. `session.cc`: Context, Session, the parallel parse. `sink.cc`: building record batches. `stream.cc`: streams. `filter_compile.cc`: compiling filters and finding prefilter literals. `regex.cc`: PCRE2. `engine.h`: internal types shared by all of these. |
| `src/input/` | `loader.cc` turns an `Input` into bytes in memory: memory map, read, gather, deflate, or the caller's decoder. `glob.cc` matches file names for `Input::Folder`. |
| `src/parsers/` | The seven built-in parsers, their list (`builtin_list.cc`), the registry (`registry.cc`), and the time-key lookup table (`keymap.cc`). |
| `src/plugin/` | `c_parser.cc` wraps a C function table as a `Parser`. `plugin_loader.cc` loads plugin files. |
| `src/simd/` | SIMD kernels (byte count, literal search) with a scalar, a NEON and an AVX2 version, chosen once per process (`simd_dispatch.cc`). |
| `src/core/` | Time and number parsing (`text_util.cc`), written dates and layouts (`time_reader.cc`), time zones from TZif files (`time_zone.cc`), UTF-16 and single-byte code pages to UTF-8 (`encoding.cc`), status names. |
| `src/platform/` | OS code: files and memory maps, shared libraries, CPU and RAM detection, the thread pool and the CPU governor. POSIX and Windows versions. |
| `src/license/` | Finds and verifies the license token (Ed25519, no external crypto library). |
| `src/capi/` | The C API, a thin layer over the C++ API. |
| `bindings/csharp/Fbmp/` | The .NET binding: P/Invoke over `fbmp_c.h`, with the C structs mirrored. |
| `parsers/contrib/` | Parsers compiled into the library with `FBMP_EXTRA_PARSERS` (example: `example_kv`). |
| `third_party/` | simdjson (JSONL) and libdeflate (deflate, CRC-32), vendored. |
| `examples/` | A parser plugin (`plugin_colon/`), a parser written in C# (`csharp/`). |
| `tests/`, `bench/`, `fuzz/` | GoogleTest tests, the benchmark, libFuzzer targets. |

## How the parts connect

```mermaid
flowchart TB
  client["Client"] --> ctx["Context<br/>ThreadPool + CpuGovernor,<br/>SIMD level, limits, license"]
  ctx --> sess["Session (immutable)<br/>Parser, CompiledFilter,<br/>LiteralSearcher, ParseSpec"]
  reg["Registry<br/>built-in, compiled-in,<br/>plugin and C parsers"] --> sess
  sess -- "Parse(inputs) / OpenStream()" --> loader["loader<br/>mmap, read, gather,<br/>deflate, caller's decoder"]
  loader --> slices["slices"]
  slices --> workers["workers (thread pool)"]
  subgraph worker["per slice"]
    pre["SIMD prefilter<br/>skip blocks that cannot match"] --> pb["Parser::ParseBlock"]
    pb --> sink["RecordSink<br/>Begin, SetTime, AddAttribute, Commit"]
    sink --> filt["filter on Commit<br/>(rejected records dropped)"]
  end
  workers --> pre
  filt --> seq["Sequencer<br/>input order, line numbers,<br/>max_records"]
  seq --> out["Results / on_batch callback"]
```

- **Context** (`src/engine/session.cc:630`) resolves limits once (`ResolveContext`, `session.cc:63`): thread count, memory budget, CPU limit. It starts the thread pool, picks the SIMD level, and verifies the license. It is shared by all sessions and is thread-safe.
- **Session** (`Session::Create`, `session.cc:684`) is built once and is immutable. It makes the parser, compiles the filter, builds the literal searcher, and works out which record parts the parser must fill. One session serves any number of threads and inputs.
- **Parser** (`include/fbmp/parser.h:202`) is immutable too. Per-thread scratch goes into a `ParserState` made by `NewThreadState()`; per-input state (a CSV header map) is made by `BeginInput()`. The engine calls `ParseBlock()` once per block of many records, not once per line.
- **RecordSink** (`parser.h:128`, `src/engine/sink.cc`) is how a parser writes records: `Begin`, `SetTime`, `AddAttribute*`, then `Commit`. `Commit` runs the compiled filter on the record at once; a rejected record is dropped before the next one starts.
- **Sequencer** (`session.cc:303`) receives each slice's batches and hands them out strictly in input order. It fixes line numbers, applies `max_records`, and calls the batch callback.
- **Registry** (`parser.h:338`, `src/parsers/registry.cc`) maps names to parser providers. The global registry holds the built-in parsers and any compiled in; plugins and in-process C parsers are added at run time.

The engine sees only `Parser`. A built-in parser, a parser from a plugin file, and a parser written in C# all look the same to it (see [features/custom-parsers.md](features/custom-parsers.md)).

### One parse, in order

```mermaid
sequenceDiagram
  autonumber
  participant App as Client
  participant C as Context
  participant S as Session
  participant L as loader
  participant W as Worker threads
  participant P as Parser
  participant Q as Sequencer

  App->>C: create (limits, license)
  C->>C: resolve limits, start pool, pick SIMD, verify license
  App->>S: Session::Create(ctx, spec)
  S->>S: make parser, compile filter, build literal searcher
  App->>S: Parse(inputs)
  S->>L: bytes of each input
  L-->>W: slices
  par each slice
    W->>W: prefilter
    W->>P: ParseBlock
    P->>W: records through RecordSink (filtered on Commit)
    W->>Q: batches of the slice
  end
  Q-->>App: batches in input order (Results or callback)
```

## Build-time options

| CMake option | Default | Effect |
|---|---|---|
| `FBMP_WITH_PCRE2` | `AUTO` | Enables `Filter::Regex` when PCRE2 is found (`cmake/Pcre2.cmake`). |
| `FBMP_EXTRA_PARSERS` | empty | Folders of extra parsers compiled into the library (`cmake/ExtraParsers.cmake`). |
| `FBMP_BUILD_SHARED` | `ON` | Builds the shared library next to the static one. |
| `FBMP_LTO` | `ON` | Link-time optimisation in release builds. |
| `FBMP_PGO` | empty | `generate` or `use` for profile-guided builds (`cmake/Pgo.cmake`). |
| `FBMP_SANITIZE` | empty | `address` or `thread`. |
| `FBMP_HARDEN` | `ON` | Exploit mitigations: stack protector, `_FORTIFY_SOURCE`, stack clash probes, full RELRO on Linux, Control Flow Guard on Windows (`cmake/FbmpHardening.cmake`). Off in sanitizer and fuzzer builds. |

## Related pages

- [data-flow.md](data-flow.md): one input from bytes to records.
- [features/](features/) and [performance/](performance/): what fbmp offers and how it is fast.
