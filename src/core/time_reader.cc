// Author: Ioannis Brant-Ioannidis

#include "fbmp/time_reader.h"

#include <vector>

#include "src/core/time_internal.h"

namespace fbmp {

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000;

bool IsDigit(char c) { return static_cast<unsigned char>(c - '0') < 10; }
bool IsBlank(char c) { return c == ' ' || c == '\t'; }

enum class Field : uint8_t {
  kLiteral,
  kSpace,
  kYear,      // %Y
  kYear2,     // %y
  kMonth,     // %m
  kDay,       // %d %e
  kHour,      // %H
  kHour12,    // %I
  kMeridiem,  // %p
  kMinute,    // %M
  kSecond,    // %S
  kFraction,  // %f
  kMonthName,
  kWeekdayName,
  kZone,      // %z
  kZoneName,  // %Z
  kEpoch,     // %s
};

struct Token {
  Field field = Field::kLiteral;
  char literal = 0;
};

// Up to `max` digits (at least `min`); -1 otherwise.
int64_t Number(const char*& p, const char* end, int min, int max) {
  int64_t v = 0;
  int n = 0;
  while (p < end && n < max && IsDigit(*p)) {
    v = v * 10 + (*p - '0');
    ++p;
    ++n;
  }
  return n < min ? -1 : v;
}

}  // namespace

struct TimeLayout::Impl {
  std::vector<Token> tokens;
};

Result<TimeLayout> TimeLayout::Compile(std::string_view layout) {
  auto impl = std::make_shared<Impl>();
  std::vector<Token>& t = impl->tokens;
  auto add = [&](Field f) { t.push_back({f, 0}); };
  for (size_t i = 0; i < layout.size(); ++i) {
    const char c = layout[i];
    if (IsBlank(c)) {
      while (i + 1 < layout.size() && IsBlank(layout[i + 1])) ++i;
      add(Field::kSpace);
      continue;
    }
    if (c != '%') {
      t.push_back({Field::kLiteral, c});
      continue;
    }
    if (++i == layout.size()) return Status(StatusCode::kInvalidArgument);
    switch (layout[i]) {
      case 'Y':
        add(Field::kYear);
        break;
      case 'y':
        add(Field::kYear2);
        break;
      case 'm':
        add(Field::kMonth);
        break;
      case 'd':
      case 'e':
        add(Field::kDay);
        break;
      case 'H':
        add(Field::kHour);
        break;
      case 'I':
        add(Field::kHour12);
        break;
      case 'p':
        add(Field::kMeridiem);
        break;
      case 'M':
        add(Field::kMinute);
        break;
      case 'S':
        add(Field::kSecond);
        break;
      case 'f':
        add(Field::kFraction);
        break;
      case 'b':
      case 'B':
      case 'h':
        add(Field::kMonthName);
        break;
      case 'a':
      case 'A':
        add(Field::kWeekdayName);
        break;
      case 'z':
        add(Field::kZone);
        break;
      case 'Z':
        add(Field::kZoneName);
        break;
      case 's':
        add(Field::kEpoch);
        break;
      case 'F':
        add(Field::kYear);
        t.push_back({Field::kLiteral, '-'});
        add(Field::kMonth);
        t.push_back({Field::kLiteral, '-'});
        add(Field::kDay);
        break;
      case 'T':
        add(Field::kHour);
        t.push_back({Field::kLiteral, ':'});
        add(Field::kMinute);
        t.push_back({Field::kLiteral, ':'});
        add(Field::kSecond);
        break;
      case 'D':
        add(Field::kMonth);
        t.push_back({Field::kLiteral, '/'});
        add(Field::kDay);
        t.push_back({Field::kLiteral, '/'});
        add(Field::kYear2);
        break;
      case '%':
        t.push_back({Field::kLiteral, '%'});
        break;
      default:
        return Status(StatusCode::kInvalidArgument);
    }
  }
  if (t.empty()) return Status(StatusCode::kInvalidArgument);
  TimeLayout out;
  out.impl_ = std::move(impl);
  return out;
}

