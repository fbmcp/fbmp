// Author: Ioannis Brant-Ioannidis

// Every kind of input gives the same records for the same bytes.

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "cmake/libdeflate_prefix.h"
#include "libdeflate.h"
#include "tests/test_util.h"

#include "fbmp/fbmp.h"

namespace fbmp {
namespace {

using test::Bytes;
using test::Dump;

Session MakeSession(Context& ctx, IoMode mode = IoMode::kAuto) {
  SessionSpec spec;
  spec.parser_name = "pattern";
  spec.parser_config = {{"pattern", test::kPattern}};
  spec.default_year = 2024;
  spec.io.mode = mode;
  spec.slice_bytes = size_t{64} << 10;
  Result<Session> s = Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok());
  return std::move(*s);
}

std::string Deflate(const std::string& data) {
  libdeflate_compressor* c = libdeflate_alloc_compressor(6);
  std::string out(libdeflate_deflate_compress_bound(c, data.size()), '\0');
  const size_t n = libdeflate_deflate_compress(c, data.data(), data.size(),
                                               out.data(), out.size());
  libdeflate_free_compressor(c);
  out.resize(n);
  return out;
}

class InputsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    log_ = test::MakePatternLog(5000, 21);
    // An "archive": junk, the log, junk.
    archive_ = std::string(1000, 'J') + log_ + std::string(500, 'K');
    deflated_ = Deflate(log_);
    archive_ += deflated_;
    deflate_offset_ = archive_.size() - deflated_.size();
    archive_path_ = dir_.Write("archive.bin", archive_);
    file_path_ = dir_.Write("plain.log", log_);
    expected_ = Dump(session_.Parse(Input::Memory("m", Bytes(log_))), false);
    ASSERT_FALSE(expected_.empty());
  }

  Context ctx_{ContextOptions{4}};
  Session session_ = MakeSession(ctx_);
  test::TempDir dir_;
  std::string log_, archive_, deflated_;
  size_t deflate_offset_ = 0;
  std::string archive_path_, file_path_;
  std::string expected_;
};

TEST_F(InputsTest, FileMappedAndRead) {
  for (IoMode mode : {IoMode::kAuto, IoMode::kRead, IoMode::kMap}) {
    Session s = MakeSession(ctx_, mode);
    const Results r = s.Parse(Input::File(file_path_));
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(Dump(r, false), expected_);
    EXPECT_EQ(r.inputs()[0].bytes, log_.size());
  }
}

TEST_F(InputsTest, SingleRangeInPlace) {
  const Results r = session_.Parse(
      Input::Ranges(archive_path_, {{1000, log_.size()}}).InnerPath("x.log"));
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(Dump(r, false), expected_);
  EXPECT_EQ(r.batches()[0].input().inner_path, "x.log");
  EXPECT_EQ(r.batches()[0].input().container, archive_path_);
}

TEST_F(InputsTest, SplitExtents) {
  // Cut the log into pieces at odd places, also inside lines.
  std::vector<ByteRange> ranges;
  uint64_t at = 1000;
  uint64_t left = log_.size();
  uint64_t piece = 777;
  while (left > 0) {
    const uint64_t n = std::min(piece, left);
    ranges.push_back({at, n});
    at += n;
    left -= n;
    piece = piece * 3 % 5000 + 1;
  }
  const Results r = session_.Parse(Input::Ranges(archive_path_, ranges));
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(Dump(r, false), expected_);
}

TEST_F(InputsTest, DeflateAndStored) {
  const Results d = session_.Parse(Input::Compressed(
      archive_path_, {deflate_offset_, deflated_.size()}, Codec::kDeflate,
      log_.size(), libdeflate_crc32(0, log_.data(), log_.size())));
  ASSERT_TRUE(d.ok()) << StatusCodeName(d.inputs()[0].status.code());
  EXPECT_EQ(Dump(d, false), expected_);

  const Results s = session_.Parse(Input::Compressed(
      archive_path_, {1000, log_.size()}, Codec::kStored, log_.size()));
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(Dump(s, false), expected_);
}

