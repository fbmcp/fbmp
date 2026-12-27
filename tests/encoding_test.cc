// Author: Ioannis Brant-Ioannidis

// UTF-8, UTF-16 and single-byte inputs: detection, conversion to UTF-8, and the
// same records for every input kind and stream piece size.

#include "src/core/encoding.h"

#include <gtest/gtest.h>

#include <random>
#include <string>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "fbmp/fbmp_c.h"

namespace fbmp {
namespace {

using internal::DetectEncoding;
using internal::Utf16Decoder;
using test::Bytes;
using test::Dump;

// UTF-8 text (valid) as UTF-16 in the given byte order.
std::string ToUtf16(const std::string& utf8, bool big_endian) {
  std::string out;
  auto put = [&](uint32_t u) {
    const char hi = static_cast<char>(u >> 8);
    const char lo = static_cast<char>(u & 0xFF);
    out += big_endian ? hi : lo;
    out += big_endian ? lo : hi;
  };
  for (size_t i = 0; i < utf8.size();) {
    const auto c = static_cast<uint8_t>(utf8[i]);
    uint32_t cp = 0;
    size_t len = 1;
    if (c < 0x80) {
      cp = c;
    } else if (c < 0xE0) {
      cp = c & 0x1F;
      len = 2;
    } else if (c < 0xF0) {
      cp = c & 0x0F;
      len = 3;
    } else {
      cp = c & 0x07;
      len = 4;
    }
    for (size_t k = 1; k < len; ++k) {
      cp = (cp << 6) | (static_cast<uint8_t>(utf8[i + k]) & 0x3F);
    }
    i += len;
    if (cp >= 0x10000) {
      cp -= 0x10000;
      put(0xD800 + (cp >> 10));
      put(0xDC00 + (cp & 0x3FF));
    } else {
      put(cp);
    }
  }
  return out;
}

std::string Decode(const std::string& utf16, bool big_endian) {
  const Utf16Decoder d(big_endian);
  const auto* src = reinterpret_cast<const uint8_t*>(utf16.data());
  std::string out(d.Utf8Size(src, utf16.size()), '\0');
  d.Convert(src, utf16.size(), reinterpret_cast<uint8_t*>(out.data()));
  return out;
}

const std::string kText =
    "2024-05-01T12:30:45Z [ERROR] t-1 a.b: caf\xC3\xA9 \xE2\x82\xAC "
    "\xF0\x9F\x98\x80 timeout\n"
    "\tat frame0\n"
    "2024-05-01T12:30:46Z [INFO] t-2 c.d: plain ascii line here\n";

TEST(EncodingTest, DetectsBomsAndBomlessUtf16) {
  EXPECT_EQ(DetectEncoding("\xEF\xBB\xBFx", Encoding::kAuto).encoding,
            Encoding::kUtf8);
  EXPECT_EQ(DetectEncoding("\xEF\xBB\xBFx", Encoding::kAuto).bom, 3u);
  EXPECT_EQ(DetectEncoding("\xFF\xFEx\0", Encoding::kAuto).encoding,
            Encoding::kUtf16Le);
  EXPECT_EQ(
      DetectEncoding(std::string("\xFE\xFF\0x", 4), Encoding::kAuto).encoding,
      Encoding::kUtf16Be);
  EXPECT_EQ(
      DetectEncoding(ToUtf16("hello world\n", false), Encoding::kAuto).encoding,
      Encoding::kUtf16Le);
  EXPECT_EQ(
      DetectEncoding(ToUtf16("hello world\n", true), Encoding::kAuto).encoding,
      Encoding::kUtf16Be);
  EXPECT_EQ(DetectEncoding(ToUtf16("hello", true), Encoding::kAuto).bom, 0u);
  EXPECT_EQ(DetectEncoding("hello world\n", Encoding::kAuto).encoding,
            Encoding::kUtf8);
  EXPECT_EQ(DetectEncoding("", Encoding::kAuto).encoding, Encoding::kUtf8);
  // An explicit encoding wins and skips only its own BOM.
  EXPECT_EQ(DetectEncoding(ToUtf16("hello", false), Encoding::kUtf8).encoding,
            Encoding::kUtf8);
  EXPECT_EQ(DetectEncoding("\xFF\xFEx\0", Encoding::kUtf16Be).bom, 0u);
  EXPECT_EQ(DetectEncoding("\xFE\xFF\0x", Encoding::kUtf16Be).bom, 2u);
}

TEST(EncodingTest, ConvertsUtf16ToUtf8) {
  for (bool be : {false, true}) {
    EXPECT_EQ(Decode(ToUtf16(kText, be), be), kText);
    EXPECT_EQ(Decode("", be), "");
  }
  // Unpaired surrogates and a lone last byte become U+FFFD.
  const std::string bad_le("\x00\xD8x\x00\x00\xDCy", 7);
  EXPECT_EQ(Decode(bad_le, false), "\xEF\xBF\xBDx\xEF\xBF\xBD\xEF\xBF\xBD");
  const std::string cut_pair("\x3D\xD8", 2);
  EXPECT_EQ(Decode(cut_pair, false), "\xEF\xBF\xBD");
}

// The 16-unit SIMD path and the scalar path must agree wherever a non-ASCII
// unit falls: before, inside or after a 16-unit block.
TEST(EncodingTest, LongAsciiRunsMatchScalar) {
  for (bool be : {false, true}) {
    for (size_t at : {size_t{0}, size_t{5}, size_t{15}, size_t{16}, size_t{17},
                      size_t{31}, size_t{40}, size_t{100}}) {
      std::string text(120, 'a');
      for (size_t i = 0; i < text.size(); ++i)
        text[i] = static_cast<char>('a' + i % 26);
      text.insert(at, "\xC3\xA9\xE2\x82\xAC");
      EXPECT_EQ(Decode(ToUtf16(text, be), be), text)
          << "be=" << be << " at=" << at;
    }
  }
}

TEST(EncodingTest, DecoderPiecesMatchWhole) {
  const std::string bad("\x00\xD8x\x00\x00\xDC", 6);
  for (bool be : {false, true}) {
    const std::string utf16 = ToUtf16(kText, be) + bad;
    const std::string whole = Decode(utf16, be);
    for (size_t piece = 1; piece <= 9; ++piece) {
      Utf16Decoder d(be);
      std::string out;
      for (size_t at = 0; at < utf16.size(); at += piece) {
        const size_t n = std::min(piece, utf16.size() - at);
        d.Feed(reinterpret_cast<const uint8_t*>(utf16.data() + at), n,
               at + n == utf16.size(), &out);
      }
      EXPECT_EQ(out, whole) << "piece " << piece << " be " << be;
    }
  }
}

SessionSpec PatternSpec(Encoding encoding = Encoding::kAuto) {
  SessionSpec spec;
  spec.parser_name = "pattern";
  spec.parser_config = {{"pattern", test::kPattern}};
  spec.default_year = 2024;
  spec.encoding = encoding;
  return spec;
}

Results ParseMemory(Context& ctx, SessionSpec spec, const std::string& data) {
  Result<Session> s = Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok());
  return s->Parse(Input::Memory("mem", Bytes(data)));
}

TEST(EncodingTest, Utf16InputsGiveTheUtf8Records) {
  Context ctx(ContextOptions{1});
  const std::string expected = Dump(ParseMemory(ctx, PatternSpec(), kText));
  ASSERT_FALSE(expected.empty());
  for (bool be : {false, true}) {
    const std::string utf16 = ToUtf16(kText, be);
    const std::string bom = be ? "\xFE\xFF" : "\xFF\xFE";
    const Encoding explicit_enc = be ? Encoding::kUtf16Be : Encoding::kUtf16Le;
    EXPECT_EQ(Dump(ParseMemory(ctx, PatternSpec(), bom + utf16)), expected);
    EXPECT_EQ(Dump(ParseMemory(ctx, PatternSpec(), utf16)), expected);
    EXPECT_EQ(Dump(ParseMemory(ctx, PatternSpec(explicit_enc), utf16)),
              expected);
    EXPECT_EQ(Dump(ParseMemory(ctx, PatternSpec(explicit_enc), bom + utf16)),
              expected);
    const Results r = ParseMemory(ctx, PatternSpec(), bom + utf16);
    ASSERT_EQ(r.inputs().size(), 1u);
    EXPECT_EQ(r.inputs()[0].bytes, bom.size() + utf16.size());
    EXPECT_EQ(r.at(0).attribute("msg"),
              "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80 timeout\n\tat frame0");
  }
  // Forcing UTF-8 parses the UTF-16 bytes as they are.
  EXPECT_NE(Dump(ParseMemory(ctx, PatternSpec(Encoding::kUtf8),
                             ToUtf16(kText, false))),
            expected);
}

TEST(EncodingTest, Utf16FilesAcrossThreadsAndSlices) {
  const std::string log = test::MakePatternLog(20000, 3);
  Context one(ContextOptions{1});
  SessionSpec base = PatternSpec();
  base.filter =
      Filter::Contains("timeout") || Filter::AttrEquals("level", "WARN");
  const std::string expected = Dump(ParseMemory(one, base, log));
  ASSERT_FALSE(expected.empty());
  test::TempDir dir;
  const std::string path =
      dir.Write("app.log", "\xFF\xFE" + ToUtf16(log, false));
  for (int threads : {1, 4}) {
    Context ctx(ContextOptions{threads});
    for (IoMode mode : {IoMode::kRead, IoMode::kMap}) {
      SessionSpec spec = base;
      spec.slice_bytes = size_t{64} << 10;
      spec.io.mode = mode;
      Result<Session> s = Session::Create(ctx, std::move(spec));
      ASSERT_TRUE(s.ok());
      const Results r = s->Parse(Input::File(path));
      EXPECT_TRUE(r.ok());
      EXPECT_EQ(Dump(r), expected) << threads;
    }
  }
}

TEST(EncodingTest, Utf16OverTheLimitFails) {
  Context ctx(ContextOptions{1});
  SessionSpec spec = PatternSpec();
  spec.limits.max_input_bytes = 16;
  const std::string utf16 = "\xFF\xFE" + ToUtf16(kText, false);
  const Results r = ParseMemory(ctx, std::move(spec), utf16);
  ASSERT_EQ(r.inputs().size(), 1u);
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kLimitExceeded);
}

