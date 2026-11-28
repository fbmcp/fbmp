// Author: Ioannis Brant-Ioannidis

// Differential tests: every SIMD kernel against a plain reference, on
// random and adversarial buffers (block edges, case variants, overlaps).

#include "src/simd/simd.h"

#include <gtest/gtest.h>

#include <random>
#include <string>
#include <vector>

#include "fbmp/lines.h"

namespace fbmp::internal {
namespace {

std::vector<SimdLevel> Levels() {
  std::vector<SimdLevel> v = {SimdLevel::kScalar};
  if (DetectSimdLevel() != SimdLevel::kScalar) v.push_back(DetectSimdLevel());
  return v;
}

char Lower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c | 0x20) : c;
}

// First position where any literal starts, or npos.
size_t NaiveFind(const std::string& hay, const std::vector<std::string>& lits,
                 bool ci) {
  for (size_t i = 0; i < hay.size(); ++i) {
    for (const std::string& lit : lits) {
      if (i + lit.size() > hay.size()) continue;
      bool ok = true;
      for (size_t k = 0; k < lit.size() && ok; ++k) {
        ok = ci ? Lower(hay[i + k]) == Lower(lit[k]) : hay[i + k] == lit[k];
      }
      if (ok) return i;
    }
  }
  return std::string::npos;
}

std::string RandomText(std::mt19937& rng, size_t n,
                       const std::string& alphabet) {
  std::string s(n, ' ');
  for (char& c : s) c = alphabet[rng() % alphabet.size()];
  return s;
}

TEST(SimdTest, CountByteMatchesReference) {
  std::mt19937 rng(7);
  for (SimdLevel level : Levels()) {
    const CountByteFn count = GetCountByte(level);
    for (size_t n : {size_t{0}, size_t{1}, size_t{15}, size_t{16}, size_t{63},
                     size_t{64}, size_t{65}, size_t{127}, size_t{128},
                     size_t{1000}, size_t{4096 * 5 + 3}, size_t{200000}}) {
      const std::string s = RandomText(rng, n, "ab\n\n");
      size_t expected = 0;
      for (char c : s) expected += c == '\n';
      EXPECT_EQ(
          count(reinterpret_cast<const uint8_t*>(s.data()), s.size(), '\n'),
          expected)
          << SimdLevelName(level) << " n=" << n;
    }
    // All newlines: the byte counters must not overflow.
    const std::string all(100000, '\n');
    EXPECT_EQ(
        count(reinterpret_cast<const uint8_t*>(all.data()), all.size(), '\n'),
        all.size());
  }
}

TEST(SimdTest, SingleLiteralMatchesReference) {
  std::mt19937 rng(11);
  const std::vector<std::string> needles = {
      "x",    "ab", "timeout", "Ab.C", "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz",
      "a\nb", "aa"};
  for (SimdLevel level : Levels()) {
    for (bool ci : {false, true}) {
      for (const std::string& needle : needles) {
        LiteralSearcher s;
        ASSERT_TRUE(s.Build({needle}, ci, level));
        for (int round = 0; round < 300; ++round) {
          std::string hay = RandomText(rng, rng() % 300, "abcABC .\nxz");
          // Plant the needle (maybe in another case) at a random place.
          if (rng() % 2 == 0 && hay.size() > needle.size()) {
            const size_t at = rng() % (hay.size() - needle.size());
            for (size_t k = 0; k < needle.size(); ++k) {
              char c = needle[k];
              if (ci && rng() % 2 == 0 && c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 32);
              }
              hay[at + k] = c;
            }
          }
          const char* hit = s.Find(hay.data(), hay.data() + hay.size());
          const size_t expected = NaiveFind(hay, {needle}, ci);
          const size_t got = hit == nullptr
                                 ? std::string::npos
                                 : static_cast<size_t>(hit - hay.data());
          ASSERT_EQ(got, expected)
              << SimdLevelName(level) << " needle=" << needle << " ci=" << ci
              << " hay=" << hay;
        }
      }
    }
  }
}

TEST(SimdTest, TeddyMatchesReference) {
  std::mt19937 rng(13);
  const std::vector<std::vector<std::string>> sets = {
      {"ab", "cd"},
      {"error", "warn", "fatal"},
      {"a", "bc", "def"},
      {"timeout", "refused", "reset", "closed", "denied", "abort", "panic",
       "oom", "kill", "segv"},
  };
  for (SimdLevel level : Levels()) {
    for (bool ci : {false, true}) {
      for (const auto& lits : sets) {
        LiteralSearcher s;
        ASSERT_TRUE(s.Build(lits, ci, level));
        for (int round = 0; round < 300; ++round) {
          std::string hay = RandomText(rng, rng() % 400, "abcdefortwnpAEF ");
          const char* hit = s.Find(hay.data(), hay.data() + hay.size());
          const size_t expected = NaiveFind(hay, lits, ci);
          const size_t got = hit == nullptr
                                 ? std::string::npos
                                 : static_cast<size_t>(hit - hay.data());
          ASSERT_EQ(got, expected)
              << SimdLevelName(level) << " ci=" << ci << " hay=" << hay;
        }
      }
    }
  }
}

TEST(SimdTest, LiteralAtBlockEdges) {
  for (SimdLevel level : Levels()) {
    LiteralSearcher one;
    ASSERT_TRUE(one.Build({"needle"}, false, level));
    LiteralSearcher many;
    ASSERT_TRUE(many.Build({"needle", "other"}, false, level));
    for (size_t len = 6; len < 200; ++len) {
      for (size_t at = 0; at + 6 <= len; ++at) {
        std::string hay(len, '.');
        hay.replace(at, 6, "needle");
        for (const LiteralSearcher* s : {&one, &many}) {
          const char* hit = s->Find(hay.data(), hay.data() + hay.size());
          ASSERT_NE(hit, nullptr) << len << " " << at;
          ASSERT_EQ(static_cast<size_t>(hit - hay.data()), at);
        }
      }
    }
  }
}

TEST(SimdTest, FindLastNewline) {
  std::mt19937 rng(17);
  for (int round = 0; round < 2000; ++round) {
    const std::string s = RandomText(rng, rng() % 100, "abcdefg\n");
    const char* got = FindLastNewline(s.data(), s.data() + s.size());
    const size_t expected = s.rfind('\n');
    if (expected == std::string::npos) {
      ASSERT_EQ(got, nullptr);
    } else {
      ASSERT_EQ(static_cast<size_t>(got - s.data()), expected);
    }
  }
}

TEST(SimdTest, LineScannerMatchesSplit) {
  std::mt19937 rng(19);
  for (int round = 0; round < 3000; ++round) {
    const std::string s = RandomText(rng, rng() % 300, "ab\n\r");
    std::vector<std::string> expected;
    size_t p = 0;
    while (p < s.size()) {
      size_t nl = s.find('\n', p);
      if (nl == std::string::npos) nl = s.size();
      std::string line = s.substr(p, nl - p);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      expected.push_back(line);
      p = nl + 1;
    }
    std::vector<std::string> got;
    LineScanner scan(s.data(), s.data() + s.size());
    std::string_view line;
    while (scan.Next(&line)) got.emplace_back(line);
    ASSERT_EQ(got, expected) << s;
  }
}

}  // namespace
}  // namespace fbmp::internal
