// Author: Ioannis Brant-Ioannidis

// Fast text helpers shared by the built-in parsers and open to parser
// authors: timestamps and numbers.

#ifndef FBMP_INCLUDE_FBMP_TEXT_UTIL_H_
#define FBMP_INCLUDE_FBMP_TEXT_UTIL_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "fbmp/export.h"
#include "fbmp/record.h"

namespace fbmp {

enum class TimeFormat : uint8_t {
  // "2024-05-01T12:30:45.123456Z", "2024-05-01 12:30:45,123 +02:00",
  // "2024-05-01T12:30:45+0200", "20240501T123045Z" is not accepted.
  // Fraction: '.' or ',' and 1-9 digits. Zone: 'Z', +hh, +hhmm, +hh:mm,
  // or none (then UTC is assumed and kTimeHasZone is not set).
  kIso8601,
  // "May  1 12:30:45" (RFC 3164 syslog); the year comes from the caller.
  kRfc3164,
  // "01/May/2024:12:30:45 +0200" (Apache / NCSA common log format).
  kClf,
  // Seconds, milliseconds, microseconds or nanoseconds since 1970, with an
  // optional fraction for seconds ("1714566645.123").
  kEpochSeconds,
  kEpochMillis,
  kEpochMicros,
  kEpochNanos,
  // An integer epoch whose unit is guessed from its size: < 1e11 seconds,
  // < 1e14 milliseconds, < 1e17 microseconds, else nanoseconds.
  kEpochAuto,
  // Try ISO 8601, then RFC 3164, then CLF, then kEpochAuto.
  kAuto,
};

struct ParsedTime {
  int64_t ns = 0;
  uint16_t flags = kTimeNone;  // TimeFlags, without kTimePresent.
  size_t consumed = 0;         // Bytes of the input that were used.
};

// Parses a timestamp at the start of `text`. Text after it is ignored
// (see `consumed`). Returns false if there is no valid timestamp.
FBMP_API bool ParseTime(std::string_view text, TimeFormat format,
                        int default_year, ParsedTime* out);

// Days since 1970-01-01 for a proleptic Gregorian date.
constexpr int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

// Parses a run of ASCII digits; false if none or on overflow.
FBMP_API bool ParseUint64(std::string_view text, uint64_t* out,
                          size_t* consumed);

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_TEXT_UTIL_H_
