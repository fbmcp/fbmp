// Author: Ioannis Brant-Ioannidis

// Pieces of timestamp parsing shared by text_util.cc, time_reader.cc and
// time_zone.cc.

#ifndef FBMP_SRC_CORE_TIME_INTERNAL_H_
#define FBMP_SRC_CORE_TIME_INTERNAL_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "fbmp/text_util.h"
#include "fbmp/time_reader.h"

namespace fbmp::internal {

// ParseTime with a date order for the written dates that kAuto accepts.
bool ParseTimeOrdered(std::string_view text, TimeFormat format,
                      DateOrder order, int default_year, ParsedTime* out);

// A fraction after '.' or ',' at p: adds nanoseconds, returns bytes used.
size_t ParseFraction(const char* p, const char* end, int64_t* ns);
// 'Z', +hh, +hhmm or +hh:mm at p: sets the offset, returns bytes used.
size_t ParseZone(const char* p, const char* end, int* offset_sec);
// A month name (English, full or three letters, any case, "Sept") at p:
// 1-12 and advances p, or 0.
int ParseMonthName(const char*& p, const char* end);
// A weekday name (English, full or abbreviated) at p: true and advances p.
bool SkipWeekdayName(const char*& p, const char* end);
// "AM"/"PM"/"a.m."/"p.m." at p, not followed by a letter or digit:
// 1 for AM, 2 for PM and advances p, or 0.
int ParseMeridiem(const char*& p, const char* end);

// 1-31 days in a month of a proleptic Gregorian year.
int DaysInMonth(int year, int month);
// Year, month and day of a day count since 1970-01-01.
void CivilFromDays(int64_t days, int* year, int* month, int* day);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_CORE_TIME_INTERNAL_H_
