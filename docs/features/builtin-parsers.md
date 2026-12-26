# Built-in Parsers

`fbmp` compiles seven built-in parsers into `Registry::Global()` via `src/parsers/builtin_list.cc`. Every parser produces the same record shape (`fbmp::RecordBatch` / `fbmp_record`): an optional UTC nanosecond timestamp (`timestamp_ns` + `time_flags`) and an ordered list of key/value attributes.

Every built-in parser can be constructed either by name through `SessionSpec::parser_name` + `SessionSpec::parser_config` (or `fbmp_session_create`) or directly in C++ via `include/fbmp/parsers.h`.

## Summary Table

| Name | Factory (C++) | `multiline` | `splittable` | `raw_field_text` | Primary Use |
|---|---|---|---|---|---|
| `lines` | `MakeLinesParser()` | `false` | `true` | `true` | Plain text lines |
| `pattern` | `MakePatternParser()` | configurable (default `true`) | `true` | `true` | Template-based log formats |
| `jsonl` | `MakeJsonlParser()` | `false` | `true` | `false` | One JSON object per line (`simdjson`) |
| `syslog` | `MakeSyslogParser()` | `false` | `true` | `true` | RFC 5424 and RFC 3164 syslog |
| `logfmt` | `MakeLogfmtParser()` | `false` | `true` | `true` | `key=value` log lines |
| `csv` | `MakeCsvParser()` | `false` | `!quoted_newlines` | `true` | Delimited tabular text |
| `xml` | `MakeXmlParser()` | `false` | `false` | `false` | Structured XML documents |

## Shared Timestamp Config Keys

`jsonl`, `logfmt`, `csv`, and `xml` share `JsonlOptions` (`src/parsers/keymap.cc`):

- `time_keys`: comma-separated list of keys that populate the record timestamp. Default: `time,ts,timestamp,@timestamp,@t,t`.
- `time_format`: format name (`auto`, `iso8601`, `rfc3339`, `rfc3164`, `syslog`, `clf`, `epoch`, `epoch_ms`, `epoch_us`, `epoch_ns`) or a `strftime` layout containing `%`.
- `date_order`: `auto`, `dmy`, `mdy`, or `ymd`.
- `time_zone`: UTC, fixed offset (`+10:00`, `-0330`, `UTC+2`), or IANA name (`Europe/Lisbon`).

`pattern` also accepts `time_format`, `date_order`, and `time_zone`.

## Parser Details

### `lines` (`src/parsers/lines.cc`)

Treats each line as a record.

- **Config keys**: none.
- **Attributes**: `msg` (the line text without `\r\n`).

### `pattern` (`src/parsers/pattern.cc`)

Compiles a template of literals, spaces, timestamps, and named fields into a linear, non-backtracking step list. Example template:

```text
%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}
```

- **Config keys**:
  - `pattern` (required): template string. `%{ts}` (aliases `time`, `timestamp`) parses the timestamp with an optional type or `strftime` layout (`%{ts:iso8601}`, `%{ts:%d/%m/%Y %H:%M}`). `%{_}` matches and discards a field. Any other `%{name}` emits attribute `name`. A space in the template matches one or more spaces or tabs.
  - `multiline`: `"true"` (default) or `"false"`. When true, lines that do not match the start of the template attach to the preceding record (up to `Limits::max_record_bytes`).
  - `time_format`, `date_order`, `time_zone`: default `TimeOptions` for `%{ts}` when no inline type is given.
- **Attributes**: one per named field, in template order. The last field consumes the remainder of the record (including continuation lines).
- **Prefilter support**: Implements `RequiredContext(attr, value)` for fields bounded by literal steps, returning `<left-literal><value><right-literal>` so the SIMD prefilter can match narrower strings.

### `jsonl` (`src/parsers/jsonl.cc`)

Reads one JSON object per line using vendored `simdjson` On-Demand (`SIMDJSON_EXCEPTIONS=0`). Blank lines are skipped (`Parsed::kSkip`).

