// Author: Ioannis Brant-Ioannidis

// Match tags: extra filters tested next to the session's filter, with a
// mask per kept record saying which of them passed.

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"

namespace fbmp {
namespace {

using test::Bytes;

constexpr int64_t kSecond = 1000000000;
constexpr int64_t kLogStart = int64_t{1714566600} * kSecond;  // MakePatternLog

SessionSpec PatternSpec() {
  SessionSpec spec;
  spec.parser_name = "pattern";
  spec.parser_config = {{"pattern", test::kPattern}};
  spec.default_year = 2024;
  return spec;
}

Results ParseWith(Context& ctx, SessionSpec spec, const std::string& data) {
  Result<Session> s = Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok());
  if (!s.ok()) return Results();
  return s->Parse(Input::Memory("mem", Bytes(data)));
}

// The records that have every bit of `bits` set, with their position.
std::string Records(const Results& r, uint64_t bits) {
  std::ostringstream out;
  for (RecordView v : r) {
    if ((v.tag_mask() & bits) != bits) continue;
    out << v.raw() << '@' << v.byte_offset() << ':' << v.line_number() << '\n';
  }
  return out.str();
}

// Every record with its mask.
std::string Masks(const Results& r) {
  std::ostringstream out;
  for (RecordView v : r) out << v.raw() << '#' << v.tag_mask() << '\n';
  return out.str();
}

TEST(TagsTest, MaskSaysWhichFiltersPassed) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x");
  spec.tags = {Filter::Contains("y"), Filter::Contains("d")};
  // Records point into the input: keep it alive.
  const std::string log = "a\nb x\nc y\nd x y\ne\n";
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_EQ(Masks(r), "b x#1\nc y#2\nd x y#7\n");
  ASSERT_EQ(r.inputs().size(), 1u);
  EXPECT_EQ(r.inputs()[0].records_matched, 2u);
  EXPECT_EQ(r.inputs()[0].records_tagged, 1u);
  ASSERT_EQ(r.batches().size(), 1u);
  EXPECT_EQ(r.batches()[0].tag_masks().size(), 3u);
}

TEST(TagsTest, NoTagsMeansNoColumn) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x");
  // Records point into the input: keep it alive.
  const std::string log = "a\nb x\nc x\n";
  const Results r = ParseWith(ctx, spec, log);
  ASSERT_EQ(r.size(), 2u);
  EXPECT_TRUE(r.batches()[0].tag_masks().empty());
  EXPECT_EQ(r.at(0).tag_mask(), 1u);
  EXPECT_EQ(r.inputs()[0].records_matched, 2u);
  EXPECT_EQ(r.inputs()[0].records_tagged, 0u);
}

TEST(TagsTest, AtMost63Tags) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.tags.assign(kMaxTags, Filter::Contains("x"));
  EXPECT_TRUE(Session::Create(ctx, spec).ok());
  spec.tags.push_back(Filter::Contains("x"));
  const Result<Session> s = Session::Create(ctx, spec);
  ASSERT_FALSE(s.ok());
  EXPECT_EQ(s.status().code(), StatusCode::kInvalidArgument);
}

TEST(TagsTest, BadTagFailsTheSession) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.tags = {Filter::Regex("(unclosed")};
  EXPECT_FALSE(Session::Create(ctx, spec).ok());
}

// Without a filter every record is kept and passes it: bit 0 is always set,
// and the tags still mark their records.
TEST(TagsTest, MatchAllFilterWithTags) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.tags = {Filter::Contains("y")};
  // Records point into the input: keep it alive.
  const std::string log = "a\nb y\nc\n";
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_EQ(Masks(r), "a#1\nb y#3\nc#1\n");
  EXPECT_EQ(r.inputs()[0].records_matched, 3u);
  EXPECT_EQ(r.inputs()[0].records_tagged, 0u);
}

// The oracle: bit k marks exactly the records a session with only that part
// as its filter returns, at every thread count and slice size, with and
// without the prefilter.
TEST(TagsTest, EachBitEqualsItsOwnSession) {
  const std::string log = test::MakePatternLog(30000, 11);
  struct TagCase {
    Filter filter;
    std::vector<Filter> tags;
  };
  const std::vector<TagCase> cases = {
      // Literals everywhere: the prefilter is on.
      {Filter::AttrEquals("level", "ERROR"),
       {Filter::Contains("refused"), Filter::Contains("IllegalState"),
        Filter::Contains("TIMEOUT", Case::kInsensitive)}},
      // A tag without literals: the prefilter is off.
      {Filter::Contains("disk"),
       {Filter::AttrEquals("thread", "t-3"), Filter::Contains("cache")}},
      // Overlapping tags and a negated one.
      {Filter::Contains("miss"),
       {Filter::Contains("miss") && Filter::AttrEquals("level", "WARN"),
        !Filter::Contains("user")}},
      // A filter that keeps nothing: every record comes from a tag.
      {Filter::None(), {Filter::Contains("connection refused")}},
  };
  Context one(ContextOptions{1});
  for (size_t c = 0; c < cases.size(); ++c) {
    const TagCase& tc = cases[c];
    // The parts alone, and their OR.
    std::vector<std::string> expected;
    Filter any = tc.filter;
    for (size_t k = 0; k <= tc.tags.size(); ++k) {
      SessionSpec alone = PatternSpec();
      alone.filter = k == 0 ? tc.filter : tc.tags[k - 1];
      if (k != 0) any = any || tc.tags[k - 1];
      expected.push_back(Records(ParseWith(one, alone, log), 0));
    }
    SessionSpec ored = PatternSpec();
    ored.filter = any;
    const std::string kept = Records(ParseWith(one, ored, log), 0);

    for (int threads : {1, 4}) {
      Context ctx(ContextOptions{threads});
      for (size_t slice : {size_t{64} << 10, size_t{1} << 30}) {
        SessionSpec spec = PatternSpec();
        spec.filter = tc.filter;
        spec.tags = tc.tags;
        spec.slice_bytes = slice;
        const Results r = ParseWith(ctx, spec, log);
        EXPECT_EQ(Records(r, 0), kept) << "case " << c;
        for (size_t k = 0; k < expected.size(); ++k) {
          EXPECT_EQ(Records(r, uint64_t{1} << k), expected[k])
              << "case " << c << " bit " << k << " threads " << threads
              << " slice " << slice;
        }
        uint64_t main = 0;
        for (RecordView v : r) main += v.tag_mask() & 1;
        EXPECT_EQ(r.inputs()[0].records_matched, main);
        EXPECT_EQ(r.inputs()[0].records_matched + r.inputs()[0].records_tagged,
                  r.size());
      }
    }
  }
}

