<!-- Author: Ioannis Brant-Ioannidis -->

# Configuration guide

This page shows how to configure fbmp, with one worked example per setting.

- [quickstart.md](quickstart.md) explains the concepts.
- This page shows what each setting does to real input.

Contents:
1. [What fbmp returns](#1-what-fbmp-returns)
2. [How to read the examples](#2-how-to-read-the-examples)
3. [Parsers and their settings](#3-parsers-and-their-settings)
4. [Session settings](#4-session-settings)
5. [Filters](#5-filters)
6. [Context: threads, CPU and memory](#6-context-threads-cpu-and-memory)
7. [Inputs and streams](#7-inputs-and-streams)
8. [C API](#8-c-api)
9. [Build options](#9-build-options)

The C++ examples assume:

```cpp
#include "fbmp/fbmp.h"
#include "fbmp/parsers.h"   // only needed for the Make…Parser functions
using namespace fbmp;
```

---

## 1. What fbmp returns

**Yes, fbmp returns structured log entries.** Each log entry becomes one **record**. Every parser returns records of the same shape, whatever the log format is.

### The structure of a record

| Part | Type | What it holds |
|---|---|---|
| `timestamp_ns()` | `int64_t` | The time, in nanoseconds since 1970-01-01 UTC. `0` when the entry has no time. |
| `has_time()` | `bool` | True when the parser found a time. |
| `time_flags()` | bit flags | `kTimePresent`; `kTimeHasZone` (the log gave a zone such as `Z` or `+02:00`); `kTimeYearInferred` (the log had no year); `kTimeEpoch` (the time was a number). |
| `attributes()` | list of key/value pairs | Everything else in the entry: level, message, host, thread, and so on. The parser chooses the keys. |
| `attribute(key)` | `string_view` | The value of one key, or `""` if the record does not have that key. |
| `raw()` | `string_view` | The entry exactly as it is in the file, including all its lines. |
| `line_number()` | `uint64_t` | The line where the entry starts, counted from 1. |
| `byte_offset()` | `uint64_t` | The byte where the entry starts in the file. |
| `flags()` | bit flags | `kRecordMalformed` (the parser could not read it); `kRecordTruncated` (it was too long and was cut). |
| `input()` | `InputInfo` | Which input it came from: `source_id`, `name`, `container`, `inner_path`. |

### A complete record

This log file has two entries. The first one has a stack trace:

```text
2024-05-01T12:30:45.123Z [ERROR] main com.acme.Db: connection timeout
	at com.acme.Db.open(Db.java:42)
2024-05-01T12:30:46Z [INFO] main com.acme.App: retry ok
```

It is parsed with this template:

```cpp
spec.parser_name = "pattern";
spec.parser_config = {{"pattern", "%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}"}};
```

fbmp returns these two records, with every part shown:

```text
Record 1
  timestamp_ns: 1714566645123000000      (2024-05-01 12:30:45.123 UTC)
  time_flags:   present, has_zone
  attributes:
    level      = "ERROR"
    thread     = "main"
    logger     = "com.acme.Db"
    msg        = "connection timeout"
    stacktrace = "\tat com.acme.Db.open(Db.java:42)"
  raw:          "2024-05-01T12:30:45.123Z [ERROR] main com.acme.Db: connection timeout\n\tat com.acme.Db.open(Db.java:42)"
  line_number:  1
  byte_offset:  0
  flags:        none
  input:        name = "app.log"

Record 2
  timestamp_ns: 1714566646000000000      (2024-05-01 12:30:46 UTC)
  time_flags:   present, has_zone
  attributes:
    level  = "INFO"
    thread = "main"
    logger = "com.acme.App"
    msg    = "retry ok"
  raw:          "2024-05-01T12:30:46Z [INFO] main com.acme.App: retry ok"
  line_number:  3
  byte_offset:  103
  flags:        none
  input:        name = "app.log"
```

### Rules for attributes

- **There is no fixed schema.** Only the timestamp is a fixed field. Which keys a record has depends on the parser and its settings. The examples in section 3 show the keys of each parser.
- **Every value is text.** A JSON number `3` becomes `"3"`, `true` becomes `"true"`, and an object or array becomes its JSON text, such as `"{"id":7}"`. Convert values yourself if you need numbers.
- **Nested JSON is not flattened.** Only top-level keys become attributes.
- **The order is kept.** Attributes come in the order they appear in the entry.
- **A key can appear twice.** `tag=a tag=b` gives two `tag` attributes. `attribute("tag")` returns the first one; loop over `attributes()` to get all of them.
- **A missing key and an empty value both read as `""`.** `level=info empty=` has an attribute `empty` with the value `""`. A record with no `empty` key gives `""` from `attribute("empty")` too.

### How the records reach you

```text
Results                      one Parse() call
 ├─ inputs()                 one InputResult per input: status, records_seen,
 │                           records_matched, malformed, bytes_skipped
 └─ batches()                up to 4096 records each, in input order, then file order
     └─ records              read them as RecordView
```

Reading them:

```cpp
Results results = session->Parse(Input::File("app.log"));

if (!results.ok()) {
  // results.status(): the request failed (bad filter, ...)
  // results.inputs()[i].status: one input failed (file missing, ...)
}

for (RecordView r : results) {
  if (r.has_time()) { int64_t ns = r.timestamp_ns(); }

  std::string_view level = r.attribute("level");      // "" if missing

  for (const Attribute& a : r.attributes()) {          // every key/value pair
    std::string_view key = r.Text(a.key);
    std::string_view value = r.Text(a.value);
  }

  std::string_view whole_entry = r.raw();
  uint64_t line = r.line_number();
}
```

The text you read points into the file's bytes and is not copied. It stays valid as long as `results` lives. For `Input::Memory`, set `copy_strings = true` if you free your bytes before the results.

---

## 2. How to read the examples

Every example below has four parts:

1. **Log file:** the input.
2. **Config:** the settings.
3. **Records returned:** what fbmp gives back, in the short form below.
4. **Why:** what the setting did.

The short form shows the time and the attributes, because those are what the settings change. `raw`, `line_number` and `byte_offset` are always set as described in section 1.

```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC          (none) when the entry has no time
  attributes:
    key = "value"
```

All the outputs on this page come from running the configs shown.

---

## 3. Parsers and their settings

You pick a parser by name with `spec.parser_name`. Its settings go in `spec.parser_config` as text key/value pairs.

| Parser | For logs that look like | Settings |
|---|---|---|
| `lines` | Any text. Every line is one record. | none |
| `pattern` | A fixed layout you describe with a template. | `pattern`, `multiline` |
| `jsonl` | One JSON object per line. | `time_keys` |
| `syslog` | Syslog, RFC 5424 or RFC 3164. | `year` |
| `logfmt` | `key=value key="value"` | `time_keys` |
| `csv` | Comma-, tab- or other-separated values. | `delimiter`, `quote`, `header`, `columns`, `quoted_newlines`, `time_keys` |

General rules:
- Values are always text: write `"true"` or `"false"`, not `true` or `false`.
- Yes/no settings take `true`, `1`, `yes`, `on` or `false`, `0`, `no`, `off`.
- A misspelled key is ignored without an error.
- A bad value for `pattern`, `delimiter`, `quote`, `columns` or `year` makes `Session::Create` fail with `kInvalidArgument`.

### 3.1 `lines`

**Log file:**
```text
server started
listening on :8080
```

**Config:**
```cpp
spec.parser_name = "lines";
```

**Records returned:**
```text
Record 1  (line 1)
  time: (none)
  attributes:
    msg = "server started"

Record 2  (line 2)
  time: (none)
  attributes:
    msg = "listening on :8080"
```

**Why:** `lines` never reads a time. It puts the whole line in `msg`. Use it when you only want to search text.

### 3.2 `pattern`

| Setting | Meaning | Default |
|---|---|---|
| `pattern` | A template of fields and fixed text (required). | — |
| `multiline` | Lines that don't match the template join the record before them. | `true` |

**How a template works:**
- **`%{name}`** is a field. Its text becomes an attribute called `name`.
- **`%{ts:type}`** is the timestamp (`%{time}` and `%{timestamp}` also work). The type says how to read it; see the table below.
- **`%{_}`** is a field whose text is thrown away.
- **Everything else** is fixed text that must be there, like `[`, `]` and `: `.
- **Field ends:** a field ends where the next fixed text starts. The last field takes the rest of the line.
- **Spaces:** a space matches one or more spaces or tabs.

**Time types:**

| Type | Example of what it reads |
|---|---|
| `iso8601` (or `rfc3339`) | `2024-05-01T12:30:45.123Z`, `2024-05-01 12:30:45,123 +02:00` |
| `rfc3164` (or `syslog`) | `May  1 12:30:45`. There is no year, so the year comes from the settings. |
| `clf` | `01/May/2024:12:30:45 +0200` (Apache, Nginx) |
| `epoch` | `1714566645` or `1714566645.123` (seconds) |
| `epoch_ms` / `epoch_us` / `epoch_ns` | milliseconds / microseconds / nanoseconds since 1970 |
| `auto`, or no type | Tries ISO 8601, then RFC 3164, then CLF, then an epoch number. |

#### Example: an application log with stack traces

**Log file:**
```text
2024-05-01T12:30:45.123Z [ERROR] main com.acme.Db: connection timeout
	at com.acme.Db.open(Db.java:42)
	at com.acme.App.main(App.java:7)
2024-05-01T12:30:46Z [INFO] main com.acme.App: retry ok
```

**Config:**
```cpp
spec.parser_name = "pattern";
spec.parser_config = {
    {"pattern", "%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}"},
};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45.123 UTC
  attributes:
    level      = "ERROR"
    thread     = "main"
    logger     = "com.acme.Db"
    msg        = "connection timeout"
    stacktrace = "\tat com.acme.Db.open(Db.java:42)\n\tat com.acme.App.main(App.java:7)"

Record 2  (line 4)
  time: 2024-05-01 12:30:46 UTC
  attributes:
    level  = "INFO"
    thread = "main"
    logger = "com.acme.App"
    msg    = "retry ok"
```

**Why:**
- Each `%{…}` name became an attribute key.
- The two `at …` lines don't start like the template, so they joined record 1 as `stacktrace`.

#### Example: the same log with `multiline` off

**Log file:**
```text
2024-05-01T12:30:45.123Z [ERROR] main com.acme.Db: connection timeout
	at com.acme.Db.open(Db.java:42)
```

**Config:**
```cpp
spec.parser_name = "pattern";
spec.parser_config = {
    {"pattern", "%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}"},
    {"multiline", "false"},
};
spec.keep_malformed = true;   // so you can see the bad line; normally it is dropped
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45.123 UTC
  attributes:
    level  = "ERROR"
    thread = "main"
    logger = "com.acme.Db"
    msg    = "connection timeout"

Record 2  (line 2)
  time: (none)
  attributes: (none)
  raw: "\tat com.acme.Db.open(Db.java:42)"
  flags: malformed
```

**Why:**
- Every line is now its own record.
- The `at …` line doesn't match the template, so it is malformed.
- Without `keep_malformed`, it would only be counted in `inputs()[0].malformed`.

#### Example: an Apache access log

**Log file:**
```text
127.0.0.1 - frank [10/Oct/2000:13:55:36 -0700] "GET /a.gif HTTP/1.0" 200 2326
```

**Config:**
```cpp
spec.parser_name = "pattern";
spec.parser_config = {
    {"pattern", R"(%{client} %{_} %{user} [%{ts:clf}] "%{request}" %{status} %{bytes})"},
};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2000-10-10 20:55:36 UTC
  attributes:
    client  = "127.0.0.1"
    user    = "frank"
    request = "GET /a.gif HTTP/1.0"
    status  = "200"
    bytes   = "2326"
```

**Why:**
- `%{_}` dropped the `-`.
- The `-0700` zone was applied, so the time is in UTC.

#### Example: an epoch time in milliseconds

**Log file:**
```text
1714566645123 web-1 GET /health 200
```

**Config:**
```cpp
spec.parser_name = "pattern";
spec.parser_config = {{"pattern", "%{ts:epoch_ms} %{host} %{_} %{path} %{status}"}};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45.123 UTC
  attributes:
    host   = "web-1"
    path   = "/health"
    status = "200"
```

#### Templates that are rejected

`Session::Create` fails with `kInvalidArgument` for these templates:

| Template | Problem |
|---|---|
| `""` | empty |
| `%{level` | `%{` without `}` |
| `%{}` | no name |
| `%{ts:weekday}` | unknown time type |
| `%{a}%{b}` | two fields with nothing between them, so fbmp can't tell where `a` ends |

### 3.3 `jsonl`

| Setting | Meaning | Default |
|---|---|---|
| `time_keys` | Comma list of keys that hold the time. **It replaces the default list.** | `time,ts,timestamp,@timestamp,@t,t` |

#### Example: default settings

**Log file:**
```text
{"ts":"2024-05-01T12:30:45Z","level":"warn","msg":"disk \"sda\" full","n":3}
```

**Config:**
```cpp
spec.parser_name = "jsonl";
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    level = "warn"
    msg   = "disk "sda" full"
    n     = "3"
```

**Why:**
- `ts` is a time key, so it became the time instead of an attribute.
- The `\"` escapes were decoded.
- The number `3` became the text `"3"`.

#### Example: numbers, booleans, null, objects and arrays

**Log file:**
```text
{"ts":1714566645,"user":{"id":7},"ids":[1,2],"ok":false,"n":null}
```

**Config:**
```cpp
spec.parser_name = "jsonl";
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    user = "{"id":7}"
    ids  = "[1,2]"
    ok   = "false"
    n    = "null"
```

**Why:**
- A number in a time key is read as an epoch. The unit is guessed from its size (seconds here).
- Objects and arrays stay as JSON text. They are not split into more attributes.

#### Example: your own time key

**Log file:**
```text
{"eventTime":1714566645123,"msg":"x","ts":"not used"}
```

**Config:**
```cpp
spec.parser_name = "jsonl";
spec.parser_config = {{"time_keys", "eventTime"}};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45.123 UTC
  attributes:
    msg = "x"
    ts  = "not used"
```

**Why:**
- `eventTime` is now the only time key. The number was read as milliseconds, because of its size.
- `ts` is no longer a time key, so it is a normal attribute.
- To keep the default keys as well, list them all: `"eventTime,time,ts,timestamp"`.

### 3.4 `syslog`

| Setting | Meaning | Default |
|---|---|---|
| `year` | The year for RFC 3164 lines, which have no year (0–9999). | `SessionSpec::default_year` (the current year) |

**Log file:**
```text
<165>1 2024-05-01T12:30:45.003Z host1 myapp 1234 ID47 [exampleSDID@32473 iut="3" eventSource="App"] An application event
<34>Oct 11 22:14:15 mymachine su[230]: 'su root' failed for lonvick
```

**Config:**
```cpp
spec.parser_name = "syslog";
spec.parser_config = {{"year", "2024"}};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45.003 UTC
  attributes:
    pri         = "165"
    hostname    = "host1"
    app_name    = "myapp"
    procid      = "1234"
    msgid       = "ID47"
    sd_id       = "exampleSDID@32473"
    iut         = "3"
    eventSource = "App"
    msg         = "An application event"

Record 2  (line 2)
  time: 2024-10-11 22:14:15 UTC
  attributes:
    pri      = "34"
    hostname = "mymachine"
    app_name = "su"
    procid   = "230"
    msg      = "'su root' failed for lonvick"
```

**Why:**
- Line 1 is RFC 5424 and line 2 is RFC 3164. fbmp detects the format per line.
- Line 2 has no year, so `year=2024` filled it in.
- There is no `level` attribute. The severity is `pri % 8` (165 % 8 = 5, "notice"), and the facility is `pri / 8`.

### 3.5 `logfmt`

| Setting | Meaning | Default |
|---|---|---|
| `time_keys` | Comma list of keys that hold the time. **It replaces the default list.** | `time,ts,timestamp,@timestamp,@t,t` |

#### Example: default settings

**Log file:**
```text
ts=2024-05-01T12:30:45Z level=warn msg="disk full" host=web-1
```

**Config:**
```cpp
spec.parser_name = "logfmt";
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    level = "warn"
    msg   = "disk full"
    host  = "web-1"
```

#### Example: your own time key

**Log file:**
```text
when=1714566645 level=info msg=ok
```

**Config:**
```cpp
spec.parser_name = "logfmt";
spec.parser_config = {{"time_keys", "when"}};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    level = "info"
    msg   = "ok"
```

#### Example: repeated and empty keys

**Log file:**
```text
level=info tag=a tag=b empty= count=3
```

**Records returned:**
```text
Record 1  (line 1)
  time: (none)
  attributes:
    level = "info"
    tag   = "a"
    tag   = "b"
    empty = ""
    count = "3"
```

**Why:** both `tag` pairs are kept. `attribute("tag")` returns `"a"`.

### 3.6 `csv`

| Setting | Meaning | Default |
|---|---|---|
| `delimiter` | One character, or `tab` (or `\t`). | `,` |
| `quote` | One character. | `"` |
| `header` | The first line holds the column names. | `true` |
| `columns` | Rename columns or pick the time column: `name=column`, where `column` is a header name or a 0-based index. The name `ts` means "this column is the time". | none |
| `quoted_newlines` | Allow line breaks inside quoted values. Each file is then read by one thread. | `false` |
| `time_keys` | Header names that hold the time. Only used when `columns` has no `ts=`. | `time,ts,timestamp,@timestamp,@t,t` |

#### Example: a file with a header

**Log file:**
```text
time,level,owner,text
2024-05-01T12:30:45Z,ERROR,alice,"hello, ""world"""
```

**Config:**
```cpp
spec.parser_name = "csv";
```

**Records returned:**
```text
Record 1  (line 2)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    level = "ERROR"
    owner = "alice"
    text  = "hello, "world""
```

**Why:**
- The header names became the keys.
- `time` is a time key, so that column became the time.
- In a quoted value, the comma stays and `""` becomes `"`.

#### Example: tab-separated (TSV)

**Log file** (columns separated by tabs):
```text
ts	level	msg
2024-05-01T12:30:45Z	INFO	started
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"delimiter", "tab"}};
```

**Records returned:**
```text
Record 1  (line 2)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    level = "INFO"
    msg   = "started"
```

#### Example: another delimiter and quote

**Log file:**
```text
ts;msg
2024-05-01T12:30:45Z;'a;b'
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"delimiter", ";"}, {"quote", "'"}};
```

**Records returned:**
```text
Record 1  (line 2)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    msg = "a;b"
```

#### Example: no header, no mapping

**Log file:**
```text
2024-05-01T12:30:45Z,ERROR,alice
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"header", "false"}};
```

**Records returned:**
```text
Record 1  (line 1)
  time: (none)
  attributes:
    c0 = "2024-05-01T12:30:45Z"
    c1 = "ERROR"
    c2 = "alice"
```

**Why:**
- Without a header, columns are named `c0`, `c1`, …
- No column was marked as the time, so the record has no time. The next example fixes that.

#### Example: no header, columns mapped by position

**Log file:**
```text
2024-05-01T12:30:45Z,ERROR,alice,hello
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"header", "false"}, {"columns", "ts=0,owner=2,text=3"}};
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    c1    = "ERROR"
    owner = "alice"
    text  = "hello"
```

**Why:**
- `ts=0` made column 0 the time.
- `owner=2` and `text=3` renamed columns 2 and 3.
- Column 1 was not mapped, so it kept the name `c1`.

#### Example: a header, columns mapped by name

**Log file:**
```text
When,Owner,FreeText
2024-05-01 12:30:45,alice,hi
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"columns", "ts=When,who=Owner"}};
```

**Records returned:**
```text
Record 1  (line 2)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    who      = "alice"
    FreeText = "hi"
```

**Why:** `ts=When` made the `When` column the time, and `who=Owner` renamed `Owner`. Mapping by name only works when `header` is `true`.

#### Example: a header name as the time key

**Log file:**
```text
Created,msg
2024-05-01T12:30:45Z,hi
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"time_keys", "Created"}};
```

**Records returned:**
```text
Record 1  (line 2)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    msg = "hi"
```

#### Example: line breaks inside quoted values

**Log file:**
```text
ts,msg
2024-05-01T12:30:45Z,"line one
line two"
2024-05-01T12:30:46Z,next
```

**Config:**
```cpp
spec.parser_name = "csv";
spec.parser_config = {{"quoted_newlines", "true"}};
```

**Records returned:**
```text
Record 1  (line 2)
  time: 2024-05-01 12:30:45 UTC
  attributes:
    msg = "line one\nline two"

Record 2  (line 4)
  time: 2024-05-01 12:30:46 UTC
  attributes:
    msg = "next"
```

**Why:** the line break inside the quotes is part of the value. Without this setting, `line two"` would be read as a new, broken record.

#### Example: a fixed time format (C++ only)

When you pick `csv` by name, times are always read with `auto`. To force a format, build the parser yourself.

**Log file:**
```text
1714566645123,hi
```

**Config:**
```cpp
auto parser = MakeCsvParser({
    .header = false,
    .columns = {"ts=0"},
    .time_format = TimeFormat::kEpochMillis,
});
spec.parser = parser->get();   // the parser must outlive the Session
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45.123 UTC
  attributes:
    c1 = "hi"
```

#### Settings that are rejected

`Session::Create` fails with `kInvalidArgument` for these settings:

| Config | Problem |
|---|---|
| `{"delimiter", "::"}` | more than one character |
| `{"header", "false"}, {"columns", "who=Owner"}` | a column name needs a header; use an index instead |
| `{"columns", "owner"}` | no `=` |

### 3.7 Building parsers in C++

Each parser has a `Make…Parser` function. It takes the same settings as typed fields.

```cpp
auto lines   = MakeLinesParser();
auto pattern = MakePatternParser({.pattern = "%{ts} %{level} %{msg}", .multiline = false});
auto jsonl   = MakeJsonlParser({.time_keys = {"eventTime"}});
auto syslog  = MakeSyslogParser({.year = 2024});
auto logfmt  = MakeLogfmtParser({.time_keys = {"when"}});
auto csv     = MakeCsvParser({.delimiter = '\t'});

spec.parser = pattern->get();   // the parser must outlive the Session
```

`MakeLinesParser()` returns the parser directly. The others return a `Result`, so check `.ok()` first.

### 3.8 Your own parser

[writing-parsers.md](writing-parsers.md) shows the three ways to add one: in your own code, compiled into fbmp, or as a plugin file. [quickstart.md, section 8](quickstart.md#8-your-own-parser) has a short example. Its settings arrive in the factory, and you read them with `ConfigValue`:

```cpp
FBMP_REGISTER_PARSER("my", [](const ParserConfig& c)
    -> Result<std::unique_ptr<Parser>> {
  std::string_view sep = ConfigValue(c, "separator", "|");   // "|" if not set
  return std::unique_ptr<Parser>(new MyParser(sep));
});

spec.parser_name = "my";
spec.parser_config = {{"separator", ";"}};
```

A plugin parser gets the same pairs as a `fbmp::plugin::Config` (`config.Get("separator", "|")`).

Each session looks names up in `Registry::Global()`, unless `spec.registry` points to another registry:

```cpp
fbmp::Registry mine(fbmp::Registry::Builtins::kExclude);   // starts empty
mine.LoadPlugin("plugins/fbmp_colon.so");
spec.registry = &mine;
spec.parser_name = "colon";
```

---

## 4. Session settings

These are fields of `SessionSpec`. They apply to every input the Session parses.

| Setting | Default | What it does |
|---|---|---|
| `filter` | every record | Which records come back. See section 5. |
| `fields` | `kWantAll` | `kWantTimestamp`: only the time; `kWantAttributes`: only the attributes. The parser skips the rest, which is faster. |
| `copy_strings` | `false` | `true`: the results hold their own copy of the text. Needed if `Input::Memory` bytes are freed before the results. |
| `line_numbers` | `true` | `false`: no line counting. `line_number()` is then `0`. |
| `multiline` | `true` | `false`: no stack-trace grouping (only `pattern` and your own parsers use it). |
| `keep_malformed` | `false` | `true`: lines the parser can't read are returned with `flags() == kRecordMalformed`. |
| `assume_sorted` | `false` | `true`: the log is in time order. With a `TimeRange` filter, whole parts of a big file are skipped. |
| `default_year` | `0` | The year for times without one. `0` means the current year. |
| `encoding` | `kAuto` | `kUtf8`, `kUtf16Le`, `kUtf16Be`. `kAuto` uses the byte order mark, or guesses. |
| `slice_bytes` | 16 MB | The size of the pieces a big file is cut into for the threads. |
| `io.mode` | `kAuto` | `kRead`: read into memory; `kMap`: memory-map; `kAuto`: map files of at least `io.map_threshold` (1 MB). |
| `limits.max_record_bytes` | 16 MB | A multi-line record longer than this is cut and gets `kRecordTruncated`. |
| `limits.max_input_bytes` | 0 | The largest input fbmp will decompress or convert. `0` means the Context's memory budget. |
| `limits.max_records` | 0 | Stop after this many matches. `0` means no limit. |
| `cancel` | — | A `CancelToken`. `token.Cancel()` from any thread stops the parse. |
| `on_batch` | empty | A callback that receives records in batches instead of collecting them. |

### Example: only the time (`fields`)

**Log file:**
```text
ts=2024-05-01T12:30:45Z level=warn
```

**Config:**
```cpp
spec.parser_name = "logfmt";
spec.fields = kWantTimestamp;
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2024-05-01 12:30:45 UTC
  attributes: (none)
```

### Example: the year for syslog lines (`default_year`)

**Log file:**
```text
<34>Oct 11 22:14:15 mymachine su[230]: hello
```

**Config:**
```cpp
spec.parser_name = "syslog";
spec.default_year = 2023;
```

**Records returned:**
```text
Record 1  (line 1)
  time: 2023-10-11 22:14:15 UTC
  attributes:
    pri      = "34"
    hostname = "mymachine"
    app_name = "su"
    procid   = "230"
    msg      = "hello"
```

The parser's own `year` setting (section 3.4) wins over `default_year`, if both are set.

### Example: stop early (`limits.max_records`)

**Log file:**
```text
a
b
c
```

**Config:**
```cpp
spec.parser_name = "lines";
spec.limits.max_records = 1;
```

**Records returned:**
```text
Record 1  (line 1)
  time: (none)
  attributes:
    msg = "a"
```

### Example: records in batches (`on_batch`)

With `on_batch`, records go to your function instead of into `Results`. Use it for big jobs, so memory is freed as fbmp goes. The batch is only valid during the call.

```cpp
spec.on_batch = [](const RecordBatch& batch) {
  for (size_t i = 0; i < batch.size(); ++i) {
    RecordView r = batch[i];
    std::string_view msg = r.attribute("msg");
    // copy what you want to keep
  }
  return Action::kContinue;   // kSkipRestOfInput, kStopGroup or kStopAll to stop early
};
Results results = session->Parse(Input::File("big.log"));
// results now holds only results.inputs(): statuses and counters
```

### Example: cancel from another thread

```cpp
CancelToken token;
spec.cancel = token;
// ... later, from any thread:
token.Cancel();   // the parse stops; inputs not finished get kCancelled
```

### Example: other options

```cpp
spec.copy_strings = true;                      // results own their text
spec.line_numbers = false;                     // skip line counting
spec.encoding = Encoding::kUtf16Le;            // every input is UTF-16 LE
spec.slice_bytes = size_t{4} << 20;            // 4 MB pieces
spec.io.mode = IoMode::kRead;                  // never memory-map
spec.limits.max_record_bytes = size_t{1} << 20;   // cut records above 1 MB
spec.limits.max_input_bytes = uint64_t{8} << 30;  // allow decoded inputs up to 8 GB
```

---

## 5. Filters

A filter decides which records come back. Set it on `spec.filter`. Combine filters with `&&` (and), `||` (or) and `!` (not).

| Filter | Keeps records where |
|---|---|
| `Filter::All()` | always (the default) |
| `Filter::None()` | never |
| `Filter::TimeRange(from_ns, to_ns)` | the time is in `[from, to)`. Records without a time are dropped. |
| `Filter::Contains("x")` | the raw entry contains `x` |
| `Filter::ContainsAny({"x", "y"})` | the raw entry contains `x` or `y` |
| `Filter::AttrEquals("k", "v")` | attribute `k` is exactly `v` |
| `Filter::AttrContains("k", "v")` | attribute `k` contains `v` |
| `Filter::Text(FieldRef::Attr("k"), TextOp::kPrefix, "v")` | attribute `k` starts with `v` |
| `Filter::Text(FieldRef::Raw(), TextOp::kEquals, "v")` | the whole raw entry is exactly `v` |
| `Filter::Exists(FieldRef::Attr("k"))` | attribute `k` is not empty |
| `Filter::Regex("re")` | the raw entry matches the regex (needs PCRE2) |
| `Filter::Regex("re", FieldRef::Attr("k"))` | attribute `k` matches the regex |

Text filters can take `Case::kInsensitive` as their last argument, to ignore upper and lower case (ASCII letters only).

#### Example: level and text

**Log file:**
```text
level=warn msg=disk
level=info msg=ok
level=WARN msg=healthcheck
```

**Config:**
```cpp
spec.parser_name = "logfmt";
spec.filter = Filter::AttrEquals("level", "WARN", Case::kInsensitive) &&
              !Filter::Contains("healthcheck");
```

**Records returned:**
```text
Record 1  (line 1)
  time: (none)
  attributes:
    level = "warn"
    msg   = "disk"
```

**Why:** line 2 is not a warning, and line 3 contains `healthcheck`.

#### More filters, with the lines they keep

| Parser | Filter | Log file | Lines kept |
|---|---|---|---|
| `logfmt` | `Text(FieldRef::Attr("path"), TextOp::kPrefix, "/api/") && Exists(FieldRef::Attr("user"))` | 1: `path=/api/x user=bob`<br>2: `path=/api/y`<br>3: `path=/web user=amy` | 1 |
| `lines` | `ContainsAny({"timeout", "refused"})` | 1: `a timeout`<br>2: `b ok`<br>3: `c refused` | 1, 3 |
| `lines` | `Regex(R"(user=\d+)")` | 1: `user=12`<br>2: `user=x` | 1 |
| `pattern` `%{status} %{msg}` | `Regex(R"(^5\d\d$)", FieldRef::Attr("status"))` | 1: `503 bad`<br>2: `200 ok`<br>3: `5000 no` | 1 |
| `logfmt` | `TimeRange(<12:30:45>, <12:30:46>)` | 1: `ts=2024-05-01T12:30:44Z`<br>2: `ts=2024-05-01T12:30:45Z`<br>3: `ts=2024-05-01T12:30:46Z` | 2 |

Filter keys are the parser's attribute keys. A level filter on a `pattern` log uses the name from your template, such as `%{level}`. `syslog` has no `level` at all.

---

## 6. Context: threads, CPU and memory

The `Context` holds the threads. Create one and share it for the whole program.

| Setting | Default | What it does |
|---|---|---|
| `threads` | `0` = the number of performance cores | How many threads one `Parse()` uses. |
| `memory_budget` | `0` = `memory_budget_percent` of RAM, at most `max_memory_budget` | The most memory fbmp holds at once for inputs it decompresses or converts. |
| `memory_budget_percent` | `0` = 75 | Share of RAM for the default budget, 1-100. Used only when `memory_budget` is 0. |
| `max_memory_budget` | `0` = 16 GB | Upper bound of the default budget. Used only when `memory_budget` is 0. |
| `max_cpu_percent` | `100` (no limit) | The share of all cores fbmp may keep busy, 1–100. |

```cpp
Context ctx({
    .threads = 2,
    .memory_budget = uint64_t{512} << 20,   // 512 MB
    .max_cpu_percent = 50,
});

ctx.threads();          // 2
ctx.memory_budget();    // 536870912
ctx.max_cpu_percent();  // 50
ctx.simd();             // "neon", "avx2" or "scalar"
```

---

## 7. Inputs and streams

### Files and folders

```cpp
session->Parse(Input::File("app.log"));
session->Parse(Input::Files({"a.log", "b.log"}));

// Every file below logs/, in all subfolders:
Result<std::vector<Input>> all = Input::Folder("logs/");

// Only .log and .txt files named app-* or web-<digit>*, in logs/ itself:
Result<std::vector<Input>> some = Input::Folder("logs/", {
    .extensions = {".log", ".txt"},
    .globs = {"app-*", "web-[0-9]*"},
    .case_sensitive = true,
}, /*recursive=*/false);
if (some.ok()) session->Parse(std::move(*some));
```

### Bytes and archives

```cpp
// Bytes you hold. Keep them alive while you use the results, or set copy_strings.
Input::Memory("buffer", bytes);

// Uncompressed ranges inside an archive:
Input::Ranges("setup.zip", {{offset, length}});
Input::Ranges("setup.cab", {{offset1, length1}, {offset2, length2}});   // joined in order

// A deflate-compressed range (ZIP method 8). crc32 = 0 skips the check.
Input::Compressed("setup.zip", {offset, length}, Codec::kDeflate, uncompressed_size, crc32);

// Any other format: your function writes the decoded bytes.
Input::Decoded("custom.log", size, [](std::span<uint8_t> out) {
  // fill all out.size() bytes
  return Status::Ok();
});
```

### Labels on an input

Labels are copied into every record's `input()`, so you can tell where a record came from.

```cpp
Input::File("a.log").Id(42).Name("a").Container("setup.zip").InnerPath("logs/a.log");
```

### Other ways to parse

```cpp
// On the calling thread only (for use inside another library's callback):
Results r = session->ParseBytes(bytes, {.source_id = 7, .name = "cb.log"});

// Build a Session and parse, in one call:
Results r = Parse(ctx, spec, {Input::File("one.log")});
```

### Streams: data that arrives in pieces

```cpp
Stream st = session->OpenStream({.source_id = 7, .name = "x.log"});
st.Feed(piece1, /*offset=*/0);
st.Feed(piece2, /*offset=*/piece1.size(), /*last=*/true);
Results r = st.Finish();   // or st.Abort() to drop everything
```

A stream always copies its text. A gap between pieces fails it with `kTruncated`.

---

## 8. C API

The C API uses the same parser names and settings. Settings are a flat array of strings: key, value, key, value, …

```c
#include "fbmp/fbmp_c.h"

/* 1. Context */
fbmp_context_options co;
fbmp_context_options_init(&co);        /* defaults first */
co.threads = 4;
co.memory_budget = 1ull << 30;         /* 1 GB */
co.max_cpu_percent = 75;
fbmp_context* ctx = fbmp_context_create_with(&co);

/* 2. Session options */
fbmp_options o;
fbmp_options_init(&o);                 /* defaults first */
o.copy_strings = 1;
o.line_numbers = 1;
o.multiline = 1;
o.keep_malformed = 0;
o.assume_sorted = 0;
o.default_year = 2024;
o.max_records = 0;
o.encoding = FBMP_ENCODING_AUTO;       /* or _UTF8, _UTF16LE, _UTF16BE */

/* 3. Filter. text_op: 0 contains, 1 equals, 2 prefix, 3 exists */
fbmp_filter* is_error = fbmp_filter_attribute("level", 1, "ERROR", 5, /*ignore case*/ 1);
fbmp_filter* timeout  = fbmp_filter_text(0, "timeout", 7, 0);
fbmp_filter* either   = fbmp_filter_or(is_error, timeout);
/* also: fbmp_filter_and, _not, _regex, _time_range, _all, _none */

/* 4. Session: the csv parser with three settings (3 pairs) */
const char* cfg[] = {"delimiter", "tab", "header", "true", "columns", "ts=0"};
fbmp_session* s = NULL;
fbmp_status st = fbmp_session_create(ctx, "csv", cfg, 3, either, &o, &s);

/* 5. Parse and read */
fbmp_results* r = fbmp_session_parse_file(s, "app.tsv", 0);
for (size_t i = 0; i < fbmp_results_count(r); ++i) {
  fbmp_record rec;
  fbmp_results_get(r, i, &rec);        /* timestamp_ns, raw, line_number, ... */
  for (size_t a = 0; a < rec.attribute_count; ++a) {
    fbmp_str key, value;
    fbmp_results_attribute(r, i, a, &key, &value);
  }
}

/* 6. Clean up: every filter, including those combined with or/and/not */
fbmp_results_destroy(r);
fbmp_session_destroy(s);
fbmp_filter_destroy(is_error);
fbmp_filter_destroy(timeout);
fbmp_filter_destroy(either);
fbmp_context_destroy(ctx);
```

Other inputs: `fbmp_session_parse_files`, `_memory`, `_ranges`, `_compressed` (codec `0` stored, `1` deflate), and the stream calls `fbmp_stream_open` / `_feed` / `_finish` / `_abort`.

C++ only: `fields`, `slice_bytes`, `io`, `max_record_bytes`, `max_input_bytes`, `on_batch`, cancel tokens, and custom parsers.

---

## 9. Build options

Set them with `-D` when you run CMake, or use a preset.

| Option | Default | What it does |
|---|---|---|
| `FBMP_WITH_PCRE2` | `AUTO` | Regex filters. `AUTO`: on if PCRE2 is installed; `ON`: required; `OFF`: left out. |
| `FBMP_PCRE2_STATIC` | `OFF` | Set it when `FBMP_PCRE2_LIBRARY` points to a static PCRE2. The shared library then contains PCRE2 and keeps its symbols private. The PCRE2 library is installed next to the static library, which needs it to link. The release packages are built this way. |
| `FBMP_BUILD_SHARED` | `ON` | Also build a shared library. |
| `FBMP_LTO` | `ON` | Link-time optimisation in release builds. |
| `FBMP_BUILD_TESTS` | on when fbmp is the main project | Build the unit tests. |
| `FBMP_BUILD_BENCH` | on when fbmp is the main project | Build the benchmark. |
| `FBMP_BUILD_FUZZERS` | `OFF` | Build the fuzz tests (clang only). |
| `FBMP_SANITIZE` | empty | `address` or `thread`: a sanitizer build. |
| `FBMP_PGO` | empty | `generate` or `use`: profile-guided optimisation. |
| `FBMP_PGO_PROFILE` | `build/…/fbmp.profdata` | The profile file for `FBMP_PGO=use`. |
| `FBMP_BUILD_FBME_BRIDGE` | on if fbme is found | Build the fbme examples. |
| `FBMP_FBME_DIR` | `../fbme` | Where fbme's sources are. |
| `FBMP_EXTRA_PARSERS` | empty | Folders of parsers to compile into the library, each with a `parser.cmake` ([writing-parsers.md](writing-parsers.md#b-compiled-into-fbmp)). Example: `parsers/contrib/example_kv`. |

```sh
cmake --preset release -DFBMP_WITH_PCRE2=ON -DFBMP_BUILD_SHARED=OFF
```

Presets: `release`, `relwithdebinfo`, `debug`, `asan`, `tsan`, `fuzz`, `pgo-gen`, `pgo-use`, `windows-msvc`, `windows-clang-cl`.
