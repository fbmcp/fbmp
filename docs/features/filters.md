# Filters

A filter decides which records come back (`include/fbmp/filter.h`).
It is a tree of predicates joined with `&&`, `||` and `!`.
A session compiles it once and reuses it for every input.

```cpp
using fbmp::Filter;
Filter f = Filter::AttrEquals("level", "error", fbmp::Case::kInsensitive) &&
           (Filter::Contains("timeout") || Filter::Contains("refused")) &&
           !Filter::AttrEquals("app", "healthcheck");
```

## Predicates

| Predicate | Matches when |
|---|---|
| `All()` (the default) | always |
| `None()` | never |
| `TimeRange(from_ns, to_ns)` | the record has a timestamp in `[from, to)`. Records without a time never match. |
| `Contains(text)` / `ContainsAny({...})` | the raw record (all its lines) contains the text / one of the texts. |
| `Text(where, op, value)` | `where` is `FieldRef::Raw()` or `FieldRef::Attr(key)`; `op` is `kContains`, `kEquals`, `kPrefix` or `kExists` (not empty). |
| `AttrEquals(key, v)`, `AttrContains(key, v)`, `Exists(where)` | shortcuts for `Text`. A missing attribute counts as `""`. If a key repeats, the first value is used. |
| `Regex(pattern, where)` | a PCRE2 (JIT) search finds the pattern. Needs a build with PCRE2; otherwise creating the session fails with `Unsupported`. |

Every text predicate takes `Case::kSensitive` (default) or `Case::kInsensitive` (ASCII letters only).
Attribute keys are the ones the parser writes ([parsers.md](parsers.md)).

## Match tags

A session can test more filters next to its filter, called match tags (`SessionSpec::tags`, at most 63).
A record is kept when the filter or any tag passes. Each kept record gets a tag mask that says which of them passed:
bit 0 is the filter, bit `k` is `tags[k - 1]`.

```cpp
SessionSpec spec;
spec.parser_name = "lines";
spec.filter = Filter::Contains("ERROR");                   // bit 0
spec.tags = {Filter::Contains("PAYMENT START"),            // bit 1
             Filter::Contains("PAYMENT END")};             // bit 2
// "PAYMENT START id=7"        -> kept, mask 0b010
// "ERROR PAYMENT END id=7"    -> kept, mask 0b101
// "INFO heartbeat"            -> dropped
for (RecordView r : results) {
  if (r.tag_mask() & 1) { /* a match of the filter */ }
  if (r.tag_mask() & 2) { /* a payment start */ }
}
```

The use: one pass over the logs serves the filter's rows and other questions at the same time. fbmcp-w uses it for
workflow rules (durations and sequences), whose step lines must not change the workflow's matches.

| What | With tags |
|---|---|
| The mask | `RecordBatch::tag_masks()` (a column) and `tag_mask(i)`, `RecordView::tag_mask()`. Without tags the column is empty and `tag_mask()` is 1. |
| Counters | `records_matched` counts records that passed the filter; `records_tagged` counts records kept only because a tag passed. |
| `max_records` | Counts every kept record, tagged or not. |
| Prefilter | Uses the literals of the filter OR every tag. A tag without literals (for example an `Exists` or a negation) turns the prefilter off. |
| `assume_sorted` | Skips slices only by a time range of the filter OR every tag, so a tag without the same time range turns the skipping off. |
| Without tags | Nothing changes: no mask column, the same code path and speed. |

Every part is compiled once on its own to set its bit, and once more as one OR for the prefilter, the fields to parse
and the time range (`Session::Create`, `src/engine/session.cc`). `RecordSink::Commit()` tests the filter and every tag
on each record, so a mask always lists every part that passed (`src/engine/sink.cc`).

## Explain sessions

An explain session answers "why was this line not kept?". It is for fbmcp-w's workflow sandbox only: no setting
turns it on, and production sessions never take this path. `Session::CreateExplain(ctx, spec, probes, record_limit)`
makes one (`include/fbmp/fbmp.h`); C: `fbmp_session_create_explain`.

