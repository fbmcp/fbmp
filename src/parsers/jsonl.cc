// Author: Ioannis Brant-Ioannidis

// "jsonl": one JSON object per line, read with simdjson On-Demand.
//
// On-Demand parses only what is touched: keys are compared in their raw
// (escaped) form, and values are only read when they are wanted (the time
// key for the timestamp, the others as attributes). Strings without
// escapes point straight into the input; strings with escapes are decoded
// into the batch's own buffer.

#include <cstring>
#include <string>

#include "simdjson.h"

#include "fbmp/parsers.h"
#include "fbmp/text_util.h"
#include "src/parsers/builtin.h"
#include "src/parsers/keymap.h"

namespace fbmp {

namespace {

namespace od = simdjson::ondemand;
using internal::Slot;

struct JsonThreadState final : ParserState {
  od::parser parser;
  std::string scratch;    // A copy of a line with padding, near buffer ends.
  std::string unesc_val;  // Reusable unescape buffer for string values.
  std::string unesc_key;  // Reusable unescape buffer for string keys.
};

void AppendUtf8(uint32_t cp, std::string* out) {
  if (cp < 0x80) {
    out->push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

int Hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool Hex4(std::string_view s, size_t i, uint32_t* out) {
  if (i + 4 > s.size()) return false;
  uint32_t v = 0;
  for (size_t k = 0; k < 4; ++k) {
    const int h = Hex(s[i + k]);
    if (h < 0) return false;
    v = (v << 4) | static_cast<uint32_t>(h);
  }
  *out = v;
  return true;
}

// Decodes the inside of a JSON string (without quotes) into `*out`.
void JsonUnescape(std::string_view s, std::string* out) {
  out->clear();
  out->reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c != '\\' || i + 1 >= s.size()) {
      out->push_back(c);
      continue;
    }
    const char e = s[++i];
    switch (e) {
      case 'n':
        out->push_back('\n');
        break;
      case 't':
        out->push_back('\t');
        break;
      case 'r':
        out->push_back('\r');
        break;
      case 'b':
        out->push_back('\b');
        break;
      case 'f':
        out->push_back('\f');
        break;
      case 'u': {
        uint32_t cp = 0;
        if (!Hex4(s, i + 1, &cp)) {
          out->push_back('u');
          break;
        }
        i += 4;
        if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < s.size() &&
            s[i + 1] == '\\' && s[i + 2] == 'u') {
          uint32_t lo = 0;
          if (Hex4(s, i + 3, &lo) && lo >= 0xDC00 && lo < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            i += 6;
          }
        }
        AppendUtf8(cp, out);
        break;
      }
      default:
        out->push_back(e);
        break;  // '"', '\\', '/'.
    }
  }
}

std::string_view TrimRight(std::string_view v) {
  while (!v.empty() && (v.back() == ' ' || v.back() == '\t' ||
                        v.back() == '\n' || v.back() == '\r')) {
    v.remove_suffix(1);
  }
  return v;
}

class JsonlParser final : public LineParser<JsonlParser> {
 public:
  JsonlParser(const JsonlOptions& keys, TimeReader time)
      : keys_(keys), time_(std::move(time)) {}

  std::string_view name() const override { return "jsonl"; }
  ParserCaps caps() const override {
    ParserCaps c;
    c.raw_field_text = false;  // Values may be escaped.
    return c;
  }
  std::unique_ptr<ParserState> NewThreadState() const override {
    return std::make_unique<JsonThreadState>();
  }

