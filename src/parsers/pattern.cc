// Author: Ioannis Brant-Ioannidis

// "pattern": lines described by a template such as
//   "%{ts:iso8601} [%{level}] %{thread} %{logger}: %{msg}"
//
// %{ts} is the timestamp; every other named field is an attribute with
// that name as its key. The template is compiled once into a short list of
// steps: match a literal, skip spaces, read a timestamp, read a field up to the
// next literal. There is no backtracking: each step runs once per line.

#include <cstring>
#include <string>
#include <vector>

#include "fbmp/parsers.h"
#include "fbmp/text_util.h"
#include "src/parsers/builtin.h"
#include "src/parsers/keymap.h"

namespace fbmp {

namespace {

struct Step {
  enum class Kind : uint8_t { kLiteral, kSpace, kTime, kField };
  Kind kind = Kind::kLiteral;
  std::string literal;                  // kLiteral.
  TimeFormat time = TimeFormat::kAuto;  // kTime.
  std::string attr;                     // kField: the attribute key.
  bool skip = false;                    // kField: %{_}, not kept.
  // How a kField ends: at the next literal, at a space, or at line end.
  enum class Until : uint8_t { kLiteral, kChar, kSpace, kEnd };
  Until until = Until::kEnd;
  std::string until_literal;
  char until_char = '\0';
};

bool IsSpace(char c) { return c == ' ' || c == '\t'; }

class PatternParser final : public LineParser<PatternParser> {
 public:
  static Result<std::unique_ptr<Parser>> Create(const PatternOptions& o);

  std::string_view name() const override { return "pattern"; }
  ParserCaps caps() const override {
    ParserCaps c;
    c.multiline = multiline_;
    return c;
  }

  bool IsStart(std::string_view line) const {
    if (steps_.empty()) return true;
    const Step& s = steps_[0];
    if (s.kind == Step::Kind::kTime) {
      ParsedTime t;
      return ParseTime(line, s.time, 2000, &t);
    }
    if (s.kind == Step::Kind::kLiteral) {
      if (line.size() < s.literal.size() ||
          std::memcmp(line.data(), s.literal.data(), s.literal.size()) != 0) {
        return false;
      }
      if (steps_.size() > 1 && steps_[1].kind == Step::Kind::kTime) {
        ParsedTime t;
        return ParseTime(line.substr(s.literal.size()), steps_[1].time, 2000,
                         &t);
      }
      if (steps_.size() == 1) return true;
    }
    return Run(line, nullptr, 0);
  }

  // A field between two literals: a record whose field equals `value` has
  // the literals right around it, since a field ends at the first match of
  // the literal after it.
  std::string RequiredContext(std::string_view attr,
                              std::string_view value) const override {
    size_t at = steps_.size();
    for (size_t i = 0; i < steps_.size(); ++i) {
      const Step& s = steps_[i];
      if (s.kind != Step::Kind::kField || s.skip || s.attr != attr) continue;
      if (at != steps_.size()) return {};  // The key appears twice.
      at = i;
    }
    if (at == steps_.size()) return {};
    std::string out;
    if (at > 0 && steps_[at - 1].kind == Step::Kind::kLiteral) {
      out = steps_[at - 1].literal;
    }
    out.append(value);
    if (at + 1 < steps_.size() && steps_[at + 1].kind == Step::Kind::kLiteral) {
      if (value.find(steps_[at + 1].literal) != std::string_view::npos) {
        return {};  // Such a field would have ended inside the value.
      }
      out.append(steps_[at + 1].literal);
    }
    return out.size() > value.size() ? out : std::string{};
  }

  bool ParseRecord(const RecordText& r, const Block& b,
                   RecordSink& sink) const {
    return Run(r.raw, &sink, b.spec->default_year);
  }

 private:
  // Matches `input`; writes fields into `sink` when it is not null.
  bool Run(std::string_view line, RecordSink* sink, int year) const {
    const char* p = line.data();
    const char* end = p + line.size();
    for (const Step& s : steps_) {
      switch (s.kind) {
        case Step::Kind::kLiteral:
          if (static_cast<size_t>(end - p) < s.literal.size() ||
              std::memcmp(p, s.literal.data(), s.literal.size()) != 0) {
            return false;
          }
          p += s.literal.size();
          break;
        case Step::Kind::kSpace:
          if (p >= end || !IsSpace(*p)) return false;
          while (p < end && IsSpace(*p)) ++p;
          break;
        case Step::Kind::kTime: {
          ParsedTime t;
          if (!ParseTime(std::string_view(p, static_cast<size_t>(end - p)),
                         s.time, year == 0 ? 1970 : year, &t)) {
            return false;
          }
          if (sink != nullptr && sink->wants_time()) {
            sink->SetTime(t.ns, t.flags);
          }
          p += t.consumed;
          break;
        }
        case Step::Kind::kField: {
          const char* fe = end;
          if (s.until == Step::Until::kSpace) {
            fe = p;
            while (fe < end && !IsSpace(*fe) && *fe != '\r' && *fe != '\n')
              ++fe;
          } else if (s.until == Step::Until::kChar) {
            fe = p;
            const char ch = s.until_char;
            while (fe < end && *fe != ch) ++fe;
            if (fe >= end) return false;
          } else if (s.until == Step::Until::kLiteral) {
            const std::string_view rest(p, static_cast<size_t>(end - p));
            const size_t at = rest.find(s.until_literal);
            if (at == std::string_view::npos) return false;
            fe = p + at;
          }
          if (sink != nullptr && !s.skip && sink->wants_attributes()) {
            sink->AddAttributeFixedKey(
                s.attr, std::string_view(p, static_cast<size_t>(fe - p)),
                false);
          }
          p = fe;
          break;
        }
      }
    }
    return true;
  }

