# The SIMD prefilter: parse only what can match

The biggest speedup in fbmp comes from not parsing records at all.
Before a slice is parsed, its raw bytes are searched with SIMD for text that every matching record must contain. Only the records around a hit are parsed.
This is ripgrep's approach: search the whole buffer first, then find the line around a hit.

## Step 1: find the required literals (once per session)

`Required()` (`src/engine/filter_compile.cc:130`) walks the compiled filter:

| Filter part | Literals it gives |
|---|---|
| `Contains`, `Equals`, `Prefix` on the raw record | its value |
| the same on an attribute | its value, if the parser copies values unchanged (`ParserCaps::raw_field_text`) and the value has no quote, backslash, tab or newline that an escape could stand for (`FieldLiteralSafe`, `filter_compile.cc:108`) |
| `AttrEquals` with a parser that knows the surrounding text | the value with that text, for example `[ERROR]` for `[%{level}]` (`Parser::RequiredContext`, `src/parsers/pattern.cc:76`) |
| `Regex` | its longest run of plain characters that is required; none if the pattern has a top-level alternation (`RequiredRegexLiteral`) |
| AND | the child with the fewest literals (then the longest shortest one) |
| OR | the union of its children's literals, if every child has some and there are at most 64 |
| NOT, `Exists`, time, none | none |

JSON values may be escaped, so `jsonl` sets `raw_field_text = false` and its attribute filters never feed the prefilter; raw `Contains` still does.
CSV sets it only when the quote is `"`.

## Step 2: search, then parse around each hit (per slice)

`PrefilterSlice` (`src/engine/session.cc:218`):

1. Search from the current position for any literal with the `LiteralSearcher` ([simd-kernels.md](simd-kernels.md)).
2. No hit: count the newlines of the rest with the SIMD byte counter, add the bytes to `bytes_skipped`, done.
3. A hit: step back to the start of its line, then (for multi-line parsers) further back to the line that starts the record.
4. Step forward past the end of the hit's line and any continuation lines.
5. Count the newlines of the skipped gap, so line numbers stay exact.
6. Parse just that record (`ParseRegion`), then continue the search after it.

The parsed record still goes through the full filter in `Commit()`. A hit only means "maybe": `"timeout"` in the message does not make `level` equal `ERROR`.

## Match tags

With match tags the literals are those of the filter OR every tag: a record may be kept for any of them
([../features/filters.md](../features/filters.md#match-tags)). More tags mean more literals and more hits, and past 64
literals the prefilter is off.

## Dense hits: switch to a full parse

If hits are frequent the search costs more than it saves.
After 64 hits, if the parsed bytes are more than a third of the bytes walked, the rest of the slice is parsed normally (`session.cc:270`).

## Streams

Streams use the same method on the complete records at the front of their buffer (`PrefilterFront`, `src/engine/stream.cc:196`).

## When it is off

- The filter gives no literals (for example only a time range, or `!Contains(...)`).
- The parser is not splittable (CSV with `quoted_newlines`).

## Checked by tests

`tests/engine_test.cc` compares prefilter and full-parse results for many filters; `fuzz/search_fuzzer.cc` checks the literal search on random input.

## Effect

From the benchmark (Apple M4, one core, 128 MB `pattern` log): `Contains("deadlock")` with 0.5% of records matching runs at 10.0 GB/s, against 1.38 GB/s for a full parse ([benchmarks.md](benchmarks.md)).
