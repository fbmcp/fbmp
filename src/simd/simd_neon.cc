// Author: Ioannis Brant-Ioannidis

// ARM64 NEON kernels. NEON is part of the ARM64 baseline, so no runtime
// check is needed beyond the architecture.

#include "src/core/compiler.h"
#include "src/simd/simd.h"

#if defined(FBMP_ARCH_ARM64)

#include <arm_neon.h>

#include <algorithm>
#include <bit>

namespace fbmp::internal::neon {

namespace {

// 4 bits per byte: nibble i is 0xF when byte i of `eq` is 0xFF.
FBMP_ALWAYS_INLINE uint64_t NibbleMask(uint8x16_t eq) {
  return vget_lane_u64(
      vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)), 0);
}

}  // namespace

size_t CountByte(const uint8_t* p, size_t n, uint8_t c) {
  const uint8x16_t needle = vdupq_n_u8(c);
  size_t count = 0;
  size_t i = 0;
  // Each compare gives 0xFF (-1) per match; subtracting it adds one. A
  // byte lane gets up to 4 per round, so flush after 63 rounds.
  while (i + 64 <= n) {
    uint8x16_t acc = vdupq_n_u8(0);
    const size_t rounds_end = std::min(n - 63, i + 64 * 63);
    for (; i < rounds_end; i += 64) {
      acc = vsubq_u8(acc, vceqq_u8(vld1q_u8(p + i), needle));
      acc = vsubq_u8(acc, vceqq_u8(vld1q_u8(p + i + 16), needle));
      acc = vsubq_u8(acc, vceqq_u8(vld1q_u8(p + i + 32), needle));
      acc = vsubq_u8(acc, vceqq_u8(vld1q_u8(p + i + 48), needle));
    }
    // At most 252 per lane; vaddlvq widens while adding.
    count += vaddlvq_u8(acc);
  }
  for (; i < n; ++i) count += p[i] == c;
  return count;
}

namespace {

template <bool kCi>
const char* FindPairImpl(const LiteralSearcher& s, const char* b,
                         const char* e) {
  const LiteralSearcher::PackedPair& pp = s.pair();
  const size_t n = pp.needle.size();
  if (static_cast<size_t>(e - b) < n) return nullptr;
  const uint8x16_t v1 = vdupq_n_u8(pp.b1);
  const uint8x16_t v2 = vdupq_n_u8(pp.b2);
  const uint8x16_t f1 = vdupq_n_u8(pp.fold1);
  const uint8x16_t f2 = vdupq_n_u8(pp.fold2);
  const size_t i1 = pp.i1;
  const size_t i2 = pp.i2;
  const char* p = b;
  const size_t reach = std::max(i2 + 16, n + 15);
  while (static_cast<size_t>(e - p) >= reach) {
    const uint8_t* q = reinterpret_cast<const uint8_t*>(p);
    uint8x16_t a = vld1q_u8(q + i1);
    uint8x16_t c = vld1q_u8(q + i2);
    if constexpr (kCi) {
      a = vorrq_u8(a, f1);
      c = vorrq_u8(c, f2);
    }
    const uint8x16_t eq = vandq_u8(vceqq_u8(a, v1), vceqq_u8(c, v2));
    uint64_t mask = NibbleMask(eq);
    while (mask != 0) {
      const int k = std::countr_zero(mask) >> 2;
      mask &= ~(uint64_t{0xF} << (k * 4));
      if (LiteralSearcher::Matches(p + k, pp.needle, kCi)) return p + k;
    }
    p += 16;
  }
  return ScanPairScalar(s, p, e);
}

}  // namespace

const char* FindPair(const LiteralSearcher& s, const char* b, const char* e) {
  return s.case_insensitive() ? FindPairImpl<true>(s, b, e)
                              : FindPairImpl<false>(s, b, e);
}

const char* FindTeddy(const LiteralSearcher& s, const char* b, const char* e) {
  const LiteralSearcher::Teddy& t = s.teddy();
  const int m = t.m;
  const uint8x16_t low4 = vdupq_n_u8(0x0F);
  uint8x16_t lo[3], hi[3];
  for (int k = 0; k < m; ++k) {
    lo[k] = vld1q_u8(t.lo[k]);
    hi[k] = vld1q_u8(t.hi[k]);
  }
  const char* p = b;
  const size_t reach = static_cast<size_t>(m - 1) + 16;
  while (static_cast<size_t>(e - p) >= reach) {
    const uint8_t* q = reinterpret_cast<const uint8_t*>(p);
    uint8x16_t v = vld1q_u8(q);
    uint8x16_t res = vandq_u8(vqtbl1q_u8(lo[0], vandq_u8(v, low4)),
                              vqtbl1q_u8(hi[0], vshrq_n_u8(v, 4)));
    if (m > 1) {
      v = vld1q_u8(q + 1);
      res = vandq_u8(res, vandq_u8(vqtbl1q_u8(lo[1], vandq_u8(v, low4)),
                                   vqtbl1q_u8(hi[1], vshrq_n_u8(v, 4))));
    }
    if (m > 2) {
      v = vld1q_u8(q + 2);
      res = vandq_u8(res, vandq_u8(vqtbl1q_u8(lo[2], vandq_u8(v, low4)),
                                   vqtbl1q_u8(hi[2], vshrq_n_u8(v, 4))));
    }
    if (vmaxvq_u8(res) != 0) {
      alignas(16) uint8_t bits[16];
      vst1q_u8(bits, res);
      for (int k = 0; k < 16; ++k) {
        if (bits[k] == 0) continue;
        if (const char* hit = VerifyTeddy(s, p + k, e, bits[k])) return hit;
      }
    }
    p += 16;
  }
  return ScanTeddyScalar(s, p, e);
}

}  // namespace fbmp::internal::neon

#endif  // FBMP_ARCH_ARM64