  Parsed ParseRecord(const RecordText& r, const Block& b,
                     RecordSink& sink) const {
    std::string_view line = r.first_line;
    size_t lead = 0;
    while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) {
      ++lead;
    }
    if (lead == line.size()) return Parsed::kSkip;  // Blank line.
    auto* ts = static_cast<JsonThreadState*>(b.thread_state);
    // simdjson reads up to SIMDJSON_PADDING bytes past the end. Inside the
    // block that is just the next lines; near the end of the buffer, copy.
    const char* data = line.data();
    const bool copied =
        static_cast<size_t>(b.readable_end - (data + line.size())) <
        simdjson::SIMDJSON_PADDING;
    if (copied) {
      ts->scratch.assign(line.data(), line.size());
      ts->scratch.append(simdjson::SIMDJSON_PADDING, '\0');
      data = ts->scratch.data();
    }
    // Maps a view into the copy back into the block.
    auto back = [&](std::string_view v) {
      if (!copied || v.empty()) return v;
      return std::string_view(line.data() + (v.data() - data), v.size());
    };
    od::document doc;
    if (ts->parser
            .iterate(simdjson::padded_string_view(
                data, line.size(), line.size() + simdjson::SIMDJSON_PADDING))
            .get(doc)) {
      return Parsed::kMalformed;
    }
    od::object obj;
    if (doc.get_object().get(obj)) return Parsed::kMalformed;
    for (auto field_result : obj) {
      od::field field;
      if (std::move(field_result).get(field)) return Parsed::kMalformed;
      const std::string_view key = back(field.escaped_key());
      const Slot slot = keys_.Find(key);
      if (!Wanted(slot, sink)) continue;  // Skipped without reading.
      od::value value = field.value();
      od::json_type type;
      if (value.type().get(type)) return Parsed::kMalformed;
      std::string_view raw;
      if (value.raw_json().get(raw)) return Parsed::kMalformed;
      raw = back(TrimRight(raw));
      if (!Put(slot, key, type, raw, ts, b, sink)) return Parsed::kMalformed;
    }
    if (doc.at_end() == false) return Parsed::kMalformed;
    return Parsed::kOk;
  }

 private:
  static bool Wanted(Slot slot, const RecordSink& sink) {
    switch (slot) {
      case Slot::kNone:
        return sink.wants_attributes();
      case Slot::kTime:
        return sink.wants_time();
    }
    return false;
  }

  bool Put(Slot slot, std::string_view key, od::json_type type,
           std::string_view raw, JsonThreadState* ts, const Block& b,
           RecordSink& sink) const {
    // String content without quotes, decoded if it has escapes.
    std::string_view text = raw;
    bool owned = false;
    if (type == od::json_type::string) {
      if (raw.size() < 2) return false;
      text = raw.substr(1, raw.size() - 2);
      if (std::memchr(text.data(), '\\', text.size()) != nullptr) {
        JsonUnescape(text, &ts->unesc_val);
        text = ts->unesc_val;
        owned = true;
      }
    }
    switch (slot) {
      case Slot::kTime: {
        ParsedTime t;
        const bool ok = type == od::json_type::number
                            ? time_.Read(text, TimeFormat::kEpochAuto,
                                         b.spec->default_year, &t)
                            : time_.Read(text, b.spec->default_year, &t);
        if (ok) {
          sink.SetTime(t.ns, t.flags);
        }
        return true;
      }
      case Slot::kNone: {
        const bool key_escaped =
            std::memchr(key.data(), '\\', key.size()) != nullptr;
        if (key_escaped) {
          JsonUnescape(key, &ts->unesc_key);
          sink.AddAttributeOwned(ts->unesc_key, true, text, owned);
        } else if (owned) {
          sink.AddAttributeOwned(key, false, text, true);
        } else {
          sink.AddAttribute(key, text);
        }
        return true;
      }
    }
    return true;
  }

  internal::KeyMap keys_;
  TimeReader time_;
};

}  // namespace

Result<std::unique_ptr<Parser>> MakeJsonlParser(const JsonlOptions& keys) {
  Result<TimeReader> time = TimeReader::Make(keys.time);
  if (!time.ok()) return time.status();
  return std::unique_ptr<Parser>(new JsonlParser(keys, std::move(*time)));
}

namespace internal {

Result<std::unique_ptr<Parser>> CreateJsonlParser(const ParserConfig& c) {
  JsonlOptions keys;
  if (Status st = ApplyKeyConfig(c, &keys); !st.ok()) return st;
  return MakeJsonlParser(keys);
}

}  // namespace internal

}  // namespace fbmp
