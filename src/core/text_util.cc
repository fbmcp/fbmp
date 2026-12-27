// Author: Ioannis Brant-Ioannidis

#include "fbmp/text_util.h"

#include <cstring>

#include "src/core/compiler.h"
#include "src/core/time_internal.h"

namespace fbmp {

namespace {

using internal::Load64Le;

constexpr int64_t kNsPerSec = 1'000'000'000;

FBMP_ALWAYS_INLINE bool IsDigit(char c) {
  return static_cast<unsigned char>(c - '0') < 10;
}

// Two digits at p, or -1.
FBMP_ALWAYS_INLINE int Two(const char* p) {
  if (!IsDigit(p[0]) || !IsDigit(p[1])) return -1;
  return (p[0] - '0') * 10 + (p[1] - '0');
}

// Eight digits at p (all must be digits): SWAR, three multiplies (Lemire).
FBMP_ALWAYS_INLINE bool Eight(const char* p, uint32_t* out) {
  uint64_t v;
  std::memcpy(&v, p, 8);
  // Every byte must be in '0'..'9'.
  const uint64_t a = v + 0x4646464646464646ULL;  // > '9' sets bit 7.
  const uint64_t b = v - 0x3030303030303030ULL;  // < '0' sets bit 7.
  if (((a | b) & 0x8080808080808080ULL) != 0) return false;
  v = b;
  v = (v * 10) + (v >> 8);
  v = (((v & 0x000000FF000000FFULL) * (100 + (1000000ULL << 32))) +
       (((v >> 16) & 0x000000FF000000FFULL) * (1 + (10000ULL << 32)))) >>
      32;
  *out = static_cast<uint32_t>(v);
  return true;
}

FBMP_ALWAYS_INLINE uint8_t Lower(char c) {
  return static_cast<uint8_t>(c) | 0x20;
}

// Month from a three-letter English abbreviation (any case), 1-12, or 0.
int Month3(const char* p) {
  const uint32_t key = (uint32_t{Lower(p[0])} << 16) |
                       (uint32_t{Lower(p[1])} << 8) | Lower(p[2]);
  switch (key) {
    case ('j' << 16) | ('a' << 8) | 'n':
      return 1;
    case ('f' << 16) | ('e' << 8) | 'b':
      return 2;
    case ('m' << 16) | ('a' << 8) | 'r':
      return 3;
    case ('a' << 16) | ('p' << 8) | 'r':
      return 4;
    case ('m' << 16) | ('a' << 8) | 'y':
      return 5;
    case ('j' << 16) | ('u' << 8) | 'n':
      return 6;
    case ('j' << 16) | ('u' << 8) | 'l':
      return 7;
    case ('a' << 16) | ('u' << 8) | 'g':
      return 8;
    case ('s' << 16) | ('e' << 8) | 'p':
      return 9;
    case ('o' << 16) | ('c' << 8) | 't':
      return 10;
    case ('n' << 16) | ('o' << 8) | 'v':
      return 11;
    case ('d' << 16) | ('e' << 8) | 'c':
      return 12;
    default:
      return 0;
  }
}

bool ValidClock(int h, int mi, int s) {
  return h >= 0 && h < 24 && mi >= 0 && mi < 60 && s >= 0 && s <= 60;
}

bool ValidDate(int y, int m, int d) {
  (void)y;
  return m >= 1 && m <= 12 && d >= 1 && d <= 31;
}

// Fraction after '.' or ',' at p (p[0] is the separator). Adds nanoseconds,
// returns bytes used (0 if no fraction).
size_t Fraction(const char* p, const char* end, int64_t* ns) {
  if (p >= end || (*p != '.' && *p != ',')) return 0;
  const char* q = p + 1;
  if (q >= end || !IsDigit(*q)) return 0;
  // Fast paths for the two most common log precisions: 3 digits (ms) and
  // 6 digits (us). Avoids running the 8-digit SWAR check when only 3 or 6
  // fractional digits are present.
  if (end - q >= 3 && IsDigit(q[1]) && IsDigit(q[2])) {
    const int64_t ms = (q[0] - '0') * 100 + (q[1] - '0') * 10 + (q[2] - '0');
    if (end - q == 3 || !IsDigit(q[3])) {
      *ns += ms * 1'000'000;
      return 4;
    }
    if (end - q >= 6 && IsDigit(q[3]) && IsDigit(q[4]) && IsDigit(q[5]) &&
        (end - q == 6 || !IsDigit(q[6]))) {
      const int64_t us = (q[3] - '0') * 100 + (q[4] - '0') * 10 + (q[5] - '0');
      *ns += (ms * 1000 + us) * 1'000;
      return 7;
    }
  }
  int64_t frac = 0;
  int digits = 0;
  if (end - q >= 8) {
    uint32_t v;
    if (Eight(q, &v)) {
      frac = v;
      digits = 8;
      q += 8;
    }
  }
  while (q < end && IsDigit(*q)) {
    if (digits < 9) {
      frac = frac * 10 + (*q - '0');
      ++digits;
    }
    ++q;
  }
  static constexpr int64_t kScale[10] = {
      1000000000, 100000000, 10000000, 1000000, 100000,
      10000,      1000,      100,      10,      1};
  *ns += frac * kScale[digits];
  return static_cast<size_t>(q - p);
}

// Zone at p: 'Z', "+hh", "+hhmm", "+hh:mm", " +hhmm" is not accepted here.
// Sets *offset_sec, returns bytes used.
size_t Zone(const char* p, const char* end, int* offset_sec) {
  if (p >= end) return 0;
  if (*p == 'Z' || *p == 'z') {
    *offset_sec = 0;
    return 1;
  }
  if (*p != '+' && *p != '-') return 0;
  if (end - p < 3) return 0;
  const int hh = Two(p + 1);
  if (hh < 0 || hh > 23) return 0;
  size_t used = 3;
  int mm = 0;
  if (end - p >= 6 && p[3] == ':' && Two(p + 4) >= 0) {
    mm = Two(p + 4);
    used = 6;
  } else if (end - p >= 5 && Two(p + 3) >= 0) {
    mm = Two(p + 3);
    used = 5;
  }
  if (mm > 59) return 0;
  const int off = hh * 3600 + mm * 60;
  *offset_sec = *p == '-' ? -off : off;
  return used;
}

// Cache of the last ISO date and second seen by this thread. Consecutive log
// lines almost always share the same date and often the same second.
struct IsoMemo {
  char sec_key[19] = {};
  int64_t secs = 0;
  int64_t days = 0;
  bool sec_valid = false;
  bool day_valid = false;
};
thread_local IsoMemo iso_memo;

struct CivilMemo {
  int year = 0;
  int mo = 0;
  int d = 0;
  int64_t days = 0;
  bool valid = false;
};
thread_local CivilMemo civil_memo;

FBMP_ALWAYS_INLINE int64_t CachedDaysFromCivil(int y, int mo, int d) {
  if (civil_memo.valid && civil_memo.year == y && civil_memo.mo == mo &&
      civil_memo.d == d) {
    return civil_memo.days;
  }
  const int64_t days =
      DaysFromCivil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d));
  civil_memo = {y, mo, d, days, true};
  return days;
}