TEST_F(InputsTest, CompressedErrors) {
  // Wrong CRC.
  Results r = session_.Parse(
      Input::Compressed(archive_path_, {deflate_offset_, deflated_.size()},
                        Codec::kDeflate, log_.size(), 0x12345678));
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kChecksumMismatch);
  // Wrong size.
  r = session_.Parse(Input::Compressed(archive_path_,
                                       {deflate_offset_, deflated_.size()},
                                       Codec::kDeflate, log_.size() - 1));
  EXPECT_FALSE(r.inputs()[0].status.ok());
  // Not deflate data.
  r = session_.Parse(
      Input::Compressed(archive_path_, {0, 1000}, Codec::kDeflate, 5000));
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kCorrupt);
  // Range past the end.
  r = session_.Parse(Input::Ranges(archive_path_, {{archive_.size(), 10}}));
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kTruncated);
  // Missing file.
  r = session_.Parse(Input::File(dir_.path() + "/missing.log"));
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kIo);
}

TEST_F(InputsTest, DecodedByCallback) {
  const std::string copy = log_;
  const Results r = session_.Parse(
      Input::Decoded("dec", copy.size(), [&copy](std::span<uint8_t> out) {
        std::memcpy(out.data(), copy.data(), out.size());
        return Status::Ok();
      }));
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(Dump(r, false), expected_);

  const Results bad =
      session_.Parse(Input::Decoded("dec", 10, [](std::span<uint8_t>) {
        return Status(StatusCode::kCorrupt);
      }));
  EXPECT_EQ(bad.inputs()[0].status.code(), StatusCode::kDecoderFailed);
  EXPECT_EQ(bad.inputs()[0].status.detail(),
            static_cast<int64_t>(StatusCode::kCorrupt));
}

TEST_F(InputsTest, FolderWalkAndOrder) {
  test::TempDir d;
  d.Write("b.log", "2024-05-01T12:30:45Z [INFO] t svc.b: two\n");
  d.Write("a.log", "2024-05-01T12:30:45Z [INFO] t svc.a: one\n");
  d.Write("sub/c.LOG", "2024-05-01T12:30:45Z [INFO] t svc.c: three\n");
  d.Write("skip.txt", "2024-05-01T12:30:45Z [INFO] t svc.x: no\n");
  PathMatch m;
  m.extensions = {".log"};
  Result<std::vector<Input>> inputs = Input::Folder(d.path(), m);
  ASSERT_TRUE(inputs.ok());
  ASSERT_EQ(inputs->size(), 3u);
  const Results r = session_.Parse(std::move(*inputs));
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(r.at(0).attribute("msg"), "one");
  EXPECT_EQ(r.at(1).attribute("msg"), "two");
  EXPECT_EQ(r.at(2).attribute("msg"), "three");
  EXPECT_EQ(r.at(2).input_index(), 2u);

  Result<std::vector<Input>> flat = Input::Folder(d.path(), m, false);
  ASSERT_TRUE(flat.ok());
  EXPECT_EQ(flat->size(), 2u);
  PathMatch g;
  g.globs = {"[ab].*"};
  EXPECT_EQ(Input::Folder(d.path(), g)->size(), 2u);
  EXPECT_FALSE(Input::Folder(d.path() + "/nope").ok());
}

TEST_F(InputsTest, ManyInputsKeepOrderAndIds) {
  std::vector<Input> inputs;
  std::vector<std::string> data;
  for (int i = 0; i < 50; ++i) {
    data.push_back("2024-05-01T12:30:45Z [INFO] t svc: input " +
                   std::to_string(i) + "\n");
  }
  for (int i = 0; i < 50; ++i) {
    inputs.push_back(Input::Memory("m", Bytes(data[static_cast<size_t>(i)]))
                         .Id(static_cast<uint64_t>(1000 + i)));
  }
  const Results r = session_.Parse(std::move(inputs));
  ASSERT_EQ(r.size(), 50u);
  for (size_t i = 0; i < 50; ++i) {
    EXPECT_EQ(r.at(i).attribute("msg"), "input " + std::to_string(i));
    EXPECT_EQ(r.at(i).input().source_id, 1000 + i);
  }
}

}  // namespace
}  // namespace fbmp
