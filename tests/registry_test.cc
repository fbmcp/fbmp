// Author: Ioannis Brant-Ioannidis

// Adding a parser: the extension contract end to end.

#include <gtest/gtest.h>

#include <string>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "fbmp/parser.h"

namespace {

// "key: value" lines; "  more" lines continue the record. The parser
// chooses its own attribute keys: the key written in the line, and
// "more" for the continuation lines.
class ColonParser final : public fbmp::LineParser<ColonParser> {
 public:
  std::string_view name() const override { return "colon"; }
  fbmp::ParserCaps caps() const override {
    fbmp::ParserCaps c;
    c.multiline = true;
    return c;
  }
  bool IsStart(std::string_view line) const {
    return !line.empty() && line[0] != ' ';
  }
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::Block&,
                   fbmp::RecordSink& sink) const {
    const size_t colon = r.first_line.find(": ");
    if (colon == std::string_view::npos) return false;
    if (sink.wants_attributes()) {
      // Both point into the input: nothing is copied.
      sink.AddAttribute(r.first_line.substr(0, colon),
                        r.first_line.substr(colon + 2));
      if (!r.rest.empty()) sink.AddAttributeFixedKey("more", r.rest, false);
    }
    return true;
  }
};

fbmp::Result<std::unique_ptr<fbmp::Parser>> MakeColon(
    const fbmp::ParserConfig&) {
  return std::unique_ptr<fbmp::Parser>(new ColonParser);
}

FBMP_REGISTER_PARSER("colon", &MakeColon);

TEST(RegistryTest, BuiltinsAndCustom) {
  const std::vector<std::string> names = fbmp::Registry::Global().Names();
  for (const char* n :
       {"lines", "pattern", "jsonl", "syslog", "logfmt", "csv", "colon"}) {
    EXPECT_NE(std::find(names.begin(), names.end(), n), names.end()) << n;
  }
  EXPECT_FALSE(fbmp::Registry::Global().Register("colon", &MakeColon).ok());
}

TEST(RegistryTest, CustomParserByNameAndByInstance) {
  const std::string data = "boot: started\n  extra detail\nnet: up\n";
  fbmp::Context ctx(fbmp::ContextOptions{2});
  fbmp::SessionSpec by_name;
  by_name.parser_name = "colon";
  fbmp::Result<fbmp::Session> s = fbmp::Session::Create(ctx, by_name);
  ASSERT_TRUE(s.ok());
  const fbmp::Results r = s->ParseBytes(fbmp::test::Bytes(data));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r.at(0).attribute("boot"), "started");
  EXPECT_EQ(r.at(0).attribute("more"), "  extra detail");
  EXPECT_EQ(r.at(1).attribute("net"), "up");

  ColonParser instance;
  fbmp::SessionSpec by_instance;
  by_instance.parser = &instance;
  by_instance.filter = fbmp::Filter::Exists(fbmp::FieldRef::Attr("net"));
  fbmp::Result<fbmp::Session> s2 = fbmp::Session::Create(ctx, by_instance);
  ASSERT_TRUE(s2.ok());
  const fbmp::Results r2 = s2->ParseBytes(fbmp::test::Bytes(data));
  ASSERT_EQ(r2.size(), 1u);
  EXPECT_EQ(r2.at(0).attribute("net"), "up");
}

}  // namespace
