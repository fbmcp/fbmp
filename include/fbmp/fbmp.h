// Author: Ioannis Brant-Ioannidis

// fbmp: fast bare metal parser for log files.
//
// Public C++ API. A client creates one Context, builds a Session (a parser,
// a filter and options, compiled once), and parses Inputs with it. Every
// parser returns the same record shape (fbmp/record.h).
//
//   fbmp::Context ctx;
//   auto session = fbmp::Session::Create(ctx, {
//       .parser_name = "logfmt",
//       .filter = fbmp::Filter::AttrEquals("level", "warn"),
//   });
//   fbmp::Results results = session->Parse({fbmp::Input::File("app.log")});
//   for (fbmp::RecordView r : results) {
//     /* r.timestamp_ns(), r.attribute("msg"), r.attributes() */
//   }
//
// Inputs cover plain files and folders, bytes in memory, byte ranges inside
// an archive, deflate-compressed ranges, data that a caller-given Decoder
// produces, and Streams that are fed piece by piece. The inputs only take
// paths, offsets and bytes.

#ifndef FBMP_INCLUDE_FBMP_FBMP_H_
#define FBMP_INCLUDE_FBMP_FBMP_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "fbmp/export.h"
#include "fbmp/filter.h"
#include "fbmp/parser.h"
#include "fbmp/record.h"
#include "fbmp/status.h"

namespace fbmp {

inline constexpr int kVersionMajor = 4;
inline constexpr int kVersionMinor = 1;
inline constexpr int kVersionPatch = 0;

FBMP_API std::string_view Version();

using ByteView = std::span<const uint8_t>;

// ---------------------------------------------------------------------------
// Inputs
// ---------------------------------------------------------------------------

struct ByteRange {
  uint64_t offset = 0;
  uint64_t length = 0;
};

enum class Codec : uint8_t {
  kStored,   // The range holds the bytes as they are.
  kDeflate,  // Raw deflate (RFC 1951), as in ZIP method 8.
};

// Fills `out` (exactly the size given to Input::Decoded) with the input's
// bytes. Returns a non-OK Status to fail the input. Called once, from a
// worker thread.
using Decoder = std::function<Status(std::span<uint8_t> out)>;

// Which files of a folder are wanted.
struct PathMatch {
  // Name ends in one of these (".log" or "log"). Empty: any extension.
  std::vector<std::string> extensions;
  // Name matches one of these globs: '*', '?', '[abc]', '[a-z]', '[!a]'.
  std::vector<std::string> globs;
  bool case_sensitive = false;
};

class FBMP_API Input {
 public:
  enum class Kind : uint8_t {
    kFile,
    kMemory,
    kRanges,
    kCompressed,
    kDecoded,
  };

  // A plain file on disk.
  static Input File(std::string utf8_path);
  // Bytes the caller holds. They must stay valid until Parse() returns, and
  // as long as the Results live unless SessionSpec::copy_strings is set.
  static Input Memory(std::string name, ByteView data);
  // Byte ranges inside a file (an archive), concatenated. One range is
  // parsed in place from a memory map; several are gathered first.
  static Input Ranges(std::string archive_path, std::vector<ByteRange> ranges);
  // One range inside a file, compressed with `codec`. `crc32`, if not 0,
  // is checked against the decoded bytes.
  static Input Compressed(std::string archive_path, ByteRange range,
                          Codec codec, uint64_t uncompressed_size,
                          uint32_t crc32 = 0);
  // Bytes produced by `decoder` (any format fbmp cannot decode itself).
  static Input Decoded(std::string name, uint64_t size, Decoder decoder);

  // Many plain files.
  static std::vector<Input> Files(const std::vector<std::string>& paths);
  // Every matching regular file below `dir` (sorted by path).
  static Result<std::vector<Input>> Folder(std::string_view dir,
                                           const PathMatch& match = {},
                                           bool recursive = true);

  // Provenance, copied into the results.
  Input& Id(uint64_t source_id) {
    info_.source_id = source_id;
    return *this;
  }
  Input& Name(std::string name) {
    info_.name = std::move(name);
    return *this;
  }
  Input& Container(std::string archive) {
    info_.container = std::move(archive);
    return *this;
  }
  Input& InnerPath(std::string path) {
    info_.inner_path = std::move(path);
    return *this;
  }

  Kind kind() const { return kind_; }
  const InputInfo& info() const { return info_; }
  const std::string& path() const { return path_; }
  ByteView data() const { return data_; }
  const std::vector<ByteRange>& ranges() const { return ranges_; }
  Codec codec() const { return codec_; }
  uint64_t size() const { return size_; }
  uint32_t crc32() const { return crc32_; }
  const Decoder& decoder() const { return decoder_; }

