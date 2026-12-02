<!-- Author: Ioannis Brant-Ioannidis -->

# Quickstart

This page shows how to use fbmp: the parsers, filters, inputs, streams and callbacks, how to use fbmp with fbme, how to write your own parser, and the C API.

For a copy-ready example of every setting, with sample input and output for each parser, see [configuration.md](configuration.md).

## 1. The three objects

- A **`Context`** owns the thread pool and the SIMD dispatch tables. Make one and reuse it. It is thread-safe.
- A **`Session`** is a parser, a compiled filter and options. Build it once (the filter is compiled once) and use it for any number of inputs, from any number of threads.
- **`Results`** hold the records of one `Parse()` call, in input order, then file order.

```cpp
#include "fbmp/fbmp.h"

fbmp::Context ctx;                       // threads = performance cores
fbmp::SessionSpec spec;
spec.parser_name = "logfmt";
spec.filter = fbmp::Filter::AttrEquals("level", "warn", fbmp::Case::kInsensitive);
fbmp::Result<fbmp::Session> session = fbmp::Session::Create(ctx, spec);
if (!session.ok()) { /* session.status().code() */ }

fbmp::Results r = session->Parse(fbmp::Input::File("app.log"));
for (fbmp::RecordView v : r) {
  std::string_view msg = v.attribute("msg");   // "" if the record has none
  printf("%lld %.*s\n", (long long)v.timestamp_ns(), (int)msg.size(), msg.data());
  for (const fbmp::Attribute& a : v.attributes()) {
    /* v.Text(a.key), v.Text(a.value) */
  }
}
// Per input: r.inputs()[i].status, .records_seen, .records_matched,
// .malformed, .bytes_skipped
```

The library never throws. Errors come back as `Status` / `Result<T>`.

A record is a timestamp plus a key-value list built by the parser. Each parser decides which keys go into the list (message, level, host, thread, …), and the client receives the list as it is. The table in section 2 lists the keys of each parser.

## 2. Choosing a parser

The caller picks the parser. There are two ways:

```cpp
// By name, from the registry (also what the C API uses):
spec.parser_name = "csv";
spec.parser_config = {{"delimiter", "tab"}, {"header", "true"}};

// Or an instance you built (it must outlive the Session):
auto p = fbmp::MakeSyslogParser({.year = 2024});
spec.parser = p->get();
```

| Name | What it reads | Attribute keys it writes | Settings (`parser_config` keys) |
|---|---|---|---|
| `lines` | Every line is a record. | `msg` (the line) | none |
| `pattern` | Lines described by a template. | One per `%{name}` in the template | `pattern` (required), `multiline` (default `true`) |
| `jsonl` | One JSON object per line (simdjson On-Demand). | Every top-level key as written, except the time key | `time_keys` (comma list) |
| `syslog` | RFC 5424 and RFC 3164, detected per line. | `pri`, `hostname`, `app_name`, `procid`, `msgid`, `sd_id` plus its parameters, `msg` | `year` (for 3164 timestamps) |
| `logfmt` | `key=value` pairs. | Every key as written, except the time key | `time_keys` (comma list) |
| `csv` | Delimited records. | Header names, or `c0`, `c1`, … without a header | `delimiter` (`,` `tab` `;` …), `quote`, `header` (default `true`), `columns` (`ts=0,owner=2,text=FreeText`), `quoted_newlines` |

Notes:
- The time key fills the timestamp, not an attribute. The default time keys are `time`, `ts`, `timestamp`, `@timestamp`, `@t`, `t`.
- A key the record does not have is not written. `attribute(key)` then gives `""`.
- In `csv`, `columns` renames a column (`owner=2`) or makes it the timestamp (`ts=0`).

Rules for every `parser_config`:
- Values are strings. A key the parser does not know is ignored without an error, so check the spelling.
- Yes/no settings take `true`, `1`, `yes`, `on` or `false`, `0`, `no`, `off`. Any other value keeps the default.
- Other bad values make `Session::Create` fail with `kInvalidArgument`: for example a two-character `delimiter`, a `year` that is not a number, or a `columns` entry without `=`.
- There is no `tsv` parser. For tab-separated files, use `csv` with `delimiter=tab`.