bool ParseIso(const char* p, const char* end, ParsedTime* out) {
  // YYYY-MM-DD[T ]HH:MM:SS
  if (end - p < 19) return false;
  int64_t base_secs;
  if (iso_memo.sec_valid && std::memcmp(iso_memo.sec_key, p, 19) == 0) {
    base_secs = iso_memo.secs;
  } else {
    int64_t days;
    if (iso_memo.day_valid && std::memcmp(iso_memo.sec_key, p, 10) == 0) {
      days = iso_memo.days;
    } else {
      if (p[4] != '-' || p[7] != '-') return false;
      const int y1 = Two(p);
      const int y2 = Two(p + 2);
      const int mo = Two(p + 5);
      const int d = Two(p + 8);
      if (y1 < 0 || y2 < 0 || !ValidDate(y1 * 100 + y2, mo, d)) return false;
      days = DaysFromCivil(y1 * 100 + y2, static_cast<unsigned>(mo),
                           static_cast<unsigned>(d));
      std::memcpy(iso_memo.sec_key, p, 10);
      iso_memo.days = days;
      iso_memo.day_valid = true;
      iso_memo.sec_valid = false;
    }
    if (p[10] != 'T' && p[10] != ' ' && p[10] != 't') return false;
    if (p[13] != ':' || p[16] != ':') return false;
    const int h = Two(p + 11);
    const int mi = Two(p + 14);
    const int s = Two(p + 17);
    if (!ValidClock(h, mi, s)) return false;
    base_secs = days * 86400 + h * 3600 + mi * 60 + s;
    std::memcpy(iso_memo.sec_key + 10, p + 10, 9);
    iso_memo.secs = base_secs;
    iso_memo.sec_valid = true;
  }
  int64_t ns = 0;
  const char* q = p + 19;
  q += Fraction(q, end, &ns);
  int offset = 0;
  uint16_t flags = kTimeNone;
  size_t z = Zone(q, end, &offset);
  if (z == 0 && q < end && *q == ' ' && q + 1 < end &&
      (q[1] == '+' || q[1] == '-' || q[1] == 'Z')) {
    // "2024-05-01 12:30:45 +02:00"
    z = Zone(q + 1, end, &offset);
    if (z != 0) ++z;
  }
  if (z != 0) flags |= kTimeHasZone;
  q += z;
  out->ns = (base_secs - offset) * kNsPerSec + ns;
  out->flags = flags;
  out->consumed = static_cast<size_t>(q - p);
  return true;
}

