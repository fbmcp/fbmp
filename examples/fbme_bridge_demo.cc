// Author: Ioannis Brant-Ioannidis

// Parses the log files inside an archive with fbme + fbmp.
//
//   fbme_bridge_demo <archive> <zip|cab|zip-cab|cab-zip>
//                    <locations|whole|stream|folder> <parser> [pattern]
//
// Prints one line per record: the time, then every attribute as key=value.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

#include "examples/fbme_bridge.h"

int main(int argc, char** argv) {
  if (argc < 5) {
    std::fprintf(stderr,
                 "usage: %s <archive> <zip|cab|zip-cab|cab-zip> "
                 "<locations|whole|stream|folder> <parser> [pattern]\n",
                 argv[0]);
    return 2;
  }
  const std::string kind = argv[2];
  const std::string mode = argv[3];
  fbme::Request req;
  req.archives = {argv[1]};
  req.kind = kind == "cab"       ? fbme::ArchiveKind::kCab
             : kind == "zip-cab" ? fbme::ArchiveKind::kZipWithCab
             : kind == "cab-zip" ? fbme::ArchiveKind::kCabWithZip
                                 : fbme::ArchiveKind::kZip;
  req.match = fbme::Match::Ext({".log", ".txt", ".jsonl", ".csv"});

  fbmp::SessionSpec spec;
  spec.parser_name = argv[4];
  if (argc > 5) spec.parser_config = {{"pattern", argv[5]}};
  spec.copy_strings = true;  // Needed for the callback modes.
  fbmp::Context pctx;
  fbme::Context ectx;
  fbmp::Result<fbmp::Session> session = fbmp::Session::Create(pctx, spec);
  if (!session.ok()) {
    std::fprintf(
        stderr, "bad parser settings: %s\n",
        std::string(fbmp::StatusCodeName(session.status().code())).c_str());
    return 1;
  }

  std::vector<fbmp::Results> all;
  if (mode == "locations") {
    req.output = fbme::Output::Locations();
    fbme::Manifest m = fbme::Extract(ectx, req);
    all.push_back(
        session->Parse(fbmp_bridge::InputsFromLocations(&ectx, req, m)));
  } else if (mode == "folder") {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "fbme_bridge_demo";
    req.output = fbme::Output::ToFolder(dir.string());
    fbme::Manifest m = fbme::Extract(ectx, req);
    all.push_back(session->Parse(fbmp_bridge::InputsFromFolderManifest(m)));
  } else {
    fbmp_bridge::Collected out;
    fbmp_bridge::StreamCallback streams(&*session, &out);
    req.output = mode == "whole" ? fbmp_bridge::ParseWholeFiles(&*session, &out)
                                 : streams.Output(64 << 10);
    fbme::Extract(ectx, req);
    for (auto& [key, r] : out.by_file) all.push_back(std::move(r));
  }
  size_t n = 0;
  for (const fbmp::Results& r : all) {
    for (fbmp::RecordView v : r) {
      std::printf("%lld", static_cast<long long>(v.timestamp_ns() / 1000000000));
      for (const fbmp::Attribute& a : v.attributes()) {
        const std::string_view key = v.Text(a.key);
        const std::string_view value = v.Text(a.value);
        std::printf(" %.*s=%.*s", static_cast<int>(key.size()), key.data(),
                    static_cast<int>(value.size()), value.data());
      }
      std::printf("\n");
      ++n;
    }
  }
  std::fprintf(stderr, "%zu records\n", n);
  return 0;
}