 private:
  Input() = default;
  Kind kind_ = Kind::kFile;
  InputInfo info_;
  std::string path_;
  ByteView data_;
  std::vector<ByteRange> ranges_;
  Codec codec_ = Codec::kStored;
  uint64_t size_ = 0;
  uint32_t crc32_ = 0;
  Decoder decoder_;
};

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------

// What a callback wants next.
enum class Action : uint8_t {
  kContinue,
  kSkipRestOfInput,  // Skip the rest of this input.
  kStopGroup,        // Stop this group of inputs. For fbmp the same as
                     // kStopAll within one Parse() call.
  kStopAll,          // Stop everything.
};

// Called with each batch of matching records, in input order. Calls come
// from one thread at a time. The batch is valid only during the call.
using BatchCallback = std::function<Action(const RecordBatch& batch)>;

// Stops a running Parse() from another thread. Copies share one flag.
class CancelToken {
 public:
  CancelToken() : flag_(std::make_shared<std::atomic<bool>>(false)) {}
  void Cancel() const { flag_->store(true, std::memory_order_relaxed); }
  bool cancelled() const { return flag_->load(std::memory_order_relaxed); }

 private:
  std::shared_ptr<std::atomic<bool>> flag_;
};

enum class IoMode : uint8_t {
  kAuto,  // Memory-map files of at least map_threshold bytes; read others.
  kRead,  // Always read into memory.
  kMap,   // Always memory-map.
};

struct IoOptions {
  IoMode mode = IoMode::kAuto;
  uint64_t map_threshold = uint64_t{1} << 20;
};

// The text encoding of the inputs. Parsers always read UTF-8: fbmp turns
// UTF-16 and single-byte inputs into UTF-8 first, into a buffer it owns.
// Byte offsets of records then count bytes of that UTF-8 text.
enum class Encoding : uint8_t {
  // A byte order mark decides: UTF-8, UTF-16LE or UTF-16BE. Without one,
  // an input whose first bytes are ASCII written as UTF-16 (a zero byte in
  // every other position) is UTF-16; an input that starts with an XML
  // declaration naming one of the encodings below is read in it; anything
  // else is UTF-8.
  kAuto,
  kUtf8,     // Skips a UTF-8 BOM.
  kUtf16Le,  // Skips a UTF-16LE BOM (FF FE).
  kUtf16Be,  // Skips a UTF-16BE BOM (FE FF).
  // Single-byte code pages: each byte is one character. A byte the code
  // page leaves undefined becomes U+FFFD.
  kWindows1250,  // Central European.
  kWindows1251,  // Cyrillic.
  kWindows1252,  // Western European.
  kWindows1253,  // Greek.
  kWindows1254,  // Turkish.
  kWindows1255,  // Hebrew.
  kWindows1256,  // Arabic.
  kWindows1257,  // Baltic.
  kWindows1258,  // Vietnamese.
  kIso8859_1,    // Latin-1.
  kIso8859_2,    // Latin-2.
  kIso8859_7,    // Greek.
  kIso8859_15,   // Latin-9 (Latin-1 with the euro sign).
};

struct Limits {
  // A multi-line record longer than this keeps only its first bytes of
  // continuation lines (kRecordTruncated).
  size_t max_record_bytes = size_t{16} << 20;
  // Inputs fbmp decodes, gathers or turns from UTF-16 into UTF-8 that are
  // larger than this fail with kLimitExceeded. 0: the Context's memory budget.
  uint64_t max_input_bytes = 0;
  // Stop after this many matching records in one Parse() / Stream (0: no
  // limit). The input where it happens gets kOk; later ones kCancelled.
  uint64_t max_records = 0;
};

// The most match tags a Session takes (SessionSpec::tags).
inline constexpr size_t kMaxTags = 63;

struct SessionSpec {
  // The parser: an instance the caller owns (it must outlive the Session),
  // or a name from the Registry with its settings.
  const Parser* parser = nullptr;
  std::string parser_name;
  ParserConfig parser_config;
  // Where parser_name is looked up; nullptr: Registry::Global(). Only used
  // while the Session is built.
  const Registry* registry = nullptr;

  Filter filter;
  // Match tags: more filters, tested on every record next to `filter`. A
  // record is kept when `filter` or any tag passes. Each kept record gets a
  // tag mask (RecordBatch::tag_mask): bit 0 is set when `filter` passed,
  // bit k when tags[k - 1] passed. At most kMaxTags. Empty: no mask column,
  // and parsing works exactly as without tags. Limits::max_records counts
  // every kept record, tagged or not.
  std::vector<Filter> tags;
  FieldMask fields = kWantAll;

