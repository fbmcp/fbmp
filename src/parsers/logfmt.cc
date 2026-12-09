// Author: Ioannis Brant-Ioannidis

// "logfmt": key=value pairs separated by spaces.
//
//   ts=2024-05-01T12:30:45Z level=warn msg="disk almost full" free=1.2GB
//
// A time key fills the timestamp; every other key becomes an attribute
// with its key as written. A quoted value with escapes is unescaped into the
// batch's own buffer; every other value points straight into the input.

#include <string>

#include "fbmp/parsers.h"
#include "fbmp/text_util.h"
#include "src/parsers/builtin.h"
#include "src/parsers/keymap.h"

namespace fbmp {

namespace {

using internal::Slot;

// Byte classes for the scanner: one table lookup per byte.
struct Classes {
  bool stop_key[256] = {};    // ' ', '=', '\t'.
  bool stop_value[256] = {};  // ' ', '\t'.
  constexpr Classes() {
    stop_key[' '] = stop_key['='] = stop_key['\t'] = true;
    stop_value[' '] = stop_value['\t'] = true;
  }
};
constexpr Classes kClasses;

std::string Unescape(std::string_view v) {
  std::string out;
  out.reserve(v.size());
  for (size_t i = 0; i < v.size(); ++i) {
    char c = v[i];
    if (c == '\\' && i + 1 < v.size()) {
      c = v[++i];
      if (c == 'n') {
        c = '\n';
      } else if (c == 't') {
        c = '\t';
      } else if (c == 'r') {
        c = '\r';
      }
    }
    out.push_back(c);
  }
  return out;
}

class LogfmtParser final : public LineParser<LogfmtParser> {
 public:
  LogfmtParser(const JsonlOptions& keys, TimeReader time)
      : keys_(keys), time_(std::move(time)) {}

  std::string_view name() const override { return "logfmt"; }

  bool ParseRecord(const RecordText& r, const Block& b,
                   RecordSink& sink) const {
    const unsigned char* p =
        reinterpret_cast<const unsigned char*>(r.first_line.data());
    const unsigned char* end = p + r.first_line.size();
    int pairs = 0;
    while (p < end) {
      while (p < end && kClasses.stop_value[*p]) ++p;
      if (p >= end) break;
      const unsigned char* k = p;
      while (p < end && !kClasses.stop_key[*p]) ++p;
      const std::string_view key(reinterpret_cast<const char*>(k),
                                 static_cast<size_t>(p - k));
      std::string_view value;
      bool escaped = false;
      if (p < end && *p == '=') {
        ++p;
        if (p < end && *p == '"') {
          const unsigned char* v = ++p;
          while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
              escaped = true;
              ++p;
            }
            ++p;
          }
          value = std::string_view(reinterpret_cast<const char*>(v),
                                   static_cast<size_t>(p - v));
          if (p < end) ++p;  // Closing quote.
        } else {
          const unsigned char* v = p;
          while (p < end && !kClasses.stop_value[*p]) ++p;
          value = std::string_view(reinterpret_cast<const char*>(v),
                                   static_cast<size_t>(p - v));
        }
        ++pairs;
      } else if (key.empty()) {
        ++p;  // A stray '='.
        continue;
      }
      Put(key, value, escaped, b, sink);
    }
    return pairs > 0;
  }

 private:
  void Put(std::string_view key, std::string_view value, bool escaped,
           const Block& b, RecordSink& sink) const {
    const Slot slot = keys_.Find(key);
    switch (slot) {
      case Slot::kTime: {
        ParsedTime t;
        if (sink.wants_time() &&
            time_.Read(value, b.spec->default_year, &t)) {
          sink.SetTime(t.ns, t.flags);
        }
        return;
      }
      case Slot::kNone:
        if (!sink.wants_attributes()) return;
        if (escaped) {
          sink.AddAttributeOwned(key, false, Unescape(value), true);
        } else {
          sink.AddAttribute(key, value);
        }
        return;
    }
  }

  internal::KeyMap keys_;
  TimeReader time_;
};

}  // namespace

Result<std::unique_ptr<Parser>> MakeLogfmtParser(const JsonlOptions& keys) {
  Result<TimeReader> time = TimeReader::Make(keys.time);
  if (!time.ok()) return time.status();
  return std::unique_ptr<Parser>(new LogfmtParser(keys, std::move(*time)));
}

namespace internal {

Result<std::unique_ptr<Parser>> CreateLogfmtParser(const ParserConfig& c) {
  JsonlOptions keys;
  if (Status st = ApplyKeyConfig(c, &keys); !st.ok()) return st;
  return MakeLogfmtParser(keys);
}

}  // namespace internal

}  // namespace fbmp