// assume_sorted may skip slices outside the filter's time range only when
// no tag can match there.
TEST(TagsTest, AssumeSortedKeepsTagsOutsideTheRange) {
  const std::string log = test::MakePatternLog(20000, 4);
  Context ctx(ContextOptions{4});
  SessionSpec spec = PatternSpec();
  spec.filter = Filter::TimeRange(kLogStart + 5000 * kSecond,
                                  kLogStart + 6000 * kSecond);
  spec.tags = {Filter::Contains("IllegalStateException")};
  spec.slice_bytes = size_t{64} << 10;
  const std::string expected = Masks(ParseWith(ctx, spec, log));
  spec.assume_sorted = true;
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_EQ(Masks(r), expected);
  EXPECT_GT(r.inputs()[0].records_tagged, 0u);
}

// A callback gets the masks too, also from batches reused from the pool.
TEST(TagsTest, CallbackBatchesCarryMasks) {
  const std::string log = test::MakePatternLog(20000, 6);
  Context ctx(ContextOptions{4});
  SessionSpec spec = PatternSpec();
  spec.filter = Filter::Contains("refused");
  spec.tags = {Filter::AttrEquals("level", "ERROR")};
  spec.slice_bytes = size_t{64} << 10;
  const std::string expected = Masks(ParseWith(ctx, spec, log));

  std::ostringstream got;
  spec.on_batch = [&got](const RecordBatch& b) {
    EXPECT_EQ(b.tag_masks().size(), b.size());
    for (size_t i = 0; i < b.size(); ++i) {
      got << b.raw(i) << '#' << b.tag_mask(i) << '\n';
    }
    return Action::kContinue;
  };
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_EQ(got.str(), expected);
  EXPECT_GT(r.inputs()[0].records_tagged, 0u);
}

// max_records counts every kept record; the truncated batch keeps its masks.
TEST(TagsTest, MaxRecordsCountsTaggedRecords) {
  const std::string log = test::MakePatternLog(20000, 8);
  Context ctx(ContextOptions{4});
  SessionSpec spec = PatternSpec();
  spec.filter = Filter::AttrEquals("level", "WARN");
  spec.tags = {Filter::AttrEquals("level", "ERROR")};
  const Results full = ParseWith(ctx, spec, log);
  spec.limits.max_records = 100;
  spec.slice_bytes = size_t{64} << 10;
  const Results r = ParseWith(ctx, spec, log);
  ASSERT_EQ(r.size(), 100u);
  for (size_t i = 0; i < r.size(); ++i) {
    EXPECT_EQ(r.at(i).raw(), full.at(i).raw());
    EXPECT_EQ(r.at(i).tag_mask(), full.at(i).tag_mask());
  }
  EXPECT_EQ(r.inputs()[0].records_matched + r.inputs()[0].records_tagged,
            100u);
}

// A stream fed in random pieces gives the same masks and counters.
TEST(TagsTest, StreamMatchesParse) {
  const std::string log = test::MakePatternLog(8000, 2);
  Context ctx(ContextOptions{2});
  SessionSpec spec = PatternSpec();
  spec.filter = Filter::Contains("timeout");
  spec.tags = {Filter::Contains("IllegalState"),
               Filter::AttrEquals("level", "DEBUG")};
  const Results whole = ParseWith(ctx, spec, log);

  Result<Session> s = Session::Create(ctx, spec);
  ASSERT_TRUE(s.ok());
  std::mt19937 rng(3);
  Stream st = s->OpenStream();
  size_t at = 0;
  while (at < log.size()) {
    const size_t n = std::min(log.size() - at, size_t{1} + rng() % 5000);
    st.Feed(ByteView(reinterpret_cast<const uint8_t*>(log.data() + at), n), at,
            at + n == log.size());
    at += n;
  }
  const Results streamed = st.Finish();
  EXPECT_EQ(Masks(streamed), Masks(whole));
  EXPECT_EQ(streamed.inputs()[0].records_matched,
            whole.inputs()[0].records_matched);
  EXPECT_EQ(streamed.inputs()[0].records_tagged,
            whole.inputs()[0].records_tagged);
}

}  // namespace
}  // namespace fbmp