  std::vector<Step> steps_;
  bool multiline_ = true;
};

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

Result<std::unique_ptr<Parser>> PatternParser::Create(const PatternOptions& o) {
  auto parser = std::make_unique<PatternParser>();
  parser->multiline_ = o.multiline;
  std::vector<Step>& steps = parser->steps_;
  const std::string& t = o.pattern;
  if (t.empty()) return Status(StatusCode::kInvalidArgument);
  std::string lit;
  auto flush_lit = [&] {
    if (!lit.empty()) {
      Step s;
      s.kind = Step::Kind::kLiteral;
      s.literal = std::move(lit);
      steps.push_back(std::move(s));
      lit.clear();
    }
  };
  for (size_t i = 0; i < t.size();) {
    if (t.compare(i, 2, "%{") == 0) {
      const size_t close = t.find('}', i + 2);
      if (close == std::string::npos) {
        return Status(StatusCode::kInvalidArgument);
      }
      flush_lit();
      std::string_view body(t.data() + i + 2, close - i - 2);
      std::string_view type;
      const size_t colon = body.find(':');
      if (colon != std::string_view::npos) {
        type = body.substr(colon + 1);
        body = body.substr(0, colon);
      }
      if (body.empty()) return Status(StatusCode::kInvalidArgument);
      Step s;
      if (internal::IsTimeName(body)) {
        // Without a type: the self-delimiting auto parse.
        s.kind = Step::Kind::kTime;
        if (!TimeFormatFromName(type, &s.time)) {
          return Status(StatusCode::kInvalidArgument);
        }
      } else {
        s.kind = Step::Kind::kField;
        if (body == "_") {
          s.skip = true;
        } else {
          s.attr = std::string(body);
        }
      }
      steps.push_back(std::move(s));
      i = close + 1;
      continue;
    }
    if (IsSpace(t[i])) {
      flush_lit();
      while (i < t.size() && IsSpace(t[i])) ++i;
      Step s;
      s.kind = Step::Kind::kSpace;
      steps.push_back(std::move(s));
      continue;
    }
    lit.push_back(t[i++]);
  }
  flush_lit();
  // Decide where each field ends.
  for (size_t i = 0; i < steps.size(); ++i) {
    Step& s = steps[i];
    if (s.kind != Step::Kind::kField) continue;
    if (i + 1 == steps.size()) {
      s.until = Step::Until::kEnd;
    } else if (steps[i + 1].kind == Step::Kind::kLiteral) {
      if (steps[i + 1].literal.size() == 1) {
        s.until = Step::Until::kChar;
        s.until_char = steps[i + 1].literal[0];
      } else {
        s.until = Step::Until::kLiteral;
        s.until_literal = steps[i + 1].literal;
      }
    } else if (steps[i + 1].kind == Step::Kind::kSpace) {
      s.until = Step::Until::kSpace;
    } else {
      return Status(StatusCode::kInvalidArgument);  // Two fields in a row.
    }
  }
  return std::unique_ptr<Parser>(std::move(parser));
}

}  // namespace

Result<std::unique_ptr<Parser>> MakePatternParser(const PatternOptions& o) {
  return PatternParser::Create(o);
}

namespace internal {

bool ConfigBool(const ParserConfig& c, std::string_view key, bool fallback) {
  const std::string_view v = ConfigValue(c, key);
  if (v == "true" || v == "1" || v == "yes" || v == "on") return true;
  if (v == "false" || v == "0" || v == "no" || v == "off") return false;
  return fallback;
}

Result<std::unique_ptr<Parser>> CreatePatternParser(const ParserConfig& c) {
  PatternOptions o;
  o.pattern = std::string(ConfigValue(c, "pattern"));
  o.multiline = ConfigBool(c, "multiline", true);
  return MakePatternParser(o);
}

}  // namespace internal

}  // namespace fbmp
