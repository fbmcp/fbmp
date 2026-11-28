// Author: Ioannis Brant-Ioannidis

// An example parser plugin: built on its own and loaded into fbmp at run
// time (Registry::LoadPlugin, fbmp_plugin_load). It uses only
// fbmp/plugin_sdk.h and links to nothing from fbmp.
//
// "colon": "key: value" lines; lines that start with a space continue the
// record before them.
// Attributes: the key written in the line with its value, and "more" for
// the continuation lines.
// Settings: "time_key" (default "at"): a key whose value is an ISO 8601
// timestamp; it fills the record's time instead of an attribute.

#include <memory>
#include <string>
#include <string_view>

#include "fbmp/plugin_sdk.h"

namespace {

using fbmp::plugin::Block;
using fbmp::plugin::Config;
using fbmp::plugin::ParserCaps;
using fbmp::plugin::RecordSink;

class ColonParser final : public fbmp::plugin::LineParser<ColonParser> {
 public:
  explicit ColonParser(const Config& config)
      : time_key_(config.Get("time_key", "at")) {}

  ParserCaps caps() const override {
    ParserCaps c;
    c.multiline = true;
    return c;
  }

  bool IsStart(std::string_view line) const {
    return !line.empty() && line[0] != ' ';
  }

  bool ParseRecord(const fbmp::RecordText& r, const Block& block,
                   RecordSink& sink) const {
    const size_t colon = r.first_line.find(": ");
    if (colon == std::string_view::npos) return false;  // Malformed.
    const std::string_view key = r.first_line.substr(0, colon);
    const std::string_view value = r.first_line.substr(colon + 2);
    if (key == time_key_) {
      fbmp::plugin::ParsedTime t;
      if (!fbmp::plugin::ParseTime(value, FBMP_TIME_ISO8601,
                                   block.spec.default_year(), &t)) {
        return false;
      }
      sink.SetTime(t.ns, t.flags);
      return true;
    }
    if (sink.wants_attributes()) {
      // Both point into the input: nothing is copied.
      sink.AddAttribute(key, value);
      if (!r.rest.empty()) sink.AddAttributeFixedKey("more", r.rest, false);
    }
    return true;
  }

 private:
  std::string time_key_;
};

}  // namespace

// The tests build a second copy under another name.
#ifndef FBMP_COLON_PARSER_NAME
#define FBMP_COLON_PARSER_NAME "colon"
#endif

FBMP_PLUGIN(FBMP_PLUGIN_PARSER(FBMP_COLON_PARSER_NAME, ColonParser))
