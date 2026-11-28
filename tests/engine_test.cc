// Author: Ioannis Brant-Ioannidis

// Engine behaviour: determinism, prefilter equivalence, limits, callbacks.

#include <gtest/gtest.h>

#include <atomic>
#include <string>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"

namespace fbmp {
namespace {

using test::Bytes;
using test::Dump;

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
  return s->Parse(Input::Memory("mem", Bytes(data)));
}

// Every thread count and slice size gives the same records, in order, with
// the same line numbers and offsets.
TEST(EngineTest, DeterministicAcrossThreadsAndSlices) {
  const std::string log = test::MakePatternLog(40000);
  Context one(ContextOptions{1});
  SessionSpec base = PatternSpec();
  base.slice_bytes = size_t{1} << 30;
  const std::string expected = Dump(ParseWith(one, base, log));
  ASSERT_FALSE(expected.empty());
  for (int threads : {1, 2, 4, 8}) {
    Context ctx(ContextOptions{threads});
    for (size_t slice :
         {size_t{64} << 10, size_t{100} << 10, size_t{1} << 20}) {
      SessionSpec spec = PatternSpec();
      spec.slice_bytes = slice;
      EXPECT_EQ(Dump(ParseWith(ctx, spec, log)), expected)
          << "threads=" << threads << " slice=" << slice;
    }
  }
}

// The SIMD prefilter must give exactly what a full parse plus filter gives.
TEST(EngineTest, PrefilterEqualsFullParse) {
  const std::string log = test::MakePatternLog(30000, 5);
  Context ctx(ContextOptions{4});
  const std::vector<Filter> filters = {
      Filter::Contains("timeout"),
      Filter::Contains("TIMEOUT", Case::kInsensitive),
      Filter::Contains("IllegalState"),  // In stack traces only.
      Filter::ContainsAny({"refused", "miss"}),
      Filter::AttrContains("source", "disk") &&
          (Filter::AttrEquals("level", "WARN") ||
           Filter::AttrEquals("level", "ERROR")),
      Filter::Contains("123") || Filter::Contains("Foo.java"),
      Filter::Contains("no such text anywhere"),
  };
  for (const Filter& f : filters) {
    SessionSpec with = PatternSpec();
    with.filter = f;
    with.slice_bytes = size_t{64} << 10;
    // The same filter, wrapped so no literal can be extracted: no prefilter.
    SessionSpec without = PatternSpec();
    without.filter = f || Filter::TimeRange(0, 1);
    without.slice_bytes = size_t{64} << 10;
    const Results a = ParseWith(ctx, with, log);
    const Results b = ParseWith(ctx, without, log);
    EXPECT_EQ(Dump(a), Dump(b));
    EXPECT_EQ(a.inputs()[0].records_matched, b.inputs()[0].records_matched);
  }
}

TEST(EngineTest, PrefilterSkipsBytes) {
  const std::string log = test::MakePatternLog(20000, 9);
  Context ctx(ContextOptions{2});
  SessionSpec spec = PatternSpec();
  spec.filter = Filter::Contains("IllegalStateException");
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_GT(r.size(), 0u);
  EXPECT_GT(r.inputs()[0].bytes_skipped, log.size() / 2);
  for (RecordView v : r) {
    EXPECT_NE(v.attribute("stacktrace").find("IllegalStateException"),
              std::string::npos);
  }
}

TEST(EngineTest, MaxRecordsKeepsTheFirstOnes) {
  const std::string log = test::MakePatternLog(20000, 3);
  Context ctx(ContextOptions{4});
  SessionSpec all = PatternSpec();
  all.filter = Filter::AttrEquals("level", "WARN") ||
               Filter::AttrEquals("level", "ERROR");
  const Results full = ParseWith(ctx, all, log);
  SessionSpec limited = all;
  limited.limits.max_records = 100;
  limited.slice_bytes = size_t{64} << 10;
  const Results r = ParseWith(ctx, limited, log);
  ASSERT_EQ(r.size(), 100u);
  for (size_t i = 0; i < 100; ++i) {
    EXPECT_EQ(r.at(i).raw(), full.at(i).raw());
  }
}

TEST(EngineTest, CallbackGetsBatchesInOrderAndCanStop) {
  const std::string log = test::MakePatternLog(30000, 4);
  Context ctx(ContextOptions{4});
  std::string got;
  SessionSpec spec = PatternSpec();
  spec.slice_bytes = size_t{64} << 10;
  spec.copy_strings = true;
  spec.on_batch = [&](const RecordBatch& b) {
    for (size_t i = 0; i < b.size(); ++i) {
      // Rebuild a one-record Results-like dump line.
      got +=
          std::to_string(b.line_number(i)) + ":" + std::string(b.raw(i)) + "\n";
    }
    return Action::kContinue;
  };
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_EQ(r.size(), 0u);  // Callback mode collects nothing.
  std::string want;
  const Results full = ParseWith(ctx, PatternSpec(), log);
  for (RecordView v : full) {
    want += std::to_string(v.line_number()) + ":" + std::string(v.raw()) + "\n";
  }
  EXPECT_EQ(got, want);
  EXPECT_EQ(r.inputs()[0].records_matched, full.size());

  // Stop after the first batch.
  int calls = 0;
  spec.on_batch = [&](const RecordBatch&) {
    ++calls;
    return Action::kStopAll;
  };
  const Results stopped = ParseWith(ctx, spec, log);
  EXPECT_EQ(calls, 1);
  EXPECT_GT(stopped.inputs()[0].records_matched, 0u);
  EXPECT_LT(stopped.inputs()[0].records_matched, full.size());
}

TEST(EngineTest, SkipRestOfInputMovesToTheNextInput) {
  const std::string a = test::MakePatternLog(20000, 1);
  const std::string b = test::MakePatternLog(100, 2);
  Context ctx(ContextOptions{4});
  SessionSpec spec = PatternSpec();
  spec.slice_bytes = size_t{64} << 10;
  std::vector<uint32_t> inputs_seen;
  size_t first_batch = 0;
  spec.on_batch = [&](const RecordBatch& batch) {
    if (inputs_seen.empty()) first_batch = batch.size();
    inputs_seen.push_back(batch.input_index());
    return batch.input_index() == 0 ? Action::kSkipRestOfInput
                                    : Action::kContinue;
  };
  Result<Session> s = Session::Create(ctx, spec);
  ASSERT_TRUE(s.ok());
  std::vector<Input> inputs;
  inputs.push_back(Input::Memory("a", Bytes(a)));
  inputs.push_back(Input::Memory("b", Bytes(b)));
  const Results r = s->Parse(std::move(inputs));
  ASSERT_GE(inputs_seen.size(), 2u);
  EXPECT_EQ(inputs_seen[0], 0u);
  EXPECT_EQ(inputs_seen[1], 1u);
  EXPECT_EQ(r.inputs()[1].records_matched, r.inputs()[1].records_seen);
  // Only the first batch of input 0 was delivered. How much more of it was
  // parsed before the stop took effect depends on timing.
  EXPECT_EQ(r.inputs()[0].records_matched, first_batch);
  EXPECT_LE(r.inputs()[0].records_matched, r.inputs()[0].records_seen);
}

TEST(EngineTest, AssumeSortedSkipsSlicesWithSameResult) {
  const std::string log = test::MakePatternLog(60000, 8);
  Context ctx(ContextOptions{4});
  // 2024-05-01T13:00:00Z .. 13:10:00Z.
  const int64_t from = int64_t{1714568400} * 1'000'000'000;
  const int64_t to = from + int64_t{600} * 1'000'000'000;
  SessionSpec spec = PatternSpec();
  spec.filter = Filter::TimeRange(from, to);
  spec.slice_bytes = size_t{64} << 10;
  const Results plain = ParseWith(ctx, spec, log);
  spec.assume_sorted = true;
  const Results sorted = ParseWith(ctx, spec, log);
  EXPECT_GT(plain.size(), 0u);
  EXPECT_EQ(Dump(sorted), Dump(plain));
  EXPECT_GT(sorted.inputs()[0].bytes_skipped, log.size() / 2);
}

TEST(EngineTest, CancelStopsTheRequest) {
  const std::string log = test::MakePatternLog(20000, 6);
  Context ctx(ContextOptions{2});
  SessionSpec spec = PatternSpec();
  spec.cancel.Cancel();
  const Results r = ParseWith(ctx, spec, log);
  EXPECT_EQ(r.size(), 0u);
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kCancelled);
}