bool ParseRfc3164(const char* p, const char* end, int year, ParsedTime* out) {
  // "Mmm dd hh:mm:ss" with a space-padded day ("May  1").
  if (end - p < 15) return false;
  const int mo = Month3(p);
  if (mo == 0 || p[3] != ' ') return false;
  int d;
  if (p[4] == ' ' && IsDigit(p[5])) {
    d = p[5] - '0';
  } else {
    d = Two(p + 4);
  }
  if (d < 1 || d > 31 || p[6] != ' ' || p[9] != ':' || p[12] != ':') {
    return false;
  }
  const int h = Two(p + 7);
  const int mi = Two(p + 10);
  const int s = Two(p + 13);
  if (!ValidClock(h, mi, s)) return false;
  int64_t ns = 0;
  const char* q = p + 15;
  q += Fraction(q, end, &ns);
  const int64_t days = CachedDaysFromCivil(year, mo, d);
  out->ns = (days * 86400 + h * 3600 + mi * 60 + s) * kNsPerSec + ns;
  out->flags = kTimeYearInferred;
  out->consumed = static_cast<size_t>(q - p);
  return true;
}

bool ParseClf(const char* p, const char* end, ParsedTime* out) {
  // "01/May/2024:12:30:45 +0200"
  if (end - p < 20) return false;
  const int d = Two(p);
  const int mo = Month3(p + 3);
  if (d < 1 || mo == 0 || p[2] != '/' || p[6] != '/' || p[11] != ':') {
    return false;
  }
  const int y1 = Two(p + 7);
  const int y2 = Two(p + 9);
  if (y1 < 0 || y2 < 0 || p[14] != ':' || p[17] != ':') return false;
  const int h = Two(p + 12);
  const int mi = Two(p + 15);
  const int s = Two(p + 18);
  if (!ValidClock(h, mi, s)) return false;
  int64_t ns = 0;
  const char* q = p + 20;
  q += Fraction(q, end, &ns);
  int offset = 0;
  uint16_t flags = kTimeNone;
  if (q + 1 < end && *q == ' ') {
    const size_t z = Zone(q + 1, end, &offset);
    if (z != 0) {
      q += 1 + z;
      flags |= kTimeHasZone;
    }
  }
  const int64_t days = CachedDaysFromCivil(y1 * 100 + y2, mo, d);
  out->ns = (days * 86400 + h * 3600 + mi * 60 + s - offset) * kNsPerSec + ns;
  out->flags = flags;
  out->consumed = static_cast<size_t>(q - p);
  return true;
}

