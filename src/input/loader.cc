// Author: Ioannis Brant-Ioannidis

// Turns an Input into bytes in memory: a memory map, a read buffer, a
// gathered or decoded buffer, or the caller's own bytes.

#include <algorithm>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <system_error>

#include "cmake/libdeflate_prefix.h"  // Before libdeflate.h.
#include "libdeflate.h"

#include "src/core/encoding.h"
#include "src/engine/engine.h"
#include "src/input/glob.h"
#include "src/platform/file.h"

namespace fbmp {

// ---------------------------------------------------------------------------
// Input factories
// ---------------------------------------------------------------------------

Input Input::File(std::string utf8_path) {
  Input in;
  in.kind_ = Kind::kFile;
  in.info_.name = utf8_path;
  in.path_ = std::move(utf8_path);
  return in;
}

Input Input::Memory(std::string name, ByteView data) {
  Input in;
  in.kind_ = Kind::kMemory;
  in.info_.name = std::move(name);
  in.data_ = data;
  in.size_ = data.size();
  return in;
}

Input Input::Ranges(std::string archive_path, std::vector<ByteRange> ranges) {
  Input in;
  in.kind_ = Kind::kRanges;
  in.info_.name = archive_path;
  in.info_.container = archive_path;
  in.path_ = std::move(archive_path);
  in.ranges_ = std::move(ranges);
  for (const ByteRange& r : in.ranges_) in.size_ += r.length;
  return in;
}

Input Input::Compressed(std::string archive_path, ByteRange range, Codec codec,
                        uint64_t uncompressed_size, uint32_t crc32) {
  Input in;
  in.kind_ = Kind::kCompressed;
  in.info_.name = archive_path;
  in.info_.container = archive_path;
  in.path_ = std::move(archive_path);
  in.ranges_ = {range};
  in.codec_ = codec;
  in.size_ = uncompressed_size;
  in.crc32_ = crc32;
  return in;
}

Input Input::Decoded(std::string name, uint64_t size, Decoder decoder) {
  Input in;
  in.kind_ = Kind::kDecoded;
  in.info_.name = std::move(name);
  in.size_ = size;
  in.decoder_ = std::move(decoder);
  return in;
}

std::vector<Input> Input::Files(const std::vector<std::string>& paths) {
  std::vector<Input> out;
  out.reserve(paths.size());
  for (const std::string& p : paths) out.push_back(File(p));
  return out;
}

namespace {

bool HasExtension(std::string_view name, std::string_view ext, bool cs) {
  if (!ext.empty() && ext[0] == '.') ext.remove_prefix(1);
  if (name.size() < ext.size() + 2) return false;  // "x.ext" at least.
  if (name[name.size() - ext.size() - 1] != '.') return false;
  const std::string_view tail = name.substr(name.size() - ext.size());
  for (size_t i = 0; i < ext.size(); ++i) {
    char a = tail[i];
    char b = ext[i];
    if (!cs) {
      if (a >= 'A' && a <= 'Z') a = static_cast<char>(a | 0x20);
      if (b >= 'A' && b <= 'Z') b = static_cast<char>(b | 0x20);
    }
    if (a != b) return false;
  }
  return true;
}

bool Wanted(std::string_view name, const PathMatch& m) {
  if (!m.extensions.empty()) {
    bool any = false;
    for (const std::string& e : m.extensions) {
      if (HasExtension(name, e, m.case_sensitive)) {
        any = true;
        break;
      }
    }
    if (!any) return false;
  }
  if (!m.globs.empty()) {
    bool any = false;
    for (const std::string& g : m.globs) {
      if (internal::GlobMatch(g, name, m.case_sensitive)) {
        any = true;
        break;
      }
    }
    if (!any) return false;
  }
  return true;
}

std::string ToUtf8(const std::filesystem::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

}  // namespace

Result<std::vector<Input>> Input::Folder(std::string_view dir,
                                         const PathMatch& match,
                                         bool recursive) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root(std::u8string(dir.begin(), dir.end()));
  if (!fs::is_directory(root, ec)) return Status(StatusCode::kInvalidArgument);
  std::vector<std::string> paths;
  auto visit = [&](const fs::directory_entry& e) {
    std::error_code fec;
    if (!e.is_regular_file(fec)) return;
    const std::string name = ToUtf8(e.path().filename());
    if (Wanted(name, match)) paths.push_back(ToUtf8(e.path()));
  };
  if (recursive) {
    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    if (ec) return Status(StatusCode::kIo, ec.value());
    for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) return Status(StatusCode::kIo, ec.value());
      visit(*it);
    }
  } else {
    fs::directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    if (ec) return Status(StatusCode::kIo, ec.value());
    for (; it != fs::directory_iterator(); it.increment(ec)) {
      if (ec) return Status(StatusCode::kIo, ec.value());
      visit(*it);
    }
  }
  std::sort(paths.begin(), paths.end());
  return Files(paths);
}

}  // namespace fbmp

