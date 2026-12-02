// Author: Ioannis Brant-Ioannidis

// Context limits: thread count from the CPU limit, the RAM-aware memory
// budget, the window size and the default max_input_bytes it gives.

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <string>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "src/engine/engine.h"
#include "src/platform/cpu.h"
#include "src/platform/cpu_governor.h"
#include "src/platform/thread_pool.h"

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace fbmp {
namespace {

using internal::ContextLimits;
using internal::CpuInfo;
using internal::ResolveContext;

constexpr uint64_t kMB = uint64_t{1} << 20;
constexpr uint64_t kGB = uint64_t{1} << 30;

CpuInfo Cpu(int performance, int logical, uint64_t ram) {
  CpuInfo c;
  c.performance_cores = performance;
  c.logical_cpus = logical;
  c.physical_memory = ram;
  return c;
}

ContextOptions Options(int threads, int percent, uint64_t budget = 0) {
  ContextOptions o;
  o.threads = threads;
  o.max_cpu_percent = percent;
  o.memory_budget = budget;
  return o;
}

TEST(ContextLimitsTest, BudgetFollowsRam) {
  // 8 GB PC: budget 75%, window capped at 1 GB.
  ContextLimits l = ResolveContext({}, Cpu(4, 4, 8 * kGB));
  EXPECT_EQ(l.memory_budget, 8 * kGB / 100 * 75);
  EXPECT_EQ(l.window_bytes, 1 * kGB);
  // 2 GB: budget 1.5 GB, window 768 MB.
  l = ResolveContext({}, Cpu(4, 4, 2 * kGB));
  EXPECT_EQ(l.memory_budget, 2 * kGB / 100 * 75);
  EXPECT_EQ(l.window_bytes, 2 * kGB / 100 * 75 / 2);
  // Big machines stop at 16 GB; the window at 1 GB.
  l = ResolveContext({}, Cpu(4, 4, 256 * kGB));
  EXPECT_EQ(l.memory_budget, 16 * kGB);
  EXPECT_EQ(l.window_bytes, 1 * kGB);
  // RAM unknown: 1 GB.
  l = ResolveContext({}, Cpu(4, 4, 0));
  EXPECT_EQ(l.memory_budget, 1 * kGB);
  EXPECT_EQ(l.window_bytes, 512 * kMB);
}

TEST(ContextLimitsTest, BudgetShareAndCapCanBeSet) {
  ContextOptions o;
  o.memory_budget_percent = 25;
  EXPECT_EQ(ResolveContext(o, Cpu(4, 4, 8 * kGB)).memory_budget,
            8 * kGB / 100 * 25);
  o.max_memory_budget = 1 * kGB;
  EXPECT_EQ(ResolveContext(o, Cpu(4, 4, 8 * kGB)).memory_budget, 1 * kGB);
  // Above 100 is clamped; the cap applies to the RAM share only.
  o.memory_budget_percent = 500;
  o.max_memory_budget = 64 * kGB;
  EXPECT_EQ(ResolveContext(o, Cpu(4, 4, 8 * kGB)).memory_budget,
            8 * kGB / 100 * 100);
  o.memory_budget = 300 * kMB;
  EXPECT_EQ(ResolveContext(o, Cpu(4, 4, 8 * kGB)).memory_budget, 300 * kMB);
}

TEST(ContextLimitsTest, ExplicitBudgetWins) {
  ContextLimits l =
      ResolveContext(Options(0, 100, 300 * kMB), Cpu(4, 4, 64 * kGB));
  EXPECT_EQ(l.memory_budget, 300 * kMB);
  EXPECT_EQ(l.window_bytes, 150 * kMB);
  // A tiny budget still keeps a 64 MB window.
  l = ResolveContext(Options(0, 100, 1 * kMB), Cpu(4, 4, 64 * kGB));
  EXPECT_EQ(l.memory_budget, 1 * kMB);
  EXPECT_EQ(l.window_bytes, 64 * kMB);
}

TEST(ContextLimitsTest, CpuPercentClampsAndCapsThreads) {
  const CpuInfo cpu = Cpu(4, 4, 8 * kGB);
  // Default: the performance cores, no limit.
  ContextLimits l = ResolveContext({}, cpu);
  EXPECT_EQ(l.threads, 4);
  EXPECT_EQ(l.max_cpu_percent, 100);
  EXPECT_EQ(l.busy_cores, 0.0);
  // 90% of 4 cores is 3.6: 4 threads, paced by the pool.
  l = ResolveContext(Options(0, 90), cpu);
  EXPECT_EQ(l.threads, 4);
  EXPECT_EQ(l.max_cpu_percent, 90);
  EXPECT_DOUBLE_EQ(l.busy_cores, 3.6);
  l = ResolveContext(Options(0, 50), cpu);
  EXPECT_EQ(l.threads, 2);
  EXPECT_DOUBLE_EQ(l.busy_cores, 2.0);
  l = ResolveContext(Options(0, 1), cpu);
  EXPECT_EQ(l.threads, 1);
  // Explicit threads above the limit are lowered.
  l = ResolveContext(Options(8, 50), cpu);
  EXPECT_EQ(l.threads, 2);
  // Without a limit, explicit threads are kept as asked.
  l = ResolveContext(Options(8, 100), cpu);
  EXPECT_EQ(l.threads, 8);
  // 0 and negative mean the default; above 100 is clamped.
  EXPECT_EQ(ResolveContext(Options(0, 0), cpu).max_cpu_percent, 100);
  EXPECT_EQ(ResolveContext(Options(0, -5), cpu).max_cpu_percent, 100);
  EXPECT_EQ(ResolveContext(Options(0, 250), cpu).max_cpu_percent, 100);
}

TEST(ContextLimitsTest, ContextReportsResolvedValues) {
  Context ctx(Options(2, 70, 512 * kMB));
  EXPECT_EQ(ctx.memory_budget(), 512 * kMB);
  EXPECT_EQ(ctx.max_cpu_percent(), 70);
  EXPECT_GE(ctx.threads(), 1);
  EXPECT_LE(ctx.threads(), 2);
}

// Fills a decoded input with `lines` log lines; every 10,000th has "needle".
Decoder LogDecoder(int input, std::atomic<int>* decoded) {
  return [input, decoded](std::span<uint8_t> out) {
    std::string line;
    size_t pos = 0;
    for (uint64_t n = 0; pos < out.size(); ++n) {
      line = "2024-05-01T10:00:00Z INFO input " + std::to_string(input) +
             " line " + std::to_string(n) +
             (n % 10000 == 0 ? " needle" : " filler text") + "\n";
      const size_t take = std::min(line.size(), out.size() - pos);
      std::memcpy(out.data() + pos, line.data(), take);
      pos += take;
    }
    decoded->fetch_add(1);
    return Status();
  };
}

// The default max_input_bytes is the Context's budget; an explicit value
// overrides it.
TEST(ContextLimitsTest, MaxInputBytesDefaultsToBudget) {
  Context ctx(Options(1, 100, 1 * kMB));
  std::atomic<int> decoded{0};
  SessionSpec spec;
  spec.parser_name = "lines";
  Result<Session> s = Session::Create(ctx, spec);
  ASSERT_TRUE(s.ok());
  Results r = s->Parse(Input::Decoded("big", 2 * kMB, LogDecoder(0, &decoded)));
  ASSERT_EQ(r.inputs().size(), 1u);
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kLimitExceeded);

  spec.limits.max_input_bytes = 4 * kMB;
  s = Session::Create(ctx, spec);
  ASSERT_TRUE(s.ok());
  r = s->Parse(Input::Decoded("big", 2 * kMB, LogDecoder(0, &decoded)));
  EXPECT_TRUE(r.inputs()[0].status.ok());
}

// A small budget cuts the inputs into more windows. Records must be the same
// as with one big window.
TEST(ContextLimitsTest, SmallWindowGivesSameRecords) {
  constexpr int kInputs = 4;
  constexpr uint64_t kInputBytes = 24 * kMB;
  auto run = [&](uint64_t budget, int* decoded_at_first_batch) {
    Context ctx(Options(4, 100, budget));
    std::atomic<int> decoded{0};
    std::vector<Input> inputs;
    for (int i = 0; i < kInputs; ++i) {
      inputs.push_back(Input::Decoded("in" + std::to_string(i), kInputBytes,
                                      LogDecoder(i, &decoded)));
    }
    SessionSpec spec;
    spec.parser_name = "lines";
    spec.filter = Filter::Contains("needle");
    spec.copy_strings = true;
    std::string out;
    *decoded_at_first_batch = -1;
    spec.on_batch = [&](const RecordBatch& b) {
      if (*decoded_at_first_batch < 0) *decoded_at_first_batch = decoded.load();
      for (size_t i = 0; i < b.size(); ++i) {
        out.append(b.raw(i));
        out.push_back('\n');
      }
      return Action::kContinue;
    };
    Result<Session> s = Session::Create(ctx, std::move(spec));
    EXPECT_TRUE(s.ok());
    Results r = s->Parse(std::move(inputs));
    for (const InputResult& ir : r.inputs()) EXPECT_TRUE(ir.status.ok());
    return out;
  };
  int big_first = 0;
  int small_first = 0;
  const std::string big = run(4 * kGB, &big_first);        // 1 GB window.
  const std::string small = run(128 * kMB, &small_first);  // 64 MB window.
  ASSERT_FALSE(big.empty());
  EXPECT_EQ(small, big);
  // One window holds all four inputs; the 64 MB window holds two.
  EXPECT_EQ(big_first, kInputs);
  EXPECT_EQ(small_first, 2);
}

// The pool is governed only when the cap is below its thread count.
TEST(CpuGovernorTest, OnlyWhenNeeded) {
  EXPECT_FALSE(internal::ThreadPool(4).governed());
  EXPECT_FALSE(internal::ThreadPool(4, 4.0).governed());
  EXPECT_FALSE(internal::ThreadPool(2, 3.6).governed());
  EXPECT_TRUE(internal::ThreadPool(4, 3.6).governed());
}

#if !defined(_WIN32)
double ProcessCpuSeconds() {
  rusage u{};
  getrusage(RUSAGE_SELF, &u);
  return static_cast<double>(u.ru_utime.tv_sec + u.ru_stime.tv_sec) +
         static_cast<double>(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

// Four threads capped at 1.5 cores: the measured CPU use stays near 1.5.
TEST(CpuGovernorTest, CapsMeasuredCpu) {
  if (internal::GetCpuInfo().logical_cpus < 4) GTEST_SKIP();
  constexpr double kCores = 1.5;
  internal::ThreadPool pool(4, kCores);
  ASSERT_TRUE(pool.governed());
  std::atomic<uint64_t> sink{0};
  auto spin = [&](size_t) {
    // About 2 ms of work, like a parse slice.
    const auto end =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
    uint64_t x = 0;
    while (std::chrono::steady_clock::now() < end) ++x;
    sink.fetch_add(x, std::memory_order_relaxed);
  };
  const double cpu0 = ProcessCpuSeconds();
  const auto wall0 = std::chrono::steady_clock::now();
  pool.ParallelFor(400, spin);  // 0.8 s of work: ~0.53 s at 1.5 cores.
  const double wall =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0)
          .count();
  const double busy = (ProcessCpuSeconds() - cpu0) / wall;
  EXPECT_LE(busy, kCores * 1.1) << "wall " << wall;
  EXPECT_GE(busy, kCores * 0.7) << "wall " << wall;  // Not starved either.
}
#endif

// A CPU limit changes only the speed, never the records.
TEST(CpuGovernorTest, SameRecordsUnderLimit) {
  const std::string log = test::MakePatternLog(40000);
  auto run = [&](int percent) {
    Context ctx(Options(4, percent));
    SessionSpec spec;
    spec.parser_name = "pattern";
    spec.parser_config = {{"pattern", test::kPattern}};
    spec.default_year = 2024;
    spec.slice_bytes = size_t{64} << 10;
    Result<Session> s = Session::Create(ctx, std::move(spec));
    EXPECT_TRUE(s.ok());
    return test::Dump(s->Parse(Input::Memory("mem", test::Bytes(log))));
  };
  const std::string expected = run(100);
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(run(15), expected);
  EXPECT_EQ(run(35), expected);
}

}  // namespace
}  // namespace fbmp
