// Author: Ioannis Brant-Ioannidis

#include "fbmp/text_util.h"

#include <gtest/gtest.h>

#include <string>

namespace fbmp {
namespace {

constexpr int64_t kSec = 1'000'000'000;
// 2024-05-01T12:30:45Z
constexpr int64_t kBase = 1714566645;

int64_t Parse(std::string_view s, TimeFormat f, uint16_t* flags = nullptr,
              size_t* consumed = nullptr, int year = 2024) {
  ParsedTime t;
  if (!ParseTime(s, f, year, &t)) return -1;
  if (flags != nullptr) *flags = t.flags;
  if (consumed != nullptr) *consumed = t.consumed;
  return t.ns;
}

TEST(TimeTest, DaysFromCivil) {
  EXPECT_EQ(DaysFromCivil(1970, 1, 1), 0);
  EXPECT_EQ(DaysFromCivil(2000, 3, 1), 11017);
  EXPECT_EQ(DaysFromCivil(1969, 12, 31), -1);
  EXPECT_EQ(DaysFromCivil(2024, 2, 29) + 1, DaysFromCivil(2024, 3, 1));
}

TEST(TimeTest, Iso8601Variants) {
  uint16_t flags = 0;
  size_t used = 0;
  EXPECT_EQ(Parse("2024-05-01T12:30:45Z", TimeFormat::kIso8601, &flags, &used),
            kBase * kSec);
  EXPECT_TRUE(flags & kTimeHasZone);
  EXPECT_EQ(used, 20u);
  EXPECT_EQ(Parse("2024-05-01 12:30:45", TimeFormat::kIso8601, &flags),
            kBase * kSec);
  EXPECT_FALSE(flags & kTimeHasZone);
  EXPECT_EQ(Parse("2024-05-01T12:30:45.123Z", TimeFormat::kIso8601),
            kBase * kSec + 123'000'000);
  EXPECT_EQ(Parse("2024-05-01T12:30:45,123456789Z", TimeFormat::kIso8601),
            kBase * kSec + 123'456'789);
  EXPECT_EQ(Parse("2024-05-01T12:30:45.1234567891Z", TimeFormat::kIso8601),
            kBase * kSec + 123'456'789);
  EXPECT_EQ(Parse("2024-05-01T14:30:45+02:00", TimeFormat::kIso8601),
            kBase * kSec);
  EXPECT_EQ(Parse("2024-05-01T14:30:45+0200", TimeFormat::kIso8601),
            kBase * kSec);
  EXPECT_EQ(Parse("2024-05-01T10:30:45-02", TimeFormat::kIso8601),
            kBase * kSec);
  EXPECT_EQ(Parse("2024-05-01 14:30:45 +02:00 rest", TimeFormat::kIso8601,
                  &flags, &used),
            kBase * kSec);
  EXPECT_EQ(used, 26u);
  EXPECT_EQ(Parse("2024-13-01T12:30:45Z", TimeFormat::kIso8601), -1);
  EXPECT_EQ(Parse("2024-05-01X12:30:45Z", TimeFormat::kIso8601), -1);
  EXPECT_EQ(Parse("2024-05-01T25:30:45Z", TimeFormat::kIso8601), -1);
  EXPECT_EQ(Parse("2024-05-01", TimeFormat::kIso8601), -1);
}

TEST(TimeTest, DateMemoDoesNotLeakBetweenDates) {
  EXPECT_EQ(Parse("2024-05-01T00:00:00Z", TimeFormat::kIso8601),
            DaysFromCivil(2024, 5, 1) * 86400 * kSec);
  EXPECT_EQ(Parse("2024-05-02T00:00:00Z", TimeFormat::kIso8601),
            DaysFromCivil(2024, 5, 2) * 86400 * kSec);
  EXPECT_EQ(Parse("2024-05-01T00:00:00Z", TimeFormat::kIso8601),
            DaysFromCivil(2024, 5, 1) * 86400 * kSec);
}

TEST(TimeTest, Rfc3164AndClf) {
  uint16_t flags = 0;
  EXPECT_EQ(Parse("May  1 12:30:45 host", TimeFormat::kRfc3164, &flags),
            kBase * kSec);
  EXPECT_TRUE(flags & kTimeYearInferred);
  EXPECT_EQ(Parse("May 01 12:30:45", TimeFormat::kRfc3164), kBase * kSec);
  EXPECT_EQ(Parse("Mar  1 00:00:00", TimeFormat::kRfc3164),
            DaysFromCivil(2024, 3, 1) * 86400 * kSec);
  EXPECT_EQ(Parse("Foo  1 12:30:45", TimeFormat::kRfc3164), -1);
  EXPECT_EQ(Parse("01/May/2024:14:30:45 +0200", TimeFormat::kClf, &flags),
            kBase * kSec);
  EXPECT_TRUE(flags & kTimeHasZone);
}

TEST(TimeTest, Epochs) {
  EXPECT_EQ(Parse("1714566645", TimeFormat::kEpochSeconds), kBase * kSec);
  EXPECT_EQ(Parse("1714566645.5", TimeFormat::kEpochSeconds),
            kBase * kSec + 500'000'000);
  EXPECT_EQ(Parse("1714566645123", TimeFormat::kEpochMillis),
            kBase * kSec + 123'000'000);
  EXPECT_EQ(Parse("1714566645123", TimeFormat::kEpochAuto),
            kBase * kSec + 123'000'000);
  EXPECT_EQ(Parse("1714566645123456", TimeFormat::kEpochAuto),
            kBase * kSec + 123'456'000);
  EXPECT_EQ(Parse("1714566645123456789", TimeFormat::kEpochAuto),
            kBase * kSec + 123'456'789);
  EXPECT_EQ(Parse("99999999999999999999999", TimeFormat::kEpochAuto), -1);
  EXPECT_EQ(Parse("abc", TimeFormat::kEpochAuto), -1);
}

TEST(TimeTest, Auto) {
  EXPECT_EQ(Parse("2024-05-01T12:30:45Z", TimeFormat::kAuto), kBase * kSec);
  EXPECT_EQ(Parse("May  1 12:30:45", TimeFormat::kAuto), kBase * kSec);
  EXPECT_EQ(Parse("01/May/2024:12:30:45", TimeFormat::kAuto), kBase * kSec);
  EXPECT_EQ(Parse("1714566645", TimeFormat::kAuto), kBase * kSec);
}

TEST(NumberTest, ParseUint64) {
  uint64_t v = 0;
  size_t used = 0;
  EXPECT_TRUE(ParseUint64("12345678901234x", &v, &used));
  EXPECT_EQ(v, 12345678901234u);
  EXPECT_EQ(used, 14u);
  EXPECT_TRUE(ParseUint64("18446744073709551615", &v, &used));
  EXPECT_EQ(v, UINT64_MAX);
  EXPECT_FALSE(ParseUint64("18446744073709551616", &v, &used));
  EXPECT_FALSE(ParseUint64("x1", &v, &used));
}

}  // namespace
}  // namespace fbmp
