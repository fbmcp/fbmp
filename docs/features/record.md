# The unified record

Every parser returns records of the same shape (`include/fbmp/record.h`).
A client reads JSON logs, syslog and CSV the same way.

## One fixed slot, then key-value pairs

| Part | Meaning |
|---|---|
| `timestamp_ns` | Nanoseconds since 1970, UTC. |
| `time_flags` | `kTimePresent` (there is a time), `kTimeHasZone` (the log gave a zone), `kTimeYearInferred` (the log had no year, as in RFC 3164 syslog), `kTimeEpoch` (written as a number). |
| `attributes` | A list of key-value pairs. The parser chooses the keys (for example `level`, `msg`, `hostname`). A key may repeat. |
| `raw` | The record as written, all its lines. |
| `byte_offset`, `line_number` | Where the record starts. Line numbers are 1-based; 0 when `line_numbers` is off. |
| `flags` | `kRecordMalformed` (the parser could not read it), `kRecordTruncated` (longer than `max_record_bytes`). |
| `input()` | Where it came from: `source_id`, `name`, `container` (archive path), `inner_path`. |

The timestamp is the only fixed slot, because ordering and time filters need it in every format.
fbmp defines no other keys. Each parser documents the keys it writes ([parsers.md](parsers.md)).

`r.attribute("level")` returns the first value with that key, or `""` when there is none.
It is a linear scan, so code that reads many keys should walk `r.attributes()` once.

## Batches

Records come in `RecordBatch`es of up to 4096 records of one input.
A batch is stored column by column: one array of timestamps, one of flags, one of raw spans, and so on.
A client can scan one column, for example all timestamps, without touching the rest.
A session with match tags adds one more column, the tag masks (`tag_masks()`).

```cpp
for (const fbmp::RecordBatch& b : results.batches()) {
  for (int64_t ts : b.timestamps()) { /* ... */ }
}
for (fbmp::RecordView r : results) { /* one record at a time */ }
```

The C API gives the same columns without copying: `fbmp_results_batch` fills an `fbmp_batch_view` with pointers to every column (`include/fbmp/fbmp_c.h:260`).

## Text is a span, not a copy

A text value is a `Span`: a 32-bit offset and a 32-bit length.
If the high bit of the offset is clear, the text is in the input bytes. If it is set, the text is in the batch's own buffer (for unescaped JSON strings, for example).
`RecordBatch::Text(span)` resolves both.

The batch holds a shared reference to the input bytes (a memory map or a buffer), so the text stays valid as long as the results live.
For `Input::Memory`, the caller's bytes must stay valid that long, unless `copy_strings` is set.
With `copy_strings`, every kept record's text is copied into the batch, and the results no longer point into the input. Streams always copy.

## Results

`Results` holds the batches (collect mode) and one `InputResult` per input:

| Field | Meaning |
|---|---|
| `status` | `Ok`, or why this input failed (`Io`, `Corrupt`, `ChecksumMismatch`, `LimitExceeded`, `Cancelled`, ...). |
| `bytes` | Size of the input (before UTF-16 or a code page became UTF-8). |
| `records_seen` | Records the parser read. |
| `records_matched` | Records that passed the filter and were delivered. |
| `records_tagged` | Records delivered only because a match tag passed ([filters.md](filters.md#match-tags)). 0 without tags. |
| `malformed` | Records the parser could not read. |
| `bytes_skipped` | Bytes never parsed (prefilter, `assume_sorted`). |

`results.status()` is not OK only when the request itself failed. A bad input does not fail the request: check `results.ok()` or each input's status.

Related: [filters.md](filters.md), [../performance/memory.md](../performance/memory.md).
