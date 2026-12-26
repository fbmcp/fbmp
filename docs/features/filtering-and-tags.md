# Filtering, SIMD Prefiltering, and Match Tags

`fbmp` compiles filter expressions once when a `Session` is created (`src/engine/filter.cc`, `src/engine/filter_compile.cc`) and reuses them across all inputs, threads, and streams.

## Filter Predicates and Combinators (`include/fbmp/filter.h`)

- **Boolean constants**: `Filter::All()` (default-constructed `Filter`, matches every record), `Filter::None()` (matches no record).
- **Time range**: `Filter::TimeRange(from_ns, to_ns)` matches records with a present timestamp in `[from_ns, to_ns)` (UTC nanoseconds since 1970-01-01). Records without a timestamp do not match.
- **Text predicates**: `Filter::Text(where, op, value, case)` where `where` is `FieldRef::Raw()` or `FieldRef::Attr(key)` (missing attributes evaluate as `""`), `op` is `TextOp::kContains`, `kEquals`, `kPrefix`, or `kExists`, and `case` is `Case::kSensitive` or `Case::kInsensitive` (ASCII case folding).
  - Shortcuts: `Filter::Contains`, `Filter::ContainsAny`, `Filter::AttrContains`, `Filter::AttrEquals`, `Filter::Exists`.
- **Regular expressions**: `Filter::Regex(pattern, where, case)` uses PCRE2 (`src/engine/regex.cc`) with `PCRE2_UTF | PCRE2_MATCH_INVALID_UTF`, optional `PCRE2_CASELESS`, best-effort `pcre2_jit_compile`, and a `thread_local` `pcre2_match_data` block. When built with `FBMP_WITH_PCRE2=OFF` (or when PCRE2 is not found in `AUTO` mode), compiling a regex filter returns `StatusCode::kUnsupported`.
- **Combinators**: `operator&&`, `operator||`, `operator!` (in C: `fbmp_filter_and`, `fbmp_filter_or`, `fbmp_filter_not`).

## Filter Compilation (`src/engine/filter_compile.cc`)

`CompiledFilter::Compile` runs four optimization passes:

1. **Negation normal form**: Pushes `!` nodes down to leaf predicates.
2. **Cost-based reordering**: Sorts `AND` and `OR` children so cheaper checks run first (time range before text comparisons, text comparisons before regex).
3. **Field projection**: Computes `needed_fields()` (`kWantTimestamp`, `kWantAttributes`). Combined with `SessionSpec::fields`, parsers can skip parsing timestamps or attributes that neither the caller nor the filter needs.
4. **Literal and time-range extraction**:
   - Extracts a top-level time range `[time_from, time_to)` when the filter constrains timestamps.
   - Extracts a set of up to 64 required literals that every matching record must contain. Attribute predicates contribute literals only when `ParserCaps::raw_field_text` is true; equality predicates query `Parser::RequiredContext(attr, value)` to include surrounding format literals. Regex predicates call `RequiredRegexLiteral()` to extract the longest guaranteed literal substring (skipping alternations, groups, and character classes).

## SIMD Prefiltering (`src/simd/`)

When `LiteralSearcher::Build` succeeds (1–64 non-empty required literals) and `ParserCaps::splittable` is true, the engine scans raw slice/stream bytes before invoking `Parser::ParseBlock`:

- **1 literal**: Packed-pair search picks the two rarest bytes of the literal using the `Commonness()` frequency table (`src/simd/simd_dispatch.cc`) and scans with NEON (`simd_neon.cc`), AVX2 (`simd_avx2.cc`), or scalar fallback.
- **2–64 literals**: Teddy multi-substring search builds 1-to-3-byte nibble shuffle masks (`lo[3][16]`, `hi[3][16]`) across up to 8 buckets and verifies candidate hits with `VerifyTeddy`.
- On each hit, the engine expands backward to the record's start line (calling `Parser::IsRecordStart` when multiline is active) and forward to the record's end, parses only that candidate region, and counts skipped bytes in `InputResult::bytes_skipped`.
- **Adaptive bailout**: After 64 hits, if parsed bytes exceed 1/3 of the scanned range, the prefilter turns off for the rest of the slice or stream chunk so dense matches avoid redundant scanning.

## Sorted-Input Time Skipping (`assume_sorted`)

When `SessionSpec::assume_sorted` is `true` and `CompiledFilter::has_time_range()` is `true` (and the session is not an explain session), the engine probes slice boundary timestamps and skips whole slices whose timestamps fall completely outside `[time_from, time_to)`. Skipped bytes are added to `InputResult::bytes_skipped`.

## Match Tags (`SessionSpec::tags`)

A session can accept up to `kMaxTags = 63` additional `Filter`s alongside the primary `SessionSpec::filter` (in C: `fbmp_session_create_tagged`):

- A record is kept if the primary `filter` OR any tag passes.
- Each kept record receives a 64-bit `tag_mask` (`RecordBatch::tag_mask(i)`, `fbmp_results_batch_tags`, `fbmp_results_tag_mask`):
  - Bit `0` (`1ULL << 0`) is set if the primary `filter` passed.
  - Bit `k` (`1ULL << k`, for `k` in `1..63`) is set if `tags[k - 1]` passed.
- Internally, the engine compiles `filter || tags[0] || ...` as the union filter for field projection, SIMD prefiltering, and `assume_sorted`, and evaluates each individual `CompiledFilter` in `tag_filters` on parsed candidate records.
- `InputResult::records_matched` counts records that passed the primary filter; `InputResult::records_tagged` counts records kept solely because a tag passed (bit 0 clear, mask non-zero). `Limits::max_records` counts all kept records (matched or tagged).
- When `tags` is empty, no tag mask column is allocated and `tag_mask(i)` returns `1`.
