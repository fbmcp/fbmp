// Author: Ioannis Brant-Ioannidis

#include <algorithm>
#include <bit>
#include <cstring>

#include "src/core/compiler.h"
#include "src/platform/cpu.h"
#include "src/simd/simd.h"

namespace fbmp::internal {

namespace {

FBMP_ALWAYS_INLINE bool IsAlpha(uint8_t c) {
  return static_cast<uint8_t>((c | 0x20) - 'a') < 26;
}

FBMP_ALWAYS_INLINE uint8_t Lower(uint8_t c) {
  return IsAlpha(c) ? static_cast<uint8_t>(c | 0x20) : c;
}

// How common a byte is in log text (higher: more common). Used to pick the
// two rarest bytes of a literal for the packed-pair search; a rare byte
// means few false candidates.
int Commonness(uint8_t c) {
  if (c == ' ') return 255;
  if (c >= 0x80 || c < 0x20) return c == '\t' ? 120 : 10;
  if (std::strchr("etaoinsr", c) != nullptr) return 220;
  if (std::strchr("lcdumhpfgybwv", c) != nullptr) return 180;
  if (c >= 'a' && c <= 'z') return 120;  // k x j q z
  if (c >= '0' && c <= '9') return c <= '2' ? 200 : 170;
  if (std::strchr(".:-,/=_\"[]()", c) != nullptr) return 160;
  if (c >= 'A' && c <= 'Z') {
    return std::strchr("EATIONSR", c) != nullptr ? 110 : 80;
  }
  return 50;  // Other punctuation.
}

}  // namespace

std::string_view SimdLevelName(SimdLevel level) {
  switch (level) {
    case SimdLevel::kNeon:
      return "neon";
    case SimdLevel::kAvx2:
      return "avx2";
    case SimdLevel::kScalar:
      break;
  }
  return "scalar";
}

SimdLevel DetectSimdLevel() {
  const CpuInfo& cpu = GetCpuInfo();
#if defined(FBMP_ARCH_ARM64)
  if (cpu.has_neon) return SimdLevel::kNeon;
#elif defined(FBMP_ARCH_X64)
  if (cpu.has_avx2) return SimdLevel::kAvx2;
#endif
  (void)cpu;
  return SimdLevel::kScalar;
}

CountByteFn GetCountByte(SimdLevel level) {
  switch (level) {
#if defined(FBMP_ARCH_ARM64)
    case SimdLevel::kNeon:
      return &neon::CountByte;
#endif
#if defined(FBMP_ARCH_X64)
    case SimdLevel::kAvx2:
      return &avx2::CountByte;
#endif
    default:
      return &scalar::CountByte;
  }
}

bool LiteralSearcher::Matches(const char* p, std::string_view lit, bool ci) {
  if (!ci) return std::memcmp(p, lit.data(), lit.size()) == 0;
  for (size_t i = 0; i < lit.size(); ++i) {
    if (Lower(static_cast<uint8_t>(p[i])) != static_cast<uint8_t>(lit[i])) {
      return false;
    }
  }
  return true;
}

bool LiteralSearcher::Build(const std::vector<std::string>& literals,
                            bool case_insensitive, SimdLevel level) {
  find_ = nullptr;
  if (literals.empty() || literals.size() > kMaxLiterals) return false;
  ci_ = case_insensitive;
  literals_.clear();
  min_len_ = SIZE_MAX;
  for (const std::string& lit : literals) {
    if (lit.empty()) return false;
    std::string folded = lit;
    if (ci_) {
      for (char& c : folded) {
        c = static_cast<char>(Lower(static_cast<uint8_t>(c)));
      }
    }
    if (std::find(literals_.begin(), literals_.end(), folded) ==
        literals_.end()) {
      literals_.push_back(std::move(folded));
    }
    min_len_ = std::min(min_len_, lit.size());
  }

  if (literals_.size() == 1) {
    const std::string& n = literals_[0];
    pair_ = PackedPair{};
    pair_.needle = n;
    // Rarest and second-rarest positions.
    size_t best = 0;
    for (size_t i = 1; i < n.size(); ++i) {
      if (Commonness(static_cast<uint8_t>(n[i])) <
          Commonness(static_cast<uint8_t>(n[best]))) {
        best = i;
      }
    }
    size_t second = best;
    for (size_t i = 0; i < n.size(); ++i) {
      if (i == best || n[i] == n[best]) continue;
      if (second == best || Commonness(static_cast<uint8_t>(n[i])) <
                                Commonness(static_cast<uint8_t>(n[second]))) {
        second = i;
      }
    }
    if (second == best && n.size() > 1) second = best == 0 ? 1 : 0;
    pair_.i1 = std::min(best, second);
    pair_.i2 = std::max(best, second);
    pair_.b1 = static_cast<uint8_t>(n[pair_.i1]);
    pair_.b2 = static_cast<uint8_t>(n[pair_.i2]);
    pair_.fold1 = (ci_ && IsAlpha(pair_.b1)) ? 0x20 : 0;
    pair_.fold2 = (ci_ && IsAlpha(pair_.b2)) ? 0x20 : 0;
    switch (level) {
#if defined(FBMP_ARCH_ARM64)
      case SimdLevel::kNeon:
        find_ = [](const LiteralSearcher& s, const char* b, const char* e) {
          return neon::FindPair(s, b, e);
        };
        break;
#endif
#if defined(FBMP_ARCH_X64)
      case SimdLevel::kAvx2:
        find_ = [](const LiteralSearcher& s, const char* b, const char* e) {
          return avx2::FindPair(s, b, e);
        };
        break;
#endif
      default:
        find_ = [](const LiteralSearcher& s, const char* b, const char* e) {
          return scalar::FindPair(s, b, e);
        };
    }
    return true;
  }

  teddy_ = Teddy{};
  teddy_.m = static_cast<int>(std::min<size_t>(3, min_len_));
  teddy_.bucket_of.resize(literals_.size());
  teddy_.buckets.assign(8, {});
  for (size_t i = 0; i < literals_.size(); ++i) {
    const uint8_t bucket = static_cast<uint8_t>(i % 8);
    const uint8_t bit = static_cast<uint8_t>(1u << bucket);
    teddy_.bucket_of[i] = bucket;
    teddy_.buckets[bucket].push_back(static_cast<uint16_t>(i));
    for (int k = 0; k < teddy_.m; ++k) {
      const uint8_t c = static_cast<uint8_t>(literals_[i][k]);
      uint8_t variants[2] = {c, c};
      if (ci_ && IsAlpha(c)) {
        variants[0] = static_cast<uint8_t>(c | 0x20);
        variants[1] = static_cast<uint8_t>(c & ~0x20);
      }
      for (uint8_t v : variants) {
        teddy_.lo[k][v & 0xF] |= bit;
        teddy_.hi[k][v >> 4] |= bit;
        teddy_.exact[k][v] |= bit;
      }
    }
  }
  switch (level) {
#if defined(FBMP_ARCH_ARM64)
    case SimdLevel::kNeon:
      find_ = [](const LiteralSearcher& s, const char* b, const char* e) {
        return neon::FindTeddy(s, b, e);
      };
      break;
#endif
#if defined(FBMP_ARCH_X64)
    case SimdLevel::kAvx2:
      find_ = [](const LiteralSearcher& s, const char* b, const char* e) {
        return avx2::FindTeddy(s, b, e);
      };
      break;
#endif
    default:
      find_ = [](const LiteralSearcher& s, const char* b, const char* e) {
        return scalar::FindTeddy(s, b, e);
      };
  }
  return true;
}

const char* LiteralSearcher::Find(const char* begin, const char* end) const {
  if (begin >= end || static_cast<size_t>(end - begin) < min_len_) {
    return nullptr;
  }
  return find_(*this, begin, end);
}

const char* ScanPairScalar(const LiteralSearcher& s, const char* b,
                           const char* e) {
  const LiteralSearcher::PackedPair& pp = s.pair();
  const size_t n = pp.needle.size();
  if (static_cast<size_t>(e - b) < n) return nullptr;
  const char* last = e - n;
  for (const char* p = b; p <= last; ++p) {
    if ((static_cast<uint8_t>(p[pp.i1]) | pp.fold1) != pp.b1) continue;
    if ((static_cast<uint8_t>(p[pp.i2]) | pp.fold2) != pp.b2) continue;
    if (LiteralSearcher::Matches(p, pp.needle, s.case_insensitive())) return p;
  }
  return nullptr;
}

const char* VerifyTeddy(const LiteralSearcher& s, const char* p,
                        const char* end, uint8_t bits) {
  const LiteralSearcher::Teddy& t = s.teddy();
  while (bits != 0) {
    const int bucket = std::countr_zero(static_cast<unsigned>(bits));
    bits = static_cast<uint8_t>(bits & (bits - 1));
    for (uint16_t li : t.buckets[static_cast<size_t>(bucket)]) {
      const std::string& lit = s.literals()[li];
      if (static_cast<size_t>(end - p) >= lit.size() &&
          LiteralSearcher::Matches(p, lit, s.case_insensitive())) {
        return p;
      }
    }
  }
  return nullptr;
}

const char* ScanTeddyScalar(const LiteralSearcher& s, const char* b,
                            const char* e) {
  const LiteralSearcher::Teddy& t = s.teddy();
  const size_t m = static_cast<size_t>(t.m);
  if (static_cast<size_t>(e - b) < s.min_length()) return nullptr;
  const char* last = e - s.min_length();
  for (const char* p = b; p <= last; ++p) {
    uint8_t bits = t.exact[0][static_cast<uint8_t>(p[0])];
    if (bits == 0) continue;
    if (m > 1) bits &= t.exact[1][static_cast<uint8_t>(p[1])];
    if (m > 2) bits &= t.exact[2][static_cast<uint8_t>(p[2])];
    if (bits == 0) continue;
    if (const char* hit = VerifyTeddy(s, p, e, bits)) return hit;
  }
  return nullptr;
}

const char* FindLastNewline(const char* begin, const char* end) {
  const char* p = end;
  // Eight bytes at a time: a zero byte in (word ^ 0x0A0A...) marks a '\n'.
  while (p - begin >= 8) {
    const uint64_t w = Load64Le(reinterpret_cast<const uint8_t*>(p - 8)) ^
                       0x0A0A0A0A0A0A0A0AULL;
    const uint64_t z = (w - 0x0101010101010101ULL) & ~w & 0x8080808080808080ULL;
    if (z != 0) {
      for (const char* q = p - 1; q >= p - 8; --q) {
        if (*q == '\n') return q;
      }
    }
    p -= 8;
  }
  while (p > begin) {
    --p;
    if (*p == '\n') return p;
  }
  return nullptr;
}

namespace scalar {

size_t CountByte(const uint8_t* p, size_t n, uint8_t c) {
  size_t count = 0;
  for (size_t i = 0; i < n; ++i) count += p[i] == c;
  return count;
}

const char* FindPair(const LiteralSearcher& s, const char* b, const char* e) {
  return ScanPairScalar(s, b, e);
}

const char* FindTeddy(const LiteralSearcher& s, const char* b, const char* e) {
  return ScanTeddyScalar(s, b, e);
}

}  // namespace scalar

}  // namespace fbmp::internal
