// Author: Ioannis Brant-Ioannidis

#include "example_kv.h"

#include <string_view>

#include "fbmp/text_util.h"

namespace contrib {

namespace {

class ExampleKvParser final : public fbmp::LineParser<ExampleKvParser> {
 public:
  explicit ExampleKvParser(char separator) : separator_(separator) {}

  std::string_view name() const override { return "example_kv"; }

  fbmp::Parsed ParseRecord(const fbmp::RecordText& r, const fbmp::Block& b,
                           fbmp::RecordSink& sink) const {
    std::string_view line = r.first_line;
    if (line.empty()) return fbmp::Parsed::kSkip;
    size_t cut = line.find(separator_);
    const std::string_view ts = line.substr(0, cut);
    if (sink.wants_time()) {
      fbmp::ParsedTime t;
      if (!fbmp::ParseTime(ts, fbmp::TimeFormat::kIso8601, b.spec->default_year,
                           &t) ||
          t.consumed != ts.size()) {
        return fbmp::Parsed::kMalformed;
      }
      sink.SetTime(t.ns, t.flags);
    }
    if (!sink.wants_attributes()) return fbmp::Parsed::kOk;
    while (cut != std::string_view::npos) {
      line.remove_prefix(cut + 1);
      cut = line.find(separator_);
      const std::string_view pair = line.substr(0, cut);
      const size_t eq = pair.find('=');
      if (eq == std::string_view::npos) return fbmp::Parsed::kMalformed;
      // Key and value point into the input: nothing is copied.
      sink.AddAttribute(pair.substr(0, eq), pair.substr(eq + 1));
    }
    return fbmp::Parsed::kOk;
  }

 private:
  char separator_;
};

}  // namespace

fbmp::Result<std::unique_ptr<fbmp::Parser>> CreateExampleKvParser(
    const fbmp::ParserConfig& config) {
  const std::string_view sep = fbmp::ConfigValue(config, "separator", "|");
  if (sep.size() != 1) return fbmp::Status(fbmp::StatusCode::kInvalidArgument);
  return std::unique_ptr<fbmp::Parser>(new ExampleKvParser(sep[0]));
}

}  // namespace contrib
