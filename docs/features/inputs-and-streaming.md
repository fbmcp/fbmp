# Inputs and Streaming

`fbmp` supports both batch parsing (`Session::Parse`, `Session::ParseBytes`) and incremental chunked streaming (`Session::OpenStream`).

## Batch Input Types (`include/fbmp/fbmp.h`, `src/input/loader.cc`)

Every `fbmp::Input` carries optional provenance metadata (`InputInfo`: `source_id`, `name`, `container`, `inner_path`) copied into `InputResult` and `RecordBatch::input()`.

| Factory | C API Equivalent | Behavior |
|---|---|---|
| `Input::File(path)` | `fbmp_session_parse_file` / `FBMP_INPUT_FILE` | Opens a UTF-8 file path. Memory-mapped or read according to `IoOptions`. |
| `Input::Files(paths)` | `fbmp_session_parse_files` | Builds a vector of `Input::File` entries. |
| `Input::Folder(dir, match, recursive)` | — (C++ only) | Walks `dir` (recursively by default, skipping permission-denied entries), filters regular files by `PathMatch` (`extensions`, `globs` supporting `*`, `?`, `[abc]`, `[a-z]`, `[!a]`, `case_sensitive = false`), and returns inputs sorted by path. |
| `Input::Memory(name, bytes)` | `fbmp_session_parse_memory` | Parses caller-owned bytes in place. Bytes must remain valid while `Results` live unless `copy_strings = true`. |
| `Input::Ranges(archive_path, ranges)` | `fbmp_session_parse_ranges` / `FBMP_INPUT_RANGES` | Reads one or more `{offset, length}` byte ranges from an archive file. A single range is parsed directly from a memory map; multiple ranges are gathered into a contiguous padded heap buffer. |
| `Input::Compressed(archive_path, range, codec, uncompressed_size, crc32)` | `fbmp_session_parse_compressed` / `FBMP_INPUT_COMPRESSED` | Reads a single range from an archive file. Supports `Codec::kStored` (`0`) and `Codec::kDeflate` (`1`, raw RFC 1951 deflate via vendored `libdeflate`). If `crc32 != 0`, verifies the decoded bytes with `libdeflate_crc32` and fails with `kChecksumMismatch` on mismatch. |
| `Input::Decoded(name, size, decoder)` | — (C++ only) | Allocates a buffer of `size` bytes (plus 64-byte SIMD padding) and invokes `decoder(std::span<uint8_t>)` on a worker thread. Any non-OK status fails the input with `kDecoderFailed`. |

Mixed lists of `FBMP_INPUT_FILE`, `FBMP_INPUT_RANGES`, and `FBMP_INPUT_COMPRESSED` can be submitted in one C API call via `fbmp_session_parse_inputs`.

## I/O Modes and Archive Mapping Cache

`IoOptions` controls how plain files are read:

- `IoMode::kAuto` (default): Memory-maps local files whose size is at least `map_threshold` (default `1 MB` / `1 << 20`), and reads smaller or non-local files into memory.
- `IoMode::kRead`: Always reads files into a heap buffer.
- `IoMode::kMap`: Always memory-maps local files.

When memory-mapping a file, `loader.cc` issues `Advise(kSequential)` and `Prefetch(0, size)`. Within a single `Parse()` call, `MappingCache` caches open archive memory maps by path so parsing many entries from the same archive opens and maps the archive file once.

All heap-allocated input buffers include `kPadding = 64` zero bytes after the end of valid data so SIMD scanners and `simdjson` can read past the end safely.

## Parallel Windowed Execution (`src/engine/session.cc`)

`Session::Parse(inputs)` executes inputs in windows bounded by `kWindowInputs = 1024` inputs and `ContextLimits::window_bytes` (half of `memory_budget`, clamped to `[64 MB, 1 GB]`):

1. Inputs in the window are loaded, transcoded to UTF-8 if needed, and initialized (`Parser::BeginInput`) in parallel.
2. Each splittable input larger than `max(slice_bytes, 64 KB)` (default `slice_bytes = 16 MB`) is deterministically sliced at line/record boundaries (`MakeSlices`, `NextRecordStart`).
3. Slices run in parallel on the `Context` thread pool.
4. A sequencer delivers slice batches strictly in input order and file order, fixing up slice-relative line numbers and enforcing `max_records`, `record_limit`, `CancelToken`, and callback `Action`.

`Session::ParseBytes(data, info)` parses a memory buffer synchronously on the calling thread without using the thread pool.

## Incremental Streaming (`fbmp::Stream`, `src/engine/stream.cc`)

`Session::OpenStream(info)` / `fbmp_stream_open(s, name, source_id)` creates a single-threaded incremental stream for data arriving in chunks:

- **Ordered feeding**: `Feed(data, offset, last)` requires contiguous, in-order offsets. A gap or overlap fails the stream with `StatusCode::kTruncated`. Calling `Feed(data)` appends at `next_offset()`.
- **Encoding detection and transcoding**: Initial bytes are buffered in `first_bytes` until `kDetectBytes` bytes arrive (or `last = true`). UTF-16 and single-byte streams are transcoded incrementally into UTF-8 before entering the parse buffer.
- **Record framing and compaction**: After each `Feed`, `Stream` parses all complete records at the front of its internal buffer (up to the last newline, or up to the last `IsRecordStart` line for multiline parsers), advances the buffer start offset, and only shifts remaining bytes with `memmove` when additional capacity is required. The buffer always keeps 64 zero padding bytes at the end.
- **Prefiltering**: Streams run the same `LiteralSearcher` prefilter (`PrefilterFront`) with the same dense-hit bailout as batch slices when the parser is splittable and the session is not an explain session.
- **String ownership**: Streams always run with `copy_strings = true` so emitted `RecordBatch`es never dangle when the stream buffer is compacted or destroyed.
- **Completion and abort**:
  - `Finish()` / `fbmp_stream_finish(st)` parses any trailing incomplete-terminated record, flushes the open batch, and returns `Results` (in C, also destroys the stream handle).
  - `Abort()` / `fbmp_stream_abort(st)` discards all buffered and collected records; `Finish()` returns `StatusCode::kAborted`.
