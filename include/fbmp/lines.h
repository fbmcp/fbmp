// Author: Ioannis Brant-Ioannidis

// Fast line and record framing, usable by parser authors.
//
// Lines are found 64 bytes at a time: one SIMD compare turns a 64-byte
// block into a 64-bit mask of '\n' positions (simdjson's "stage 1" idea),
// and the set bits are walked with count-trailing-zeros. This is a header
// so the loop inlines into the parser that uses it.

#ifndef FBMP_INCLUDE_FBMP_LINES_H_
#define FBMP_INCLUDE_FBMP_LINES_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define FBMP_LINES_NEON 1
#elif defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#define FBMP_LINES_SSE2 1
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define FBMP_INLINE __forceinline
#else
#define FBMP_INLINE inline __attribute__((always_inline))
#endif

namespace fbmp {

namespace lines_detail {

FBMP_INLINE int Ctz64(uint64_t v) {
#if defined(_MSC_VER) && !defined(__clang__)
  unsigned long i;
  _BitScanForward64(&i, v);
  return static_cast<int>(i);
#else
  return __builtin_ctzll(v);
#endif
}

// Bit i of the result is set when p[i] == c, for i in [0, 64).
FBMP_INLINE uint64_t EqMask64(const uint8_t* p, uint8_t c) {
#if defined(FBMP_LINES_NEON)
  const uint8x16_t n = vdupq_n_u8(c);
  const uint8x16_t m0 = vceqq_u8(vld1q_u8(p), n);
  const uint8x16_t m1 = vceqq_u8(vld1q_u8(p + 16), n);
  const uint8x16_t m2 = vceqq_u8(vld1q_u8(p + 32), n);
  const uint8x16_t m3 = vceqq_u8(vld1q_u8(p + 48), n);
  // Keep one bit per byte, then fold 64 bytes into 64 bits.
  const uint8x16_t bits = {1, 2, 4, 8, 16, 32, 64, 128,
                           1, 2, 4, 8, 16, 32, 64, 128};
  uint8x16_t s0 = vpaddq_u8(vandq_u8(m0, bits), vandq_u8(m1, bits));
  uint8x16_t s1 = vpaddq_u8(vandq_u8(m2, bits), vandq_u8(m3, bits));
  s0 = vpaddq_u8(s0, s1);
  s0 = vpaddq_u8(s0, s0);
  return vgetq_lane_u64(vreinterpretq_u64_u8(s0), 0);
#elif defined(FBMP_LINES_SSE2)
  const __m128i n = _mm_set1_epi8(static_cast<char>(c));
  auto mask = [&](int off) -> uint64_t {
    const __m128i v =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + off));
    return static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(v, n)));
  };
  return mask(0) | (mask(16) << 16) | (mask(32) << 32) | (mask(48) << 48);
#else
  uint64_t m = 0;
  for (int i = 0; i < 64; ++i) m |= uint64_t{p[i] == c} << i;
  return m;
#endif
}

}  // namespace lines_detail

// Walks the lines of [begin, end). Each line is given without its '\n'
// and without a '\r' just before it. A last line without '\n' is given too.
class LineScanner {
 public:
  LineScanner(const char* begin, const char* end)
      : p_(reinterpret_cast<const uint8_t*>(begin)),
        end_(reinterpret_cast<const uint8_t*>(end)),
        block_(p_) {
    Refill();
  }

  // The next line, or false at the end. `line_begin` and `line_end` (the
  // position of the '\n', or the end) are set.
  FBMP_INLINE bool Next(const char** line_begin, const char** line_end) {
    if (p_ >= end_) return false;
    for (;;) {
      if (mask_ != 0) {
        const uint8_t* nl = block_ + lines_detail::Ctz64(mask_);
        mask_ &= mask_ - 1;
        *line_begin = reinterpret_cast<const char*>(p_);
        *line_end = reinterpret_cast<const char*>(nl);
        p_ = nl + 1;
        return true;
      }
      block_ += 64;
      if (block_ >= end_) {
        *line_begin = reinterpret_cast<const char*>(p_);
        *line_end = reinterpret_cast<const char*>(end_);
        p_ = end_;
        return true;
      }
      Refill();
    }
  }

