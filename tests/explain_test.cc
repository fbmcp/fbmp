// Author: Ioannis Brant-Ioannidis

// Explain sessions (Session::CreateExplain): every record is kept, its tag
// mask says what it passed, and one bit per probe says which conditions it
// met. Used by the workflow sandbox only.

#include <gtest/gtest.h>

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"

namespace fbmp {
namespace {

using test::Bytes;

Results ExplainWith(Context& ctx, SessionSpec spec, std::vector<Filter> probes,
                    const std::string& data) {
  Result<Session> s =
      Session::CreateExplain(ctx, std::move(spec), std::move(probes));
  EXPECT_TRUE(s.ok());
  if (!s.ok()) return Results();
  return s->Parse(Input::Memory("mem", Bytes(data)));
}

// Every record: raw text, mask, probe bits as 0/1 characters.
std::string Verdicts(const Results& r, size_t probes) {
  std::ostringstream out;
  for (RecordView v : r) {
    out << v.raw() << '#' << v.tag_mask() << ':';
    for (size_t k = 0; k < probes; ++k) {
      out << (v.batch().probe_passed(v.index(), k) ? '1' : '0');
    }
    out << '\n';
  }
  return out.str();
}

TEST(ExplainTest, KeepsEveryRecordWithItsMaskAndProbes) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x") && Filter::Contains("y");
  const std::string log = "a\nb x\nc y\nd x y\n";
  const Results r = ExplainWith(
      ctx, spec, {Filter::Contains("x"), Filter::Contains("y")}, log);
  EXPECT_EQ(Verdicts(r, 2), "a#0:00\nb x#0:10\nc y#0:01\nd x y#1:11\n");
  ASSERT_EQ(r.inputs().size(), 1u);
  // Counters stay those of a normal session.
  EXPECT_EQ(r.inputs()[0].records_seen, 4u);
  EXPECT_EQ(r.inputs()[0].records_matched, 1u);
  EXPECT_EQ(r.inputs()[0].records_tagged, 0u);
}

TEST(ExplainTest, TagsKeepTheirBits) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x");
  spec.tags = {Filter::Contains("y")};
  const std::string log = "a\nb x\nc y\n";
  const Results r = ExplainWith(ctx, spec, {}, log);
  EXPECT_EQ(Verdicts(r, 0), "a#0:\nb x#1:\nc y#2:\n");
  EXPECT_EQ(r.inputs()[0].records_matched, 1u);
  EXPECT_EQ(r.inputs()[0].records_tagged, 1u);
  EXPECT_EQ(r.batches()[0].probe_words(), 0u);
}

// The literal prefilter would never parse "a" and "c"; explain must.
TEST(ExplainTest, PrefilterIsOff) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("needle");
  std::string log;
  for (int i = 0; i < 20000; ++i) log += i == 777 ? "needle\n" : "hay\n";
  const Results r = ExplainWith(ctx, spec, {Filter::Contains("needle")}, log);
  EXPECT_EQ(r.size(), 20000u);
  EXPECT_EQ(r.inputs()[0].records_matched, 1u);
  EXPECT_EQ(r.inputs()[0].bytes_skipped, 0u);
  EXPECT_EQ(r.at(777).tag_mask(), 1u);
}

TEST(ExplainTest, AssumeSortedSkipsNothing) {
  Context ctx(ContextOptions{2});
  SessionSpec spec;
  spec.parser_name = "pattern";
  spec.parser_config = {{"pattern", test::kPattern}};
  spec.default_year = 2024;
  spec.assume_sorted = true;
  spec.slice_bytes = size_t{64} << 10;
  const std::string log = test::MakePatternLog(5000, 3);
  constexpr int64_t kSecond = 1000000000;
  const int64_t start = int64_t{1714566600} * kSecond;
  spec.filter = Filter::TimeRange(start + 100 * kSecond, start + 200 * kSecond);
  const Results r = ExplainWith(ctx, spec, {}, log);
  EXPECT_EQ(r.size(), 5000u);
  EXPECT_EQ(r.inputs()[0].bytes_skipped, 0u);
}

TEST(ExplainTest, MalformedRecordsAreKeptWithMaskZero) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "pattern";
  spec.parser_config = {{"pattern", test::kPattern}};
  spec.multiline = false;
  const std::string log =
      "2024-05-01T12:30:00Z [INFO] t1 app: hello\n"
      "garbage line\n";
  const Results r = ExplainWith(ctx, spec, {Filter::Contains("hello")}, log);
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r.at(0).tag_mask(), 1u);
  EXPECT_TRUE(r.batches()[0].probe_passed(0, 0));
  EXPECT_EQ(r.at(1).tag_mask(), 0u);
  EXPECT_NE(r.at(1).flags() & kRecordMalformed, 0);
  EXPECT_FALSE(r.batches()[0].probe_passed(1, 0));
  EXPECT_EQ(r.inputs()[0].malformed, 1u);
  EXPECT_EQ(r.inputs()[0].records_matched, 1u);
}

