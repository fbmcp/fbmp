// Author: Ioannis Brant-Ioannidis

// SIMD kernels with runtime dispatch (ggml-cpu style).
//
// Each kernel has a scalar version and one per instruction set. The best
// version for the CPU is picked once, when a Context is made; hot loops then
// call through a plain function pointer once per buffer, never per byte.
//
// Kernels:
//  - CountByte: how many times a byte occurs (line counting).
//  - LiteralSearcher: finds the first position where any of up to 64
//    literals occurs. One literal uses the "packed pair" method (two rare
//    bytes of the literal compared at once, as in Rust's memchr crate);
//    several use Teddy (nibble shuffle masks, from Hyperscan). Every
//    candidate is verified, so the result is exact.

#ifndef FBMP_SRC_SIMD_SIMD_H_
#define FBMP_SRC_SIMD_SIMD_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbmp::internal {

enum class SimdLevel : uint8_t { kScalar, kNeon, kAvx2 };

std::string_view SimdLevelName(SimdLevel level);

// The best level for this CPU (and build).
SimdLevel DetectSimdLevel();

using CountByteFn = size_t (*)(const uint8_t* p, size_t n, uint8_t c);
CountByteFn GetCountByte(SimdLevel level);

// Compiled literal set. Thread-safe after Build().
class LiteralSearcher {
 public:
  static constexpr size_t kMaxLiterals = 64;

  // False if the set cannot be searched (empty, empty literal, too many).
  bool Build(const std::vector<std::string>& literals, bool case_insensitive,
             SimdLevel level);

  // First position in [begin, end) where a literal starts, or nullptr.
  const char* Find(const char* begin, const char* end) const;

  bool valid() const { return find_ != nullptr; }
  size_t min_length() const { return min_len_; }

  // State shared with the kernels.
  struct PackedPair {
    std::string needle;     // Folded to lower case when case-insensitive.
    size_t i1 = 0, i2 = 0;  // Offsets of the two rare bytes, i1 < i2 (or ==
                            // for one-byte needles).
    uint8_t b1 = 0, b2 = 0;
    uint8_t fold1 = 0, fold2 = 0;  // 0x20 if the byte is a letter and the
                                   // search ignores case, else 0.
  };
  struct Teddy {
    int m = 1;  // Fingerprint length 1..3.
    alignas(16) uint8_t lo[3][16] = {};
    alignas(16) uint8_t hi[3][16] = {};
    uint8_t exact[3][256] = {};      // Scalar version: bucket bits per byte.
    std::vector<uint8_t> bucket_of;  // Per literal.
    std::vector<std::vector<uint16_t>> buckets;  // Literal indices.
  };

  const PackedPair& pair() const { return pair_; }
  const Teddy& teddy() const { return teddy_; }
  const std::vector<std::string>& literals() const { return literals_; }
  bool case_insensitive() const { return ci_; }

  // Is `lit` at p (p + lit.size() <= end checked by the caller)?
  static bool Matches(const char* p, std::string_view lit, bool ci);

 private:
  using FindFn = const char* (*)(const LiteralSearcher&, const char*,
                                 const char*);
  FindFn find_ = nullptr;
  bool ci_ = false;
  size_t min_len_ = 0;
  std::vector<std::string> literals_;  // Folded when case-insensitive.
  PackedPair pair_;
  Teddy teddy_;
};

// Per-level kernels (defined in simd_<level>.cc).
namespace scalar {
size_t CountByte(const uint8_t* p, size_t n, uint8_t c);
const char* FindPair(const LiteralSearcher& s, const char* b, const char* e);
const char* FindTeddy(const LiteralSearcher& s, const char* b, const char* e);
}  // namespace scalar
namespace neon {
size_t CountByte(const uint8_t* p, size_t n, uint8_t c);
const char* FindPair(const LiteralSearcher& s, const char* b, const char* e);
const char* FindTeddy(const LiteralSearcher& s, const char* b, const char* e);
}  // namespace neon
namespace avx2 {
size_t CountByte(const uint8_t* p, size_t n, uint8_t c);
const char* FindPair(const LiteralSearcher& s, const char* b, const char* e);
const char* FindTeddy(const LiteralSearcher& s, const char* b, const char* e);
}  // namespace avx2

// Scalar helpers used by the vector kernels for their tails.
const char* ScanPairScalar(const LiteralSearcher& s, const char* b,
                           const char* e);
const char* ScanTeddyScalar(const LiteralSearcher& s, const char* b,
                            const char* e);
// Verifies the literals of the buckets in `bits` at position p.
const char* VerifyTeddy(const LiteralSearcher& s, const char* p,
                        const char* end, uint8_t bits);

// Last '\n' in [begin, end), or nullptr.
const char* FindLastNewline(const char* begin, const char* end);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_SIMD_SIMD_H_
