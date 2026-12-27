// Author: Ioannis Brant-Ioannidis

#include "src/core/encoding.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace fbmp::internal {

namespace {

bool StartsWith(std::string_view s, std::string_view prefix) {
  return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";
constexpr std::string_view kUtf16LeBom = "\xFF\xFE";
constexpr std::string_view kUtf16BeBom = "\xFE\xFF";

template <bool kBigEndian>
inline uint32_t Unit(const uint8_t* p) {
  return kBigEndian ? (uint32_t{p[0]} << 8) | p[1]
                    : uint32_t{p[0]} | (uint32_t{p[1]} << 8);
}

// Writes `cp` as UTF-8 to `dst` (if kWrite) and returns its length.
template <bool kWrite>
inline size_t PutUtf8(uint32_t cp, uint8_t* dst) {
  if (cp < 0x80) {
    if (kWrite) dst[0] = static_cast<uint8_t>(cp);
    return 1;
  }
  if (cp < 0x800) {
    if (kWrite) {
      dst[0] = static_cast<uint8_t>(0xC0 | (cp >> 6));
      dst[1] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
    }
    return 2;
  }
  if (cp < 0x10000) {
    if (kWrite) {
      dst[0] = static_cast<uint8_t>(0xE0 | (cp >> 12));
      dst[1] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
      dst[2] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
    }
    return 3;
  }
  if (kWrite) {
    dst[0] = static_cast<uint8_t>(0xF0 | (cp >> 18));
    dst[1] = static_cast<uint8_t>(0x80 | ((cp >> 12) & 0x3F));
    dst[2] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
    dst[3] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
  }
  return 4;
}

constexpr uint32_t kReplacement = 0xFFFD;

// Converts the code units of [src, src + n). Without `last`, stops before a
// code unit or surrogate pair cut at the end. Returns the UTF-8 bytes
// written (or counted, without kWrite); `*consumed` gets the input bytes
// used.
template <bool kBigEndian, bool kWrite>
size_t ConvertUnits(const uint8_t* src, size_t n, bool last, uint8_t* dst,
                    size_t* consumed) {
  size_t i = 0;
  size_t o = 0;
  while (i + 2 <= n) {
#if defined(__aarch64__) || defined(__ARM_NEON)
    // Fastest path: sixteen ASCII code units at once (as simdutf does). Only
    // little-endian input, the common case (Windows logs).
    if constexpr (!kBigEndian && std::endian::native == std::endian::little) {
      while (i + 32 <= n) {
        const uint16x8_t a = vreinterpretq_u16_u8(vld1q_u8(src + i));
        const uint16x8_t b = vreinterpretq_u16_u8(vld1q_u8(src + i + 16));
        if (vmaxvq_u16(vorrq_u16(a, b)) >= 0x80) break;
        if (kWrite) vst1q_u8(dst + o, vcombine_u8(vmovn_u16(a), vmovn_u16(b)));
        o += 16;
        i += 32;
      }
    }
#elif defined(__SSE2__)
    if constexpr (!kBigEndian && std::endian::native == std::endian::little) {
      const __m128i high = _mm_set1_epi16(static_cast<short>(0xFF80));
      while (i + 32 <= n) {
        const __m128i a =
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const __m128i b =
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 16));
        const __m128i any = _mm_and_si128(_mm_or_si128(a, b), high);
        if (_mm_movemask_epi8(_mm_cmpeq_epi16(any, _mm_setzero_si128())) !=
            0xFFFF)
          break;
        if (kWrite)
          _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + o),
                           _mm_packus_epi16(a, b));
        o += 16;
        i += 32;
      }
    }
