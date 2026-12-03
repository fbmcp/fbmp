# Built-in parsers

fbmp has six built-in parsers. A session picks one by name and passes its settings as key-value strings (`SessionSpec::parser_config` in C++, `config` pairs in `fbmp_session_create`).
The same settings exist as C++ structs in `include/fbmp/parsers.h` for clients that build a parser directly.

Every parser sets the record's timestamp when it finds one and writes everything else as attributes ([record.md](record.md)).
A key the record does not have is not written.

## `lines`

Every line is one record. Attribute: `msg` (the line). A blank line is a record without attributes. No settings.

## `pattern`

A template of literals and fields, for logs with a fixed layout.

| Setting | Meaning |
|---|---|
| `pattern` | The template. Required. |
| `multiline` | `true` (default): a line that does not match the template continues the record before it (stack traces). |

Template rules:
- `%{ts}` (also `%{time}`, `%{timestamp}`) is the timestamp. An optional type follows a colon: `iso8601`, `rfc3164` (or `syslog`), `clf`, `epoch`, `epoch_ms`, `epoch_us`, `epoch_ns`, `auto` (the default).
- `%{_}` is read and dropped. Any other name becomes an attribute with that key, in template order.
- A field ends at the literal after it. The last field takes the rest of the record, continuation lines included.
- A space in the template matches one or more spaces or tabs.
- Two fields in a row, with nothing between them, are refused (`InvalidArgument`).

Example:

```
pattern = %{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}
line    = 2024-05-01T12:30:46.001Z [ERROR] worker-3 app.Db: query timeout after 30s
record  = ts 2024-05-01T12:30:46.001Z, level=ERROR, thread=worker-3, logger=app.Db, msg="query timeout after 30s"
```

## `jsonl`

One JSON object per line, read with simdjson On-Demand.

| Setting | Meaning |
|---|---|
| `time_keys` | Comma list of keys that hold the time. Default `time,ts,timestamp,@timestamp,@t,t`. The first one that parses as a time fills the timestamp. |

Attributes: every top-level key except the time key, with its key as written.
String values are unquoted and unescaped. Numbers, booleans, `null`, objects and arrays keep their JSON text.

```
line   = {"time":"2024-05-01T12:00:00Z","level":"warn","msg":"disk \"/\" full","free":12}
record = ts 2024-05-01T12:00:00Z, level=warn, msg=disk "/" full, free=12
```

## `syslog`

RFC 5424 and RFC 3164 (BSD), detected per line.

| Setting | Meaning |
|---|---|
| `year` | Year for RFC 3164 timestamps, which have none. Default: the session's `default_year` (the current UTC year). |

Attributes, in this order: `pri` (facility × 8 + severity), `hostname`, `app_name` (APP-NAME, or the 3164 tag), `procid` (PROCID, or the 3164 `[pid]`), `msgid`, then for each structured-data element `sd_id` followed by its parameters under their own names, and last `msg`.

```
line   = <34>1 2024-05-01T12:00:00Z host1 sshd 4242 ID47 [auth@1 user="bob"] login failed
record = pri=34, hostname=host1, app_name=sshd, procid=4242, msgid=ID47, sd_id=auth@1, user=bob, msg=login failed
```

## `logfmt`

`key=value` pairs separated by spaces.

| Setting | Meaning |
|---|---|
| `time_keys` | As for `jsonl`. |

Attributes: every key except the time key, as written. Quoted values are unquoted and unescaped.

```
line   = ts=2024-05-01T12:30:45Z level=warn msg="disk almost full" free=1.2GB
record = ts 2024-05-01T12:30:45Z, level=warn, msg=disk almost full, free=1.2GB
```

## `csv`

Delimited records (CSV, TSV, ...).

| Setting | Meaning |
|---|---|
| `delimiter` | `,` (default), `tab` (or `\t`), `;`, `|`, ... |
| `quote` | Default `"`. |
| `header` | `true` (default): the first line names the columns. |
| `columns` | Explicit mapping, comma list of `name=column`, where column is a header name or a 0-based index: `ts=0,owner=2,text=FreeText`. `ts` (or `time`, `timestamp`) makes the column the timestamp. |
| `quoted_newlines` | `true`: newlines may be inside quoted fields. The input is then parsed on one thread (it cannot be cut into slices). |
| `time_keys` | Header names that are the timestamp when `columns` is not given. |

Attributes: one per column, keyed by the header name, `c0`, `c1`, ... without a header, or the name given in `columns`.

```
header = time,level,message
line   = 2024-05-01T12:00:00Z,ERROR,"disk full, retrying"
record = ts 2024-05-01T12:00:00Z, level=ERROR, message=disk full, retrying
```

## Session options that change parsing

| Option (C++ `SessionSpec` / C `fbmp_options`) | Default | Effect |
|---|---|---|
| `multiline` | on | Lets multi-line parsers (`pattern`, plugins) join continuation lines. |
| `keep_malformed` | off | Keep records the parser could not read, with only `raw` and the position set. |
| `default_year` | current UTC year | Year for timestamps without one. |
| `line_numbers` | on | Off saves the newline counting. |
| `fields` (C++ only) | all | Projection: `kWantTimestamp`, `kWantAttributes`. A parser may skip work for parts nobody reads. |
| `limits.max_record_bytes` (C++ only) | 16 MB | A longer multi-line record keeps only its first bytes of continuation lines and is flagged truncated. |

Writing your own parser: [custom-parsers.md](custom-parsers.md).