TEST(ExplainTest, MoreThan64Probes) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  std::vector<Filter> probes;
  probes.reserve(130);
  for (int k = 0; k < 130; ++k) {
    probes.push_back(k == 129 ? Filter::Contains("z") : Filter::Contains("q"));
  }
  const std::string log = "z\n";
  const Results r = ExplainWith(ctx, spec, probes, log);
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.batches()[0].probe_words(), 3u);
  EXPECT_TRUE(r.batches()[0].probe_passed(0, 129));
  EXPECT_FALSE(r.batches()[0].probe_passed(0, 128));
  EXPECT_FALSE(r.batches()[0].probe_passed(0, 0));
}

TEST(ExplainTest, ProbeLimit) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  std::vector<Filter> probes(kMaxProbes, Filter::Contains("x"));
  EXPECT_TRUE(Session::CreateExplain(ctx, spec, probes).ok());
  probes.push_back(Filter::Contains("x"));
  const Result<Session> s = Session::CreateExplain(ctx, spec, probes);
  ASSERT_FALSE(s.ok());
  EXPECT_EQ(s.status().code(), StatusCode::kInvalidArgument);
}

TEST(ExplainTest, BadProbeFailsTheSession) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  EXPECT_FALSE(
      Session::CreateExplain(ctx, spec, {Filter::Regex("(unclosed")}).ok());
}

// max_records counts kept records only: the unmatched ones in between are
// delivered but do not use up the limit.
TEST(ExplainTest, MaxRecordsCountsKeptOnly) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x");
  spec.limits.max_records = 2;
  const std::string log = "a\nb x\nc\nd x\ne x\nf\n";
  const Results r = ExplainWith(ctx, spec, {}, log);
  EXPECT_EQ(Verdicts(r, 0), "a#0:\nb x#1:\nc#0:\nd x#1:\n");
  EXPECT_EQ(r.inputs()[0].records_matched, 2u);
}

// A normal session over the same input keeps exactly the records an
// explain session gives a non-zero mask, with the same masks, matched and
// tagged counters and positions, at several thread counts and slice sizes.
TEST(ExplainTest, KeptRecordsEqualANormalSession) {
  const std::string log = test::MakePatternLog(30000, 7);
  for (int threads : {1, 4}) {
    for (size_t slice : {size_t{64} << 10, size_t{1} << 30}) {
      Context ctx(ContextOptions{threads});
      SessionSpec spec;
      spec.parser_name = "pattern";
      spec.parser_config = {{"pattern", test::kPattern}};
      spec.default_year = 2024;
      spec.slice_bytes = slice;
      spec.filter =
          Filter::AttrEquals("level", "ERROR") && Filter::Contains("refused");
      spec.tags = {Filter::Contains("timeout", Case::kInsensitive)};
      Result<Session> normal = Session::Create(ctx, spec);
      ASSERT_TRUE(normal.ok());
      const Results n = normal->Parse(Input::Memory("mem", Bytes(log)));
      const Results e = ExplainWith(
          ctx, spec,
          {Filter::AttrEquals("level", "ERROR"), Filter::Contains("refused")},
          log);
      std::ostringstream kept_n, kept_e;
      for (RecordView v : n) {
        kept_n << v.byte_offset() << ':' << v.line_number() << '#'
               << v.tag_mask() << '\n';
      }
      uint64_t all = 0;
      for (RecordView v : e) {
        ++all;
        // The probes agree with the filter they were split from.
        const bool both = v.batch().probe_passed(v.index(), 0) &&
                          v.batch().probe_passed(v.index(), 1);
        EXPECT_EQ(both, (v.tag_mask() & 1) != 0);
        if (v.tag_mask() == 0) continue;
        kept_e << v.byte_offset() << ':' << v.line_number() << '#'
               << v.tag_mask() << '\n';
      }
      EXPECT_EQ(kept_e.str(), kept_n.str()) << threads << ' ' << slice;
      EXPECT_EQ(all, e.inputs()[0].records_seen);
      EXPECT_EQ(e.inputs()[0].records_matched, n.inputs()[0].records_matched);
      EXPECT_EQ(e.inputs()[0].records_tagged, n.inputs()[0].records_tagged);
      // records_seen differs on purpose: the normal session's prefilter
      // never parses lines without a literal hit; explain parses them all.
      EXPECT_EQ(e.inputs()[0].records_seen, 30000u);
      EXPECT_LE(n.inputs()[0].records_seen, e.inputs()[0].records_seen);
    }
  }
}