Details per parser:
- **`jsonl`, `logfmt`:** `time_keys` replaces the default list. It does not add to it, so list every key you need.
- **`jsonl`:** a time key that holds a JSON number is read as a time since 1970. The unit comes from the size of the number: below 1e11 seconds, below 1e14 milliseconds, below 1e17 microseconds, else nanoseconds.
- **`jsonl`:** attribute filters do not speed up the search, because values are unescaped before they are compared. For a selective search, also add a `Contains(...)` on the raw text.
- **`logfmt`:** the time format is always detected (`auto`). It cannot be set.
- **`syslog`:** `year` must be a whole number from 0 to 9999. There is no `level` attribute. The severity is `pri % 8` and the facility is `pri / 8`.
- **`csv`:** `delimiter` and `quote` must be one character. For the delimiter, `tab` or `\t` also work.
- **`csv`:** a `columns` entry that names a column by its header name (`text=FreeText`) needs `header=true`. Without a header, use an index (`text=3`).
- **`csv`:** when `columns` maps the timestamp (`ts=…`), header names are not checked against `time_keys`.
- **`csv`:** with `quoted_newlines=true`, an input cannot be split for several threads. Each input is parsed on one thread.
- **`csv`:** the time format is `auto` by name. To force one, build the parser in C++ with `fbmp::MakeCsvParser({.time_format = …})` and pass it as `spec.parser`.

### Pattern templates

```
%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}
```

- **Field names:** `ts` (aliases `time`, `timestamp`) is the timestamp. `_` is skipped. Any other name becomes an attribute with that key, so `%{Owner} %{FunctionName} %{FreeText}` gives exactly those three attributes.
- **Time types:** `iso8601` (alias `rfc3339`), `rfc3164` (alias `syslog`), `clf`, `epoch`, `epoch_ms`, `epoch_us`, `epoch_ns`, `auto`. `%{ts}` without a type is `auto`.
- **Field ends:** a field runs until the literal after it, or until the next space or tab when a space follows it in the template. The last field takes the rest of the record.
- **Spaces:** a space in the template matches one or more spaces or tabs.
- **Multi-line records:** a line that does not start like the template (for example, it does not begin with a timestamp) continues the record before it, and the template runs against the full multi-line record (so the last field, or a field closed by a later literal, captures the continuation lines). With `multiline=false`, such a line is a malformed record instead.
- **Rejected templates:** `Session::Create` fails with `kInvalidArgument` for an empty template, a `%{` without its `}`, an empty name (`%{}`), an unknown time type, or two fields with nothing between them (`%{a}%{b}`).

## 3. Filters

Filters are combined with `&&`, `||` and `!`:

```cpp
using fbmp::Filter;
Filter f = Filter::TimeRange(from_ns, to_ns) &&
           Filter::AttrEquals("level", "error", fbmp::Case::kInsensitive) &&
           (Filter::Contains("timeout") || Filter::Contains("refused")) &&
           !Filter::AttrEquals("logger", "healthcheck") &&
           Filter::AttrEquals("tenant", "acme", fbmp::Case::kInsensitive);
```

| Builder | Matches |
|---|---|
| `TimeRange(from, to)` | A time in `[from, to)`, in ns since 1970 UTC. |
| `Contains(lit)` / `ContainsAny({...})` | The raw record (all its lines) contains the text. |
| `AttrEquals(key, v)` / `AttrContains(key, v)` | The value of an attribute. A missing attribute is seen as `""`. |
| `Text(where, op, value)` / `Exists(where)` | `where` is `FieldRef::Raw()` or `FieldRef::Attr(key)`; `op` is `kContains`, `kEquals`, `kPrefix` or `kExists`. |
| `All()` / `None()` | Every record / no record. |
| `Regex(pattern, where)` | PCRE2 with JIT. Needs a build with PCRE2; otherwise `Session::Create` fails with `kUnsupported`. |

Any predicate can ignore ASCII case with `Case::kInsensitive`. The keys are the ones the parser writes, so a level filter on a `pattern` log uses the name from the template (`%{level}`), and on syslog there is no `level` at all.

How the filter makes parsing faster:
- fbmp finds literals that every match must contain. It searches for them in the raw bytes with SIMD and only parses the records around a hit.
- Attribute predicates feed the prefilter too, when the parser copies values as they are (all built-in parsers except `jsonl`).