bool ParseEpoch(const char* p, const char* end, TimeFormat format,
                ParsedTime* out) {
  const char* q = p;
  bool negative = false;
  if (q < end && *q == '-') {
    negative = true;
    ++q;
  }
  uint64_t v = 0;
  size_t used = 0;
  if (!ParseUint64(std::string_view(q, static_cast<size_t>(end - q)), &v,
                   &used)) {
    return false;
  }
  q += used;
  if (format == TimeFormat::kEpochAuto) {
    if (v < 100'000'000'000ULL) {
      format = TimeFormat::kEpochSeconds;
    } else if (v < 100'000'000'000'000ULL) {
      format = TimeFormat::kEpochMillis;
    } else if (v < 100'000'000'000'000'000ULL) {
      format = TimeFormat::kEpochMicros;
    } else {
      format = TimeFormat::kEpochNanos;
    }
  }
  int64_t mult = 1;
  switch (format) {
    case TimeFormat::kEpochSeconds:
      mult = kNsPerSec;
      break;
    case TimeFormat::kEpochMillis:
      mult = 1'000'000;
      break;
    case TimeFormat::kEpochMicros:
      mult = 1'000;
      break;
    default:
      mult = 1;
      break;
  }
  if (v > static_cast<uint64_t>(INT64_MAX / mult)) return false;
  int64_t ns = static_cast<int64_t>(v) * mult;
  if (format == TimeFormat::kEpochSeconds) {
    int64_t frac = 0;
    q += Fraction(q, end, &frac);
    ns += frac;
  }
  out->ns = negative ? -ns : ns;
  out->flags = kTimeEpoch | kTimeHasZone;
  out->consumed = static_cast<size_t>(q - p);
  return true;
}

}  // namespace

bool ParseUint64(std::string_view text, uint64_t* out, size_t* consumed) {
  const char* p = text.data();
  const char* end = p + text.size();
  if (p == end || !IsDigit(*p)) return false;
  uint64_t v = 0;
  const char* q = p;
  while (end - q >= 8) {
    uint32_t eight;
    if (!Eight(q, &eight)) break;
    if (v > (UINT64_MAX - eight) / 100'000'000ULL) return false;
    v = v * 100'000'000ULL + eight;
    q += 8;
  }
  while (q < end && IsDigit(*q)) {
    const uint64_t d = static_cast<uint64_t>(*q - '0');
    if (v > (UINT64_MAX - d) / 10) return false;
    v = v * 10 + d;
    ++q;
  }
  *out = v;
  *consumed = static_cast<size_t>(q - p);
  return true;
}

bool ParseTime(std::string_view text, TimeFormat format, int default_year,
               ParsedTime* out) {
  return internal::ParseTimeOrdered(text, format, DateOrder::kAuto,
                                    default_year, out);
}