  // Copy every kept record's text into the results, so they do not point
  // into the input. Always on for Streams.
  bool copy_strings = false;
  bool line_numbers = true;
  bool multiline = true;
  bool keep_malformed = false;
  // Logs are in time order: skip whole slices outside a TimeRange filter.
  bool assume_sorted = false;
  int default_year = 0;  // 0: the current year (UTC).
  // The encoding of every input and stream of this Session.
  Encoding encoding = Encoding::kAuto;

  // Big inputs are cut into slices of about this size for the threads.
  size_t slice_bytes = size_t{16} << 20;

  // Collect mode when empty; else batches go to the callback and Results
  // hold only per-input statuses and counters.
  BatchCallback on_batch;

  IoOptions io;
  Limits limits;
  CancelToken cancel;
};

// ---------------------------------------------------------------------------
// Results
// ---------------------------------------------------------------------------

struct InputResult {
  Status status;
  InputInfo info;
  uint64_t bytes = 0;            // Bytes of the input (before UTF-16 is
                                 // turned into UTF-8).
  uint64_t records_seen = 0;     // Records the parser read.
  uint64_t records_matched = 0;  // Records that passed the filter.
  uint64_t records_tagged = 0;   // Records kept only because a tag passed.
  uint64_t malformed = 0;        // Records the parser could not read.
  uint64_t bytes_skipped = 0;    // Bytes never parsed (prefilter, sorted).
};

class FBMP_API Results {
 public:
  Results();
  ~Results();
  Results(Results&&) noexcept;
  Results& operator=(Results&&) noexcept;

  // Not OK if the request itself failed (bad filter...); per-input errors
  // are in inputs().
  Status status() const { return status_; }
  // OK if the request and every input are OK.
  bool ok() const;

  std::span<const InputResult> inputs() const { return inputs_; }
  std::span<const RecordBatch> batches() const { return batches_; }
  size_t size() const { return total_; }
  bool empty() const { return total_ == 0; }

  // The i-th record over all batches (binary search; prefer iteration).
  RecordView at(size_t i) const;

  class Iterator {
   public:
    Iterator(const Results* r, size_t batch, size_t index)
        : r_(r), batch_(batch), index_(index) {}
    RecordView operator*() const {
      return RecordView(&r_->batches_[batch_], index_);
    }
    Iterator& operator++() {
      if (++index_ == r_->batches_[batch_].size()) {
        ++batch_;
        index_ = 0;
      }
      return *this;
    }
    bool operator==(const Iterator& o) const {
      return batch_ == o.batch_ && index_ == o.index_;
    }

   private:
    const Results* r_;
    size_t batch_;
    size_t index_;
  };
  Iterator begin() const { return Iterator(this, 0, 0); }
  Iterator end() const { return Iterator(this, batches_.size(), 0); }

 private:
  friend class ResultsAccess;
  Status status_;
  std::vector<InputResult> inputs_;
  std::vector<RecordBatch> batches_;
  std::vector<size_t> starts_;  // First record index of each batch.
  size_t total_ = 0;
};

// ---------------------------------------------------------------------------
// Licensing
// ---------------------------------------------------------------------------

enum class LicenseState : uint8_t {
  kValid = 0,
  kExpiringSoon = 1,
  kGracePeriod = 2,
  kMissing = 3,
  kInvalidFormat = 4,
  kUnknownKey = 5,
  kInvalidSignature = 6,
  kWrongProduct = 7,
  kUnsupportedVersion = 8,
  kRevoked = 9,
  kClockSkew = 10,
  kNotYetValid = 11,
  kExpired = 12,
};

struct LicenseInfo {
  LicenseState state = LicenseState::kMissing;
  bool usable = false;
  bool in_grace = false;
  bool expiring_soon = false;
  int64_t expires_at = 0;     // UTC epoch seconds; 0 = perpetual.
  int64_t grace_ends_at = 0;  // UTC epoch seconds; 0 = none/perpetual.
  int max_major = 0;
  std::string customer;
  std::string license_id;
  Status status;
};

FBMP_API LicenseInfo VerifyLicense(std::string_view token);

// ---------------------------------------------------------------------------
// Context, Session, Stream
// ---------------------------------------------------------------------------

struct ContextOptions {
  // Threads per Parse() call, including the caller. 0: the number of
  // performance cores.
  int threads = 0;
  // Memory fbmp may hold at once for decoded and gathered inputs, plus its
  // buffers. 0: memory_budget_percent of RAM, at most max_memory_budget (1 GB
  // if RAM can't be read).
  uint64_t memory_budget = 0;
  // Share of RAM for the default budget, 1-100 (larger values are clamped).
  // 0 means 75.
  int memory_budget_percent = 0;
  // Upper bound of the default budget. 0 means 16 GB.
  uint64_t max_memory_budget = 0;
  // Share of all logical cores this Context may keep busy, 1-100. 0 means
  // 100; larger values are clamped to 100. It caps fbmp's own threads only, not
  // other programs. Below 100 it lowers the thread count and paces the threads.
  int max_cpu_percent = 100;
  // Optional explicit license file path or raw FBM1 token text. When both are
  // empty, fbmp checks FBMP_LICENSE, FBMP_LICENSE_FILE, and standard paths.
  std::string license_path;
  std::string license_text;
};

// Owns the thread pool and CPU dispatch tables. Create one and reuse it.
// Thread-safe.
class FBMP_API Context {
 public:
  explicit Context(ContextOptions options = {});
  ~Context();
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;

