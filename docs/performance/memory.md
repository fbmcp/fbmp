# Memory engineering

fbmp avoids copying text, avoids allocating per record, and bounds what it holds at once.

## Zero copy from file to record

- **Memory maps.** Local files of at least 1 MB are mapped, with `MADV_SEQUENTIAL` and `MADV_WILLNEED` on the whole range, so the OS reads ahead while fbmp parses (`src/input/loader.cc:226`, as llama.cpp's model loader does).
- **Ranges in place.** One byte range inside an archive is parsed straight from a map of the archive (`loader.cc:276`). A `MappingCache` keeps one map per archive path for the whole `Parse()` call, so 1,000 files from one ZIP map the archive once (`src/engine/engine.h:174`).
- **Spans, not strings.** Every text slot of a record is an 8-byte `Span` (offset, length) into the input ([../features/record.md](../features/record.md)). Only text a parser changed (unescaped JSON or logfmt strings) or made up is copied, into the batch's own buffer.
- **Lifetime by reference.** Each batch holds a `shared_ptr` to the map or buffer it points into, so the bytes live exactly as long as the results that need them.
- **Fixed keys once per batch.** A constant key such as syslog's `hostname` is copied into a batch the first time it is used and then shared by every record (`SinkCore::FixedKey`, `src/engine/sink.cc:300`), found by its address in a 64-entry table.
- **`copy_strings`.** When the caller needs results that outlive the input, each kept record's raw text is copied once and every span inside it is re-pointed into the copy (`SinkCore::Rebase`, `sink.cc:320`), instead of copying each attribute separately.

## No allocation per record

- **Columns sized once.** A new batch resizes its per-record columns to 4096 up front (`SinkCore::NewBatch`, `sink.cc:186`). Writing a record is then a few indexed stores through cached pointers (`Bind`), with no bounds checks or `push_back` per column.
- **Rejected records cost nothing.** `Commit()` filters the open row; a rejected row is not counted and the attributes and owned text it appended are truncated back (`SinkCore::Pop`, `sink.cc:290`). The next record reuses the slot.
- **Size hints.** Each thread remembers how many attributes and owned bytes its last batch needed (plus 1/8) and reserves that much in the next one (`SinkCore::Flush`, `sink.cc:240`).
- **Batch reuse.** In single-thread callback runs, delivered batches return to a small free list (`BatchPool`, `engine.h:147`) instead of being freed and rebuilt.
- **Per-thread scratch made once.** The simdjson parser, the JSONL padded scratch line, and the libdeflate decompressor (`thread_local`, `loader.cc:360`) are reused across inputs. The time parser keeps per-thread memos of the last date seen ([parsers.md](parsers.md)).

## Bounded memory

- **Windows.** Inputs fbmp must hold in RAM (decoded, gathered, converted) are processed in windows of at most half the memory budget and 1024 inputs ([../features/limits.md](../features/limits.md)).
- **Per-input limit.** Such an input larger than `max_input_bytes` fails with `LimitExceeded` before anything is allocated (`Allocate`, `loader.cc`).
- **Allocation failure is a status.** Buffers are allocated with `new (std::nothrow)`; failure gives `OutOfMemory` for that input instead of ending the process. The library is built without exceptions.
- **Slice buffers are freed as they are delivered.** The sequencer releases each slice's batch list after handing it over (`session.cc:409`).
- **Streams** keep only the unfinished record in their buffer; parsed bytes are dropped and the buffer is compacted when it must grow (`src/engine/stream.cc:62`).

## UTF-16

UTF-16 input is converted in two passes: first the exact UTF-8 size is counted, then one buffer of that size is written (`Utf16Decoder::Utf8Size`, `Convert`, `src/core/encoding.cc`). The UTF-16 map or buffer is then released.

## 31-bit offsets

Span offsets have 31 bits. When a record would start more than 1 GB after the batch's base, or the owned buffer passes 1 GB, the open batch is flushed and the base moves forward (`SinkCore::Begin`, `sink.cc:258`). So huge inputs work with 8-byte spans.