TEST(EncodingTest, StreamPiecesMatchOneBuffer) {
  Context ctx(ContextOptions{1});
  Result<Session> s = Session::Create(ctx, PatternSpec());
  ASSERT_TRUE(s.ok());
  const std::string log = test::MakePatternLog(300, 3) + kText;
  const std::string expected = Dump(s->Parse(Input::Memory("mem", Bytes(log))));
  std::mt19937 rng(42);
  for (bool be : {false, true}) {
    for (bool with_bom : {false, true}) {
      const std::string data =
          (with_bom ? std::string(be ? "\xFE\xFF" : "\xFF\xFE") : "") +
          ToUtf16(log, be);
      for (size_t max_piece : {size_t{1}, size_t{3}, size_t{7}, size_t{500}}) {
        Stream st = s->OpenStream();
        size_t at = 0;
        while (at < data.size()) {
          const size_t n = std::min(data.size() - at, 1 + rng() % max_piece);
          st.Feed(
              ByteView(reinterpret_cast<const uint8_t*>(data.data() + at), n),
              at, at + n == data.size());
          at += n;
        }
        const Results r = st.Finish();
        EXPECT_TRUE(r.ok());
        EXPECT_EQ(r.inputs()[0].bytes, data.size());
        EXPECT_EQ(Dump(r), expected) << "be " << be << " piece " << max_piece;
      }
    }
  }
  // A stream shorter than the detection window.
  Stream st = s->OpenStream();
  const std::string tiny = "\xFF\xFE" + ToUtf16("x\n", false);
  st.Feed(Bytes(tiny), 0, true);
  EXPECT_EQ(st.Finish().inputs()[0].status.code(), StatusCode::kOk);
}