Two options help more:
- `spec.fields`: a projection: `kWantTimestamp`, `kWantAttributes` or `kWantAll`. A parser skips the parts that are not wanted (plus what the filter needs).
- `spec.assume_sorted = true`: for logs in time order with a `TimeRange`. Whole slices of a big file outside the range are skipped.

## 4. Inputs

```cpp
fbmp::Input::File("app.log");                             // mmap or read
fbmp::Input::Files({"a.log", "b.log"});                   // many files
fbmp::Input::Folder("logs/", {.extensions = {".log"}});   // a directory walk
fbmp::Input::Memory("name", bytes);                       // your bytes
fbmp::Input::Ranges("setup.zip", {{offset, length}});     // in place in an archive
fbmp::Input::Ranges("setup.cab", {{o1, l1}, {o2, l2}});   // extents, gathered
fbmp::Input::Compressed("setup.zip", {offset, length},    // raw deflate,
                        fbmp::Codec::kDeflate, size, crc32);  // decoded by fbmp
fbmp::Input::Decoded("name", size, [](std::span<uint8_t> out) {
  /* fill out */ return fbmp::Status::Ok(); });          // anything else
```

Every input can carry provenance. It is copied into the results (`RecordView::input()`):

```cpp
fbmp::Input::File(p).Id(42).Container("setup.zip").InnerPath("logs/a.log");
```

Text in the results points into the input bytes (zero copy). Memory-mapped and decoded inputs are kept alive by the `Results`. For `Input::Memory`, your bytes must outlive the results, unless you set `spec.copy_strings = true`.

### Text encodings: UTF-8 and UTF-16

Parsers always read UTF-8. fbmp reads UTF-8 and UTF-16 (little- and big-endian) inputs, files and streams alike. It turns UTF-16 into UTF-8 before parsing, so filters, attributes and `raw()` are UTF-8 in every case.

```cpp
spec.encoding = fbmp::Encoding::kAuto;     // default
spec.encoding = fbmp::Encoding::kUtf16Le;  // or kUtf8, kUtf16Be
```

- **`kAuto`:** a byte order mark decides (`EF BB BF`, `FF FE` or `FE FF`). Without one, an input whose first 256 bytes look like ASCII written as UTF-16 (a zero byte in every other position) is read as UTF-16. Anything else is UTF-8.
- **An explicit encoding:** every input of the Session is read that way, and only that encoding's BOM is skipped.
- **Bad UTF-16:** an unpaired surrogate or a lone last byte becomes U+FFFD.
- **Cost:** a UTF-16 input is converted into a new buffer fbmp owns, so it uses memory like a decoded input and counts against `limits.max_input_bytes`.
- **Offsets:** `byte_offset()` counts bytes of the converted UTF-8 text, and `InputResult::bytes` is the size of the original input.

In the C API, set `fbmp_options.encoding` to `FBMP_ENCODING_AUTO`, `FBMP_ENCODING_UTF8`, `FBMP_ENCODING_UTF16LE` or `FBMP_ENCODING_UTF16BE`.

## 5. Callbacks and limits

```cpp
spec.on_batch = [](const fbmp::RecordBatch& b) {
  for (size_t i = 0; i < b.size(); ++i) { /* b.timestamp_ns(i), b.attribute(i, "msg") */ }
  return fbmp::Action::kContinue;   // or kSkipRestOfInput, kStopGroup, kStopAll
};
spec.limits.max_records = 100;      // the first 100 matches, in order
spec.cancel = token;                // token.Cancel() from any thread
```

Batches come in input order, from one thread at a time. A batch is valid only during the call. It is column by column: `b.timestamps()`, `b.time_flags()`, `b.raw_column()`, `b.line_numbers()` are plain arrays. `b.attributes(i)` gives the attributes of record `i`.

### CPU and memory limits

Both are set on the `Context`:

```cpp
fbmp::Context ctx({
    .threads = 0,                       // performance cores
    .memory_budget = 0,                 // 75% of RAM, at most 16 GB
    .max_cpu_percent = 90,              // keep at most 90% of all cores busy
});
ctx.threads();          // the thread count actually used
ctx.memory_budget();    // the budget actually used, in bytes
```