namespace internal {

size_t ParseFraction(const char* p, const char* end, int64_t* ns) {
  return Fraction(p, end, ns);
}

size_t ParseZone(const char* p, const char* end, int* offset_sec) {
  return Zone(p, end, offset_sec);
}

namespace {

bool IsAlpha(char c) {
  return static_cast<unsigned char>((c | 0x20) - 'a') < 26;
}
bool IsBlank(char c) { return c == ' ' || c == '\t'; }

// The letters at p, lower-cased into buf (at most 15), advancing p.
std::string_view Word(const char*& p, const char* end, char (&buf)[16]) {
  size_t n = 0;
  while (p < end && IsAlpha(*p)) {
    if (n < sizeof(buf)) buf[n++] = static_cast<char>(Lower(*p));
    ++p;
  }
  return {buf, n};
}

// A name matches a full name, or its first three letters, or an extra.
int MatchName(std::string_view w, const std::string_view* names, int count) {
  if (w.size() < 3) return 0;
  for (int i = 0; i < count; ++i) {
    if (w == names[i] || (w.size() == 3 && names[i].substr(0, 3) == w)) {
      return i + 1;
    }
  }
  return 0;
}

constexpr std::string_view kMonths[] = {
    "january", "february", "march",     "april",   "may",      "june",
    "july",    "august",   "september", "october", "november", "december"};
constexpr std::string_view kWeekdays[] = {"monday",   "tuesday", "wednesday",
                                          "thursday", "friday",  "saturday",
                                          "sunday"};

// Up to `max` digits at p; -1 if fewer than `min` or if more digits follow.
int Digits(const char*& p, const char* end, int min, int max, int* count) {
  int v = 0;
  int n = 0;
  const char* q = p;
  while (q < end && n < max && IsDigit(*q)) {
    v = v * 10 + (*q - '0');
    ++q;
    ++n;
  }
  if (n < min || (q < end && IsDigit(*q))) return -1;
  p = q;
  if (count != nullptr) *count = n;
  return v;
}

// A year of 2 or 4 digits: 00-69 are 2000-2069, 70-99 are 1970-1999.
int Year(const char*& p, const char* end) {
  int n = 0;
  const int v = Digits(p, end, 2, 4, &n);
  if (v < 0 || n == 3) return -1;
  if (n == 2) return v < 70 ? 2000 + v : 1900 + v;
  return v;
}

// "st", "nd", "rd" or "th" after a day number.
void SkipOrdinal(const char*& p, const char* end) {
  if (end - p >= 2 && IsAlpha(p[0]) && IsAlpha(p[1]) &&
      (p + 2 == end || !IsAlpha(p[2]))) {
    const char a = static_cast<char>(Lower(p[0]));
    const char b = static_cast<char>(Lower(p[1]));
    if ((a == 's' && b == 't') || (a == 'n' && b == 'd') ||
        (a == 'r' && b == 'd') || (a == 't' && b == 'h')) {
      p += 2;
    }
  }
}

void SkipBlanks(const char*& p, const char* end) {
  while (p < end && IsBlank(*p)) ++p;
}

// A year after a day and month name ("3 Jul 2023", "Jul 3, 2023"), unless
// what follows is a time ("Jul 3 10:53"). -1: none; -2: invalid.
int OptionalYear(const char*& p, const char* end) {
  const char* q = p;
  if (q < end && (*q == ',' || *q == '-' || *q == '/' || *q == '.')) ++q;
  SkipBlanks(q, end);
  if (q >= end || !IsDigit(*q)) return -1;
  const char* r = q;
  int n = 0;
  if (Digits(r, end, 1, 4, &n) < 0) return -2;
  if (r < end && *r == ':') return -1;  // A time, not a year.
  const int y = Year(q, end);
  if (y < 0) return -2;
  p = q;
  return y;
}

}  // namespace

int ParseMonthName(const char*& p, const char* end) {
  const char* q = p;
  char buf[16];
  const std::string_view w = Word(q, end, buf);
  int m = MatchName(w, kMonths, 12);
  if (m == 0 && w == "sept") m = 9;
  if (m == 0) return 0;
  if (q < end && *q == '.') ++q;
  p = q;
  return m;
}

bool SkipWeekdayName(const char*& p, const char* end) {
  const char* q = p;
  char buf[16];
  const std::string_view w = Word(q, end, buf);
  if (MatchName(w, kWeekdays, 7) == 0 && w != "tues" && w != "thur" &&
      w != "thurs") {
    return false;
  }
  if (q < end && *q == '.') ++q;
  p = q;
  return true;
}

int ParseMeridiem(const char*& p, const char* end) {
  const char* q = p;
  if (q >= end) return 0;
  const char c = static_cast<char>(Lower(*q));
  if (c != 'a' && c != 'p') return 0;
  ++q;
  if (q < end && *q == '.') ++q;
  if (q >= end || Lower(*q) != 'm') return 0;
  ++q;
  if (q < end && *q == '.') ++q;
  if (q < end && (IsAlpha(*q) || IsDigit(*q))) return 0;
  p = q;
  return c == 'a' ? 1 : 2;
}

int DaysInMonth(int year, int month) {
  static constexpr int kDays[] = {31, 28, 31, 30, 31, 30,
                                  31, 31, 30, 31, 30, 31};
  if (month == 2) {
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return leap ? 29 : 28;
  }
  return kDays[month - 1];
}

void CivilFromDays(int64_t z, int* year, int* month, int* day) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp < 10 ? mp + 3 : mp - 9;
  *year = static_cast<int>(static_cast<int64_t>(yoe) + era * 400 + (m <= 2));
  *month = static_cast<int>(m);
  *day = static_cast<int>(d);
}