| What | In an explain session |
|---|---|
| Records | Every record is kept. The tag mask is 0 for a record that passed neither the filter nor a tag, so there is always a mask column. Malformed records are kept too, with mask 0. |
| Probes | Up to `kMaxProbes` (4096) extra filters, usually one per leaf condition of the filter. Each record gets one bit per probe: `RecordBatch::probe_passed(i, k)`, the raw words in `probe_bits()`. Probes do not change the mask. |
| Prefilter, `assume_sorted` | Off. Every line is parsed, so a line the prefilter would skip still gets its verdict. |
| Counters | `records_matched` and `records_tagged` count as in a normal session. `records_seen` counts every line, so it can be higher than a normal session's. |
| `max_records` | Counts records with a mask other than 0, as in a normal session. |
| `record_limit` | 0: none. The session delivers at most this many records in all, of any mask, over every `Parse()` and `Stream`: the sandbox's line limit. The batch where it is reached is cut at that record; the request stops as with `max_records` (later inputs of that `Parse()` are `kCancelled`, a `Stream` skips the rest of its input), and later requests deliver nothing. `records_seen` still counts what was parsed. |

The caller evaluates its own filter tree from the probe bits (fbmcp-w: `Sandbox/FilterExplainer.cs`), so fbmp does
not have to report node numbers of its compiled tree, which it reorders (see below). Tests: `tests/explain_test.cc`.
Fuzzing: `fuzz/explain_fuzzer.cc` checks, on arbitrary bytes and every built-in parser, that the probes agree with the
filter, that the records with a mask equal a normal session's, that a stream fed in pieces gives the same verdicts,
and that a record limit gives exactly the first records.

## C API

The C API builds the same tree with functions; every filter must be destroyed, and combinators copy their arguments:

```c
fbmp_filter* lvl = fbmp_filter_attribute("level", 1 /* equals */, "warn", 4, 0 /* case-sensitive */);
fbmp_filter* txt = fbmp_filter_text(0 /* contains */, "timeout", 7, 0);
fbmp_filter* f   = fbmp_filter_and(lvl, txt);
fbmp_filter_destroy(lvl);
fbmp_filter_destroy(txt);
/* pass f to fbmp_session_create, then fbmp_filter_destroy(f) */
```

Match tags go to `fbmp_session_create_tagged` as an array of filters. The masks come from
`fbmp_results_batch_tags` (one per record of a batch) or `fbmp_results_tag_mask`.

## What compiling does

`CompiledFilter::Compile` (`src/engine/filter_compile.cc:320`) runs once per session:

1. **Negation normal form.** Every NOT is pushed down to the predicates with De Morgan's rules (`ToNnf`, `filter_compile.cc:56`). Nested ANDs and ORs are flattened.
2. **Cheap tests first.** The children of each AND and OR are sorted by cost: time and none, then exists, then equals and prefix, then contains (longer and raw costs more), then regex (`LeafCost`, `filter_compile.cc:39`). The sort is stable, so equal costs keep the user's order.
3. **Required literals.** It finds literals every match must contain. These feed the SIMD prefilter, which skips records that cannot match before they are parsed ([../performance/prefilter.md](../performance/prefilter.md)).
4. **Needed parts.** It notes whether the filter reads the timestamp or the attributes, so the parser fills only what is needed.
5. **Time range.** A time range at the top level (alone or directly under the root AND) is kept apart for `assume_sorted`.

The tree is stored as a flat array of nodes. `Matches()` evaluates it on the record just written, inside `RecordSink::Commit()` (`src/engine/sink.cc:362`).

## `assume_sorted`

With `assume_sorted` and a top-level `TimeRange`, fbmp parses the first record of each slice. A slice that starts at or after the range's end, or whose next slice starts before the range's start, is skipped without parsing (`session.cc:529`). Use it only for logs in time order.

## Stopping early

| Option | Effect |
|---|---|
| `limits.max_records` (C: `max_records`) | Stop after this many matching records in one Parse() or Stream. The input where it happens keeps `Ok`; later inputs get `Cancelled`. |
| `cancel` (a `CancelToken`) | Another thread calls `Cancel()`; inputs not finished get `Cancelled`. |
| `on_batch` callback | Returns `kSkipRestOfInput` or `kStopAll` (see [inputs.md](inputs.md)). |