TEST(ExplainTest, StreamsExplainToo) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x");
  Result<Session> s =
      Session::CreateExplain(ctx, spec, {Filter::Contains("x")});
  ASSERT_TRUE(s.ok());
  Stream st = s->OpenStream();
  const std::string a = "a\nb ";
  const std::string b = "x\nc\n";
  st.Feed(Bytes(a));
  st.Feed(Bytes(b), a.size(), true);
  const Results r = st.Finish();
  EXPECT_EQ(Verdicts(r, 1), "a#0:0\nb x#1:1\nc#0:0\n");
  EXPECT_EQ(r.inputs()[0].records_matched, 1u);
  EXPECT_EQ(r.inputs()[0].records_tagged, 0u);
}

// record_limit counts every record (any mask) over the whole session, and
// cuts the batch where it is reached.
TEST(ExplainTest, RecordLimitCountsEveryRecord) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  spec.filter = Filter::Contains("x");
  Result<Session> s = Session::CreateExplain(ctx, spec, {}, 4);
  ASSERT_TRUE(s.ok());
  // Results point into the input: it must outlive them.
  const std::string log = "a\nb x\nc\nd x\ne x\nf\ng\nh\ni\nj\n";
  const Results r = s->Parse(Input::Memory("mem", Bytes(log)));
  EXPECT_EQ(Verdicts(r, 0), "a#0:\nb x#1:\nc#0:\nd x#1:\n");
  EXPECT_TRUE(r.status().ok());
  ASSERT_EQ(r.inputs().size(), 1u);
  EXPECT_TRUE(r.inputs()[0].status.ok());
  EXPECT_EQ(r.inputs()[0].records_matched, 2u);
}

// The limit is the session's: inputs of one request and later requests share
// it.
TEST(ExplainTest, RecordLimitSpansInputsAndRequests) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  Result<Session> s = Session::CreateExplain(ctx, spec, {}, 3);
  ASSERT_TRUE(s.ok());
  const std::string one = "a\nb\n", two = "c\nd\n", three = "e\n", four = "f\n";
  std::vector<Input> inputs;
  inputs.push_back(Input::Memory("one", Bytes(one)));
  inputs.push_back(Input::Memory("two", Bytes(two)));
  inputs.push_back(Input::Memory("three", Bytes(three)));
  const Results r = s->Parse(std::move(inputs));
  // No filter: every record passes it (mask 1).
  EXPECT_EQ(Verdicts(r, 0), "a#1:\nb#1:\nc#1:\n");
  ASSERT_EQ(r.inputs().size(), 3u);
  EXPECT_TRUE(r.inputs()[1].status.ok());
  EXPECT_EQ(r.inputs()[2].status.code(), StatusCode::kCancelled);
  // A later request reads nothing at all.
  const Results later = s->Parse(Input::Memory("four", Bytes(four)));
  EXPECT_EQ(later.size(), 0u);
  ASSERT_EQ(later.inputs().size(), 1u);
  EXPECT_EQ(later.inputs()[0].status.code(), StatusCode::kCancelled);
  EXPECT_EQ(later.inputs()[0].records_seen, 0u);
  Stream st = s->OpenStream();
  st.Feed(Bytes(four), 0, true);
  const Results streamed = st.Finish();
  EXPECT_EQ(streamed.size(), 0u);
  EXPECT_EQ(streamed.inputs()[0].status.code(), StatusCode::kCancelled);
  EXPECT_EQ(streamed.inputs()[0].records_seen, 0u);
}

TEST(ExplainTest, RecordLimitStopsAStream) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  Result<Session> s = Session::CreateExplain(ctx, spec, {}, 2);
  ASSERT_TRUE(s.ok());
  Stream st = s->OpenStream();
  const std::string a = "a\nb\nc\n", d = "d\n";
  st.Feed(Bytes(a));
  st.Feed(Bytes(d), a.size(), true);
  const Results r = st.Finish();
  EXPECT_EQ(Verdicts(r, 0), "a#1:\nb#1:\n");
}

// Many threads and small slices: the limit is still exact, and in order.
TEST(ExplainTest, RecordLimitIsExactAcrossSlices) {
  const std::string log = test::MakePatternLog(20000, 3);
  Context ctx(ContextOptions{4});
  SessionSpec spec;
  spec.parser_name = "pattern";
  spec.parser_config = {{"pattern", test::kPattern}};
  spec.default_year = 2024;
  spec.slice_bytes = size_t{16} << 10;
  const Results all = ExplainWith(ctx, spec, {}, log);
  Result<Session> s = Session::CreateExplain(ctx, spec, {}, 7777);
  ASSERT_TRUE(s.ok());
  const Results r = s->Parse(Input::Memory("mem", Bytes(log)));
  ASSERT_EQ(r.size(), 7777u);
  size_t i = 0;
  for (RecordView v : r) {
    ASSERT_EQ(v.byte_offset(), all.at(i).byte_offset()) << i;
    ++i;
  }
}

// Without a limit nothing changes.
TEST(ExplainTest, NoRecordLimitByDefault) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  const std::string log = "a\nb\nc\n";
  const Results r = ExplainWith(ctx, spec, {}, log);
  EXPECT_EQ(r.size(), 3u);
}

}  // namespace
}  // namespace fbmp
