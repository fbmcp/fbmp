// Author: Ioannis Brant-Ioannidis

// Reading timestamps the way people write them: any common written date,
// an explicit layout ("%d/%m/%Y %H:%M"), and the time zone of times that
// carry none. The built-in parsers read their timestamps through a
// TimeReader; parser authors can use one too.

#ifndef FBMP_INCLUDE_FBMP_TIME_READER_H_
#define FBMP_INCLUDE_FBMP_TIME_READER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "fbmp/export.h"
#include "fbmp/status.h"
#include "fbmp/text_util.h"

namespace fbmp {

// Which number is the day in a date such as "3/07/2023".
enum class DateOrder : uint8_t {
  // Decided per value: a first number above 12 is a day ("13/07/2023"), a
  // second number above 12 is a day ("07/13/2023"). A value that could be
  // either ("3/07/2023") is refused rather than guessed.
  kAuto,
  kDayMonthYear,
  kMonthDayYear,
  kYearMonthDay,
};

// Parses a timestamp written in any common way at the start of `text`:
//   2023-07-03, 2023/07/03 10:53, 3/07/2023 10:53, 07-13-2023 4:05 PM,
//   3.7.23, 03-Jul-2023 10:53:00, 3 July 2023, Jul 3, 2023 10:53:00 +02:00,
//   Mon, 03 Jul 2023 10:53:00 GMT, 2023-07-03T10:53Z.
// Month and weekday names are English, full or abbreviated, any case.
// A two-digit year is 2000-2069 or 1970-1999. A date without a year
// ("Jul 3 10:53") takes `default_year` and sets kTimeYearInferred. A time
// without a zone is UTC and kTimeHasZone is not set. A bare number is not
// a date (use an epoch format for that). Returns false if nothing parses.
FBMP_API bool ParseAnyTime(std::string_view text, DateOrder order,
                           int default_year, ParsedTime* out);

// An explicit layout in strftime notation:
//   %Y year (1-4 digits)  %y two-digit year  %m month  %d %e day
//   %H hour (0-23)  %I hour (1-12)  %p AM/PM  %M minute  %S second
//   %f fraction digits    %b %B %h month name  %a %A weekday name (skipped)
//   %z zone (Z, +hh, +hhmm, +hh:mm)  %Z zone name (UTC, GMT, Z)
//   %s seconds since 1970  %F = %Y-%m-%d  %T = %H:%M:%S  %D = %m/%d/%y
//   %% a percent sign
// Numbers may have one digit less than usual ("3/7/2023" matches
// "%d/%m/%Y"). A space matches one or more spaces or tabs; any other
// character must match itself.
class FBMP_API TimeLayout {
 public:
  static Result<TimeLayout> Compile(std::string_view layout);
  // Parses `text` from its start; text after the layout is ignored.
  bool Parse(std::string_view text, int default_year, ParsedTime* out) const;

  struct Impl;

 private:
  std::shared_ptr<const Impl> impl_;
};

// A time zone: UTC, a fixed offset ("+10:00", "-0330", "UTC+2") or an IANA
// name ("Europe/Lisbon"). Names are read from the system's zoneinfo files
// ($TZDIR, /usr/share/zoneinfo, /usr/lib/zoneinfo, /usr/share/lib/zoneinfo),
// so they need the tz database installed. Windows has none: set TZDIR to a
// copy of it there, or use a fixed offset.
class FBMP_API TimeZone {
 public:
  TimeZone();  // UTC.
  static Result<TimeZone> Find(std::string_view name);

  bool utc() const;
  // The UTC offset in seconds at a moment in UTC.
  int32_t OffsetAt(int64_t utc_seconds) const;
  // A wall-clock time in this zone (nanoseconds as if it were UTC) to UTC.
  // In the hour skipped by a change to summer time, and in the hour that
  // happens twice at the change back, the earlier offset is used.
  int64_t LocalToUtc(int64_t local_ns) const;

  struct Data;

 private:
  std::shared_ptr<const Data> data_;
};

// How a parser reads its timestamps. Parser setting keys in brackets.
struct TimeOptions {
  // ["time_format"] A format name (auto, iso8601, rfc3339, rfc3164,
  // syslog, clf, epoch, epoch_ms, epoch_us, epoch_ns) or a layout with
  // '%' ("%d/%m/%Y %H:%M"). auto also reads any written date
  // (ParseAnyTime).
  std::string format;
  // ["date_order"] auto, dmy, mdy or ymd: for auto dates such as
  // "3/07/2023".
  DateOrder order = DateOrder::kAuto;
  // ["time_zone"] The zone of times that carry none. Empty means UTC.
  std::string zone;
};

// Reads "auto"/"iso8601"/... into a format; false for an unknown name.
FBMP_API bool TimeFormatFromName(std::string_view name, TimeFormat* out);
// Reads "auto"/"dmy"/"mdy"/"ymd"; false for anything else.
FBMP_API bool DateOrderFromName(std::string_view name, DateOrder* out);

// Options compiled once: parses a timestamp, then moves a time without a
// zone from the configured zone to UTC (and sets kTimeHasZone).
class FBMP_API TimeReader {
 public:
  TimeReader() = default;  // auto, any date order, UTC.
  static Result<TimeReader> Make(const TimeOptions& options);
  // As Make, with a format or layout that replaces options.format when it
  // is not empty (a pattern's %{ts:...}).
  static Result<TimeReader> Make(const TimeOptions& options,
                                 std::string_view format);

  bool Read(std::string_view text, int default_year, ParsedTime* out) const;
  // As Read, but with `format` instead of the configured one (JSON numbers
  // are always epochs).
  bool Read(std::string_view text, TimeFormat format, int default_year,
            ParsedTime* out) const;

 private:
  bool Zone(bool ok, ParsedTime* out) const;

  TimeFormat format_ = TimeFormat::kAuto;
  DateOrder order_ = DateOrder::kAuto;
  std::shared_ptr<const TimeLayout> layout_;
  std::shared_ptr<const TimeZone> zone_;  // Null: UTC.
};

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_TIME_READER_H_
