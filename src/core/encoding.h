// Author: Ioannis Brant-Ioannidis

// Text encodings: detects UTF-8 and UTF-16 inputs, and turns UTF-16 and
// single-byte code pages into the UTF-8 that every parser reads.

#ifndef FBMP_SRC_CORE_ENCODING_H_
#define FBMP_SRC_CORE_ENCODING_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "fbmp/fbmp.h"

namespace fbmp::internal {

// The encoding of an input and the length of its byte order mark.
struct DetectedEncoding {
  Encoding encoding = Encoding::kUtf8;  // Never kAuto.
  size_t bom = 0;                       // 0, 2 (UTF-16) or 3 (UTF-8).
};

// Picks the encoding of an input from its first bytes. With kAuto, a BOM
// decides; without one, text whose first bytes are ASCII in UTF-16 (a zero
// byte in every other position) is UTF-16, an XML declaration naming a
// single-byte encoding picks it, and anything else is UTF-8. With an
// explicit encoding, only that encoding's BOM is skipped.
DetectedEncoding DetectEncoding(std::string_view head, Encoding requested);

// Bytes the first bytes need before DetectEncoding() can decide with kAuto.
inline constexpr size_t kDetectBytes = 256;

// Turns UTF-16 into UTF-8, possibly piece by piece. Unpaired surrogates
// and a lone last byte become U+FFFD.
class Utf16Decoder {
 public:
  explicit Utf16Decoder(bool big_endian) : big_endian_(big_endian) {}

  // UTF-8 bytes that Convert() writes for a whole input of `n` bytes.
  size_t Utf8Size(const uint8_t* src, size_t n) const;
  // Converts a whole input. `dst` holds Utf8Size(src, n) bytes.
  void Convert(const uint8_t* src, size_t n, uint8_t* dst) const;

  // Appends the UTF-8 of the next piece to `out`. A code unit or surrogate
  // pair cut at the end of a piece is kept for the next one. `last` ends
  // the input.
  void Feed(const uint8_t* src, size_t n, bool last, std::string* out);

 private:
  bool big_endian_;
  uint8_t carry_[4] = {};
  size_t carry_size_ = 0;
};

// True for the single-byte code pages (kWindows1250 ... kIso8859_15).
bool IsSingleByte(Encoding e);

// Turns a single-byte code page into UTF-8. Every byte is one character,
// so pieces need no carry.
class SingleByteDecoder {
 public:
  explicit SingleByteDecoder(Encoding encoding);

  // UTF-8 bytes that Convert() writes for `n` bytes.
  size_t Utf8Size(const uint8_t* src, size_t n) const;
  // Converts `n` bytes. `dst` holds Utf8Size(src, n) bytes.
  void Convert(const uint8_t* src, size_t n, uint8_t* dst) const;
  // Appends the UTF-8 of the next piece to `out`.
  void Feed(const uint8_t* src, size_t n, std::string* out) const;

 private:
  const uint16_t* high_;  // Code points of bytes 0x80-0xFF.
};

}  // namespace fbmp::internal

#endif  // FBMP_SRC_CORE_ENCODING_H_