bool ParseTimeOrdered(std::string_view text, TimeFormat format, DateOrder order,
                      int default_year, ParsedTime* out) {
  const char* p = text.data();
  const char* end = p + text.size();
  switch (format) {
    case TimeFormat::kIso8601:
      return ParseIso(p, end, out);
    case TimeFormat::kRfc3164:
      return ParseRfc3164(p, end, default_year, out);
    case TimeFormat::kClf:
      return ParseClf(p, end, out);
    case TimeFormat::kEpochSeconds:
    case TimeFormat::kEpochMillis:
    case TimeFormat::kEpochMicros:
    case TimeFormat::kEpochNanos:
    case TimeFormat::kEpochAuto:
      return ParseEpoch(p, end, format, out);
    case TimeFormat::kAuto:
      // The fixed formats first: they are the fast paths for logs.
      if (text.size() >= 19 && IsDigit(p[0]) && p[4] == '-' &&
          ParseIso(p, end, out)) {
        return true;
      }
      if (text.size() >= 15 && !IsDigit(p[0]) &&
          ParseRfc3164(p, end, default_year, out)) {
        return true;
      }
      if (text.size() >= 20 && p[2] == '/' && ParseClf(p, end, out)) {
        return true;
      }
      if (ParseAnyTime(text, order, default_year, out)) return true;
      {
        // A number followed by a date or time separator is a broken date
        // ("2024-13-01"), not an epoch.
        const char* q = p;
        while (q < end && IsDigit(*q)) ++q;
        if (q > p && q < end && (*q == '-' || *q == '/' || *q == ':')) {
          return false;
        }
      }
      return ParseEpoch(p, end, TimeFormat::kEpochAuto, out);
  }
  return false;
}

}  // namespace internal