// Only the first BOM is one. A U+FEFF right after it is text, kept by a
// whole input and by a stream alike (a stream used to drop it: after
// UTF-16 became UTF-8, it looked like a UTF-8 BOM). Found by the fuzzer.
TEST(EncodingTest, SecondBomIsTextInStreamsToo) {
  Context ctx(ContextOptions{1});
  SessionSpec spec;
  spec.parser_name = "lines";
  Result<Session> s = Session::Create(ctx, spec);
  ASSERT_TRUE(s.ok());
  const std::string inputs[] = {
      "\xFE\xFF" + ToUtf16("\xEF\xBB\xBFx\ny\n", true),
      "\xFF\xFE" + ToUtf16("\xEF\xBB\xBFx\ny\n", false),
      "\xEF\xBB\xBF\xEF\xBB\xBFx\ny\n",  // UTF-8, two BOMs.
      "\xEF\xBB\xBFx\ny\n",
  };
  for (const std::string& data : inputs) {
    const Results whole = s->Parse(Input::Memory("mem", Bytes(data)));
    ASSERT_EQ(whole.size(), 2u);
    for (size_t piece : {size_t{1}, size_t{2}, size_t{5}, data.size()}) {
      Stream st = s->OpenStream();
      for (size_t at = 0; at < data.size(); at += piece) {
        const size_t n = std::min(piece, data.size() - at);
        st.Feed(ByteView(reinterpret_cast<const uint8_t*>(data.data() + at), n),
                at, at + n == data.size());
      }
      EXPECT_EQ(Dump(st.Finish()), Dump(whole)) << "piece " << piece;
    }
  }
  // The U+FEFF after a UTF-16 BOM stays in the record.
  const Results r = s->Parse(Input::Memory("mem", Bytes(inputs[0])));
  EXPECT_EQ(r.at(0).raw(), "\xEF\xBB\xBFx");
}