  // Same, as a string_view with a trailing '\r' removed.
  FBMP_INLINE bool Next(std::string_view* line) {
    const char* b;
    const char* e;
    if (!Next(&b, &e)) return false;
    if (e > b && e[-1] == '\r') --e;
    *line = std::string_view(b, static_cast<size_t>(e - b));
    return true;
  }

  // Where the next line starts.
  const char* position() const { return reinterpret_cast<const char*>(p_); }

 private:
  FBMP_INLINE void Refill() {
    const size_t left = static_cast<size_t>(end_ - block_);
    if (left >= 64) {
      mask_ = lines_detail::EqMask64(block_, '\n');
    } else {
      uint8_t tmp[64];
      std::memset(tmp, 0, sizeof(tmp));
      std::memcpy(tmp, block_, left);
      mask_ = lines_detail::EqMask64(tmp, '\n') &
              ((left == 0) ? 0 : (~uint64_t{0} >> (64 - left)));
    }
    // Skip newlines before p_ (when p_ is in the middle of the block).
    const size_t skip = static_cast<size_t>(p_ - block_);
    if (skip > 0 && skip < 64) mask_ &= ~uint64_t{0} << skip;
  }

  const uint8_t* p_;
  const uint8_t* end_;
  const uint8_t* block_;
  uint64_t mask_ = 0;
};

// One record of a block: its first line and its continuation lines.
struct RecordText {
  std::string_view first_line;  // Without '\r\n'.
  std::string_view rest;        // Continuation lines; empty if none.
  std::string_view raw;         // The whole record without its final '\r\n'.
  uint64_t line = 0;            // Line number of first_line.
  bool truncated = false;       // `rest` was cut at max_bytes.
};

// Splits [begin, end) into records. Without `multiline` every line is a
// record. With it, a line for which is_start(line) is false belongs to the
// record before it (stack traces, wrapped messages). Lines before the first
// start line form records of their own. `fn(const RecordText&)` returns
// false to stop. Returns the number of lines walked.
template <typename IsStart, typename Fn>
uint64_t ForEachRecord(const char* begin, const char* end, uint64_t first_line,
                       bool multiline, size_t max_bytes, IsStart&& is_start,
                       Fn&& fn) {
  LineScanner scan(begin, end);
  std::string_view line;
  uint64_t line_no = first_line;
  if (!multiline) {
    while (scan.Next(&line)) {
      RecordText r{line, {}, line, line_no, false};
      ++line_no;
      if (!fn(r)) break;
    }
    return line_no - first_line;
  }
  bool have = false;
  RecordText cur;
  const char* rest_begin = nullptr;
  const char* rest_end = nullptr;
  auto flush = [&]() -> bool {
    if (!have) return true;
    if (rest_begin != nullptr) {
      cur.rest = std::string_view(rest_begin,
                                  static_cast<size_t>(rest_end - rest_begin));
      cur.raw = std::string_view(
          cur.first_line.data(),
          static_cast<size_t>(rest_end - cur.first_line.data()));
    } else {
      cur.rest = {};
      cur.raw = cur.first_line;
    }
    have = false;
    return fn(static_cast<const RecordText&>(cur));
  };
  while (scan.Next(&line)) {
    const uint64_t this_line = line_no++;
    if (have && !is_start(line)) {
      // Continuation of the current record.
      const char* line_end = line.data() + line.size();
      if (static_cast<size_t>(line_end - cur.first_line.data()) <= max_bytes) {
        if (rest_begin == nullptr) rest_begin = line.data();
        rest_end = line_end;
      } else {
        cur.truncated = true;
      }
      continue;
    }
    if (!flush()) return line_no - first_line;
    cur = RecordText{line, {}, line, this_line, false};
    rest_begin = rest_end = nullptr;
    have = true;
  }
  flush();
  return line_no - first_line;
}

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_LINES_H_
