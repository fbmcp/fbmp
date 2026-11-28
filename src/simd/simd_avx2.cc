// Author: Ioannis Brant-Ioannidis

// x86-64 AVX2 kernels, used only when the CPU has AVX2 (checked at
// runtime). The functions carry a target attribute, so the rest of the
// library stays baseline x86-64.

#include "src/core/compiler.h"
#include "src/simd/simd.h"

#if defined(FBMP_ARCH_X64)

#include <immintrin.h>

#include <algorithm>
#include <bit>

#if defined(_MSC_VER) && !defined(__clang__)
#define FBMP_AVX2_TARGET
#else
#define FBMP_AVX2_TARGET __attribute__((target("avx2,bmi")))
#endif

namespace fbmp::internal::avx2 {

FBMP_AVX2_TARGET size_t CountByte(const uint8_t* p, size_t n, uint8_t c) {
  const __m256i needle = _mm256_set1_epi8(static_cast<char>(c));
  const __m256i zero = _mm256_setzero_si256();
  __m256i total = zero;  // Four 64-bit sums.
  size_t i = 0;
  while (i + 128 <= n) {
    __m256i acc = zero;
    const size_t rounds_end = std::min(n - 127, i + 128 * 63);
    for (; i < rounds_end; i += 128) {
      for (int k = 0; k < 4; ++k) {
        const __m256i v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(p + i + 32 * k));
        acc = _mm256_sub_epi8(acc, _mm256_cmpeq_epi8(v, needle));
      }
    }
    total = _mm256_add_epi64(total, _mm256_sad_epu8(acc, zero));
  }
  alignas(32) uint64_t lanes[4];
  _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), total);
  size_t count = static_cast<size_t>(lanes[0] + lanes[1] + lanes[2] + lanes[3]);
  for (; i < n; ++i) count += p[i] == c;
  return count;
}

FBMP_AVX2_TARGET const char* FindPair(const LiteralSearcher& s, const char* b,
                                      const char* e) {
  const LiteralSearcher::PackedPair& pp = s.pair();
  const size_t n = pp.needle.size();
  if (static_cast<size_t>(e - b) < n) return nullptr;
  const __m256i v1 = _mm256_set1_epi8(static_cast<char>(pp.b1));
  const __m256i v2 = _mm256_set1_epi8(static_cast<char>(pp.b2));
  const __m256i f1 = _mm256_set1_epi8(static_cast<char>(pp.fold1));
  const __m256i f2 = _mm256_set1_epi8(static_cast<char>(pp.fold2));
  const bool ci = s.case_insensitive();
  const char* p = b;
  const size_t reach = std::max(pp.i2 + 32, n + 31);
  while (static_cast<size_t>(e - p) >= reach) {
    const __m256i a = _mm256_or_si256(
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + pp.i1)), f1);
    const __m256i c = _mm256_or_si256(
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + pp.i2)), f2);
    uint32_t mask = static_cast<uint32_t>(_mm256_movemask_epi8(
        _mm256_and_si256(_mm256_cmpeq_epi8(a, v1), _mm256_cmpeq_epi8(c, v2))));
    while (mask != 0) {
      const int k = std::countr_zero(mask);
      mask &= mask - 1;
      if (LiteralSearcher::Matches(p + k, pp.needle, ci)) return p + k;
    }
    p += 32;
  }
  return ScanPairScalar(s, p, e);
}

FBMP_AVX2_TARGET const char* FindTeddy(const LiteralSearcher& s, const char* b,
                                       const char* e) {
  const LiteralSearcher::Teddy& t = s.teddy();
  const int m = t.m;
  const __m256i low4 = _mm256_set1_epi8(0x0F);
  __m256i lo[3], hi[3];
  for (int k = 0; k < m; ++k) {
    // The shuffle works per 128-bit lane: put the table in both lanes.
    lo[k] = _mm256_broadcastsi128_si256(
        _mm_load_si128(reinterpret_cast<const __m128i*>(t.lo[k])));
    hi[k] = _mm256_broadcastsi128_si256(
        _mm_load_si128(reinterpret_cast<const __m128i*>(t.hi[k])));
  }
  const char* p = b;
  const size_t reach = static_cast<size_t>(m - 1) + 32;
  while (static_cast<size_t>(e - p) >= reach) {
    __m256i res = _mm256_set1_epi8(-1);
    for (int k = 0; k < m; ++k) {
      const __m256i v =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + k));
      const __m256i l = _mm256_shuffle_epi8(lo[k], _mm256_and_si256(v, low4));
      const __m256i h = _mm256_shuffle_epi8(
          hi[k], _mm256_and_si256(_mm256_srli_epi16(v, 4), low4));
      res = _mm256_and_si256(res, _mm256_and_si256(l, h));
    }
    uint32_t nonzero = ~static_cast<uint32_t>(
        _mm256_movemask_epi8(_mm256_cmpeq_epi8(res, _mm256_setzero_si256())));
    if (nonzero != 0) {
      alignas(32) uint8_t bits[32];
      _mm256_store_si256(reinterpret_cast<__m256i*>(bits), res);
      while (nonzero != 0) {
        const int k = std::countr_zero(nonzero);
        nonzero &= nonzero - 1;
        if (const char* hit = VerifyTeddy(s, p + k, e, bits[k])) return hit;
      }
    }
    p += 32;
  }
  return ScanTeddyScalar(s, p, e);
}

}  // namespace fbmp::internal::avx2

#endif  // FBMP_ARCH_X64
