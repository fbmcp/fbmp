// Author: Ioannis Brant-Ioannidis

// libFuzzer target: the SIMD literal search against a naive search, and
// the regex literal extractor (must never return text the pattern does not
// need: checked loosely by running it, crash-only).

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "src/engine/filter_compile.h"
#include "src/simd/simd.h"

namespace {

char Lower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c | 0x20) : c;
}

size_t Naive(const std::string& hay, const std::vector<std::string>& lits,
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

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 3) return 0;
  const bool ci = (data[0] & 1) != 0;
  const size_t count = 1 + data[0] % 5;
  const std::string all(reinterpret_cast<const char*>(data + 1), size - 1);
  // Literals are short pieces of the front; the haystack is the rest.
  std::vector<std::string> lits;
  size_t at = 0;
  for (size_t i = 0; i < count && at < all.size(); ++i) {
    const size_t n = 1 + static_cast<uint8_t>(all[at]) % 6;
    lits.push_back(all.substr(at + 1, n));
    at += 1 + n;
  }
  if (lits.empty() || at >= all.size()) return 0;
  for (const std::string& l : lits) {
    if (l.empty()) return 0;
  }
  const std::string hay = all.substr(at);
  for (auto level : {fbmp::internal::SimdLevel::kScalar,
                     fbmp::internal::DetectSimdLevel()}) {
    fbmp::internal::LiteralSearcher s;
    if (!s.Build(lits, ci, level)) abort();
    const char* hit = s.Find(hay.data(), hay.data() + hay.size());
    const size_t got = hit == nullptr ? std::string::npos
                                      : static_cast<size_t>(hit - hay.data());
    if (got != Naive(hay, lits, ci)) abort();
  }
  bool rci = false;
  (void)fbmp::internal::RequiredRegexLiteral(all, &rci);
  return 0;
}
