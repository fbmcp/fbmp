// Author: Ioannis Brant-Ioannidis

// End to end: logs inside ZIP and CAB archives, extracted by fbme in every
// output mode and parsed by fbmp, must give the same records as parsing the
// original files.

#include "examples/fbme_bridge.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

#include "tests/cab_builder.h"
#include "tests/zip_builder.h"

namespace {

std::string Log(int n, int seed) {
  std::mt19937 rng(static_cast<uint32_t>(seed));
  std::string out;
  for (int i = 0; i < n; ++i) {
    out += "ts=2024-05-01T12:" + std::to_string(10 + i % 50) +
           ":00Z level=" + (rng() % 5 == 0 ? "error" : "info") +
           " msg=\"event " + std::to_string(i) + " of file " +
           std::to_string(seed) + "\"\n";
  }
  return out;
}

// Records, without positions (offsets differ between whole and per-file).
std::string Dump(const fbmp::Results& r) {
  std::ostringstream o;
  for (fbmp::RecordView v : r) {
    o << v.input().inner_path << '|' << v.timestamp_ns() << '|'
      << v.attribute("level") << '|' << v.attribute("msg") << '|'
      << v.line_number() << '\n';
  }
  return o.str();
}

class BridgeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("fbmp_bridge_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir_);
    for (int i = 0; i < 6; ++i) logs_.push_back(Log(3000 + i * 500, i));
    spec_.parser_name = "logfmt";
    spec_.copy_strings = true;
    spec_.filter = fbmp::Filter::AttrEquals("level", "error");
    session_.emplace(*fbmp::Session::Create(pctx_, spec_));
    // Expected: each log parsed on its own, in name order.
    ASSERT_TRUE(session_.has_value());
    for (int i = 0; i < 6; ++i) {
      fbmp::InputInfo info;
      info.inner_path = Name(i);
      expected_ += Dump(session_->ParseBytes(
          fbmp::ByteView(reinterpret_cast<const uint8_t*>(logs_[i].data()),
                         logs_[i].size()),
          info));
    }
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  static std::string Name(int i) {
    return "logs/app" + std::to_string(i) + ".log";
  }

  std::string Write(const std::string& name, const std::vector<uint8_t>& data) {
    const std::string p = (dir_ / name).string();
    std::ofstream(p, std::ios::binary)
        .write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    return p;
  }

  // Runs fbme in every output mode and checks fbmp's records.
  void CheckAllModes(fbme::Request req) {
    ASSERT_FALSE(expected_.empty());
    req.match = fbme::Match::Ext({".log"});
    // Locations.
    req.output = fbme::Output::Locations();
    fbme::Manifest m = fbme::Extract(ectx_, req);
    ASSERT_TRUE(m.status().ok());
    fbmp::Results r =
        session_->Parse(fbmp_bridge::InputsFromLocations(&ectx_, req, m));
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(Dump(r), expected_) << "locations";
    // Folder.
    req.output = fbme::Output::ToFolder(
        (dir_ / "out").string(),
        fbme::FolderOptions{.layout = fbme::FolderLayout::kRelativeToFolder});
    m = fbme::Extract(ectx_, req);
    r = session_->Parse(fbmp_bridge::InputsFromFolderManifest(m));
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(Dump(r), expected_) << "folder";
    // Callback, whole files and chunks, parallel and in order.
    for (bool parallel : {true, false}) {
      for (int chunked = 0; chunked < 2; ++chunked) {
        fbmp_bridge::Collected out;
        fbmp_bridge::StreamCallback streams(&*session_, &out);
        req.output =
            chunked ? streams.Output(4096, parallel)
                    : fbmp_bridge::ParseWholeFiles(&*session_, &out, parallel);
        fbme::Extract(ectx_, req);
        std::string got;
        for (auto& [key, res] : out.by_file) got += Dump(res);
        EXPECT_EQ(got, expected_)
            << "callback parallel=" << parallel << " chunked=" << chunked;
      }
    }
  }

  std::filesystem::path dir_;
  std::vector<std::string> logs_;
  fbmp::Context pctx_{fbmp::ContextOptions{4}};
  fbme::Context ectx_;
  fbmp::SessionSpec spec_;
  std::optional<fbmp::Session> session_;
  std::string expected_;
};

TEST_F(BridgeTest, ZipStoredAndDeflate) {
  std::vector<fbme::testing::ZipEntrySpec> entries;
  for (int i = 0; i < 6; ++i) {
    fbme::testing::ZipEntrySpec e;
    e.name = Name(i);
    e.data = logs_[i];
    e.method = i % 2 == 0 ? 0 : 8;
    entries.push_back(e);
  }
  fbme::Request req;
  req.archives = {Write("logs.zip", fbme::testing::ZipBuilder::Build(entries))};
  req.kind = fbme::ArchiveKind::kZip;
  CheckAllModes(req);
}

TEST_F(BridgeTest, CabStoredMszipLzx) {
  std::vector<fbme::testing::CabFolderSpec> folders(3);
  folders[0].compression = fbme::testing::CabCompression::kNone;
  folders[1].compression = fbme::testing::CabCompression::kMszip;
  folders[2].compression = fbme::testing::CabCompression::kLzx;
  for (int i = 0; i < 6; ++i) {
    folders[static_cast<size_t>(i / 2)].files.push_back({Name(i), logs_[i]});
  }
  fbme::Request req;
  req.archives = {Write("logs.cab", fbme::testing::CabBuilder::Build(folders))};
  req.kind = fbme::ArchiveKind::kCab;
  CheckAllModes(req);
}

TEST_F(BridgeTest, CabInsideZip) {
  std::vector<fbme::testing::CabFolderSpec> folders(1);
  folders[0].compression = fbme::testing::CabCompression::kMszip;
  for (int i = 0; i < 6; ++i) folders[0].files.push_back({Name(i), logs_[i]});
  const std::vector<uint8_t> cab = fbme::testing::CabBuilder::Build(folders);
  fbme::testing::ZipEntrySpec e;
  e.name = "inner/logs.cab";
  e.data = std::string(cab.begin(), cab.end());
  e.method = 8;
  fbme::Request req;
  req.archives = {Write("outer.zip", fbme::testing::ZipBuilder::Build({e}))};
  req.kind = fbme::ArchiveKind::kZipWithCab;
  CheckAllModes(req);
}

TEST_F(BridgeTest, FbmpCanStopFbme) {
  std::vector<fbme::testing::ZipEntrySpec> entries;
  for (int i = 0; i < 6; ++i) {
    entries.push_back({Name(i), logs_[i], 8});
  }
  fbme::Request req;
  req.archives = {Write("stop.zip", fbme::testing::ZipBuilder::Build(entries))};
  req.kind = fbme::ArchiveKind::kZip;
  req.match = fbme::Match::Ext({".log"});
  fbmp::SessionSpec spec = spec_;
  spec.on_batch = [](const fbmp::RecordBatch&) {
    return fbmp::Action::kStopAll;
  };
  fbmp::Result<fbmp::Session> s = fbmp::Session::Create(pctx_, spec);
  ASSERT_TRUE(s.ok());
  fbmp_bridge::Collected out;
  fbmp_bridge::StreamCallback streams(&*s, &out);
  req.output = streams.Output(1024, /*parallel=*/false);
  fbme::Manifest m = fbme::Extract(ectx_, req);
  size_t cancelled = 0;
  for (const fbme::FileRecord& f : m) {
    if (f.status.code() == fbme::StatusCode::kCancelled) ++cancelled;
  }
  EXPECT_GT(cancelled, 0u);  // fbme stopped before the other files.
}

TEST(BridgeLicenseIsolationTest, ModulesRejectEachOthersLicenses) {
  const char* p_tok = std::getenv("FBMP_LICENSE");
  const char* e_tok = std::getenv("FBME_LICENSE");
  ASSERT_NE(p_tok, nullptr);
  ASSERT_NE(e_tok, nullptr);

  fbme::ContextOptions e_with_p;
  e_with_p.license_text = p_tok;
  fbme::Context bad_ectx(e_with_p);
  EXPECT_EQ(bad_ectx.license_status().code(),
            fbme::StatusCode::kLicenseInvalid);

  fbmp::ContextOptions p_with_e;
  p_with_e.license_text = e_tok;
  fbmp::Context bad_pctx(p_with_e);
  EXPECT_EQ(bad_pctx.license_status().code(),
            fbmp::StatusCode::kLicenseInvalid);
}

}  // namespace
