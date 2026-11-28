// Author: Ioannis Brant-Ioannidis

// fbme -> fbmp bridge: feeds every fbme output mode into fbmp.
//
// fbmp and fbme do not depend on each other. This header is the glue an
// orchestrator would write; it is the only place that includes both.
//
//   Locations mode -> InputFromRecord(): parse in place (stored), decode
//                     with fbmp's libdeflate (deflate), or let fbme decode
//                     (MSZIP, LZX, Deflate64, files in CAB folders, nested).
//   Callback, whole files -> ParseWholeFiles(): Session::ParseBytes() inside
//                     the callback.
//   Callback, chunks -> StreamCallback: one fbmp::Stream per file, fed as
//                     fbme decodes; fbmp's Action goes back as fbme's
//                     CallbackAction, so fbmp can stop fbme early.
//   Folder mode    -> InputsFromFolderManifest(): the written files.

#ifndef FBMP_EXAMPLES_FBME_BRIDGE_H_
#define FBMP_EXAMPLES_FBME_BRIDGE_H_

#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "fbme/fbme.h"

#include "fbmp/fbmp.h"

namespace fbmp_bridge {

inline fbme::CallbackAction ToFbme(fbmp::Action a) {
  switch (a) {
    case fbmp::Action::kContinue:
      return fbme::CallbackAction::kContinue;
    case fbmp::Action::kSkipRestOfInput:
      return fbme::CallbackAction::kSkipRestOfFile;
    case fbmp::Action::kStopGroup:
      return fbme::CallbackAction::kStopArchive;
    case fbmp::Action::kStopAll:
      return fbme::CallbackAction::kStopAll;
  }
  return fbme::CallbackAction::kContinue;
}

inline fbmp::InputInfo InfoOf(const fbme::FileRecord& f, uint64_t id) {
  fbmp::InputInfo info;
  info.source_id = id;
  info.name = std::string(f.name);
  info.container = std::string(f.source_file);
  info.inner_path = std::string(f.path);
  return info;
}

// Decodes one file with fbme (for locations fbmp cannot read itself).
// `request` is the request that produced the record (archive kind and
// nested settings are reused).
inline fbmp::Decoder FbmeDecoder(fbme::Context* ctx,
                                 const fbme::Request& request,
                                 const fbme::FileRecord& f) {
  fbme::Request one = request;
  one.archives = {std::string(f.source_file)};
  one.folder = std::string(f.folder);
  one.recursive = false;
  one.match = fbme::Match().Glob({f.name}).CaseSensitive();
  const std::string inner =
      f.inner != nullptr ? std::string(f.inner->path) : std::string();
  const std::string path(f.path);
  return [ctx, one, inner, path](std::span<uint8_t> out) mutable {
    bool found = false;
    one.output = fbme::Output::Callback(
        [&](const fbme::FileRecord& r, fbme::ByteView bytes) {
          if (found || r.path != path) return fbme::CallbackAction::kContinue;
          if (!inner.empty() &&
              (r.inner == nullptr || r.inner->path != inner)) {
            return fbme::CallbackAction::kContinue;
          }
          if (bytes.size() != out.size()) return fbme::CallbackAction::kStopAll;
          std::memcpy(out.data(), bytes.data(), bytes.size());
          found = true;
          return fbme::CallbackAction::kStopAll;
        },
        fbme::CallbackOptions{.parallel = false});
    fbme::Manifest m = fbme::Extract(*ctx, one);
    return found ? fbmp::Status::Ok()
                 : fbmp::Status(fbmp::StatusCode::kCorrupt);
  };
}

// Locations mode: one fbmp Input per matched file record.
inline fbmp::Input InputFromRecord(fbme::Context* ctx,
                                   const fbme::Request& request,
                                   const fbme::FileRecord& f, uint64_t id) {
  const fbme::Location& loc = f.location;
  const std::string archive(f.source_file);
  fbmp::Input in = [&]() -> fbmp::Input {
    switch (loc.kind) {
      case fbme::LocationKind::kPhysicalRaw:
      case fbme::LocationKind::kPhysicalExtents: {
        std::vector<fbmp::ByteRange> ranges;
        for (const fbme::ByteRange& r : loc.ranges) {
          ranges.push_back({r.offset, r.length});
        }
        return fbmp::Input::Ranges(archive, std::move(ranges));
      }
      case fbme::LocationKind::kPhysicalCompressed:
        if (f.method == fbme::Method::kDeflate && loc.ranges.size() == 1) {
          return fbmp::Input::Compressed(
              archive, {loc.ranges[0].offset, loc.ranges[0].length},
              fbmp::Codec::kDeflate, f.uncompressed_size, f.crc32);
        }
        [[fallthrough]];
      default:
        return fbmp::Input::Decoded(std::string(f.name), f.uncompressed_size,
                                    FbmeDecoder(ctx, request, f));
    }
  }();
  const fbmp::InputInfo info = InfoOf(f, id);
  in.Id(info.source_id)
      .Name(info.name)
      .Container(info.container)
      .InnerPath(info.inner_path);
  return in;
}

inline std::vector<fbmp::Input> InputsFromLocations(
    fbme::Context* ctx, const fbme::Request& request,
    const fbme::Manifest& manifest) {
  std::vector<fbmp::Input> inputs;
  uint64_t id = 0;
  for (const fbme::FileRecord& f : manifest) {
    if (f.type != fbme::RecordType::kFile || !f.status.ok()) continue;
    inputs.push_back(InputFromRecord(ctx, request, f, id++));
  }
  return inputs;
}

// Folder mode: the files fbme wrote.
inline std::vector<fbmp::Input> InputsFromFolderManifest(
    const fbme::Manifest& manifest) {
  std::vector<fbmp::Input> inputs;
  uint64_t id = 0;
  for (const fbme::FileRecord& f : manifest) {
    if (f.type != fbme::RecordType::kFile || !f.status.ok() ||
        f.disk_path.empty()) {
      continue;
    }
    fbmp::Input in = fbmp::Input::File(std::string(f.disk_path));
    const fbmp::InputInfo info = InfoOf(f, id++);
    in.Id(info.source_id)
        .Name(info.name)
        .Container(info.container)
        .InnerPath(info.inner_path);
    inputs.push_back(std::move(in));
  }
  return inputs;
}

// Results of many files, collected from fbme's callback threads.
struct Collected {
  std::mutex mu;
  // Keyed by "source_file\npath", so the order is stable.
  std::map<std::string, fbmp::Results> by_file;
};

inline std::string Key(const fbme::FileRecord& f) {
  return std::string(f.source_file) + "\n" + std::string(f.path);
}

// Callback mode with whole files. The session should set copy_strings,
// because fbme's bytes are only valid during the call.
inline fbme::Output ParseWholeFiles(const fbmp::Session* session,
                                    Collected* out, bool parallel = true) {
  return fbme::Output::Callback(
      [session, out](const fbme::FileRecord& f, fbme::ByteView bytes) {
        fbmp::Results r = session->ParseBytes(
            fbmp::ByteView(bytes.data(), bytes.size()), InfoOf(f, 0));
        std::lock_guard<std::mutex> lock(out->mu);
        out->by_file[Key(f)] = std::move(r);
        return fbme::CallbackAction::kContinue;
      },
      fbme::CallbackOptions{.parallel = parallel, .whole_file = true});
}

// Callback mode with chunks: one Stream per file.
class StreamCallback {
 public:
  StreamCallback(const fbmp::Session* session, Collected* out)
      : session_(session), out_(out) {}