#endif
    // Fast path: four ASCII code units at once. On a little-endian host
    // the mask covers each unit's high byte and bit 7 of its low byte.
    if constexpr (std::endian::native == std::endian::little) {
      constexpr uint64_t kNotAscii =
          kBigEndian ? 0x80FF80FF80FF80FFull : 0xFF80FF80FF80FF80ull;
      while (i + 8 <= n) {
        uint64_t w;
        std::memcpy(&w, src + i, 8);
        if ((w & kNotAscii) != 0) break;
        if (kWrite) {
          for (size_t k = 0; k < 4; ++k) {
            dst[o + k] = src[i + 2 * k + (kBigEndian ? 1 : 0)];
          }
        }
        o += 4;
        i += 8;
      }
    }
    if (i + 2 > n) break;
    const uint32_t u = Unit<kBigEndian>(src + i);
    uint32_t cp = u;
    size_t used = 2;
    if (u >= 0xD800 && u <= 0xDBFF) {
      if (i + 4 > n) {
        if (!last) break;
        cp = kReplacement;
      } else {
        const uint32_t low = Unit<kBigEndian>(src + i + 2);
        if (low >= 0xDC00 && low <= 0xDFFF) {
          cp = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
          used = 4;
        } else {
          cp = kReplacement;
        }
      }
    } else if (u >= 0xDC00 && u <= 0xDFFF) {
      cp = kReplacement;
    }
    o += PutUtf8<kWrite>(cp, kWrite ? dst + o : nullptr);
    i += used;
  }
  if (last && i < n) {  // A lone last byte.
    o += PutUtf8<kWrite>(kReplacement, kWrite ? dst + o : nullptr);
    i = n;
  }
  *consumed = i;
  return o;
}

template <bool kWrite>
size_t ConvertAny(bool big_endian, const uint8_t* src, size_t n, bool last,
                  uint8_t* dst, size_t* consumed) {
  return big_endian ? ConvertUnits<true, kWrite>(src, n, last, dst, consumed)
                    : ConvertUnits<false, kWrite>(src, n, last, dst, consumed);
}

}  // namespace

namespace {

#include "src/core/single_byte_tables.inc"

char Lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
}

// The encoding an XML declaration at the front names (`<?xml version="1.0"
// encoding="windows-1253"?>`), if it is a single-byte one fbmp reads.
std::optional<Encoding> XmlDeclared(std::string_view head) {
  size_t i = 0;
  while (i < head.size() && (head[i] == ' ' || head[i] == '\t' ||
                             head[i] == '\r' || head[i] == '\n')) {
    ++i;
  }
  head.remove_prefix(i);
  if (!StartsWith(head, "<?xml")) return std::nullopt;
  const size_t close = head.find("?>");
  const std::string_view decl =
      head.substr(0, close == std::string_view::npos ? head.size() : close);
  const size_t at = decl.find("encoding");
  if (at == std::string_view::npos) return std::nullopt;
  size_t p = at + 8;
  while (p < decl.size() && (decl[p] == ' ' || decl[p] == '=')) ++p;
  if (p >= decl.size() || (decl[p] != '"' && decl[p] != '\'')) {
    return std::nullopt;
  }
  const char quote = decl[p++];
  const size_t end = decl.find(quote, p);
  if (end == std::string_view::npos || end - p > 32) return std::nullopt;
  std::string name;
  for (size_t k = p; k < end; ++k) {
    if (decl[k] != '-' && decl[k] != '_') name.push_back(Lower(decl[k]));
  }
  struct Named {
    std::string_view name;
    Encoding encoding;
  };
  static constexpr Named kNames[] = {
      {"windows1250", Encoding::kWindows1250},
      {"cp1250", Encoding::kWindows1250},
      {"windows1251", Encoding::kWindows1251},
      {"cp1251", Encoding::kWindows1251},
      {"windows1252", Encoding::kWindows1252},
      {"cp1252", Encoding::kWindows1252},
      {"windows1253", Encoding::kWindows1253},
      {"cp1253", Encoding::kWindows1253},
      {"windows1254", Encoding::kWindows1254},
      {"cp1254", Encoding::kWindows1254},
      {"windows1255", Encoding::kWindows1255},
      {"cp1255", Encoding::kWindows1255},
      {"windows1256", Encoding::kWindows1256},
      {"cp1256", Encoding::kWindows1256},
      {"windows1257", Encoding::kWindows1257},
      {"cp1257", Encoding::kWindows1257},
      {"windows1258", Encoding::kWindows1258},
      {"cp1258", Encoding::kWindows1258},
      {"iso88591", Encoding::kIso8859_1},
      {"latin1", Encoding::kIso8859_1},
      {"iso88592", Encoding::kIso8859_2},
      {"latin2", Encoding::kIso8859_2},
      {"iso88597", Encoding::kIso8859_7},
      {"iso885915", Encoding::kIso8859_15},
      {"latin9", Encoding::kIso8859_15},
  };
  for (const Named& n : kNames) {
    if (name == n.name) return n.encoding;
  }
  return std::nullopt;
}

