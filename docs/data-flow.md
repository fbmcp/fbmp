# Data flow: one log file, from bytes to records

This page follows one real call through every stage.
The output shown is what the library returned for this input.

## The input and the call

`app.log` (272 bytes, 5 lines, 3 records; the error has a two-line stack trace):

```
2024-05-01T12:30:45.123Z [INFO] main app.Server: started on :8080
2024-05-01T12:30:46.001Z [ERROR] worker-3 app.Db: query timeout after 30s
java.sql.SQLTimeoutException: timeout
	at app.Db.run(Db.java:42)
2024-05-01T12:30:47.500Z [WARN] worker-1 app.Cache: miss rate high
```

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
```

## The result

One record comes back:

```
timestamp_ns = 1714566646001000000   time_flags = present | has_zone
line_number  = 2                     byte_offset = 66
level  = "ERROR"
thread = "worker-3"
logger = "app.Db"
msg    = "query timeout after 30s\njava.sql.SQLTimeoutException: timeout\n\tat app.Db.run(Db.java:42)"
```

The input's counters: `bytes = 272`, `records_seen = 1`, `records_matched = 1`, `bytes_skipped = 133`.
Only one of the three records was ever parsed. The stages below show why.

## Stage 1: Context

`Context` (`src/engine/session.cc:615`) resolves its limits: threads (the performance cores), the memory budget, the CPU limit.
It starts the thread pool, picks the SIMD level (`neon` on Apple silicon), and verifies the license once.
Without a usable license, `Session::Create` returns `LicenseMissing` (or `LicenseInvalid`, `LicenseExpired`) and nothing is parsed.

## Stage 2: Session (compiled once)

`Session::Create` (`session.cc:668`):

1. Makes the `pattern` parser from the registry. The template is compiled once into steps: time, spaces, literal `[`, field `level` (ends at `]`), literal `]`, spaces, field `thread` (ends at a space), spaces, field `logger` (ends at `:`), literal `:`, spaces, field `msg` (the rest of the record) (`src/parsers/pattern.cc`).
2. Compiles the filter (`src/engine/filter_compile.cc:320`). It finds literals every match must contain:
   - `AttrEquals("level", "WARN")` gives `"[WARN]"`, because the pattern parser knows the literals around the field (`Parser::RequiredContext`, `pattern.cc:76`). The same for `"[ERROR]"`.
   - The OR needs one of its children, so it gives `{"[WARN]", "[ERROR]"}`.
   - `Contains("timeout")` gives `{"timeout"}`.
   - The AND keeps the child with fewer literals: `{"timeout"}`.
3. Builds a `LiteralSearcher` for `"timeout"` (one literal: the packed-pair SIMD search).
4. Notes that the filter reads attributes, so the parser must fill them.

## Stage 3: Load

`RunParse` (`session.cc:439`) takes the inputs in windows. `LoadInput` (`src/input/loader.cc:405`) reads this small file into a buffer with 64 zero bytes after it; a file of 1 MB or more would be memory-mapped instead.
`BeginInput` (`loader.cc:437`) detects the encoding (UTF-8, no BOM) and lets the parser look at the first bytes (the pattern parser skips no header).

## Stage 4: Slice

`MakeSlices` (`session.cc:170`) cuts inputs larger than 16 MB into slices at record starts.
This file is one slice.

## Stage 5: Prefilter and parse (on a worker thread)

Because the session has literals, the slice runs `PrefilterSlice` (`session.cc:218`):

1. Search the bytes for `"timeout"`. The first hit is in line 2.
2. Step back to the start of that record (line 2 starts a record: it begins with a timestamp).
3. Step forward to the end of the record: lines 3 and 4 do not start with a timestamp, so they belong to it. Line 5 does, so the record ends before it.
4. Line 1 is skipped without parsing; its newline is counted with the SIMD byte counter, so the record still gets line number 2.
5. Parse only lines 2–4 with `Parser::ParseBlock`. The pattern parser writes the timestamp and four attributes into the `RecordSink`. Every value is a span into the input: nothing is copied.
6. `Commit` (`src/engine/sink.cc:347`) runs the full compiled filter: `level` is `ERROR` and the raw text contains `timeout`, so the record is kept.
7. Search again from line 5: no hit. Line 5 is skipped.

The two skipped lines are the 133 `bytes_skipped`; the one parsed record is `records_seen = 1`.

## Stage 6: Deliver in order

The worker hands its batch to the `Sequencer` (`session.cc:305`).
It adds the line count of earlier slices to the line numbers, applies `max_records`, and appends the batch to the results (or calls `on_batch` in callback mode).
`Results` then holds one `RecordBatch` and one `InputResult` with the counters above.

## What goes out

The batch stores the record column by column (`include/fbmp/record.h`).
Its text spans point into the file's buffer, which the batch keeps alive.
The client reads it with `RecordView` (C++) or `fbmp_results_get` / `fbmp_results_batch` (C).
In fbmcp, fbmcp-w then turns each record into one NDJSON line for fbmdr (see [system.md](system.md)).

Related: [performance/prefilter.md](performance/prefilter.md), [performance/parallelism.md](performance/parallelism.md), [features/record.md](features/record.md).
