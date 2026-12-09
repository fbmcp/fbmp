// Author: Ioannis Brant-Ioannidis

// TimeZone: fixed offsets, and IANA zones read from TZif files (RFC 8536).
// A TZif file lists the zone's past changes; its footer, a POSIX TZ rule
// such as "WET0WEST,M3.5.0/1,M10.5.0", gives every change after the last
// one listed. Both are read once, when the zone is found.

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "fbmp/time_reader.h"
#include "src/core/time_internal.h"

namespace fbmp {

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000;

bool IsDigit(char c) { return static_cast<unsigned char>(c - '0') < 10; }
bool IsAlpha(char c) {
  return static_cast<unsigned char>((c | 0x20) - 'a') < 26;
}

// One end of summer time in a POSIX rule.
struct RuleDate {
  enum class Kind : uint8_t { kMonthWeekDay, kJulian1, kJulian0 };
  Kind kind = Kind::kMonthWeekDay;
  int month = 0, week = 0, weekday = 0;  // kMonthWeekDay ("M3.5.0").
  int day = 0;                           // kJulian1 ("J60"), kJulian0 ("59").
  int32_t time = 7200;                   // Local seconds after midnight.
};

struct Rule {
  int32_t std_offset = 0;  // Seconds east of UTC.
  bool has_dst = false;
  int32_t dst_offset = 0;
  RuleDate start, end;
};

int64_t FloorDiv(int64_t a, int64_t b) {
  return a / b - ((a % b != 0) && ((a < 0) != (b < 0)));
}

// The day (since 1970) a rule date falls on in `year`.
int64_t RuleDay(const RuleDate& r, int year) {
  const int64_t jan1 = DaysFromCivil(year, 1, 1);
  switch (r.kind) {
    case RuleDate::Kind::kJulian1: {
      // 1-365, February 29 never counted.
      int64_t day = jan1 + r.day - 1;
      const bool leap =
          (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
      if (leap && r.day >= 60) ++day;
      return day;
    }
    case RuleDate::Kind::kJulian0:
      return jan1 + r.day;
    case RuleDate::Kind::kMonthWeekDay: {
      const int64_t first = DaysFromCivil(year, static_cast<unsigned>(r.month), 1);
      const int wd1 = static_cast<int>(((first + 4) % 7 + 7) % 7);  // 0 = Sun.
      int day = 1 + (r.weekday - wd1 + 7) % 7 + (r.week - 1) * 7;
      const int last = internal::DaysInMonth(year, r.month);
      while (day > last) day -= 7;
      return first + day - 1;
    }
  }
  return jan1;
}

// [+-]hh[:mm[:ss]] as seconds; false if malformed.
bool PosixTime(const char*& p, const char* end, int32_t* out) {
  int sign = 1;
  if (p < end && (*p == '+' || *p == '-')) sign = *p++ == '-' ? -1 : 1;
  int32_t parts[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) {
    if (i > 0) {
      if (p >= end || *p != ':') break;
      ++p;
    }
    if (p >= end || !IsDigit(*p)) return false;
    int v = 0;
    while (p < end && IsDigit(*p)) v = v * 10 + (*p++ - '0');
    parts[i] = v;
  }
  *out = sign * (parts[0] * 3600 + parts[1] * 60 + parts[2]);
  return true;
}

bool PosixName(const char*& p, const char* end) {
  if (p < end && *p == '<') {
    while (p < end && *p != '>') ++p;
    if (p >= end) return false;
    ++p;
    return true;
  }
  const char* s = p;
  while (p < end && IsAlpha(*p)) ++p;
  return p - s >= 3;
}

bool PosixDate(const char*& p, const char* end, RuleDate* d) {
  if (p >= end) return false;
  auto num = [&](int* v) {
    if (p >= end || !IsDigit(*p)) return false;
    *v = 0;
    while (p < end && IsDigit(*p)) *v = *v * 10 + (*p++ - '0');
    return true;
  };
  if (*p == 'M') {
    ++p;
    d->kind = RuleDate::Kind::kMonthWeekDay;
    if (!num(&d->month) || p >= end || *p++ != '.' || !num(&d->week) ||
        p >= end || *p++ != '.' || !num(&d->weekday)) {
      return false;
    }
    if (d->month < 1 || d->month > 12 || d->week < 1 || d->week > 5 ||
        d->weekday > 6) {
      return false;
    }
  } else if (*p == 'J') {
    ++p;
    d->kind = RuleDate::Kind::kJulian1;
    if (!num(&d->day) || d->day < 1 || d->day > 365) return false;
  } else {
    d->kind = RuleDate::Kind::kJulian0;
    if (!num(&d->day) || d->day > 365) return false;
  }
  if (p < end && *p == '/') {
    ++p;
    if (!PosixTime(p, end, &d->time)) return false;
  }
  return true;
}

// "STDoff[DST[off][,start[/time],end[/time]]]". POSIX offsets are west of
// UTC, so their sign is the opposite of ours.
bool ParsePosixRule(std::string_view s, Rule* r) {
  const char* p = s.data();
  const char* end = p + s.size();
  int32_t off = 0;
  if (!PosixName(p, end) || !PosixTime(p, end, &off)) return false;
  r->std_offset = -off;
  if (p == end) return true;
  if (!PosixName(p, end)) return false;
  r->has_dst = true;
  r->dst_offset = r->std_offset + 3600;
  if (p < end && *p != ',') {
    if (!PosixTime(p, end, &off)) return false;
    r->dst_offset = -off;
  }
  if (p == end) {
    // No dates: the US rules of POSIX ("M3.2.0,M11.1.0").
    r->start = {RuleDate::Kind::kMonthWeekDay, 3, 2, 0, 0, 7200};
    r->end = {RuleDate::Kind::kMonthWeekDay, 11, 1, 0, 0, 7200};
    return true;
  }
  if (*p++ != ',' || !PosixDate(p, end, &r->start) || p >= end ||
      *p++ != ',' || !PosixDate(p, end, &r->end)) {
    return false;
  }
  return p == end;
}

uint32_t Be32(const unsigned char* p) {
  return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) |
         (uint32_t{p[2]} << 8) | p[3];
}

int64_t Be64(const unsigned char* p) {
  return static_cast<int64_t>((uint64_t{Be32(p)} << 32) | Be32(p + 4));
}

bool ValidZoneName(std::string_view n) {
  if (n.empty() || n.size() > 255 || n.front() == '/' ||
      n.find("..") != std::string_view::npos) {
    return false;
  }
  for (char c : n) {
    if (!IsAlpha(c) && !IsDigit(c) && c != '/' && c != '_' && c != '-' &&
        c != '+') {
      return false;
    }
  }
  return true;
}

bool ReadFile(const std::string& path, std::string* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), {});
  return true;
}

}  // namespace

