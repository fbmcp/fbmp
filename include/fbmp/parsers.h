// Author: Ioannis Brant-Ioannidis

// The built-in parsers, for clients that build them directly instead of by
// name. The same settings are available by name through ParserConfig keys
// (listed with each option).

#ifndef FBMP_INCLUDE_FBMP_PARSERS_H_
#define FBMP_INCLUDE_FBMP_PARSERS_H_

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fbmp/export.h"
#include "fbmp/parser.h"
#include "fbmp/status.h"
#include "fbmp/text_util.h"
#include "fbmp/time_reader.h"

namespace fbmp {

// Every parser sets the record's timestamp when it finds one and writes
// everything else as attributes. The keys each parser writes are listed
// below. A key the record does not have is not written: look it up with
// RecordView::attribute(), which gives "" for a missing key.

// "lines": every line is a record.
// Attributes: "msg" (the line).
FBMP_API std::unique_ptr<Parser> MakeLinesParser();

// "pattern": a template of literals and fields, for example
//   "%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}"
// %{ts} (alias time, timestamp) is the timestamp, with an optional type:
// iso8601, rfc3164, clf, epoch, epoch_ms, epoch_us, epoch_ns, auto, or a
// layout ("%{ts:%d/%m/%Y %H:%M}", see TimeLayout). Without a type it uses
// `time` (auto by default).
// %{_} is skipped. Any other name is an attribute with that key. A field
// runs until the literal after it; the last field takes the rest of the
// record (including continuation lines when `multiline` is true). A space
// in the template matches one or more spaces or tabs.
// Attributes: one per named field, in template order.
struct PatternOptions {
  std::string pattern;  // Key "pattern".
  // A line that does not match the template continues the record before
  // it (stack traces). Key "multiline" ("true"/"false").
  bool multiline = true;
  // How %{ts} reads: keys "time_format", "date_order", "time_zone".
  TimeOptions time;
};
FBMP_API Result<std::unique_ptr<Parser>> MakePatternParser(
    const PatternOptions& options);

// Settings shared by "jsonl", "logfmt" and "csv": which keys hold the
// timestamp, and how it is written. The first of them that parses as a
// time fills it.
struct JsonlOptions {
  // Key "time_keys" as a comma list.
  std::vector<std::string> time_keys = {"time",       "ts", "timestamp",
                                        "@timestamp", "@t", "t"};
  // Keys "time_format", "date_order", "time_zone". JSON numbers are always
  // epochs.
  TimeOptions time;
};

// "jsonl": one JSON object per line (simdjson On-Demand).
// Attributes: every top-level key except the time keys, with its key as
// written. String values are unquoted and unescaped; other values (numbers,
// booleans, null, objects, arrays) are their JSON text.
FBMP_API Result<std::unique_ptr<Parser>> MakeJsonlParser(
    const JsonlOptions& options = {});

// "syslog": RFC 5424 and RFC 3164 (BSD), detected per line.
//   RFC 5424: <PRI>VERSION TIMESTAMP HOSTNAME APP-NAME PROCID MSGID SD MSG
//   RFC 3164: <PRI>TIMESTAMP HOSTNAME TAG[pid]: MSG
// Attributes: "pri" (the PRI number, facility * 8 + severity), "hostname",
// "app_name" (APP-NAME, or the 3164 TAG), "procid" (PROCID, or the 3164
// [pid]), "msgid", then per structured-data element "sd_id" followed by its
// parameters (their own names), and last "msg".
struct SyslogOptions {
  int year = 0;  // Year for RFC 3164 timestamps; 0: SessionSpec's year.
};
FBMP_API Result<std::unique_ptr<Parser>> MakeSyslogParser(
    const SyslogOptions& options = {});

// "logfmt": key=value pairs ("ts=... level=warn msg=\"disk full\"").
// Attributes: every key except the time keys, with its key as written.
// Quoted values are unquoted and unescaped.
FBMP_API Result<std::unique_ptr<Parser>> MakeLogfmtParser(
    const JsonlOptions& keys = {});

// "csv": delimited records.
// Attributes: one per column, keyed by the header name (or "c0", "c1", ...
// without a header, or the names given in `columns`). A column whose header
// is a time key fills the timestamp instead, unless `columns` names one.
// `columns` may name a column more than once: it then gives the timestamp
// and attributes, or several attributes.
struct CsvOptions {
  char delimiter = ',';  // Key "delimiter" ("," "tab" ";" "|").
  char quote = '"';      // Key "quote".
  bool header = true;    // Key "header": the first line names columns.
  // Explicit mapping "name=column" where column is a header name or a
  // 0-based index, e.g. {"ts=0", "owner=2", "text=FreeText"}. The name
  // "ts" (alias time, timestamp) makes the column the timestamp; any other
  // name becomes the column's attribute key. Key "columns" as a comma list.
  std::vector<std::string> columns;
  // Allow newlines inside quoted fields. The input is then parsed on one
  // thread. Key "quoted_newlines".
  bool quoted_newlines = false;
  // Header names that are the timestamp (no mapping), and how it is
  // written.
  JsonlOptions keys;
};
FBMP_API Result<std::unique_ptr<Parser>> MakeCsvParser(
    const CsvOptions& options = {});

// "xml": one record per element at `record_path`. The whole document is
// read at once (not splittable). Fields: the record element's attributes
// and its own text (keyed by their names), and the text and attributes of
// its descendants, keyed by their path below it ("Guest.Country",
// "Guest.type"). Namespace prefixes are dropped. A value written twice
// (repeated children, or an attribute and a child of the same name) gives
// the key twice, in document order.
struct XmlOptions {
  // Key "record_path": "/Reservations/Reservation".
  std::string record_path;
  // Key "inherit": ancestors of the records ("/Reservations/Reservation"
  // when the records are its "/Reservations/Reservation/Nights/Night")
  // whose fields every record gets, outermost first, keyed under the
  // ancestor's name ("Reservation.id", "Reservation.Total"). An ancestor's
  // fields leave out its descendants on the way to the records.
  std::vector<std::string> inherit;
  // Key "max_depth": deepest element read, 1-1024.
  int max_depth = 64;
  // Keys that are the timestamp, and how it is written.
  JsonlOptions keys;
};
FBMP_API Result<std::unique_ptr<Parser>> MakeXmlParser(
    const XmlOptions& options = {});

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_PARSERS_H_
