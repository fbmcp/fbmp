// Author: Ioannis Brant-Ioannidis

// Streams: pieces of any size give the same records as one buffer.

#include <gtest/gtest.h>

#include <random>
#include <string>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"

namespace fbmp {
namespace {

using test::Bytes;
using test::Dump;

Session Make(Context& ctx, std::string parser, ParserConfig config,
             Filter filter = Filter()) {
  SessionSpec spec;
  spec.parser_name = std::move(parser);
  spec.parser_config = std::move(config);
  spec.filter = std::move(filter);
  spec.default_year = 2024;
  Result<Session> s = Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok());
  return std::move(*s);
}

Results Feed(const Session& s, const std::string& data, std::mt19937& rng,
             size_t max_piece) {
  Stream st = s.OpenStream(InputInfo{7, "stream", "", ""});
  size_t at = 0;
  while (at < data.size()) {
    const size_t n = std::min(data.size() - at, 1 + rng() % max_piece);
    st.Feed(ByteView(reinterpret_cast<const uint8_t*>(data.data() + at), n), at,
            at + n == data.size());
    at += n;
  }
  return st.Finish();
}

TEST(StreamTest, RandomPiecesMatchOneBuffer) {
  Context ctx(ContextOptions{2});
  struct Case {
    std::string parser;
    ParserConfig config;
    std::string data;
  };
  const std::vector<Case> cases = {
      {"pattern", {{"pattern", test::kPattern}}, test::MakePatternLog(3000, 3)},
      {"lines",
       {},
       "\xEF\xBB\xBF"
       "a\nbb\r\n\nccc"},
      {"csv",
       {},
       "time,level,message\n2024-05-01T12:30:45Z,WARN,\"a,b\"\n"
       "2024-05-01T12:30:46Z,INFO,c\n"},
      {"jsonl",
       {},
       "{\"msg\":\"a\"}\n{\"msg\":\"b\\\"c\",\"level\":\"warn\"}\n"},
  };
  std::mt19937 rng(5);
  for (const Case& c : cases) {
    Session s = Make(ctx, c.parser, c.config);
    const std::string expected = Dump(s.ParseBytes(Bytes(c.data)));
    ASSERT_FALSE(expected.empty()) << c.parser;
    for (size_t max_piece : {size_t{1}, size_t{2}, size_t{7}, size_t{64},
                             size_t{1000}, size_t{100000}}) {
      const Results r = Feed(s, c.data, rng, max_piece);
      ASSERT_TRUE(r.ok()) << c.parser;
      EXPECT_EQ(Dump(r), expected) << c.parser << " piece<=" << max_piece;
    }
  }
}

// An equality on a pattern field feeds the prefilter "[WARN]", not "WARN",
// and a stream parses only the records around each hit. The records must be
// exactly those of a full parse, in pieces of any size.
TEST(StreamTest, FieldContextPrefilterMatchesFullParse) {
  Context ctx(ContextOptions{2});
  const std::string log = test::MakePatternLog(5000, 6);
  for (const Filter& f : {Filter::AttrEquals("level", "WARN"),
                          Filter::AttrEquals("level", "ERROR") ||
                              Filter::AttrEquals("level", "WARN"),
                          Filter::AttrEquals("thread", "no-such-thread")}) {
    Session s = Make(ctx, "pattern", {{"pattern", test::kPattern}}, f);
    // Wrapped so no literal can be found: no prefilter at all.
    Session plain = Make(ctx, "pattern", {{"pattern", test::kPattern}},
                         f || Filter::TimeRange(0, 1));
    const std::string expected = Dump(plain.ParseBytes(Bytes(log)));
    std::mt19937 rng(3);
    for (size_t max_piece : {size_t{97}, size_t{4096}, size_t{1} << 20}) {
      const Results r = Feed(s, log, rng, max_piece);
      ASSERT_TRUE(r.ok());
      EXPECT_EQ(Dump(r), expected) << "piece<=" << max_piece;
    }
  }
  Session warn = Make(ctx, "pattern", {{"pattern", test::kPattern}},
                      Filter::AttrEquals("level", "WARN"));
  std::mt19937 rng(4);
  const Results r = Feed(warn, log, rng, 4096);
  EXPECT_GT(r.inputs()[0].bytes_skipped, log.size() / 2);
}

TEST(StreamTest, FilterAndProvenance) {
  Context ctx(ContextOptions{1});
  const std::string log = test::MakePatternLog(2000, 4);
  Session s = Make(ctx, "pattern", {{"pattern", test::kPattern}},
                   Filter::Contains("timeout"));
  const std::string expected = Dump(s.ParseBytes(Bytes(log)));
  std::mt19937 rng(1);
  const Results r = Feed(s, log, rng, 300);
  EXPECT_EQ(Dump(r), expected);
  ASSERT_FALSE(r.empty());
  EXPECT_EQ(r.at(0).input().source_id, 7u);
  EXPECT_EQ(r.inputs()[0].bytes, log.size());
}

TEST(StreamTest, GapFailsAbortDrops) {
  Context ctx(ContextOptions{1});
  Session s = Make(ctx, "lines", {});
  Stream st = s.OpenStream();
  const std::string a = "one\ntwo\n";
  EXPECT_EQ(st.Feed(Bytes(a), 0), Action::kContinue);
  EXPECT_EQ(st.Feed(Bytes(a), 100), Action::kSkipRestOfInput);
  EXPECT_EQ(st.status().code(), StatusCode::kTruncated);
  EXPECT_EQ(st.Finish().inputs()[0].status.code(), StatusCode::kTruncated);

  Stream st2 = s.OpenStream();
  st2.Feed(Bytes(a));
  st2.Abort();
  const Results r = st2.Finish();
  EXPECT_EQ(r.size(), 0u);
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kAborted);
}

TEST(StreamTest, CallbackAndLimit) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.limits.max_records = 3;
  int got = 0;
  spec.on_batch = [&](const RecordBatch& b) {
    got += static_cast<int>(b.size());
    return Action::kContinue;
  };
  Result<Session> s = Session::Create(ctx, spec);
  ASSERT_TRUE(s.ok());
  Stream st = s->OpenStream();
  std::string data;
  for (int i = 0; i < 10000; ++i) data += "line\n";
  const Action a = st.Feed(Bytes(data), 0, true);
  EXPECT_EQ(a, Action::kSkipRestOfInput);
  const Results r = st.Finish();
  EXPECT_EQ(got, 3);
  EXPECT_EQ(r.size(), 0u);
  EXPECT_EQ(r.inputs()[0].records_matched, 3u);
}

}  // namespace
}  // namespace fbmp
