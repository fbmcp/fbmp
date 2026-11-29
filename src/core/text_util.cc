// Author: Ioannis Brant-Ioannidis

#include "fbmp/text_util.h"

#include <cstring>

#include "src/core/compiler.h"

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
    const int64_t ms =
        (q[0] - '0') * 100 + (q[1] - '0') * 10 + (q[2] - '0');
    if (end - q == 3 || !IsDigit(q[3])) {
      *ns += ms * 1'000'000;
      return 4;
    }
    if (end - q >= 6 && IsDigit(q[3]) && IsDigit(q[4]) && IsDigit(q[5]) &&
        (end - q == 6 || !IsDigit(q[6]))) {
      const int64_t us =
          (q[3] - '0') * 100 + (q[4] - '0') * 10 + (q[5] - '0');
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
      if (text.size() >= 19 && IsDigit(p[0]) && p[4] == '-') {
        return ParseIso(p, end, out);
      }
      if (text.size() >= 15 && !IsDigit(p[0])) {
        return ParseRfc3164(p, end, default_year, out);
      }
      if (text.size() >= 20 && p[2] == '/') return ParseClf(p, end, out);
      return ParseEpoch(p, end, TimeFormat::kEpochAuto, out);
  }
  return false;
}

}  // namespace fbmp
