// Author: Ioannis Brant-Ioannidis

// "syslog": RFC 5424 and RFC 3164 (BSD) messages, detected per line.
//
//   <34>1 2003-10-11T22:14:15.003Z host app 1234 ID47 [x@1 k="v"] message
//   <34>Oct 11 22:14:15 host app[1234]: message
//
// Attributes: pri, hostname, app_name, procid, msgid, sd_id and the
// structured-data parameters, msg (see fbmp/parsers.h). Values point into
// the input, except unescaped structured-data values.

#include <cstring>

#include "fbmp/parsers.h"
#include "fbmp/text_util.h"
#include "src/parsers/builtin.h"

namespace fbmp {

namespace {

bool IsDigit(char c) { return static_cast<unsigned char>(c - '0') < 10; }

class SyslogParser final : public LineParser<SyslogParser> {
 public:
  explicit SyslogParser(const SyslogOptions& o) : year_(o.year) {}

  std::string_view name() const override { return "syslog"; }

  bool ParseRecord(const RecordText& r, const Block& b,
                   RecordSink& sink) const {
    const char* p = r.first_line.data();
    const char* end = p + r.first_line.size();
    // PRI.
    if (p < end && *p == '<') {
      const char* q = p + 1;
      int pri = 0;
      int digits = 0;
      while (q < end && IsDigit(*q) && digits < 3) {
        pri = pri * 10 + (*q - '0');
        ++q;
        ++digits;
      }
      if (q >= end || *q != '>' || digits == 0 || pri > 191) return false;
      Put(sink, "pri", std::string_view(p + 1, static_cast<size_t>(digits)));
      p = q + 1;
    }
    // RFC 5424: VERSION SP.
    if (p + 1 < end && IsDigit(p[0]) &&
        (p[1] == ' ' || (p + 2 < end && IsDigit(p[1]) && p[2] == ' '))) {
      return Parse5424(p, end, sink);
    }
    return Parse3164(p, end, b.spec->default_year, sink);
  }

 private:
  // Next space-separated token; "-" means empty.
  static std::string_view Token(const char*& p, const char* end) {
    const char* b = p;
    while (p < end && *p != ' ') ++p;
    std::string_view t(b, static_cast<size_t>(p - b));
    if (p < end) ++p;
    return t == "-" ? std::string_view() : t;
  }

  // Adds an attribute with a fixed key, if the value is not empty.
  static void Put(RecordSink& sink, std::string_view key, std::string_view v) {
    if (!v.empty() && sink.wants_attributes()) {
      sink.AddAttributeFixedKey(key, v, false);
    }
  }

  static bool Parse5424(const char* p, const char* end, RecordSink& sink) {
    Token(p, end);  // Version.
    const std::string_view ts = Token(p, end);
    if (!ts.empty() && sink.wants_time()) {
      ParsedTime t;
      if (!ParseTime(ts, TimeFormat::kIso8601, 1970, &t)) return false;
      sink.SetTime(t.ns, t.flags);
    }
    Put(sink, "hostname", Token(p, end));
    Put(sink, "app_name", Token(p, end));
    Put(sink, "procid", Token(p, end));
    Put(sink, "msgid", Token(p, end));
    // Structured data: "-" or one or more [id k="v" ...].
    if (p < end && *p == '-') {
      ++p;
    } else {
      while (p < end && *p == '[') {
        ++p;
        const char* id = p;
        while (p < end && *p != ' ' && *p != ']') ++p;
        const std::string_view sd_id(id, static_cast<size_t>(p - id));
        Put(sink, "sd_id", sd_id);
        while (p < end && *p == ' ') {
          ++p;
          const char* k = p;
          while (p < end && *p != '=' && *p != ']') ++p;
          if (p >= end || *p != '=') return false;
          const std::string_view key(k, static_cast<size_t>(p - k));
          ++p;
          if (p >= end || *p != '"') return false;
          ++p;
          const char* v = p;
          bool escaped = false;
          while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
              escaped = true;
              ++p;
            }
            ++p;
          }
          if (p >= end) return false;
          const std::string_view value(v, static_cast<size_t>(p - v));
          ++p;
          if (sink.wants_attributes()) {
            if (escaped) {
              std::string un;
              for (size_t i = 0; i < value.size(); ++i) {
                if (value[i] == '\\' && i + 1 < value.size()) ++i;
                un.push_back(value[i]);
              }
              sink.AddAttributeOwned(key, false, un, true);
            } else {
              sink.AddAttribute(key, value);
            }
          }
        }
        if (p >= end || *p != ']') return false;
        ++p;
      }
    }
    if (p < end && *p == ' ') ++p;
    // A UTF-8 BOM may start MSG.
    if (end - p >= 3 && std::memcmp(p, "\xEF\xBB\xBF", 3) == 0) p += 3;
    Put(sink, "msg", std::string_view(p, static_cast<size_t>(end - p)));
    return true;
  }

  bool Parse3164(const char* p, const char* end, int default_year,
                 RecordSink& sink) const {
    ParsedTime t;
    const std::string_view rest(p, static_cast<size_t>(end - p));
    const int year = year_ != 0 ? year_ : default_year;
    bool ok = false;
    if (!rest.empty() && IsDigit(rest[0])) {
      ok = ParseTime(rest, TimeFormat::kIso8601, year, &t);
    } else {
      ok = ParseTime(rest, TimeFormat::kRfc3164, year, &t);
    }
    if (!ok) return false;
    if (sink.wants_time()) sink.SetTime(t.ns, t.flags);
    p += t.consumed;
    while (p < end && *p == ' ') ++p;
    // HOSTNAME.
    const char* h = p;
    while (p < end && *p != ' ') ++p;
    Put(sink, "hostname", std::string_view(h, static_cast<size_t>(p - h)));
    while (p < end && *p == ' ') ++p;
    // TAG[pid]: MSG. Without a ':' the whole rest is the message.
    const char* tag = p;
    while (p < end && *p != ':' && *p != '[' && *p != ' ') ++p;
    const char* tag_end = p;
    const char* pid = nullptr;
    const char* pid_end = nullptr;
    if (p < end && *p == '[') {
      pid = p + 1;
      while (p < end && *p != ']') ++p;
      pid_end = p;
      if (p < end) ++p;
    }
    if (p < end && *p == ':') {
      Put(sink, "app_name",
          std::string_view(tag, static_cast<size_t>(tag_end - tag)));
      if (pid != nullptr) {
        Put(sink, "procid",
            std::string_view(pid, static_cast<size_t>(pid_end - pid)));
      }
      ++p;
      if (p < end && *p == ' ') ++p;
    } else {
      p = tag;
    }
    Put(sink, "msg", std::string_view(p, static_cast<size_t>(end - p)));
    return true;
  }

  int year_;
};

}  // namespace

Result<std::unique_ptr<Parser>> MakeSyslogParser(const SyslogOptions& o) {
  return std::unique_ptr<Parser>(new SyslogParser(o));
}

namespace internal {

Result<std::unique_ptr<Parser>> CreateSyslogParser(const ParserConfig& c) {
  SyslogOptions o;
  const std::string_view y = ConfigValue(c, "year");
  if (!y.empty()) {
    uint64_t v = 0;
    size_t used = 0;
    if (!ParseUint64(y, &v, &used) || used != y.size() || v > 9999) {
      return Status(StatusCode::kInvalidArgument);
    }
    o.year = static_cast<int>(v);
  }
  return MakeSyslogParser(o);
}

}  // namespace internal

}  // namespace fbmp