bool ParseAnyTime(std::string_view text, DateOrder order, int default_year,
                  ParsedTime* out) {
  const char* const start = text.data();
  const char* const end = start + text.size();
  const char* p = start;
  using internal::ParseMonthName;
  using internal::SkipBlanks;

  // An optional weekday: "Mon, 03 Jul 2023", "Monday 3 July 2023".
  if (p < end && internal::IsAlpha(*p)) {
    const char* q = p;
    if (internal::SkipWeekdayName(q, end)) {
      if (q < end && *q == ',') ++q;
      SkipBlanks(q, end);
      p = q;
    }
  }

  int y = -1;
  int m = 0;
  int d = 0;
  if (p < end && IsDigit(*p)) {
    int n1d = 0;
    const int n1 = internal::Digits(p, end, 1, 4, &n1d);
    if (n1 < 0 || n1d == 3 || p >= end) return false;
    const char s1 = *p;
    if (n1d == 4) {
      // Year first: 2023-07-03, 2023/7/3, 2023.07.03, 2023-Jul-03.
      if (s1 != '-' && s1 != '/' && s1 != '.') return false;
      ++p;
      y = n1;
      if (p < end && IsDigit(*p)) {
        m = internal::Digits(p, end, 1, 2, nullptr);
      } else {
        m = ParseMonthName(p, end);
      }
      if (m <= 0 || p >= end || *p != s1) return false;
      ++p;
      d = internal::Digits(p, end, 1, 2, nullptr);
    } else if (s1 == '/' || s1 == '-' || s1 == '.') {
      ++p;
      if (p < end && internal::IsAlpha(*p)) {
        // 03-Jul-2023, 3/Jul/23.
        d = n1;
        m = ParseMonthName(p, end);
        if (m == 0 || p >= end || *p != s1) return false;
        ++p;
        y = internal::Year(p, end);
        if (y < 0) return false;
      } else {
        const int n2 = internal::Digits(p, end, 1, 2, nullptr);
        if (n2 < 0 || p >= end || *p != s1) return false;
        ++p;
        if (order == DateOrder::kYearMonthDay) {
          if (n1d != 2) return false;
          y = n1 < 70 ? 2000 + n1 : 1900 + n1;
          m = n2;
          d = internal::Digits(p, end, 1, 2, nullptr);
        } else {
          y = internal::Year(p, end);
          if (y < 0) return false;
          if (order == DateOrder::kDayMonthYear) {
            d = n1;
            m = n2;
          } else if (order == DateOrder::kMonthDayYear) {
            m = n1;
            d = n2;
          } else if (n1 > 12 && n2 <= 12) {
            d = n1;
            m = n2;
          } else if (n2 > 12 && n1 <= 12) {
            m = n1;
            d = n2;
          } else if (n1 == n2) {
            d = m = n1;
          } else {
            return false;  // "3/07/2023": day or month first? Not guessed.
          }
        }
      }
    } else {
      // A day, then a month name: "3 July 2023", "3rd Jul, 2023".
      d = n1;
      internal::SkipOrdinal(p, end);
      SkipBlanks(p, end);
      m = ParseMonthName(p, end);
      if (m == 0) return false;
      y = internal::OptionalYear(p, end);
      if (y == -2) return false;
    }
  } else if (p < end && internal::IsAlpha(*p)) {
    // A month name, then a day: "Jul 3, 2023", "July 03 2023 10:53".
    m = ParseMonthName(p, end);
    if (m == 0) return false;
    if (p < end && (*p == '-' || *p == '/')) ++p;
    SkipBlanks(p, end);
    d = internal::Digits(p, end, 1, 2, nullptr);
    if (d < 0) return false;
    internal::SkipOrdinal(p, end);
    y = internal::OptionalYear(p, end);
    if (y == -2) return false;
  } else {
    return false;
  }

  uint16_t flags = kTimeNone;
  if (y == -1) {
    y = default_year;
    flags |= kTimeYearInferred;
  }
  if (y < 0 || m < 1 || m > 12 || d < 1 || d > internal::DaysInMonth(y, m)) {
    return false;
  }

  // An optional time: "T10:53", " 10:53:07.25", ", 4:05 PM".
  int h = 0;
  int mi = 0;
  int s = 0;
  int64_t ns = 0;
  {
    const char* q = p;
    if (q < end && (*q == 'T' || *q == 't')) {
      ++q;
    } else {
      if (q < end && *q == ',') ++q;
      SkipBlanks(q, end);
    }
    if (q > p && q < end && IsDigit(*q)) {
      const int hh = internal::Digits(q, end, 1, 2, nullptr);
      if (hh >= 0 && q < end && *q == ':') {
        ++q;
        const int mm = internal::Digits(q, end, 2, 2, nullptr);
        if (mm >= 0) {
          int ss = 0;
          if (q + 1 < end && *q == ':' && IsDigit(q[1])) {
            ++q;
            ss = internal::Digits(q, end, 2, 2, nullptr);
            if (ss >= 0) q += Fraction(q, end, &ns);
          }
          const char* a = q;
          SkipBlanks(a, end);
          const int mer = internal::ParseMeridiem(a, end);
          int hour = hh;
          bool ok = ss >= 0 && ValidClock(hh, mm, ss);
          if (mer != 0) {
            ok = ok && hh >= 1 && hh <= 12;
            hour = hh % 12 + (mer == 2 ? 12 : 0);
            q = a;
          }
          if (ok) {
            h = hour;
            mi = mm;
            s = ss;
            p = q;
          } else {
            ns = 0;
          }
        }
      }
    }
  }

  // An optional zone: "Z", "+02:00", " +0200", " UTC", " GMT+2".
  int offset = 0;
  {
    size_t z = Zone(p, end, &offset);
    if (z == 0 && p + 1 < end && *p == ' ') {
      z = Zone(p + 1, end, &offset);
      if (z != 0) ++z;
    }
    if (z == 0) {
      const char* q = p;
      SkipBlanks(q, end);
      if (end - q >= 3) {
        const uint32_t key = (uint32_t{Lower(q[0])} << 16) |
                             (uint32_t{Lower(q[1])} << 8) | Lower(q[2]);
        if ((key == (('u' << 16) | ('t' << 8) | 'c') ||
             key == (('g' << 16) | ('m' << 8) | 't')) &&
            (q + 3 == end || !internal::IsAlpha(q[3]))) {
          q += 3;
          // "GMT+2", "UTC-03:30".
          offset = 0;
          if (q + 1 < end && (*q == '+' || *q == '-') && IsDigit(q[1])) {
            const int sign = *q == '-' ? -1 : 1;
            const char* r = q + 1;
            const int hh = internal::Digits(r, end, 1, 2, nullptr);
            int mm = 0;
            if (r + 2 < end && *r == ':' && IsDigit(r[1])) {
              ++r;
              mm = internal::Digits(r, end, 2, 2, nullptr);
            }
            if (hh >= 0 && hh <= 18 && mm >= 0 && mm < 60) {
              offset = sign * (hh * 3600 + mm * 60);
              q = r;
            }
          }
          z = static_cast<size_t>(q - p);
        }
      }
    }
    if (z != 0) {
      flags |= kTimeHasZone;
      p += z;
    }
  }

  const int64_t days = CachedDaysFromCivil(y, m, d);
  out->ns = (days * 86400 + h * 3600 + mi * 60 + s - offset) * kNsPerSec + ns;
  out->flags = flags;
  out->consumed = static_cast<size_t>(p - start);
  return true;
}

}  // namespace fbmp