**`max_cpu_percent`** is the share of all logical cores fbmp may keep busy, from 1 to 100. `0` means 100 (no limit).
- fbmp first lowers the thread count to the cores the limit allows, rounded up. On 4 cores, 90% allows 3.6 cores, so fbmp keeps 4 threads.
- The pool then pauses its threads between jobs, so that on average only 3.6 of them are busy. Over a whole run, the CPU use stays within a few percent of the limit.
- The limit covers fbmp's own threads only. It cannot hold down other programs, so a machine can still be at 100% because of them.
- At 100 nothing is paced and nothing is measured, so the default costs nothing.

**`memory_budget`** limits the memory fbmp holds at once for inputs it decodes or gathers.
- Half of the budget is the "window": `Parse()` loads at most that many bytes of decoded inputs (between 64 MB and 1 GB), parses them, and then loads the next ones. The rest of the budget is room for batches, slices and per-thread buffers.
- On an 8 GB PC the budget is 2 GB and the window 1 GB. On a 4 GB PC they are 1 GB and 512 MB.
- A smaller window does not change the records, only how many inputs are held at once. One input bigger than the window is still parsed, on its own.
- Inputs that fbmp reads in place (plain files, memory-mapped files, stored ranges) do not count against it.

**`limits.max_input_bytes`** is the largest single input fbmp will decode or gather. The default `0` means "the Context's memory budget". A bigger input fails with `kLimitExceeded`. Set a value to override it.

On an 8 GB PC this is 2 GB. If you parse single decoded files bigger than that, set `memory_budget` or `max_input_bytes` yourself.

Collected `Results` keep every decoded input alive until you drop them, and the budget does not limit that. For big jobs, use `on_batch` (and `copy_strings` if you keep records), so each window is freed after it is parsed.

**A hard limit from the OS.** `max_cpu_percent` is enforced by fbmp itself. If you need the OS to enforce a limit for the whole process, set it in your application: on Windows, put the process in a Job Object with `JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP`. macOS has no such limit, so use `max_cpu_percent` there. fbmp never sets these itself, because they affect the whole host process.

## 6. Streams

A stream is for data that arrives in pieces:

```cpp
fbmp::Stream st = session->OpenStream({.source_id = 7, .name = "x.log"});
st.Feed(piece1, /*offset=*/0);
st.Feed(piece2, piece1.size(), /*last=*/true);
fbmp::Results r = st.Finish();       // or st.Abort() to drop everything
```

How a stream behaves:
- Records are parsed as soon as they are complete, and their text is copied.
- A gap between pieces fails the stream with `kTruncated`.
- Results are final only after the last piece. fbme checks a file's CRC at the end, so if it reports the file as bad, call `Abort()`.

## 7. With fbme

fbmp does not depend on fbme. [`examples/fbme_bridge.h`](../examples/fbme_bridge.h) is the small adapter an orchestrator needs:

| fbme output | fbmp side |
|---|---|
| `Output::Locations()` | `InputsFromLocations()`. A stored file is parsed in place from the archive, a deflate file is decoded by fbmp. MSZIP, LZX, Deflate64, CAB folders and nested archives go through a `Decoder` that asks fbme for the bytes. |
| `Output::Callback`, whole files | `ParseWholeFiles()`: `Session::ParseBytes()` inside the callback (set `copy_strings`). |
| `Output::Callback`, chunks | `StreamCallback`: one `Stream` per file. fbmp's `Action` goes back as fbme's `CallbackAction`, so fbmp can stop fbme early. |
| `Output::ToFolder()` | `InputsFromFolderManifest()`: the written files. |

**CPU limits with fbme.** Who does the work depends on the mode, so set the same `max_cpu_percent` in both Contexts:

| Mode | Whose threads do the work | Setting that matters |
|---|---|---|
| fbme whole-file callback → `ParseBytes` | fbme's | fbme's `max_cpu_percent` |
| fbme locations → fbmp `Parse` | fbme's, then fbmp's, one after the other | each library's own setting |
| fbme chunked callback → fbmp `Stream` | fbme's | fbme's `max_cpu_percent` |

`fbme_bridge_demo` is a small program that runs any of these modes: `fbme_bridge_demo setup.zip zip stream logfmt`.

## 8. Your own parser

This section shows a parser in your own C++ code. To compile a parser into the fbmp library, or to ship it as a plugin file next to a released fbmp, see [writing-parsers.md](writing-parsers.md).

