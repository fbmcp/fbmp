// Author: Ioannis Brant-Ioannidis

#include "fbmp/time_reader.h"

#include <gtest/gtest.h>

#include <string_view>

namespace fbmp {
namespace {

constexpr int64_t kSec = 1'000'000'000;

int64_t At(int y, unsigned mo, unsigned d, int h = 0, int mi = 0, int s = 0) {
  return (DaysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s) * kSec;
}

int64_t Any(std::string_view s, DateOrder order = DateOrder::kAuto,
            uint16_t* flags = nullptr, size_t* used = nullptr) {
  ParsedTime t;
  if (!ParseAnyTime(s, order, 2024, &t)) return -1;
  if (flags != nullptr) *flags = t.flags;
  if (used != nullptr) *used = t.consumed;
  return t.ns;
}

TEST(AnyTimeTest, NumericDates) {
  EXPECT_EQ(Any("2023-07-03"), At(2023, 7, 3));
  EXPECT_EQ(Any("2023/7/3 10:53"), At(2023, 7, 3, 10, 53));
  EXPECT_EQ(Any("2023.07.03 10:53:07"), At(2023, 7, 3, 10, 53, 7));
  EXPECT_EQ(Any("2023-07-03T10:53Z"), At(2023, 7, 3, 10, 53));
  EXPECT_EQ(Any("13/07/2023 10:53"), At(2023, 7, 13, 10, 53));
  EXPECT_EQ(Any("07/13/2023 4:05 PM"), At(2023, 7, 13, 16, 5));
  EXPECT_EQ(Any("12/12/2023"), At(2023, 12, 12));
  EXPECT_EQ(Any("31.12.99"), At(1999, 12, 31));
  EXPECT_EQ(Any("1-1-05 12:00 am"), At(2005, 1, 1, 0, 0));
}

TEST(AnyTimeTest, AmbiguousOrderIsRefusedUnlessGiven) {
  EXPECT_EQ(Any("3/07/2023 10:53"), -1);
  EXPECT_EQ(Any("3/07/2023 10:53", DateOrder::kDayMonthYear),
            At(2023, 7, 3, 10, 53));
  EXPECT_EQ(Any("3/07/2023 10:53", DateOrder::kMonthDayYear),
            At(2023, 3, 7, 10, 53));
  EXPECT_EQ(Any("23/07/03", DateOrder::kYearMonthDay), At(2023, 7, 3));
}

TEST(AnyTimeTest, MonthNames) {
  EXPECT_EQ(Any("03-Jul-2023 10:53:00"), At(2023, 7, 3, 10, 53));
  EXPECT_EQ(Any("3 July 2023"), At(2023, 7, 3));
  EXPECT_EQ(Any("3rd Sept, 2023"), At(2023, 9, 3));
  EXPECT_EQ(Any("Jul 3, 2023 10:53:00 +02:00"), At(2023, 7, 3, 8, 53));
  EXPECT_EQ(Any("Mon, 03 Jul 2023 10:53:00 GMT"), At(2023, 7, 3, 10, 53));
  EXPECT_EQ(Any("Monday 3 July 2023 9:00 p.m."), At(2023, 7, 3, 21, 0));
  uint16_t flags = 0;
  EXPECT_EQ(Any("Jul 3 10:53", DateOrder::kAuto, &flags),
            At(2024, 7, 3, 10, 53));
  EXPECT_TRUE(flags & kTimeYearInferred);
}

TEST(AnyTimeTest, ZonesAndFractions) {
  uint16_t flags = 0;
  EXPECT_EQ(Any("2023-07-03 10:53:07.25 UTC", DateOrder::kAuto, &flags),
            At(2023, 7, 3, 10, 53, 7) + 250'000'000);
  EXPECT_TRUE(flags & kTimeHasZone);
  EXPECT_EQ(Any("3 Jul 2023 10:53 GMT+2"), At(2023, 7, 3, 8, 53));
  EXPECT_EQ(Any("13/07/2023 10:53", DateOrder::kAuto, &flags),
            At(2023, 7, 13, 10, 53));
  EXPECT_FALSE(flags & kTimeHasZone);
}

TEST(AnyTimeTest, StopsWhereTheTimeEnds) {
  size_t used = 0;
  EXPECT_EQ(Any("13/07/2023 10:53 INFO started", DateOrder::kAuto, nullptr,
                &used),
            At(2023, 7, 13, 10, 53));
  EXPECT_EQ(used, 16u);
  EXPECT_EQ(Any("13/07/2023 PMS ready", DateOrder::kAuto, nullptr, &used),
            At(2023, 7, 13));
  EXPECT_EQ(used, 10u);
}

TEST(AnyTimeTest, RejectsWhatIsNotADate) {
  EXPECT_EQ(Any("1714566645"), -1);
  EXPECT_EQ(Any("10:53"), -1);
  EXPECT_EQ(Any("31/02/2023"), -1);
  EXPECT_EQ(Any("2023-13-01"), -1);
  EXPECT_EQ(Any("13/13/2023"), -1);
  EXPECT_EQ(Any("13/07/2023 13:00 PM"), At(2023, 7, 13));  // No such hour.
  EXPECT_EQ(Any("INFO started"), -1);
  EXPECT_EQ(Any("1.2.3"), -1);
}

TEST(AnyTimeTest, AutoFormatUsesIt) {
  ParsedTime t;
  ASSERT_TRUE(ParseTime("13/07/2023 10:53", TimeFormat::kAuto, 2024, &t));
  EXPECT_EQ(t.ns, At(2023, 7, 13, 10, 53));
  ASSERT_TRUE(ParseTime("2024-05-01", TimeFormat::kAuto, 2024, &t));
  EXPECT_EQ(t.ns, At(2024, 5, 1));
  EXPECT_FALSE(ParseTime("2024-13-01T12:30:45Z", TimeFormat::kAuto, 2024, &t));
  ASSERT_TRUE(ParseTime("-60", TimeFormat::kAuto, 2024, &t));
  EXPECT_EQ(t.ns, -60 * kSec);
}

TEST(TimeLayoutTest, Layouts) {
  auto parse = [](std::string_view layout, std::string_view text) {
    Result<TimeLayout> l = TimeLayout::Compile(layout);
    if (!l.ok()) return int64_t{-2};
    ParsedTime t;
    return l->Parse(text, 2024, &t) ? t.ns : int64_t{-1};
  };
  EXPECT_EQ(parse("%d/%m/%Y %H:%M", "3/07/2023 10:53"), At(2023, 7, 3, 10, 53));
  EXPECT_EQ(parse("%m/%d/%y %I:%M %p", "07/03/23 04:05 PM"),
            At(2023, 7, 3, 16, 5));
  EXPECT_EQ(parse("%a %b %e %T %Y", "Mon Jul  3 10:53:07 2023"),
            At(2023, 7, 3, 10, 53, 7));
  EXPECT_EQ(parse("%FT%T.%f%z", "2023-07-03T10:53:07.5+02:00"),
            At(2023, 7, 3, 8, 53, 7) + 500'000'000);
  EXPECT_EQ(parse("%Y%m%d", "20230703"), At(2023, 7, 3));
  EXPECT_EQ(parse("%s", "1688381580"), At(2023, 7, 3, 10, 53));
  EXPECT_EQ(parse("%d/%m/%Y", "31/02/2023"), -1);
  EXPECT_EQ(parse("%Q", "x"), -2);
  EXPECT_EQ(parse("%", "x"), -2);
}

TEST(TimeZoneTest, FixedOffsets) {
  for (std::string_view name : {"UTC", "Z", "GMT", "+00:00"}) {
    Result<TimeZone> z = TimeZone::Find(name);
    ASSERT_TRUE(z.ok()) << name;
    EXPECT_TRUE(z->utc()) << name;
  }
  Result<TimeZone> plus = TimeZone::Find("+10:00");
  ASSERT_TRUE(plus.ok());
  EXPECT_EQ(plus->LocalToUtc(At(2023, 7, 3, 10, 53)), At(2023, 7, 3, 0, 53));
  Result<TimeZone> minus = TimeZone::Find("-0330");
  ASSERT_TRUE(minus.ok());
  EXPECT_EQ(minus->OffsetAt(0), -(3 * 3600 + 30 * 60));
  Result<TimeZone> utc2 = TimeZone::Find("UTC+2");
  ASSERT_TRUE(utc2.ok());
  EXPECT_EQ(utc2->OffsetAt(0), 7200);
  EXPECT_FALSE(TimeZone::Find("+99:00").ok());
  EXPECT_FALSE(TimeZone::Find("../etc/passwd").ok());
  EXPECT_FALSE(TimeZone::Find("No/Such_Zone").ok());
}

// Named zones need the tz database; skipped where it is not installed.
TimeZone Named(std::string_view name) {
  Result<TimeZone> z = TimeZone::Find(name);
  return z.ok() ? *z : TimeZone();
}

TEST(TimeZoneTest, NamedZones) {
  const TimeZone lisbon = Named("Europe/Lisbon");
  if (lisbon.utc()) GTEST_SKIP() << "no tz database";
  // Summer (WEST, +1) and winter (WET, +0).
  EXPECT_EQ(lisbon.LocalToUtc(At(2025, 7, 3, 10, 53)), At(2025, 7, 3, 9, 53));
  EXPECT_EQ(lisbon.LocalToUtc(At(2026, 1, 15, 10, 0)), At(2026, 1, 15, 10, 0));
  // The skipped hour (01:00 -> 02:00) and the repeated one take the
  // earlier offset.
  EXPECT_EQ(lisbon.LocalToUtc(At(2026, 3, 29, 1, 30)), At(2026, 3, 29, 1, 30));
  EXPECT_EQ(lisbon.LocalToUtc(At(2025, 10, 26, 1, 30)),
            At(2025, 10, 26, 0, 30));
  // Past the file's last change: the POSIX rule in its footer.
  EXPECT_EQ(lisbon.LocalToUtc(At(2060, 7, 1, 12, 0)), At(2060, 7, 1, 11, 0));
  EXPECT_EQ(lisbon.LocalToUtc(At(2060, 12, 1, 12, 0)), At(2060, 12, 1, 12, 0));

  const TimeZone sydney = Named("Australia/Sydney");
  EXPECT_EQ(sydney.LocalToUtc(At(2023, 7, 3, 10, 53)), At(2023, 7, 3, 0, 53));
  EXPECT_EQ(sydney.LocalToUtc(At(2023, 12, 1, 10, 0)),
            At(2023, 11, 30, 23, 0));
  EXPECT_EQ(sydney.LocalToUtc(At(2060, 1, 1, 12, 0)), At(2060, 1, 1, 1, 0));

  const TimeZone ny = Named("America/New_York");
  EXPECT_EQ(ny.LocalToUtc(At(2024, 7, 4, 12, 0)), At(2024, 7, 4, 16, 0));
}

TEST(TimeReaderTest, OptionsTogether) {
  TimeOptions o;
  o.order = DateOrder::kDayMonthYear;
  o.zone = "+01:00";
  Result<TimeReader> r = TimeReader::Make(o);
  ASSERT_TRUE(r.ok());
  ParsedTime t;
  ASSERT_TRUE(r->Read("3/07/2023 10:53", 2024, &t));
  EXPECT_EQ(t.ns, At(2023, 7, 3, 9, 53));
  EXPECT_TRUE(t.flags & kTimeHasZone);
  // A time with its own zone keeps it.
  ASSERT_TRUE(r->Read("2023-07-03T10:53:00Z", 2024, &t));
  EXPECT_EQ(t.ns, At(2023, 7, 3, 10, 53));
  // Epochs are already UTC.
  ASSERT_TRUE(r->Read("1688381580", TimeFormat::kEpochAuto, 2024, &t));
  EXPECT_EQ(t.ns, At(2023, 7, 3, 10, 53));

  o.format = "%d/%m/%Y %H:%M";
  o.zone.clear();
  r = TimeReader::Make(o);
  ASSERT_TRUE(r.ok());
  ASSERT_TRUE(r->Read("3/07/2023 10:53", 2024, &t));
  EXPECT_EQ(t.ns, At(2023, 7, 3, 10, 53));

  o.format = "no_such_format";
  EXPECT_FALSE(TimeReader::Make(o).ok());
  o.format.clear();
  o.zone = "Nowhere/Never";
  EXPECT_FALSE(TimeReader::Make(o).ok());
}

TEST(TimeReaderTest, Names) {
  DateOrder order;
  EXPECT_TRUE(DateOrderFromName("dmy", &order));
  EXPECT_EQ(order, DateOrder::kDayMonthYear);
  EXPECT_FALSE(DateOrderFromName("dym", &order));
  TimeFormat f;
  EXPECT_TRUE(TimeFormatFromName("epoch_ms", &f));
  EXPECT_EQ(f, TimeFormat::kEpochMillis);
}

}  // namespace
}  // namespace fbmp