const uint16_t* HighHalf(Encoding e) {
  switch (e) {
    case Encoding::kWindows1250:
      return kWindows1250;
    case Encoding::kWindows1251:
      return kWindows1251;
    case Encoding::kWindows1252:
      return kWindows1252;
    case Encoding::kWindows1253:
      return kWindows1253;
    case Encoding::kWindows1254:
      return kWindows1254;
    case Encoding::kWindows1255:
      return kWindows1255;
    case Encoding::kWindows1256:
      return kWindows1256;
    case Encoding::kWindows1257:
      return kWindows1257;
    case Encoding::kWindows1258:
      return kWindows1258;
    case Encoding::kIso8859_1:
      return kIso8859_1;
    case Encoding::kIso8859_2:
      return kIso8859_2;
    case Encoding::kIso8859_7:
      return kIso8859_7;
    case Encoding::kIso8859_15:
      return kIso8859_15;
    default:
      return nullptr;
  }
}

// Bytes of [src, src + n) up to the first non-ASCII one.
size_t AsciiPrefix(const uint8_t* src, size_t n) {
  size_t i = 0;
  while (i + 8 <= n) {
    uint64_t w;
    std::memcpy(&w, src + i, 8);
    if ((w & 0x8080808080808080ULL) != 0) break;
    i += 8;
  }
  while (i < n && src[i] < 0x80) ++i;
  return i;
}

}  // namespace

bool IsSingleByte(Encoding e) { return HighHalf(e) != nullptr; }

SingleByteDecoder::SingleByteDecoder(Encoding encoding)
    : high_(HighHalf(encoding)) {}

size_t SingleByteDecoder::Utf8Size(const uint8_t* src, size_t n) const {
  size_t out = 0;
  for (size_t i = 0; i < n; ++i) {
    out += src[i] < 0x80 ? 1 : PutUtf8<false>(high_[src[i] - 0x80], nullptr);
  }
  return out;
}

void SingleByteDecoder::Convert(const uint8_t* src, size_t n,
                                uint8_t* dst) const {
  size_t i = 0;
  size_t o = 0;
  while (i < n) {
    const size_t ascii = AsciiPrefix(src + i, n - i);
    std::memcpy(dst + o, src + i, ascii);
    i += ascii;
    o += ascii;
    if (i < n) {
      o += PutUtf8<true>(high_[src[i] - 0x80], dst + o);
      ++i;
    }
  }
}

void SingleByteDecoder::Feed(const uint8_t* src, size_t n,
                             std::string* out) const {
  const size_t start = out->size();
  out->resize(start + Utf8Size(src, n));
  Convert(src, n, reinterpret_cast<uint8_t*>(out->data() + start));
}

