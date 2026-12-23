# Inputs, encodings and delivery

fbmp takes paths, offsets and bytes. It does not depend on fbme, but its input kinds cover every way fbme hands over a file.
The factories are in `include/fbmp/fbmp.h:82`; loading is in `src/input/loader.cc`.

## Input kinds

| C++ | C | What fbmp does |
|---|---|---|
| `Input::File(path)` | `fbmp_session_parse_file(s)` | Memory-maps a local file of at least 1 MB; reads smaller files, and files on network, FUSE or (macOS) removable volumes, where a map could fault if the volume goes away (`src/platform/file_posix.cc:26`). |
| `Input::Files(paths)` | `fbmp_session_parse_files` | Many files. |
| `Input::Folder(dir, match, recursive)` | — | Every regular file below `dir` whose name matches `match.extensions` and `match.globs` (`*`, `?`, `[a-z]`, `[!a]`), sorted by path. |
| `Input::Memory(name, bytes)` | `fbmp_session_parse_memory` | Parses the caller's bytes in place. |
| `Input::Ranges(archive, ranges)` | `fbmp_session_parse_ranges` | Byte ranges inside a file. One range is parsed in place from a map of the archive; several are gathered into one buffer. |
| `Input::Compressed(archive, range, codec, size, crc32)` | `fbmp_session_parse_compressed` | One range, stored or raw deflate (ZIP method 8). Decoded with libdeflate. A non-zero `crc32` is checked; a mismatch gives the input `ChecksumMismatch`. |
| `Input::Decoded(name, size, decoder)` | — | The caller's `Decoder` fills a buffer of `size` bytes (any format fbmp cannot decode, for example fbme's LZX). |
| `Session::OpenStream()` | `fbmp_stream_open` | Bytes that arrive in pieces ([streams.md](streams.md)). |

`fbmp_session_parse_inputs` takes a mixed list of files, ranges and compressed ranges in one call.

Provenance is copied into every record: `Id(source_id)`, `Name`, `Container` (the archive), `InnerPath`.

Example, a deflate file inside a ZIP as fbme reports it in Locations mode:

```cpp
auto in = fbmp::Input::Compressed("setup.zip", {.offset = 4711, .length = 9000},
                                  fbmp::Codec::kDeflate, /*uncompressed_size=*/65536,
                                  /*crc32=*/0x1c291ca3)
              .InnerPath("logs/app.log");
```

## I/O options

`SessionSpec::io` (C++ only): `mode` is `kAuto` (map files of at least `map_threshold`, 1 MB), `kRead` or `kMap`.

## Text encodings

Parsers always read UTF-8. `SessionSpec::encoding` (C: `fbmp_options.encoding`) says what the inputs are:

| Value | Effect |
|---|---|
| `kAuto` (default) | A byte order mark decides: UTF-8, UTF-16LE or UTF-16BE. Without one, text whose first bytes are ASCII written as UTF-16 (a zero byte in every other position) is UTF-16. An input that starts with an XML declaration naming a single-byte encoding below (`<?xml version="1.0" encoding="windows-1253"?>`) is read in it. Anything else is UTF-8. |
| `kUtf8`, `kUtf16Le`, `kUtf16Be` | That encoding; only its own BOM is skipped. |
| `kWindows1250` to `kWindows1258`, `kIso8859_1`, `kIso8859_2`, `kIso8859_7`, `kIso8859_15` | A single-byte code page: each byte is one character. A byte the code page leaves undefined becomes U+FFFD. |

UTF-16 and single-byte text are turned into UTF-8 in a buffer fbmp owns (`src/core/encoding.cc`). The code page tables come from the Unicode mappings (`scripts/gen_single_byte_tables.py` writes `src/core/single_byte_tables.inc`). Byte offsets then count bytes of that UTF-8 text, and `InputResult::bytes` is the size before conversion.
Unpaired surrogates and a lone last byte become U+FFFD.

## Delivery: collect or callback

- **Collect mode** (default): `Parse()` returns every matching record in `Results` ([record.md](record.md)).
- **Callback mode** (C++ only): set `SessionSpec::on_batch`. Each batch of matching records is passed to it, in input order, from one thread at a time. The batch is valid only during the call. `Results` then holds only statuses and counters. The callback returns an `Action`:

| Action | Effect |
|---|---|
| `kContinue` | Go on. |
| `kSkipRestOfInput` | No more records of this input. |
| `kStopGroup`, `kStopAll` | Stop the whole call. Inputs not reached get `Cancelled`. |

These map one-to-one onto fbme's callback actions (`kSkipRestOfFile`, `kStopArchive`, `kStopAll`), so fbmp can stop fbme early.

`Session::ParseBytes(bytes, info)` parses on the calling thread only, for use inside another library's callback (for example fbme's whole-file callback).

## Per-input errors

An input that cannot be read fails alone: its `InputResult::status` says why (`Io`, `Truncated`, `Corrupt`, `ChecksumMismatch`, `LimitExceeded`, `OutOfMemory`, `DecoderFailed`), and the other inputs are still parsed.
An input that fbmp must hold in memory (decoded, gathered, or turned from UTF-16 or a code page) and that is larger than `limits.max_input_bytes` fails with `LimitExceeded`. The default is the Context's memory budget ([limits.md](limits.md)).