- **Config keys**: `time_keys`, `time_format`, `date_order`, `time_zone`.
- **Timestamp**: The first matching time key that parses populates `timestamp_ns`. JSON numbers in a time key are always parsed as `TimeFormat::kEpochAuto`.
- **Attributes**: Every top-level key other than time keys. String values are unquoted; strings without backslashes reference the input buffer directly (zero-copy), while escaped strings are unescaped into the batch heap. Numbers, booleans, `null`, objects, and arrays are emitted as their raw JSON text.
- **Capabilities**: `raw_field_text = false` because JSON strings may be escaped.

### `syslog` (`src/parsers/syslog.cc`)

Detects RFC 5424 and RFC 3164 (BSD) per line.

- **Config keys**:
  - `year` (optional integer): default year for RFC 3164 timestamps (`0` uses `SessionSpec::default_year`).
- **Attributes**: `pri` (0–191), `hostname`, `app_name` (APP-NAME in RFC 5424 or TAG in RFC 3164), `procid` (PROCID or `[pid]`), `msgid`, per structured-data element `sd_id` followed by each parameter name/value, and `msg`. Missing/nil (`-`) fields are omitted.

### `logfmt` (`src/parsers/logfmt.cc`)

Parses whitespace-separated `key=value` pairs (`ts=... level=warn msg="disk full"`).

- **Config keys**: `time_keys`, `time_format`, `date_order`, `time_zone`.
- **Attributes**: Every key except time keys. Quoted values are unquoted and unescaped (`\n`, `\t`, `\r`, `\"`, `\\`) into the batch heap only when backslashes are present.

### `csv` (`src/parsers/csv.cc`)

Scans 64 bytes at a time using NEON or SSE2 structural bitmasks (quotes, delimiters, newlines) with prefix XOR (`PrefixXor`) to track quoted regions.

- **Config keys**:
  - `delimiter`: single character or `"tab"`, default `","` (also supports `";"`, `"|"`, etc.).
  - `quote`: quote character, default `"\""`.
  - `header`: `"true"` (default) or `"false"`. When true, `BeginInput` parses the first line to map column names and skips it. Without a header, columns are named `c0`, `c1`, ...
  - `columns`: comma-separated explicit mappings `name=column`, where `column` is a header name or 0-based index (e.g. `ts=0,owner=2,text=FreeText`). `ts` (aliases `time`, `timestamp`) assigns the timestamp column. A source column may be mapped more than once.
  - `quoted_newlines`: `"true"` or `"false"` (default). Setting `"true"` sets `splittable = false` so the input parses on one thread.
  - `time_keys`, `time_format`, `date_order`, `time_zone`.

### `xml` (`src/parsers/xml.cc`)

Parses an entire XML document into an offset-based element tree (not splittable) and emits one record per element matching `record_path`.

- **Config keys**:
  - `record_path` (required): slash-delimited path such as `/Reservations/Reservation`.
  - `inherit`: comma-separated list of ancestor paths (e.g. `/Reservations/Reservation` when `record_path` is `/Reservations/Reservation/Nights/Night`). Ancestor fields are copied onto every emitted record, outermost first, keyed under `<AncestorName>.<Field>`.
  - `max_depth`: maximum nesting depth, `1`–`1024` (default `64`).
  - `time_keys`, `time_format`, `date_order`, `time_zone`.
- **Attributes**: The record element's attributes and own text, plus descendant text and attributes keyed by relative dot path (`Guest.Country`, `Guest.type`). Namespace prefixes are stripped (`ota:Guest` -> `Guest`). Repeated keys are emitted in document order.
- **Safety limits**: `<!DOCTYPE ...>` declarations are rejected (no external or custom entity expansion). Only the five predefined XML entities and numeric character references are expanded. Enforces `kMaxAttributes = 256` per element and `kMaxName = 256` bytes per name.
