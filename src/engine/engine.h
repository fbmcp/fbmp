// Author: Ioannis Brant-Ioannidis

// Engine internals shared by the session, stream and loader code.

#ifndef FBMP_SRC_ENGINE_ENGINE_H_
#define FBMP_SRC_ENGINE_ENGINE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "fbmp/fbmp.h"
#include "src/engine/filter_compile.h"
#include "src/license/license.h"
#include "src/platform/thread_pool.h"
#include "src/simd/simd.h"

namespace fbmp {

// Gives the engine access to RecordBatch internals.
class BatchAccess {
 public:
  static void Reset(RecordBatch& b, size_t reserve);
  static void SetSource(RecordBatch& b, const char* base,
                        std::shared_ptr<const void> keep,
                        std::shared_ptr<const InputInfo> info,
                        uint32_t input_index);
  static void Truncate(RecordBatch& b, size_t n);
  // Sets the size of the per-record columns (not attributes or text).
  static void ResizeRows(RecordBatch& b, size_t n);
  static void AddLineBase(RecordBatch& b, uint64_t base);
  static std::vector<char>& heap(RecordBatch& b) { return b.heap_; }
  static const std::vector<char>& heap(const RecordBatch& b) { return b.heap_; }
  static std::vector<int64_t>& ts(RecordBatch& b) { return b.timestamp_ns_; }
  static std::vector<uint16_t>& tf(RecordBatch& b) { return b.time_flags_; }
  static std::vector<uint8_t>& flags(RecordBatch& b) { return b.flags_; }
  static std::vector<Span>& raw(RecordBatch& b) { return b.raw_; }
  static std::vector<uint64_t>& offset(RecordBatch& b) { return b.offset_; }
  static std::vector<uint64_t>& tags(RecordBatch& b) { return b.tags_; }
  static std::vector<uint64_t>& probes(RecordBatch& b) { return b.probes_; }
  static void set_probe_words(RecordBatch& b, size_t words) {
    b.probe_words_ = words;
  }
  static std::vector<uint64_t>& line(RecordBatch& b) { return b.line_; }
  static std::vector<uint32_t>& attr_begin(RecordBatch& b) {
    return b.attr_begin_;
  }
  static const std::vector<uint32_t>& attr_begin(const RecordBatch& b) {
    return b.attr_begin_;
  }
  static std::vector<uint32_t>& attr_count(RecordBatch& b) {
    return b.attr_count_;
  }
  static const std::vector<uint32_t>& attr_count(const RecordBatch& b) {
    return b.attr_count_;
  }
  static std::vector<Attribute>& attrs(RecordBatch& b) { return b.attributes_; }
  static const std::vector<Attribute>& attrs(const RecordBatch& b) {
    return b.attributes_;
  }
  static const char* base(const RecordBatch& b) { return b.base_; }
};

class ResultsAccess {
 public:
  static Status& status(Results& r) { return r.status_; }
  static std::vector<InputResult>& inputs(Results& r) { return r.inputs_; }
  static std::vector<RecordBatch>& batches(Results& r) { return r.batches_; }
  static const std::vector<RecordBatch>& batches(const Results& r) {
    return r.batches_;
  }
  // Computes the record index table after batches were added.
  static void Seal(Results& r);
};

}  // namespace fbmp

