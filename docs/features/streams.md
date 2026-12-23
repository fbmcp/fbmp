# Streams

A `Stream` is one input fed piece by piece, for data that is decoded while fbmp reads it.
In fbmcp it receives fbme's chunked callbacks: fbme decodes an MSZIP or LZX file and passes each piece on.
The code is in `src/engine/stream.cc`.

## Use

```cpp
fbmp::Stream st = session->OpenStream({.name = "app.log", .container = "setup.cab"});
// For each piece, in order:
fbmp::Action next = st.Feed(bytes, offset, /*last=*/false);
// ...
fbmp::Results r = st.Finish();   // parses the last record
```

C: `fbmp_stream_open`, `fbmp_stream_feed(st, data, size, offset, last)`, `fbmp_stream_finish`, `fbmp_stream_abort`.

Rules:
- Pieces must come in order on one thread at a time. `offset` is where the piece starts in the input. A gap or overlap fails the stream with `Truncated`.
- `Feed` returns an `Action`. In fbmcp it goes straight back to fbme as its callback action, so a `max_records` limit or a callback that says stop also stops fbme's decoding.
- Records are parsed as soon as they are complete, but they are final only after the last piece. fbme checks a file's CRC at the end; if it fails, the caller calls `Abort()`, and `Finish()` then returns `Aborted` with no records.
- Strings are always copied into the batches (`copy_strings`), because the stream's buffer is reused.

## How it works

1. **Encoding.** The first 256 bytes are held until the encoding is known (`Impl::Take`, `stream.cc:81`). UTF-16 and single-byte text are turned into UTF-8 piece by piece; a UTF-16 code unit or surrogate pair cut between pieces is kept for the next one.
2. **Buffer.** Pieces are appended to one buffer that always has 64 zero bytes after the data, for SIMD reads (`Impl::Append`, `stream.cc:62`). When it must grow, already parsed bytes at the front are moved out first.
3. **Header.** Parsing waits for a whole first line (or 64 KB), so a CSV parser can read its header in `BeginInput` (`Impl::Prepare`, `stream.cc:262`).
4. **Complete records.** After each piece, fbmp finds the bytes at the front that hold only complete records (`CompleteBytes`, `stream.cc:233`):
   - Without multi-line records, everything up to the last newline.
   - With multi-line records, everything before the last complete line that starts a record. The backward search only looks at the new bytes, so a very long record costs linear time, not quadratic.
   - A format that cannot be cut (CSV with `quoted_newlines`) is parsed once, at the end.
5. **Parse and drop.** Those bytes are parsed, with the same SIMD prefilter as whole inputs when the filter has literals (`PrefilterFront`, `stream.cc:196`), and dropped from the buffer.
6. **Batches.** Full batches (4096 records) go to the `on_batch` callback or are collected for `Finish()`.

A stream runs on the calling thread; it does not use the Context's thread pool.

## Limit

A stream hands over a batch when it has 4096 records, or at the end. A callback may therefore see records later than they were parsed.