// Greek in Windows-1253 and ISO-8859-7, Czech in Windows-1250, and the euro
// sign of ISO-8859-15: each byte above 0x7F is one character.
TEST(EncodingTest, SingleBytePagesBecomeUtf8) {
  struct Case {
    Encoding encoding;
    std::string bytes;
    std::string utf8;
  };
  const Case cases[] = {
      {Encoding::kWindows1253, "\xD0\xE1\xF1\xDF\xF3\xE9 1.234,56 \x80",
       "\xCE\xA0\xCE\xB1\xCF\x81\xCE\xAF\xCF\x83\xCE\xB9 1.234,56 "
       "\xE2\x82\xAC"},
      {Encoding::kIso8859_7, "\xC1\xE8\xDE\xED\xE1",
       "\xCE\x91\xCE\xB8\xCE\xAE\xCE\xBD\xCE\xB1"},
      {Encoding::kWindows1250,
       "P\xF8\xED"
       "bram",
       "P\xC5\x99\xC3\xAD"
       "bram"},
      {Encoding::kIso8859_15, "\xA4", "\xE2\x82\xAC"},
      {Encoding::kIso8859_1, "caf\xE9", "caf\xC3\xA9"},
      // 0x81 is undefined in Windows-1253.
      {Encoding::kWindows1253,
       "a\x81"
       "b",
       "a\xEF\xBF\xBD"
       "b"},
  };
  for (const Case& c : cases) {
    const internal::SingleByteDecoder d(c.encoding);
    const auto* src = reinterpret_cast<const uint8_t*>(c.bytes.data());
    std::string out(d.Utf8Size(src, c.bytes.size()), '\0');
    d.Convert(src, c.bytes.size(), reinterpret_cast<uint8_t*>(out.data()));
    EXPECT_EQ(out, c.utf8);
    std::string fed;
    for (size_t i = 0; i < c.bytes.size(); ++i) d.Feed(src + i, 1, &fed);
    EXPECT_EQ(fed, c.utf8);
  }
}

