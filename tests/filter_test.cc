// Author: Ioannis Brant-Ioannidis

// Filter compilation (NNF, literals, time range) and evaluation.

#include <gtest/gtest.h>

#include <string>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "src/engine/filter_compile.h"

namespace fbmp {
namespace {

using internal::CompiledFilter;
using internal::RequiredRegexLiteral;
using test::Bytes;

CompiledFilter Compile(const Filter& f, bool raw_text = true) {
  ParserCaps caps;
  caps.raw_field_text = raw_text;
  Result<CompiledFilter> cf = CompiledFilter::Compile(f, caps);
  EXPECT_TRUE(cf.ok());
  return std::move(*cf);
}

TEST(FilterCompileTest, RequiredLiterals) {
  EXPECT_TRUE(Compile(Filter()).match_all());
  EXPECT_EQ(Compile(Filter::Contains("abc")).required_literals(),
            std::vector<std::string>{"abc"});
  // AND: the most selective requirement.
  EXPECT_EQ(Compile(Filter::ContainsAny({"a", "b"}) && Filter::Contains("xyz"))
                .required_literals(),
            std::vector<std::string>{"xyz"});
  // OR: the union.
  EXPECT_EQ(Compile(Filter::Contains("ab") || Filter::Contains("cd"))
                .required_literals(),
            (std::vector<std::string>{"ab", "cd"}));
  // OR with a part that has no literal: none.
  EXPECT_TRUE(
      Compile(Filter::Contains("ab") || Filter::Exists(FieldRef::Attr("x")))
          .required_literals()
          .empty());
  // NOT never gives literals.
  EXPECT_TRUE(Compile(!Filter::Contains("ab")).required_literals().empty());
  // NOT(NOT x) is x.
  EXPECT_EQ(Compile(!!Filter::Contains("ab")).required_literals(),
            std::vector<std::string>{"ab"});
  // Attribute literals only when the parser copies text as is.
  const Filter fc = Filter::AttrContains("msg", "disk");
  EXPECT_EQ(Compile(fc).required_literals(), std::vector<std::string>{"disk"});
  EXPECT_TRUE(Compile(fc, false).required_literals().empty());
  EXPECT_TRUE(
      Compile(Filter::AttrContains("msg", "a\"b")).required_literals().empty());
  // Case-insensitive.
  const CompiledFilter ci =
      Compile(Filter::Contains("AbC", Case::kInsensitive));
  EXPECT_TRUE(ci.literals_case_insensitive());
}

TEST(FilterCompileTest, TimeRangeAndNeededFields) {
  const CompiledFilter cf =
      Compile(Filter::TimeRange(10, 20) && Filter::AttrEquals("user", "bob"));
  EXPECT_TRUE(cf.has_time_range());
  EXPECT_EQ(cf.time_from(), 10);
  EXPECT_EQ(cf.time_to(), 20);
  EXPECT_EQ(cf.needed_fields(), kWantTimestamp | kWantAttributes);
  EXPECT_EQ(Compile(Filter::Contains("x")).needed_fields(), 0u);
  EXPECT_FALSE(Compile(!Filter::TimeRange(10, 20)).has_time_range());
}

TEST(FilterCompileTest, RegexLiterals) {
  bool ci = false;
  EXPECT_EQ(RequiredRegexLiteral("timeout after \\d+ms", &ci),
            "timeout after ");
  EXPECT_EQ(RequiredRegexLiteral("a|b", &ci), "");
  EXPECT_EQ(RequiredRegexLiteral("conn(ection)? refused", &ci), " refused");
  EXPECT_EQ(RequiredRegexLiteral("ab*cdef", &ci), "cdef");
  EXPECT_EQ(RequiredRegexLiteral("x[abc]yyy", &ci), "yyy");
  EXPECT_EQ(RequiredRegexLiteral("file\\.txt", &ci), "file.txt");
  EXPECT_EQ(RequiredRegexLiteral("a(?i)bcd", &ci), "");
  ci = false;
  EXPECT_EQ(RequiredRegexLiteral("(?i)Error", &ci), "error");
  EXPECT_TRUE(ci);
}

class FilterEvalTest : public ::testing::Test {
 protected:
  Results Run(Filter f) {
    SessionSpec spec;
    spec.parser_name = "logfmt";
    spec.filter = std::move(f);
    Result<Session> s = Session::Create(ctx_, std::move(spec));
    EXPECT_TRUE(s.ok()) << StatusCodeName(s.status().code());
    if (!s.ok()) return Results();
    return s->ParseBytes(Bytes(log_));
  }
  std::vector<std::string> Messages(const Results& r) {
    std::vector<std::string> out;
    for (RecordView v : r) out.emplace_back(v.attribute("msg"));
    return out;
  }
  Context ctx_{ContextOptions{1}};
  std::string log_ =
      "ts=1000 level=info msg=a user=bob app=web\n"
      "ts=2000 level=warn msg=b user=alice app=web\n"
      "ts=3000 level=error msg=c user=bob app=db\n"
      "level=debug msg=d app=Web\n";
};

TEST_F(FilterEvalTest, Predicates) {
  using V = std::vector<std::string>;
  EXPECT_EQ(Messages(Run(Filter())), (V{"a", "b", "c", "d"}));
  EXPECT_EQ(Messages(Run(Filter::AttrEquals("level", "warn") ||
                         Filter::AttrEquals("level", "error"))),
            (V{"b", "c"}));
  EXPECT_EQ(Messages(Run(Filter::AttrContains("level", "o"))), (V{"a", "c"}));
  EXPECT_EQ(Messages(Run(Filter::TimeRange(int64_t{1500} * 1'000'000'000,
                                           int64_t{3000} * 1'000'000'000))),
            (V{"b"}));
  EXPECT_EQ(Messages(Run(Filter::AttrEquals("user", "bob"))), (V{"a", "c"}));
  EXPECT_EQ(Messages(Run(Filter::AttrEquals("app", "web"))), (V{"a", "b"}));
  EXPECT_EQ(Messages(Run(Filter::AttrEquals("app", "WEB", Case::kInsensitive))),
            (V{"a", "b", "d"}));
  EXPECT_EQ(
      Messages(Run(Filter::Text(FieldRef::Attr("app"), TextOp::kPrefix, "d"))),
      (V{"c"}));
  EXPECT_EQ(Messages(Run(Filter::AttrEquals("missing", "x"))), V{});
  EXPECT_EQ(Messages(Run(Filter::Exists(FieldRef::Attr("user")))),
            (V{"a", "b", "c"}));
  EXPECT_EQ(Messages(Run(!Filter::Exists(FieldRef::Attr("user")))), (V{"d"}));
  EXPECT_EQ(Messages(Run(!(Filter::Contains("bob") ||
                           Filter::AttrEquals("level", "warn")))),
            (V{"d"}));
  EXPECT_EQ(Messages(Run(Filter::Contains("ALICE", Case::kInsensitive))),
            (V{"b"}));
  EXPECT_EQ(Messages(Run(!Filter())), V{});
  EXPECT_EQ(Messages(Run(Filter::None())), V{});
  EXPECT_EQ(Messages(Run(!Filter::None())), (V{"a", "b", "c", "d"}));
  EXPECT_EQ(Messages(Run(Filter::ContainsAny({}))), V{});
}

TEST_F(FilterEvalTest, Regex) {
  SessionSpec spec;
  spec.parser_name = "logfmt";
  spec.filter = Filter::Regex("user=b.b");
  Result<Session> s = Session::Create(ctx_, spec);
#if defined(FBMP_WITH_PCRE2)
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(Messages(s->ParseBytes(Bytes(log_))),
            (std::vector<std::string>{"a", "c"}));
  spec.filter = Filter::Regex("^W", FieldRef::Attr("app"), Case::kInsensitive);
  s = Session::Create(ctx_, spec);
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(Messages(s->ParseBytes(Bytes(log_))),
            (std::vector<std::string>{"a", "b", "d"}));
  spec.filter = Filter::Regex("(unclosed");
  EXPECT_EQ(Session::Create(ctx_, spec).status().code(),
            StatusCode::kInvalidArgument);
#else
  EXPECT_EQ(s.status().code(), StatusCode::kUnsupported);
#endif
}

TEST_F(FilterEvalTest, PrefilterDoesNotMissEscapedTabOrCustomCsvQuote) {
  {
    const std::string data = "level=info msg=\"a\\tb\"\n";
    SessionSpec spec;
    spec.parser_name = "logfmt";
    spec.filter = Filter::AttrContains("msg", "a\tb");
    Result<Session> s = Session::Create(ctx_, spec);
    ASSERT_TRUE(s.ok());
    Results r = s->ParseBytes(Bytes(data));
    ASSERT_EQ(r.size(), 1u);
    EXPECT_EQ(r.at(0).attribute("msg"), "a\tb");
  }
  {
    const std::string data = "msg\n'it''s ok'\n";
    SessionSpec spec;
    spec.parser_name = "csv";
    spec.parser_config = {{"quote", "'"}};
    spec.filter = Filter::AttrContains("msg", "it's");
    Result<Session> s = Session::Create(ctx_, spec);
    ASSERT_TRUE(s.ok());
    Results r = s->ParseBytes(Bytes(data));
    ASSERT_EQ(r.size(), 1u);
    EXPECT_EQ(r.at(0).attribute("msg"), "it's ok");
  }
}

}  // namespace
}  // namespace fbmp