  fbme::Output Output(size_t chunk_size, bool parallel = true) {
    return fbme::Output::Callback(
        [this](const fbme::FileRecord& f, const fbme::Chunk& c) {
          return OnChunk(f, c);
        },
        fbme::CallbackOptions{.parallel = parallel,
                              .whole_file = false,
                              .chunk_size = chunk_size});
  }

 private:
  fbme::CallbackAction OnChunk(const fbme::FileRecord& f,
                               const fbme::Chunk& c) {
    const std::string key = Key(f);
    fbmp::Stream* stream = nullptr;
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = streams_.find(key);
      if (it == streams_.end()) {
        it = streams_.emplace(key, session_->OpenStream(InfoOf(f, 0))).first;
      }
      stream = &it->second;
    }
    // fbme hands out one file's chunks one at a time, so the stream is
    // fed without holding the lock.
    const fbmp::Action a = stream->Feed(
        fbmp::ByteView(c.data.data(), c.data.size()), c.offset, c.last);
    if (c.last || a != fbmp::Action::kContinue) {
      fbmp::Results r = stream->Finish();
      std::lock_guard<std::mutex> lock(mu_);
      {
        std::lock_guard<std::mutex> lock2(out_->mu);
        out_->by_file[key] = std::move(r);
      }
      streams_.erase(key);
    }
    return ToFbme(a);
  }

  const fbmp::Session* session_;
  Collected* out_;
  std::mutex mu_;
  std::map<std::string, fbmp::Stream> streams_;
};

}  // namespace fbmp_bridge

#endif  // FBMP_EXAMPLES_FBME_BRIDGE_H_
