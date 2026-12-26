# Explain Sessions

Explain sessions (`fbmp::Session::CreateExplain`, C API `fbmp_session_create_explain`) are designed for workflow sandboxes and diagnostic tools that inspect why individual records matched or failed a filter.

## Behavior Differences from Standard Sessions

Compared to `Session::Create`, an explain session changes four behaviors (`src/engine/session.cc`, `src/engine/sink.cc`):

1. **Every record is kept**: Records that fail the primary filter and all match tags are still emitted in `RecordBatch` with `tag_mask == 0`. A tag mask column (`RecordBatch::tag_masks()`) is always allocated even when `SessionSpec::tags` is empty.
2. **Malformed records are always kept**: Malformed records are emitted with `RecordFlags::kRecordMalformed` set and `tag_mask == 0`, even when `SessionSpec::keep_malformed` is `false`.
3. **No prefiltering or sorted skipping**: The SIMD `LiteralSearcher` prefilter is disabled and `SessionSpec::assume_sorted` is ignored so every record in the input is parsed and evaluated.
4. **Per-record probe bitmasks**: The caller can pass up to `kMaxProbes = 4096` `Filter` expressions (`probes`). Every probe is compiled and evaluated on every non-malformed record.

## Reading Probe Results

Probe results are stored as packed 64-bit words per record (`probe_words = ceil(probe_count / 64)`):

- **C++**:
  - `RecordBatch::probe_words()` returns the number of `uint64_t` words per record (`0` for non-explain sessions).
  - `RecordBatch::probe_bits()` returns a flat `std::span<const uint64_t>` of length `batch.size() * batch.probe_words()`.
  - `RecordBatch::probe_passed(record_index, probe_index)` tests bit `probe_index % 64` of word `probe_index / 64`.
- **C API**:
  - `fbmp_session_is_explain(s)` returns `1` for explain sessions, `0` otherwise.
  - `fbmp_session_probe_count(s)` returns the number of probes.
  - `fbmp_results_batch_probes(r, batch_index, &words)` returns a `const uint64_t*` pointer to `[count * words]` words (or `NULL` with `*words = 0` for non-explain sessions, empty batches, or invalid indices).

## Counters and `record_limit`

- `InputResult::records_matched` and `InputResult::records_tagged` count records with bit 0 set and records with only tag bits set, matching standard sessions.
- `Limits::max_records` counts only kept records with a non-zero `tag_mask` (`KeptCount` in `src/engine/engine.h`).
- **`record_limit`** (`CreateExplain(..., record_limit)` / `fbmp_session_create_explain(..., record_limit, ...)`): When non-zero, bounds the total number of records of any mask (including `tag_mask == 0` and malformed records) delivered across the entire lifetime of the `Session` across all `Parse()` calls and `Stream`s.
  - Tracked atomically via `SessionCore::records_delivered` (`TakeRecords`).
  - The batch where `record_limit` is reached is truncated at the exact limit.
  - Subsequent inputs in the same `Parse()` call receive `StatusCode::kCancelled`; an active `Stream` returns `Action::kSkipRestOfInput`; subsequent `Parse()` or `Stream` requests on the same session deliver zero records.
  - `InputResult::records_seen` still counts records parsed before stopping.