struct TimeZone::Data {
  bool fixed = true;
  int32_t offset = 0;              // Fixed zones.
  std::vector<int64_t> times;      // UTC seconds of each change.
  std::vector<int32_t> offsets;    // The offset from each change on.
  int32_t initial = 0;             // Before the first change.
  bool has_rule = false;
  Rule rule;                       // After the last change.

  int32_t At(int64_t utc) const {
    if (fixed) return offset;
    if (times.empty() || utc >= times.back()) {
      if (has_rule) return RuleAt(utc);
      return times.empty() ? initial : offsets.back();
    }
    const auto it = std::upper_bound(times.begin(), times.end(), utc);
    if (it == times.begin()) return initial;
    return offsets[static_cast<size_t>(it - times.begin() - 1)];
  }

  int32_t RuleAt(int64_t utc) const {
    if (!rule.has_dst) return rule.std_offset;
    int year = 0, month = 0, day = 0;
    internal::CivilFromDays(FloorDiv(utc + rule.std_offset, 86400), &year,
                            &month, &day);
    const int64_t start =
        RuleDay(rule.start, year) * 86400 + rule.start.time - rule.std_offset;
    const int64_t stop =
        RuleDay(rule.end, year) * 86400 + rule.end.time - rule.dst_offset;
    const bool dst = start < stop ? (utc >= start && utc < stop)
                                  : !(utc >= stop && utc < start);
    return dst ? rule.dst_offset : rule.std_offset;
  }