TEST(EngineTest, CopyStringsResultsOutliveTheInput) {
  Context ctx(ContextOptions{2});
  SessionSpec spec = PatternSpec();
  spec.copy_strings = true;
  Results r;
  std::string expected;
  {
    std::string log = test::MakePatternLog(500, 2);
    Result<Session> s = Session::Create(ctx, spec);
    r = s->Parse(Input::Memory("m", Bytes(log)));
    expected = Dump(r);
    std::fill(log.begin(), log.end(), '#');
  }
  EXPECT_EQ(Dump(r), expected);
  EXPECT_EQ(Dump(r).find('#'), std::string::npos);
}

TEST(EngineTest, BomCrlfAndNoFinalNewline) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  const std::string data =
      "\xEF\xBB\xBF"
      "first\r\nsecond";
  const Results r = ParseWith(ctx, spec, data);
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r.at(0).attribute("msg"), "first");
  EXPECT_EQ(r.at(0).byte_offset(), 3u);
  EXPECT_EQ(r.at(1).attribute("msg"), "second");
}

TEST(EngineTest, MultilineLimitTruncates) {
  Context ctx(ContextOptions{1});
  SessionSpec spec = PatternSpec();
  spec.limits.max_record_bytes = 80;
  std::string log = "2024-05-01T12:30:45Z [ERROR] t-1 a.b: failed\n";
  for (int i = 0; i < 10; ++i) log += "\tat frame" + std::to_string(i) + "\n";
  log += "2024-05-01T12:30:46Z [INFO] t-1 a.b: next\n";
  const Results r = ParseWith(ctx, spec, log);
  ASSERT_EQ(r.size(), 2u);
  EXPECT_TRUE(r.at(0).flags() & kRecordTruncated);
  EXPECT_LE(r.at(0).raw().size(), 80u);
  EXPECT_EQ(r.at(1).attribute("msg"), "next");
  EXPECT_EQ(r.at(1).line_number(), 12u);
}

TEST(EngineTest, EmptyInputAndUnknownParser) {
  Context ctx(ContextOptions{1});
  SessionSpec spec = PatternSpec();
  EXPECT_EQ(ParseWith(ctx, spec, "").size(), 0u);
  SessionSpec bad;
  bad.parser_name = "no-such-parser";
  EXPECT_EQ(Session::Create(ctx, bad).status().code(), StatusCode::kNotFound);
  const Results r = Parse(ctx, bad, {});
  EXPECT_EQ(r.status().code(), StatusCode::kNotFound);
}

}  // namespace
}  // namespace fbmp