TEST(EncodingTest, SingleByteInputsGiveTheUtf8Records) {
  Context ctx(ContextOptions{1});
  SessionSpec csv;
  csv.parser_name = "csv";
  csv.parser_config = {{"delimiter", ";"}};
  const std::string utf8 =
      "\xCE\xBF\xCE\xBD\xCE\xBF\xCE\xBC\xCE\xB1;"
      "\xCF\x80\xCE\xBF\xCF\x83\xCF\x8C\n"
      "\xCE\x94\xCE\xB7\xCE\xBC\xCE\xAE\xCF\x84\xCF\x81\xCE\xB7\xCF\x82;1.234,"
      "56\n";
  const std::string cp1253 =
      "\xEF\xED\xEF\xEC\xE1;\xF0\xEF\xF3\xFC\n\xC4\xE7\xEC\xDE\xF4\xF1\xE7\xF2;"
      "1.234,56\n";
  const std::string expected = Dump(ParseMemory(ctx, csv, utf8));
  SessionSpec explicit_enc = csv;
  explicit_enc.encoding = Encoding::kWindows1253;
  EXPECT_EQ(Dump(ParseMemory(ctx, explicit_enc, cp1253)), expected);
  // A stream, in pieces of one byte.
  Result<Session> s = Session::Create(ctx, explicit_enc);
  ASSERT_TRUE(s.ok());
  Stream st = s->OpenStream();
  for (size_t at = 0; at < cp1253.size(); ++at) {
    st.Feed(ByteView(reinterpret_cast<const uint8_t*>(cp1253.data() + at), 1),
            at, at + 1 == cp1253.size());
  }
  EXPECT_EQ(Dump(st.Finish()), expected);
}

TEST(EncodingTest, XmlDeclarationNamesTheEncoding) {
  EXPECT_EQ(DetectEncoding("<?xml version=\"1.0\" encoding=\"windows-1253\"?>",
                           Encoding::kAuto)
                .encoding,
            Encoding::kWindows1253);
  EXPECT_EQ(DetectEncoding("\n <?xml version='1.0' encoding='ISO-8859-15'?>",
                           Encoding::kAuto)
                .encoding,
            Encoding::kIso8859_15);
  EXPECT_EQ(DetectEncoding("<?xml version=\"1.0\" encoding=\"UTF-8\"?>",
                           Encoding::kAuto)
                .encoding,
            Encoding::kUtf8);
  // An explicit encoding wins over the declaration.
  EXPECT_EQ(DetectEncoding("<?xml version=\"1.0\" encoding=\"windows-1253\"?>",
                           Encoding::kUtf8)
                .encoding,
            Encoding::kUtf8);
  // Only at the front.
  EXPECT_EQ(
      DetectEncoding("x <?xml encoding=\"windows-1253\"?>", Encoding::kAuto)
          .encoding,
      Encoding::kUtf8);
}

TEST(EncodingTest, CApiEncodingOption) {
  fbmp_context* ctx = fbmp_context_create(1);
  ASSERT_NE(ctx, nullptr);
  fbmp_options options;
  fbmp_options_init(&options);
  EXPECT_EQ(options.encoding, FBMP_ENCODING_AUTO);
  options.encoding = 99;
  fbmp_session* session = nullptr;
  EXPECT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, nullptr, &options,
                                &session),
            FBMP_INVALID_ARGUMENT);
  options.encoding = FBMP_ENCODING_ISO_8859_15 + 1;
  EXPECT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, nullptr, &options,
                                &session),
            FBMP_INVALID_ARGUMENT);
  options.encoding = FBMP_ENCODING_WINDOWS_1253;
  ASSERT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, nullptr, &options,
                                &session),
            FBMP_OK);
  fbmp_session_destroy(session);
  options.encoding = FBMP_ENCODING_UTF16BE;
  ASSERT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, nullptr, &options,
                                &session),
            FBMP_OK);
  fbmp_session_destroy(session);
  fbmp_context_destroy(ctx);
}

}  // namespace
}  // namespace fbmp