namespace fbmp::internal {

struct CpuInfo;

// ContextOptions after defaults and clamping.
struct ContextLimits {
  int threads = 1;
  int max_cpu_percent = 100;
  // Average busy threads allowed: logical cores × percent / 100. 0 when
  // there is no limit.
  double busy_cores = 0;
  uint64_t memory_budget = 0;
  // Decoded or gathered input bytes one Parse() window holds at most.
  uint64_t window_bytes = 0;
};

// Pure, so tests can pass any CPU and RAM size.
ContextLimits ResolveContext(const ContextOptions& options, const CpuInfo& cpu);

// Context internals.
struct ContextCore {
  explicit ContextCore(const ContextLimits& limits,
                       license::VerifiedLicense lic = {});
  ContextLimits limits;
  license::VerifiedLicense license;
  ThreadPool pool;
  SimdLevel simd;
  CountByteFn count_byte;
};

// Session internals; immutable once built.
struct SessionCore {
  ContextCore* ctx = nullptr;
  std::unique_ptr<Parser> owned_parser;
  const Parser* parser = nullptr;
  ParserCaps caps;
  ParseSpec spec;
  // Without tags: the session's filter. With tags: the filter OR every tag,
  // used for the prefilter, the needed fields and assume_sorted only.
  CompiledFilter filter;
  // With tags: the filter, then each tag; record bit k is tag_filters[k].
  // Empty without tags.
  std::vector<CompiledFilter> tag_filters;
  LiteralSearcher searcher;  // valid() when the prefilter is on.
  SessionSpec opts;          // Filter and parser fields unused.
  // Explain sessions (Session::CreateExplain): every record is kept, the
  // filter and tags set its mask (always a tag column), and each probe sets
  // one bit of its probe column. No prefilter, no sorted-input skipping.
  bool explain = false;
  std::vector<CompiledFilter> probe_filters;
  size_t probe_words = 0;
  // Explain sessions: the most records delivered in all, over every request
  // (0: no limit), and how many were. The only mutable state of a session.
  uint64_t record_limit = 0;
  mutable std::atomic<uint64_t> records_delivered{0};
};

// Takes up to `n` records from the session's record_limit and returns how
// many it may deliver (`n` without a limit).
uint64_t TakeRecords(const SessionCore& s, uint64_t n);
// True once the session's record_limit is used up: a new request or stream
// then reads nothing (its inputs are kCancelled).
inline bool RecordLimitReached(const SessionCore& s) {
  return s.record_limit != 0 &&
         s.records_delivered.load(std::memory_order_relaxed) >= s.record_limit;
}

// Counters of one slice or stream.
struct Counters {
  uint64_t seen = 0;
  uint64_t matched = 0;
  uint64_t malformed = 0;
  uint64_t skipped_bytes = 0;
};

// Records of `batch` kept only because a tag passed (bit 0 clear, mask not
// 0).
uint64_t TagOnlyCount(const RecordBatch& batch);
// Records of `batch` that passed the filter or a tag. Every record outside
// explain sessions; in one, records with mask 0 are not counted.
uint64_t KeptCount(const RecordBatch& batch);
// The number of leading records of `batch` that hold its first `n` kept
// records (all of it when it has fewer), for Limits::max_records.
size_t KeptPrefix(const RecordBatch& batch, uint64_t n);

// Receives full batches from a SinkCore.
class BatchConsumer {
 public:
  virtual ~BatchConsumer() = default;
  virtual void Take(RecordBatch&& batch) = 0;
};

class VectorConsumer final : public BatchConsumer {
 public:
  explicit VectorConsumer(std::vector<RecordBatch>* out) : out_(out) {}
  void Take(RecordBatch&& batch) override { out_->push_back(std::move(batch)); }

 private:
  std::vector<RecordBatch>* out_;
};

// Thread-safe freelist of RecordBatches reused in callback mode so workers
// don't reallocate 10 vectors per 4096 records.
class BatchPool {
 public:
  explicit BatchPool(size_t max_cached) : max_cached_(max_cached) {}

  bool Take(RecordBatch* out) {
    std::lock_guard<std::mutex> lock(mu_);
    if (free_.empty()) return false;
    *out = std::move(free_.back());
    free_.pop_back();
    return true;
  }

  void Put(RecordBatch&& batch) {
    BatchAccess::Reset(batch, 0);
    BatchAccess::SetSource(batch, nullptr, nullptr, nullptr, 0);
    std::lock_guard<std::mutex> lock(mu_);
    if (free_.size() < max_cached_) free_.push_back(std::move(batch));
  }

 private:
  size_t max_cached_;
  std::mutex mu_;
  std::vector<RecordBatch> free_;
};

// Caches open archive memory maps within a single Parse() call so 1,000
// inner files from one ZIP don't open()/mmap() the archive 1,000 times.
class MappingCache {
 public:
  std::shared_ptr<const void> Find(const std::string& path) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = maps_.find(path);
    return it == maps_.end() ? nullptr : it->second;
  }
  void Put(const std::string& path, std::shared_ptr<const void> mapping) {
    std::lock_guard<std::mutex> lock(mu_);
    maps_.emplace(path, std::move(mapping));
  }

 private:
  std::mutex mu_;
  std::unordered_map<std::string, std::shared_ptr<const void>> maps_;
};

// Builds batches from the records a parser writes. One per thread.
class SinkCore {
 public:
  SinkCore(const SessionCore* session, bool copy_strings,
           BatchPool* pool = nullptr);
  SinkCore(const SinkCore&) = delete;
  SinkCore& operator=(const SinkCore&) = delete;