  int threads() const;
  // The resolved memory budget and CPU limit (after defaults and clamping).
  uint64_t memory_budget() const;
  int max_cpu_percent() const;
  // The SIMD level picked at start: "neon", "avx2" or "scalar".
  std::string_view simd() const;
  LicenseInfo license_info() const;
  Status license_status() const;

  struct Impl;
  Impl* impl() const { return impl_.get(); }

 private:
  std::unique_ptr<Impl> impl_;
};

class Stream;

// A parser, a compiled filter and options. Build it once and reuse it for
// any number of inputs and streams, from any number of threads.
// The most probes an explain session takes.
inline constexpr size_t kMaxProbes = 4096;

class FBMP_API Session {
 public:
  static Result<Session> Create(Context& ctx, SessionSpec spec);

  // An explain session, for tools that show why records did not match (a
  // workflow sandbox), never for production parsing. Unlike Create():
  //  - every record is kept. tag_mask() says what it passed: bit 0 the
  //    filter, bit k tag k - 1; 0 when it passed nothing. There is always a
  //    tag column, tags or not. Malformed records are kept too (flagged,
  //    mask 0) even without keep_malformed.
  //  - each record gets one bit per probe (RecordBatch::probe_passed), so a
  //    caller can split its filter into conditions and test each one.
  //  - nothing is skipped: no literal prefilter, assume_sorted is ignored.
  // records_matched and records_tagged count as in Create(); max_records
  // counts kept records only (mask not 0). At most kMaxProbes probes.
  //
  // record_limit (0: none) bounds the whole session: it delivers at most that
  // many records in all, of any mask, over every Parse() and Stream, so a
  // sandbox reads at most that many lines of an upload. The batch where it is
  // reached is cut there; the request stops as with max_records (later inputs
  // of that Parse() kCancelled, a Stream skips the rest of its input), and
  // later requests deliver nothing. records_seen still counts what was parsed.
  static Result<Session> CreateExplain(Context& ctx, SessionSpec spec,
                                       std::vector<Filter> probes,
                                       uint64_t record_limit = 0);

  Session(Session&&) noexcept;
  Session& operator=(Session&&) noexcept;
  ~Session();

  // Parses the inputs with the Context's threads. Records come back in
  // input order, then file order.
  Results Parse(std::vector<Input> inputs) const;
  Results Parse(Input input) const;

  // Parses bytes on the calling thread only (for use inside another
  // library's callback). Same as Parse(Input::Memory(...)) without threads.
  Results ParseBytes(ByteView data, InputInfo info = {}) const;

  // A stream for data that arrives in pieces.
  Stream OpenStream(InputInfo info = {}) const;

  struct Impl;
  const Impl* impl() const { return impl_.get(); }

 private:
  static Result<Session> Build(Context& ctx, SessionSpec spec,
                               const std::vector<Filter>* probes,
                               uint64_t record_limit = 0);
  explicit Session(std::shared_ptr<const Impl> impl);
  std::shared_ptr<const Impl> impl_;
};

// One input fed piece by piece, on one thread at a time. Pieces must come
// in order. Records are parsed as soon as they are complete. They are only
// final once the last piece was fed: a caller that learns at the end that
// the data was bad (for example a failed checksum) calls Abort() to drop them.
class FBMP_API Stream {
 public:
  Stream(Stream&&) noexcept;
  Stream& operator=(Stream&&) noexcept;
  ~Stream();

  // Feeds `data`, which starts at `offset` in the input. A gap or overlap
  // fails the stream with kTruncated. `last` marks the final piece; it
  // also finishes the stream. Returns what the caller should do next.
  Action Feed(ByteView data, uint64_t offset, bool last = false);
  Action Feed(ByteView data) { return Feed(data, next_offset(), false); }

  // Ends the input (parses the last record). Returns the results; in
  // callback mode only the input's status and counters.
  Results Finish();
  // Drops everything parsed so far; Finish() then returns kAborted.
  void Abort();

  uint64_t next_offset() const;
  Status status() const;

  struct Impl;

 private:
  friend class Session;
  explicit Stream(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

// Shortcut: one Session for one call.
FBMP_API Results Parse(Context& ctx, SessionSpec spec,
                       std::vector<Input> inputs);

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_FBMP_H_