  bool ParseTzif(const std::string& bytes) {
    const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
    size_t size = bytes.size();
    if (size < 44 || bytes.compare(0, 4, "TZif") != 0) return false;
    const char version = bytes[4];
    auto block_size = [&](const unsigned char* h, size_t time_size) {
      const uint32_t isut = Be32(h + 20), isstd = Be32(h + 24),
                     leap = Be32(h + 28), timecnt = Be32(h + 32),
                     typecnt = Be32(h + 36), charcnt = Be32(h + 40);
      return timecnt * time_size + timecnt + typecnt * 6 + charcnt +
             leap * (time_size + 4) + isstd + isut;
    };
    size_t at = 0;
    size_t time_size = 4;
    if (version >= '2') {
      at = 44 + block_size(b, 4);
      if (size < at + 44 || bytes.compare(at, 4, "TZif") != 0) return false;
      time_size = 8;
    }
    const unsigned char* h = b + at;
    const uint32_t timecnt = Be32(h + 32), typecnt = Be32(h + 36);
    const size_t body = at + 44;
    if (typecnt == 0 || size < body + block_size(h, time_size)) return false;
    const unsigned char* t = b + body;
    const unsigned char* idx = t + timecnt * time_size;
    const unsigned char* types = idx + timecnt;
    auto type_offset = [&](uint32_t i) {
      return static_cast<int32_t>(Be32(types + i * 6));
    };
    initial = type_offset(0);
    times.reserve(timecnt);
    offsets.reserve(timecnt);
    for (uint32_t i = 0; i < timecnt; ++i) {
      const int64_t when = time_size == 8
                               ? Be64(t + i * 8)
                               : static_cast<int32_t>(Be32(t + i * 4));
      if (idx[i] >= typecnt) return false;
      times.push_back(when);
      offsets.push_back(type_offset(idx[i]));
    }
    if (version >= '2') {
      const size_t footer = body + block_size(h, time_size);
      if (footer < size && bytes[footer] == '\n') {
        const size_t close = bytes.find('\n', footer + 1);
        if (close != std::string::npos && close > footer + 1) {
          has_rule = ParsePosixRule(
              std::string_view(bytes).substr(footer + 1, close - footer - 1),
              &rule);
        }
      }
    }
    fixed = false;
    return true;
  }
};

TimeZone::TimeZone() = default;

Result<TimeZone> TimeZone::Find(std::string_view name) {
  auto data = std::make_shared<Data>();
  // UTC, Z, GMT, and fixed offsets: "+10:00", "-0330", "UTC+2", "GMT-03".
  std::string_view rest = name;
  if (rest == "UTC" || rest == "Z" || rest == "GMT" || rest == "Etc/UTC") {
    rest = {};
  } else if (rest.size() > 3 &&
             (rest.substr(0, 3) == "UTC" || rest.substr(0, 3) == "GMT") &&
             (rest[3] == '+' || rest[3] == '-')) {
    rest.remove_prefix(3);
  }
  if (rest.empty() || rest.front() == '+' || rest.front() == '-') {
    if (!rest.empty()) {
      const char* p = rest.data();
      const char* end = p + rest.size();
      const int sign = *p == '-' ? -1 : 1;
      ++p;
      int32_t secs = 0;
      if (!PosixTime(p, end, &secs) || p != end || secs > 18 * 3600) {
        // "+0330": hours and minutes without a colon.
        p = rest.data() + 1;
        if (end - p != 4 || !IsDigit(p[0]) || !IsDigit(p[1]) ||
            !IsDigit(p[2]) || !IsDigit(p[3])) {
          return Status(StatusCode::kInvalidArgument);
        }
        secs = ((p[0] - '0') * 10 + (p[1] - '0')) * 3600 +
               ((p[2] - '0') * 10 + (p[3] - '0')) * 60;
      }
      data->offset = sign * secs;
    }
    TimeZone z;
    if (data->offset != 0) z.data_ = std::move(data);
    return z;
  }
  if (!ValidZoneName(name)) return Status(StatusCode::kInvalidArgument);
  std::vector<std::string> dirs;
  if (const char* env = std::getenv("TZDIR"); env != nullptr && *env != 0) {
    dirs.emplace_back(env);
  }
  for (const char* d : {"/usr/share/zoneinfo", "/usr/lib/zoneinfo",
                        "/usr/share/lib/zoneinfo"}) {
    dirs.emplace_back(d);
  }
  std::string bytes;
  for (const std::string& dir : dirs) {
    if (ReadFile(dir + "/" + std::string(name), &bytes)) break;
    bytes.clear();
  }
  if (bytes.empty() || !data->ParseTzif(bytes)) {
    return Status(StatusCode::kNotFound);
  }
  TimeZone z;
  z.data_ = std::move(data);
  return z;
}

bool TimeZone::utc() const {
  return !data_ || (data_->fixed && data_->offset == 0);
}

int32_t TimeZone::OffsetAt(int64_t utc_seconds) const {
  return data_ ? data_->At(utc_seconds) : 0;
}

int64_t TimeZone::LocalToUtc(int64_t local_ns) const {
  if (!data_) return local_ns;
  const int64_t local = FloorDiv(local_ns, kNsPerSec);
  // The offsets a day before and a day after: the zone's offsets on each
  // side of any change near this time. The earlier one wins when both fit.
  const int32_t before = data_->At(local - 86400);
  const int32_t after = data_->At(local + 86400);
  for (const int32_t candidate : {before, after}) {
    if (data_->At(local - candidate) == candidate) {
      return local_ns - int64_t{candidate} * kNsPerSec;
    }
  }
  return local_ns - int64_t{before} * kNsPerSec;  // In a skipped hour.
}

}  // namespace fbmp
