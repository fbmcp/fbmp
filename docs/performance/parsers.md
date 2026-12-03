# How the parsers are fast

Each built-in parser avoids per-byte branches and per-record allocation in its own way.
The settings and output of each parser are in [../features/parsers.md](../features/parsers.md).

## Shared techniques

- **One virtual call per block.** The engine calls `Parser::ParseBlock` once for many records. `LineParser<T>` generates the per-line loop around the parser's `ParseRecord` with templates, so there is no virtual call per line (`include/fbmp/parser.h:261`).
- **SIMD line framing.** Lines are found 64 bytes at a time with a newline bit mask (`include/fbmp/lines.h`).
- **Newline count in the same pass.** When a parser walks a whole block, it reports the block's newline count (`Block::newlines_out`), so the engine does not count lines a second time.
- **Projection.** `sink.wants_attributes()` and `wants_time()` tell a parser what the session reads; the `lines` benchmark with nothing projected skips writing `msg` entirely.
- **Time-key lookup.** `jsonl`, `logfmt` and `csv` find the time key with a 128-slot open-addressing hash table built once per parser: one hash and one compare per key (`src/parsers/keymap.h`).

## Timestamps (`src/core/text_util.cc`)

- Fixed-format fast paths for ISO 8601 / RFC 3339, RFC 3164, CLF and epoch numbers; `kAuto` tries them in order.
- Eight-digit fractions are parsed with SWAR in three multiplies (Lemire / fast_float, `text_util.cc:27`); 3- and 6-digit fractions take a shorter path.
- Two per-thread memos (`text_util.cc:168`, `:177`) cache the last date seen, so the calendar arithmetic runs about once per day of log instead of once per line.

## Per parser

| Parser | Technique |
|---|---|
| `pattern` (`src/parsers/pattern.cc`) | The template is compiled once into steps: literal, spaces, time, field. A field ends at a single character, a literal or a space, decided at compile time. Each step runs once per line, with no backtracking. `IsRecordStart` checks only the first step or two. `RequiredContext` gives the prefilter the text around a field value ([prefilter.md](prefilter.md)). |
| `jsonl` (`src/parsers/jsonl.cc`) | simdjson On-Demand from a per-thread parser. Keys are compared in their raw form; values are read only when wanted. Strings without escapes point into the input. simdjson may read 64 bytes past a line: inside the block those are just the next lines, so only a line near the end of the buffer is copied into a padded scratch buffer (`jsonl.cc:160`). |
| `logfmt` (`src/parsers/logfmt.cc`) | A scanner with byte-class tables: one table lookup per byte to find key and value ends. Only quoted values with escapes are copied. |
| `syslog` (`src/parsers/syslog.cc`) | A direct scanner for RFC 5424 (with structured data) and RFC 3164, detected per line. Keys are fixed, so they are stored once per batch. |
| `csv` (`src/parsers/csv.cc`) | Quote, delimiter and newline masks per 64 bytes, with a prefix XOR for "inside quotes" (simdcsv). The header is read once in `BeginInput` into a column-to-key map. |
| `lines` (`src/parsers/lines.cc`) | Framing only; `msg` is a fixed key and a span. |

## Plugins

A plugin parser pays one indirect call per sink call through the C table (`src/plugin/c_parser.cc`). `add_attributes` writes all key-value pairs of a record in one call to reduce that cost.