namespace fbmp::internal {

namespace {

// A heap buffer with kPadding zero bytes after the data.
struct OwnedBytes {
  std::unique_ptr<uint8_t[]> bytes;
  size_t size = 0;
};

Result<std::shared_ptr<OwnedBytes>> Allocate(uint64_t size, uint64_t limit) {
  if (size > limit || size > SIZE_MAX - kPadding) {
    return Status(StatusCode::kLimitExceeded);
  }
  auto owned = std::make_shared<OwnedBytes>();
  owned->bytes.reset(new (std::nothrow) uint8_t[size + kPadding]);
  if (owned->bytes == nullptr) return Status(StatusCode::kOutOfMemory);
  std::memset(owned->bytes.get() + size, 0, kPadding);
  owned->size = static_cast<size_t>(size);
  return owned;
}

void UseOwned(LoadedInput* out, std::shared_ptr<OwnedBytes> owned) {
  out->data = reinterpret_cast<const char*>(owned->bytes.get());
  out->size = owned->size;
  out->readable_end = out->data + out->size + kPadding;
  out->keep = std::move(owned);
}

// A memory-mapped file kept alive by the results that point into it.
struct Mapping {
  File file;
  MappedFile map;
};

Result<std::shared_ptr<Mapping>> MapFile(const std::string& path,
                                         MappingCache* cache) {
  if (cache != nullptr) {
    if (auto cached = cache->Find(path)) {
      return std::static_pointer_cast<Mapping>(
          std::const_pointer_cast<void>(cached));
    }
  }
  Result<File> file = File::Open(path);
  if (!file.ok()) return file.status();
  auto m = std::make_shared<Mapping>();
  m->file = std::move(*file);
  Result<MappedFile> map = MappedFile::Map(m->file);
  if (!map.ok()) return map.status();
  m->map = std::move(*map);
  if (cache != nullptr) cache->Put(path, m);
  return m;
}

void LoadFile(const Input& in, const SessionCore& s, LoadedInput* out) {
  Result<File> file = File::Open(in.path());
  if (!file.ok()) {
    out->status = file.status();
    return;
  }
  const uint64_t size = file->size();
  const IoOptions& io = s.opts.io;
  const bool map = size > 0 && file->is_local() &&
                   (io.mode == IoMode::kMap ||
                    (io.mode == IoMode::kAuto && size >= io.map_threshold));
  if (map) {
    auto m = std::make_shared<Mapping>();
    m->file = std::move(*file);
    Result<MappedFile> mf = MappedFile::Map(m->file);
    if (mf.ok()) {
      m->map = std::move(*mf);
      // Tell the OS we read front to back, and start reading now
      // (llama.cpp's mmap loader does the same).
      m->map.Advise(MappedFile::Access::kSequential);
      m->map.Prefetch(0, m->map.size());
      out->data = reinterpret_cast<const char*>(m->map.data());
      out->size = m->map.size();
      out->readable_end = out->data + out->size;
      out->keep = std::move(m);
      return;
    }
    // Fall back to a plain read.
    Result<File> again = File::Open(in.path());
    if (!again.ok()) {
      out->status = again.status();
      return;
    }
    file = std::move(again);
  }
  Result<std::shared_ptr<OwnedBytes>> owned =
      Allocate(size, s.opts.limits.max_input_bytes);
  if (!owned.ok()) {
    out->status = owned.status();
    return;
  }
  Status st = file->ReadExactAt(
      0, std::span<uint8_t>((*owned)->bytes.get(), (*owned)->size));
  if (!st.ok()) {
    out->status = st;
    return;
  }
  UseOwned(out, std::move(*owned));
}

void LoadRanges(const Input& in, const SessionCore& s, MappingCache* cache,
                LoadedInput* out) {
  if (in.ranges().size() == 1) {
    // One range: parse it in place from a map of the archive.
    Result<std::shared_ptr<Mapping>> m = MapFile(in.path(), cache);
    if (!m.ok()) {
      out->status = m.status();
      return;
    }
    const ByteRange r = in.ranges()[0];
    const uint64_t file_size = (*m)->map.size();
    if (r.offset > file_size || r.length > file_size - r.offset) {
      out->status = Status(StatusCode::kTruncated);
      return;
    }
    out->data = reinterpret_cast<const char*>((*m)->map.data()) + r.offset;
    out->size = static_cast<size_t>(r.length);
    out->readable_end =
        reinterpret_cast<const char*>((*m)->map.data()) + file_size;
    (*m)->map.Advise(MappedFile::Access::kSequential);
    (*m)->map.Prefetch(r.offset, static_cast<size_t>(r.length));
    out->keep = std::move(*m);
    return;
  }
  // Several extents: gather them into one buffer with positioned reads.
  Result<File> file = File::Open(in.path());
  if (!file.ok()) {
    out->status = file.status();
    return;
  }
  Result<std::shared_ptr<OwnedBytes>> owned =
      Allocate(in.size(), s.opts.limits.max_input_bytes);
  if (!owned.ok()) {
    out->status = owned.status();
    return;
  }
  uint8_t* dst = (*owned)->bytes.get();
  for (const ByteRange& r : in.ranges()) {
    Status st = file->ReadExactAt(
        r.offset, std::span<uint8_t>(dst, static_cast<size_t>(r.length)));
    if (!st.ok()) {
      out->status = st;
      return;
    }
    dst += r.length;
  }
  UseOwned(out, std::move(*owned));
}

void LoadCompressed(const Input& in, const SessionCore& s, MappingCache* cache,
                    LoadedInput* out) {
  const ByteRange r = in.ranges()[0];
  Result<std::shared_ptr<Mapping>> m = MapFile(in.path(), cache);
  if (!m.ok()) {
    out->status = m.status();
    return;
  }
  const uint64_t file_size = (*m)->map.size();
  if (r.offset > file_size || r.length > file_size - r.offset) {
    out->status = Status(StatusCode::kTruncated);
    return;
  }
  const uint8_t* src = (*m)->map.data() + r.offset;
  (*m)->map.Advise(MappedFile::Access::kSequential);
  Result<std::shared_ptr<OwnedBytes>> owned =
      Allocate(in.size(), s.opts.limits.max_input_bytes);
  if (!owned.ok()) {
    out->status = owned.status();
    return;
  }
  uint8_t* dst = (*owned)->bytes.get();
  const size_t dst_size = (*owned)->size;
  if (in.codec() == Codec::kStored) {
    if (r.length != in.size()) {
      out->status = Status(StatusCode::kCorrupt);
      return;
    }
    std::memcpy(dst, src, dst_size);
  } else {
    // One decompressor per thread, reused (libdeflate allocates ~32 KB).
    struct Decomp {
      libdeflate_decompressor* d = libdeflate_alloc_decompressor();
      ~Decomp() { libdeflate_free_decompressor(d); }
    };
    thread_local Decomp decomp;
    if (decomp.d == nullptr) {
      out->status = Status(StatusCode::kOutOfMemory);
      return;
    }
    size_t actual = 0;
    const libdeflate_result rc = libdeflate_deflate_decompress(
        decomp.d, src, static_cast<size_t>(r.length), dst, dst_size, &actual);
    if (rc != LIBDEFLATE_SUCCESS || actual != dst_size) {
      out->status = Status(rc == LIBDEFLATE_INSUFFICIENT_SPACE
                               ? StatusCode::kLimitExceeded
                               : StatusCode::kCorrupt);
      return;
    }
  }
  if (in.crc32() != 0 && libdeflate_crc32(0, dst, dst_size) != in.crc32()) {
    out->status = Status(StatusCode::kChecksumMismatch);
    return;
  }
  UseOwned(out, std::move(*owned));
}

void LoadDecoded(const Input& in, const SessionCore& s, LoadedInput* out) {
  if (!in.decoder()) {
    out->status = Status(StatusCode::kUnsupported);
    return;
  }
  Result<std::shared_ptr<OwnedBytes>> owned =
      Allocate(in.size(), s.opts.limits.max_input_bytes);
  if (!owned.ok()) {
    out->status = owned.status();
    return;
  }
  const Status st =
      in.decoder()(std::span<uint8_t>((*owned)->bytes.get(), (*owned)->size));
  if (!st.ok()) {
    out->status =
        Status(StatusCode::kDecoderFailed, static_cast<int64_t>(st.code()));
    return;
  }
  UseOwned(out, std::move(*owned));
}

}  // namespace

LoadedInput LoadInput(const Input& in, const SessionCore& s,
                      MappingCache* cache) {
  LoadedInput out;
  switch (in.kind()) {
    case Input::Kind::kFile:
      LoadFile(in, s, &out);
      break;
    case Input::Kind::kMemory:
      out.data = reinterpret_cast<const char*>(in.data().data());
      out.size = in.data().size();
      out.readable_end = out.data + out.size;
      break;
    case Input::Kind::kRanges:
      LoadRanges(in, s, cache, &out);
      break;
    case Input::Kind::kCompressed:
      LoadCompressed(in, s, cache, &out);
      break;
    case Input::Kind::kDecoded:
      LoadDecoded(in, s, &out);
      break;
  }
  if (out.status.ok() && out.data == nullptr) {
    // Empty input: point at a static empty buffer with padding.
    static const char kEmpty[kPadding] = {};
    out.data = kEmpty;
    out.size = 0;
    out.readable_end = kEmpty + kPadding;
  }
  return out;
}

void BeginInput(const SessionCore& s, LoadedInput* in) {
  if (!in->status.ok()) return;
  in->input_bytes = in->size;
  const DetectedEncoding enc = DetectEncoding(
      std::string_view(in->data, std::min(in->size, kDetectBytes)),
      s.opts.encoding);
  if (enc.encoding == Encoding::kUtf8) {
    in->bom = enc.bom;
  } else {
    // Parsers read UTF-8: convert into a buffer of our own. This drops the
    // map or buffer that held the UTF-16 or single-byte bytes.
    const auto* src = reinterpret_cast<const uint8_t*>(in->data) + enc.bom;
    const size_t n = in->size - enc.bom;
    auto convert = [&](const auto& decoder) {
      Result<std::shared_ptr<OwnedBytes>> owned =
          Allocate(decoder.Utf8Size(src, n), s.opts.limits.max_input_bytes);
      if (!owned.ok()) {
        in->status = owned.status();
        return false;
      }
      decoder.Convert(src, n, (*owned)->bytes.get());
      UseOwned(in, std::move(*owned));
      return true;
    };
    const bool ok =
        IsSingleByte(enc.encoding)
            ? convert(SingleByteDecoder(enc.encoding))
            : convert(Utf16Decoder(enc.encoding == Encoding::kUtf16Be));
    if (!ok) return;
    in->bom = 0;
  }
  const size_t avail = in->size - static_cast<size_t>(in->bom);
  const std::string_view head(in->data + in->bom,
                              std::min<size_t>(avail, size_t{64} << 10));
  Result<size_t> skip = s.parser->BeginInput(head, s.spec, &in->state);
  if (!skip.ok()) {
    in->status = skip.status();
    return;
  }
  in->header = std::min<size_t>(*skip, avail);
}

int CurrentYear() {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &now);
#else
  gmtime_r(&now, &tm);
#endif
  return tm.tm_year + 1900;
}

}  // namespace fbmp::internal