DetectedEncoding DetectEncoding(std::string_view head, Encoding requested) {
  if (IsSingleByte(requested)) return {requested, 0};
  switch (requested) {
    case Encoding::kUtf8:
      return {Encoding::kUtf8, StartsWith(head, kUtf8Bom) ? size_t{3} : 0};
    case Encoding::kUtf16Le:
      return {Encoding::kUtf16Le,
              StartsWith(head, kUtf16LeBom) ? size_t{2} : 0};
    case Encoding::kUtf16Be:
      return {Encoding::kUtf16Be,
              StartsWith(head, kUtf16BeBom) ? size_t{2} : 0};
    default:
      break;
  }
  if (StartsWith(head, kUtf8Bom)) return {Encoding::kUtf8, 3};
  if (StartsWith(head, kUtf16LeBom)) return {Encoding::kUtf16Le, 2};
  if (StartsWith(head, kUtf16BeBom)) return {Encoding::kUtf16Be, 2};
  // No BOM: ASCII text in UTF-16 has a zero high byte in almost every code
  // unit and no zero low bytes. UTF-8 text has no zero bytes at all.
  const size_t units = std::min(head.size(), kDetectBytes) / 2;
  if (units < 2) return {Encoding::kUtf8, 0};
  size_t zero_even = 0;
  size_t zero_odd = 0;
  for (size_t i = 0; i < units; ++i) {
    zero_even += head[2 * i] == '\0';
    zero_odd += head[2 * i + 1] == '\0';
  }
  const bool mostly_odd = zero_odd * 4 >= units * 3 && zero_even * 16 <= units;
  const bool mostly_even = zero_even * 4 >= units * 3 && zero_odd * 16 <= units;
  if (mostly_odd) return {Encoding::kUtf16Le, 0};
  if (mostly_even) return {Encoding::kUtf16Be, 0};
  if (std::optional<Encoding> declared = XmlDeclared(head)) {
    return {*declared, 0};
  }
  return {Encoding::kUtf8, 0};
}

size_t Utf16Decoder::Utf8Size(const uint8_t* src, size_t n) const {
  size_t consumed = 0;
  return ConvertAny<false>(big_endian_, src, n, true, nullptr, &consumed);
}

void Utf16Decoder::Convert(const uint8_t* src, size_t n, uint8_t* dst) const {
  size_t consumed = 0;
  ConvertAny<true>(big_endian_, src, n, true, dst, &consumed);
}

void Utf16Decoder::Feed(const uint8_t* src, size_t n, bool last,
                        std::string* out) {
  // Finish the code unit or pair cut at the end of the last piece first.
  // Four bytes always settle at least the first code unit.
  while (carry_size_ > 0) {
    uint8_t tmp[4];
    std::memcpy(tmp, carry_, carry_size_);
    const size_t take = std::min(n, sizeof(tmp) - carry_size_);
    std::memcpy(tmp + carry_size_, src, take);
    const size_t have = carry_size_ + take;
    uint8_t utf8[8];
    size_t consumed = 0;
    const size_t w = ConvertAny<true>(big_endian_, tmp, have, last && take == n,
                                      utf8, &consumed);
    out->append(reinterpret_cast<const char*>(utf8), w);
    if (consumed == 0) {  // Still cut (all of `src` is in tmp): wait.
      std::memcpy(carry_, tmp, have);
      carry_size_ = have;
      return;
    }
    if (consumed >= carry_size_) {
      src += consumed - carry_size_;
      n -= consumed - carry_size_;
      carry_size_ = 0;
    } else {
      std::memmove(carry_, carry_ + consumed, carry_size_ - consumed);
      carry_size_ -= consumed;
    }
  }
  const size_t start = out->size();
  out->resize(start + n / 2 * 3 + 3);
  size_t consumed = 0;
  const size_t w = ConvertAny<true>(
      big_endian_, src, n, last,
      reinterpret_cast<uint8_t*>(out->data() + start), &consumed);
  out->resize(start + w);
  carry_size_ = n - consumed;
  std::memcpy(carry_, src + consumed, carry_size_);
}

}  // namespace fbmp::internal