bool TimeLayout::Parse(std::string_view text, int default_year,
                       ParsedTime* out) const {
  if (!impl_) return false;
  const char* const start = text.data();
  const char* const end = start + text.size();
  const char* p = start;
  int y = -1, m = 1, d = 1, h = 0, mi = 0, s = 0, mer = 0, offset = 0;
  int64_t ns = 0;
  int64_t epoch = -1;
  uint16_t flags = kTimeNone;
  for (const Token& tk : impl_->tokens) {
    switch (tk.field) {
      case Field::kLiteral:
        if (p >= end || *p != tk.literal) return false;
        ++p;
        break;
      case Field::kSpace:
        if (p >= end || !IsBlank(*p)) return false;
        while (p < end && IsBlank(*p)) ++p;
        break;
      case Field::kYear: {
        const int64_t v = Number(p, end, 1, 4);
        if (v < 0) return false;
        y = static_cast<int>(v);
        break;
      }
      case Field::kYear2: {
        const int64_t v = Number(p, end, 2, 2);
        if (v < 0) return false;
        y = v < 70 ? 2000 + static_cast<int>(v) : 1900 + static_cast<int>(v);
        break;
      }
      case Field::kMonth:
        m = static_cast<int>(Number(p, end, 1, 2));
        if (m < 0) return false;
        break;
      case Field::kDay:
        if (p < end && *p == ' ') ++p;  // %e: " 3".
        d = static_cast<int>(Number(p, end, 1, 2));
        if (d < 0) return false;
        break;
      case Field::kHour:
      case Field::kHour12:
        h = static_cast<int>(Number(p, end, 1, 2));
        if (h < 0) return false;
        break;
      case Field::kMeridiem:
        mer = internal::ParseMeridiem(p, end);
        if (mer == 0) return false;
        break;
      case Field::kMinute:
        mi = static_cast<int>(Number(p, end, 1, 2));
        if (mi < 0) return false;
        break;
      case Field::kSecond:
        s = static_cast<int>(Number(p, end, 1, 2));
        if (s < 0) return false;
        break;
      case Field::kFraction: {
        // The digits alone (the layout holds the '.' or ',').
        if (p >= end || !IsDigit(*p)) return false;
        int64_t scale = 100'000'000;
        for (; p < end && IsDigit(*p); ++p) {
          ns += (*p - '0') * scale;
          scale /= 10;
        }
        break;
      }
      case Field::kMonthName:
        m = internal::ParseMonthName(p, end);
        if (m == 0) return false;
        break;
      case Field::kWeekdayName:
        if (!internal::SkipWeekdayName(p, end)) return false;
        break;
      case Field::kZone: {
        const size_t z = internal::ParseZone(p, end, &offset);
        if (z == 0) return false;
        p += z;
        flags |= kTimeHasZone;
        break;
      }
      case Field::kZoneName: {
        if (p < end && (*p == 'Z' || *p == 'z')) {
          ++p;
        } else if (end - p >= 3 && ((std::string_view(p, 3) == "UTC") ||
                                    (std::string_view(p, 3) == "GMT"))) {
          p += 3;
        } else {
          return false;
        }
        offset = 0;
        flags |= kTimeHasZone;
        break;
      }
      case Field::kEpoch: {
        epoch = Number(p, end, 1, 12);
        if (epoch < 0) return false;
        break;
      }
    }
  }
  if (epoch >= 0) {
    out->ns = epoch * kNsPerSec + ns;
    out->flags = kTimeEpoch | kTimeHasZone;
    out->consumed = static_cast<size_t>(p - start);
    return true;
  }
  if (mer != 0) {
    if (h < 1 || h > 12) return false;
    h = h % 12 + (mer == 2 ? 12 : 0);
  }
  if (y < 0) {
    y = default_year;
    flags |= kTimeYearInferred;
  }
  if (m < 1 || m > 12 || d < 1 || d > internal::DaysInMonth(y, m) || h > 23 ||
      mi > 59 || s > 60) {
    return false;
  }
  const int64_t days =
      DaysFromCivil(y, static_cast<unsigned>(m), static_cast<unsigned>(d));
  out->ns = (days * 86400 + h * 3600 + mi * 60 + s - offset) * kNsPerSec + ns;
  out->flags = flags;
  out->consumed = static_cast<size_t>(p - start);
  return true;
}

bool TimeFormatFromName(std::string_view n, TimeFormat* out) {
  if (n.empty() || n == "auto") {
    *out = TimeFormat::kAuto;
  } else if (n == "iso8601" || n == "rfc3339") {
    *out = TimeFormat::kIso8601;
  } else if (n == "rfc3164" || n == "syslog") {
    *out = TimeFormat::kRfc3164;
  } else if (n == "clf") {
    *out = TimeFormat::kClf;
  } else if (n == "epoch") {
    *out = TimeFormat::kEpochSeconds;
  } else if (n == "epoch_ms") {
    *out = TimeFormat::kEpochMillis;
  } else if (n == "epoch_us") {
    *out = TimeFormat::kEpochMicros;
  } else if (n == "epoch_ns") {
    *out = TimeFormat::kEpochNanos;
  } else {
    return false;
  }
  return true;
}

bool DateOrderFromName(std::string_view n, DateOrder* out) {
  if (n.empty() || n == "auto") {
    *out = DateOrder::kAuto;
  } else if (n == "dmy") {
    *out = DateOrder::kDayMonthYear;
  } else if (n == "mdy") {
    *out = DateOrder::kMonthDayYear;
  } else if (n == "ymd") {
    *out = DateOrder::kYearMonthDay;
  } else {
    return false;
  }
  return true;
}

Result<TimeReader> TimeReader::Make(const TimeOptions& o) {
  return Make(o, {});
}

Result<TimeReader> TimeReader::Make(const TimeOptions& o,
                                    std::string_view format) {
  TimeReader r;
  r.order_ = o.order;
  const std::string_view f =
      format.empty() ? std::string_view(o.format) : format;
  if (f.find('%') != std::string_view::npos) {
    Result<TimeLayout> layout = TimeLayout::Compile(f);
    if (!layout.ok()) return layout.status();
    r.layout_ = std::make_shared<const TimeLayout>(std::move(*layout));
  } else if (!TimeFormatFromName(f, &r.format_)) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (!o.zone.empty()) {
    Result<TimeZone> zone = TimeZone::Find(o.zone);
    if (!zone.ok()) return zone.status();
    if (!zone->utc()) r.zone_ = std::make_shared<const TimeZone>(*zone);
  }
  return r;
}

bool TimeReader::Read(std::string_view text, int default_year,
                      ParsedTime* out) const {
  if (layout_) return Zone(layout_->Parse(text, default_year, out), out);
  return Zone(
      internal::ParseTimeOrdered(text, format_, order_, default_year, out),
      out);
}

bool TimeReader::Read(std::string_view text, TimeFormat format,
                      int default_year, ParsedTime* out) const {
  return Zone(
      internal::ParseTimeOrdered(text, format, order_, default_year, out), out);
}

bool TimeReader::Zone(bool ok, ParsedTime* out) const {
  if (!ok) return false;
  if (zone_ && (out->flags & (kTimeHasZone | kTimeEpoch)) == 0) {
    out->ns = zone_->LocalToUtc(out->ns);
    out->flags |= kTimeHasZone;
  }
  return true;
}

}  // namespace fbmp