```cpp
#include "fbmp/parser.h"
#include "fbmp/text_util.h"

class MyParser final : public fbmp::LineParser<MyParser> {
 public:
  std::string_view name() const override { return "my"; }
  fbmp::ParserCaps caps() const override { return {.multiline = true}; }
  // Only for multi-line formats: does this line start a record?
  bool IsStart(std::string_view line) const { return !line.starts_with(' '); }
  // One record. Return false for a line you cannot read.
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::Block& b,
                   fbmp::RecordSink& sink) const {
    if (r.first_line.size() < 5) return false;
    if (sink.wants_attributes()) {
      sink.AddAttributeFixedKey("level", r.first_line.substr(0, 4), false);
      sink.AddAttributeFixedKey("msg", r.first_line.substr(5), false);
      if (!r.rest.empty()) sink.AddAttributeFixedKey("stacktrace", r.rest, false);
    }
    return true;
  }
};

FBMP_REGISTER_PARSER("my", [](const fbmp::ParserConfig&)
    -> fbmp::Result<std::unique_ptr<fbmp::Parser>> {
  return std::unique_ptr<fbmp::Parser>(new MyParser);
});
```

How the contract works:
- `LineParser` generates the line loop around `ParseRecord`, with no virtual call per line. Continuation lines arrive in `r.rest`; the parser decides which attribute they go to.
- The parser chooses every attribute key. Document them, so clients know what to look up and filter on.
- Values you add must point into the block. Text you made yourself (an unescaped string) goes through `AddAttributeOwned()`, which copies it.
- `AddAttributeFixedKey()` is for keys the parser holds (a string literal, a header name). The key is copied once per batch, not once per record.
- For full control, derive from `fbmp::Parser` and implement `ParseBlock()`. The CSV parser does this. `BeginInput()` (for headers) and `NewThreadState()` (for scratch objects) are optional.
- A parser must be immutable after it is built, because one instance serves all threads.
- `fbmp/text_util.h` has the fast helpers: `ParseTime`, `ParseUint64`.
- In a static library, `FBMP_REGISTER_PARSER` can be dropped by the linker. Call `Registry::Global().Register(...)` from `main()` instead.

## 9. C API

```c
#include "fbmp/fbmp_c.h"

fbmp_context* ctx = fbmp_context_create(0);
fbmp_filter* f = fbmp_filter_attribute("level", 1 /* equals */, "WARN", 4,
                                       1 /* ignore case */);
const char* cfg[] = {"pattern", "%{ts} %{level} %{msg}"};
fbmp_session* s = NULL;
fbmp_session_create(ctx, "pattern", cfg, 1, f, NULL, &s);
fbmp_results* r = fbmp_session_parse_file(s, "app.log", 0);
for (size_t i = 0; i < fbmp_results_count(r); ++i) {
  fbmp_record rec;
  fbmp_results_get(r, i, &rec);   /* rec.timestamp_ns, rec.raw, ... */
  for (size_t a = 0; a < rec.attribute_count; ++a) {
    fbmp_str key, value;
    fbmp_results_attribute(r, i, a, &key, &value);
  }
}
fbmp_results_destroy(r);
fbmp_session_destroy(s);
fbmp_filter_destroy(f);
fbmp_context_destroy(ctx);
```

To set the CPU and memory limits from C, use `fbmp_context_create_with`. Call `fbmp_context_options_init` first, or zero the struct: zero means "default" for every field.

```c
fbmp_context_options o;
fbmp_context_options_init(&o);
o.max_cpu_percent = 90;
o.memory_budget = 1ull << 30;   /* 1 GB */
fbmp_context* ctx = fbmp_context_create_with(&o);
/* fbmp_context_threads(ctx), fbmp_context_memory_budget(ctx) */
```

Other filters: `fbmp_filter_text` (on the raw record), `fbmp_filter_regex` (an attribute key, or `NULL` for the raw record), `fbmp_filter_time_range`, `fbmp_filter_all`, `fbmp_filter_none`, and `fbmp_filter_and` / `_or` / `_not`.

Streams work the same way: `fbmp_stream_open`, `fbmp_stream_feed`, `fbmp_stream_finish`. Custom parsers are C++ only in this version.

## 10. Build, test, benchmark

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
./build/release/bench/fbmp_bench 128          # MB of generated log per format
cmake --preset fuzz && cmake --build --preset fuzz
./build/fuzz/fuzz/fbmp_parsers_fuzzer -max_total_time=60
```
