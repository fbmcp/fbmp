// Author: Ioannis Brant-Ioannidis

// The "lines" parser: every line is a record.

#include "fbmp/parsers.h"
#include "src/parsers/builtin.h"

namespace fbmp {

namespace {

class LinesParser final : public LineParser<LinesParser> {
 public:
  std::string_view name() const override { return "lines"; }
  bool ParseRecord(const RecordText& r, const Block&, RecordSink& sink) const {
    if (!r.first_line.empty() && sink.wants_attributes()) {
      sink.AddAttributeFixedKey("msg", r.first_line, false);
    }
    return true;
  }
};

}  // namespace

std::unique_ptr<Parser> MakeLinesParser() {
  return std::make_unique<LinesParser>();
}

namespace internal {

Result<std::unique_ptr<Parser>> CreateLinesParser(const ParserConfig&) {
  return MakeLinesParser();
}

}  // namespace internal

}  // namespace fbmp
