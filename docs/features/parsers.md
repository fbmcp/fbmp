# Built-in parsers

fbmp has seven built-in parsers. A session picks one by name and passes its settings as key-value strings (`SessionSpec::parser_config` in C++, `config` pairs in `fbmp_session_create`).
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
| `time_format`, `date_order`, `time_zone` | How `%{ts}` reads its time ([Timestamps](#timestamps)). |

Template rules:
- `%{ts}` (also `%{time}`, `%{timestamp}`) is the timestamp. An optional type follows a colon: `iso8601`, `rfc3164` (or `syslog`), `clf`, `epoch`, `epoch_ms`, `epoch_us`, `epoch_ns`, `auto`, or a layout such as `%{ts:%d/%m/%Y %H:%M}`. Without a type it uses `time_format` (`auto` by default).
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
| `time_format`, `date_order`, `time_zone` | How a string time is read ([Timestamps](#timestamps)). A JSON number is always an epoch. |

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
| `time_keys`, `time_format`, `date_order`, `time_zone` | As for `jsonl`. |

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
| `columns` | Explicit mapping, comma list of `name=column`, where column is a header name or a 0-based index: `ts=0,owner=2,text=FreeText`. `ts` (or `time`, `timestamp`) makes the column the timestamp. A column may be named more than once: `ts=Arrival,arrival=Arrival` gives both the timestamp and an attribute with the text as written. |
| `quoted_newlines` | `true`: newlines may be inside quoted fields. The input is then parsed on one thread (it cannot be cut into slices). |
| `time_keys` | Header names that are the timestamp, as written in the header. Ignored when `columns` names a `ts`. |
| `time_format`, `date_order`, `time_zone` | How the time column is read ([Timestamps](#timestamps)). |

Attributes: one per column, keyed by the header name, `c0`, `c1`, ... without a header, or the names given in `columns`. The timestamp column is an attribute only when `columns` also gives it a name.

```
header = time,level,message
line   = 2024-05-01T12:00:00Z,ERROR,"disk full, retrying"
record = ts 2024-05-01T12:00:00Z, level=ERROR, message=disk full, retrying
```

## `xml`

One record per element at a path, for XML exports. A document cannot be cut at a line, so it is read whole: one thread per document, and memory for its element tree (about the size of the document).

| Setting | Meaning |
|---|---|
| `record_path` | The path of the record elements from the root: `/Reservations/Reservation`. Required. |
| `inherit` | Comma list of ancestors of the records whose fields every record gets, outermost first: `/Reservations, /Reservations/Reservation`. Each must be a strict prefix of `record_path`. |
| `max_depth` | The deepest element read, 1-1024. Default 64. |
| `time_keys`, `time_format`, `date_order`, `time_zone` | As for `jsonl`: the first time key that reads fills the timestamp ([Timestamps](#timestamps)). |

Fields:
- The record element's attributes and its own text, keyed by their names.
- Each descendant's text and attributes, keyed by the path below the record: `Guest.Country`, `Guest.type`.
- Namespace prefixes are dropped from names and paths; `xmlns` attributes are not fields.
- Text is unescaped (`&lt; &gt; &amp; &quot; &apos;` and `&#...;`), CDATA is taken as it is, and both are trimmed. An empty element without attributes gives its key with an empty value.
- A key written twice (repeated children, or an attribute and a child with the same name) is given twice, in document order.
- An inherited ancestor gives its own attributes and text and those of its descendants, except the descendants on the way to the records. They are keyed under the ancestor's name (`Reservation.id`, `Reservation.Total`), so they never collide with the record's own fields. They come before the record's own. Fields after the repeated records (a total after the lines) are inherited too.

The record's raw text is its element, from the start tag to the end tag; its line is the line of the start tag.

Safety and errors:
- A document type declaration (`<!DOCTYPE ...>`) is refused (`InvalidArgument`), so no entity is defined or fetched. Unknown entities stay as written.
- At most 256 attributes per element and 256 bytes per name.
- A document that is not well formed (an unclosed or mismatched tag, a second root, text outside the root, too deep) keeps the whole records before the error. The rest becomes one malformed record.

```
record_path = /Reservations/Reservation/Nights/Night
inherit     = /Reservations/Reservation
document    = <Reservations><Reservation id="R1"><Nights><Night date="2024-05-01">120.50</Night>
              <Night date="2024-05-02">130</Night></Nights><Total>250.50</Total></Reservation></Reservations>
records     = Reservation.id=R1, Reservation.Total=250.50, date=2024-05-01, Night=120.50
              Reservation.id=R1, Reservation.Total=250.50, date=2024-05-02, Night=130
```

## Timestamps

`pattern`, `jsonl`, `logfmt`, `csv` and `xml` read their time through a `TimeReader` (`include/fbmp/time_reader.h`, `src/core/time_reader.cc`). Three settings shape it:

| Setting | Meaning |
|---|---|
| `time_format` | `auto` (default), a fixed format (`iso8601`, `rfc3339`, `rfc3164`, `syslog`, `clf`, `epoch`, `epoch_ms`, `epoch_us`, `epoch_ns`), or a layout with `%` (`%d/%m/%Y %H:%M`). |
| `date_order` | `auto` (default), `dmy`, `mdy` or `ymd`: which number is the day in dates like `3/07/2023`. |
| `time_zone` | The zone of times that carry none: `UTC` (default), a fixed offset (`+10:00`, `-0330`, `UTC+2`), or an IANA name (`Europe/Lisbon`). |

**`auto`** tries the fast fixed formats first (ISO 8601, RFC 3164, CLF), then any common written date (`ParseAnyTime`), then an epoch number:

| Written | Read as |
|---|---|
| `2023-07-03`, `2023/7/3 10:53`, `2023-07-03T10:53Z` | year first |
| `13/07/2023 10:53`, `07/13/2023 4:05 PM`, `31.12.99` | day or month first, decided by the number above 12 |
| `3/07/2023 10:53` | refused with `date_order: auto` (day or month first?); set `date_order` |
| `03-Jul-2023 10:53:00`, `3 July 2023`, `3rd Sept, 2023` | day, month name |
| `Jul 3, 2023 10:53:00 +02:00`, `Mon, 03 Jul 2023 10:53:00 GMT` | month name, day; weekday skipped |
| `Jul 3 10:53` | the session's `default_year`, with `kTimeYearInferred` |

Month and weekday names are English, full or three letters. A two-digit year is 2000-2069 or 1970-1999. Times may have seconds, a fraction, `AM`/`PM` (`a.m.`/`p.m.`), and a zone (`Z`, `+02:00`, `UTC`, `GMT+2`). A number followed by `-`, `/` or `:` that is not a valid date is not taken for an epoch.

**Layouts** use strftime letters: `%Y %y %m %d %e %H %I %p %M %S %f %b %B %h %a %A %z %Z %s %F %T %D %%`. Numbers may be one digit short (`3/7/2023` matches `%d/%m/%Y`). A space matches one or more spaces or tabs.

**Zones.** A time that carries no zone is moved from `time_zone` to UTC, and gets `kTimeHasZone`. Times with their own zone and epochs are left alone. IANA names are read from the tz database files (`$TZDIR`, `/usr/share/zoneinfo`, `/usr/lib/zoneinfo`, `/usr/share/lib/zoneinfo`), including the POSIX rule at the end of each file for dates past its last listed change (`src/core/time_zone.cc`). In the hour skipped by the change to summer time, and in the hour that happens twice at the change back, the earlier offset is used. Windows has no tz database: set `TZDIR` to a copy, or use a fixed offset. An unknown zone, date order or layout makes the parser fail to build (`InvalidArgument` or `NotFound`).

A value that still does not parse leaves the record without a timestamp. The record itself is kept.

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