  // Starts writing records of a region whose bytes start at `base`, which
  // is at `base_offset` in the input. Flushes the open batch first if it
  // points into a different region (unless strings are copied).
  void Start(const char* base, uint64_t base_offset,
             std::shared_ptr<const void> keep,
             std::shared_ptr<const InputInfo> info, uint32_t input_index,
             BatchConsumer* out, Counters* counters,
             const std::atomic<bool>* stop);
  // Hands over the open batch, if it has records.
  void Flush();

  RecordSink& sink() { return sink_; }
  RecordBatch& batch() { return batch_; }
  // Record everything without filtering (time probes).
  void set_bypass_filter(bool v) { bypass_filter_ = v; }
  // Extra stop condition (stream limits).
  void set_local_stop(bool v) {
    local_stop_ = v;
    sink_.local_stop_ = v;
  }

  // Used by RecordSink.
  void Begin(std::string_view raw, uint64_t line);
  void Commit(bool malformed);
  void MarkTruncated();
  void Pop();
  Span Own(std::string_view text);
  Span FixedKey(std::string_view key);
  bool stopped() const {
    return local_stop_ ||
           (stop_ != nullptr && stop_->load(std::memory_order_relaxed));
  }

 private:
  void NewBatch();
  void Bind();
  // Tests the filter and every tag on a record and stores its mask. False
  // when none passed.
  bool Tag(size_t row);
  // Explain sessions: tests every probe on a record and stores its bits.
  void Probe(size_t row);
  void Rebase(size_t row);

  const SessionCore* session_;
  BatchPool* pool_ = nullptr;
  bool copy_;
  bool has_filter_ = false;
  bool has_tags_ = false;
  bool explain_ = false;
  bool line_numbers_ = true;
  bool bypass_filter_ = false;
  bool local_stop_ = false;
  RecordBatch batch_;
  RecordSink sink_;
  // Cached pointers into batch_'s columns (set by Bind()).
  uint8_t* flags_ = nullptr;
  Span* raw_ = nullptr;
  uint64_t* offset_ = nullptr;
  uint64_t* line_ = nullptr;
  uint64_t* tags_ = nullptr;    // nullptr without tags.
  uint64_t* probes_ = nullptr;  // nullptr outside explain sessions.
  uint32_t* attr_begin_ = nullptr;
  size_t attr_hint_ = 0;
  size_t heap_hint_ = 0;
  const char* base_ = nullptr;
  uint64_t base_offset_ = 0;
  std::shared_ptr<const void> keep_;
  std::shared_ptr<const InputInfo> info_;
  uint32_t input_index_ = 0;
  BatchConsumer* out_ = nullptr;
  Counters* counters_ = nullptr;
  const std::atomic<bool>* stop_ = nullptr;
  size_t heap_mark_ = 0;
  size_t attr_mark_ = 0;
  // Fixed keys already copied into the open batch, found by address.
  struct KeyEntry {
    const char* data;
    size_t size;
    Span span;
  };
  static constexpr size_t kMaxKeys = 64;
  KeyEntry keys_[kMaxKeys];
  size_t key_count_ = 0;
  size_t key_mark_ = 0;  // key_count_ at Begin().
  size_t row_ = 0;       // Records committed to batch_.
};

// An input's bytes, ready to parse.
struct LoadedInput {
  Status status;
  const char* data = nullptr;
  size_t size = 0;
  const char* readable_end = nullptr;  // >= data + size.
  std::shared_ptr<const void> keep;    // Owns the bytes.
  uint64_t input_bytes = 0;            // Size before UTF-16 became UTF-8.
  uint64_t bom = 0;                    // Bytes skipped at the start (BOM).
  uint64_t header = 0;                 // Bytes skipped after it (header).
  std::unique_ptr<ParserState> state;  // From Parser::BeginInput.
};

LoadedInput LoadInput(const Input& input, const SessionCore& s,
                      MappingCache* cache = nullptr);

// Prepares a loaded input for parsing: turns UTF-16 into UTF-8, skips a
// UTF-8 BOM, calls Parser::BeginInput.
void BeginInput(const SessionCore& s, LoadedInput* in);

// Bytes padded for SIMD reads past the end.
inline constexpr size_t kPadding = 64;

// The current year (UTC).
int CurrentYear();

}  // namespace fbmp::internal

namespace fbmp {

struct Context::Impl : internal::ContextCore {
  explicit Impl(const internal::ContextLimits& limits,
                license::VerifiedLicense lic = {})
      : ContextCore(limits, std::move(lic)) {}
};

struct Session::Impl : internal::SessionCore {};

}  // namespace fbmp

#endif  // FBMP_SRC_ENGINE_ENGINE_H_
