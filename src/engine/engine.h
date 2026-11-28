// Author: Ioannis Brant-Ioannidis

// Engine internals shared by the session, stream and loader code.

#ifndef FBMP_SRC_ENGINE_ENGINE_H_
#define FBMP_SRC_ENGINE_ENGINE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "fbmp/fbmp.h"
#include "src/engine/filter_compile.h"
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
  static std::vector<int64_t>& ts(RecordBatch& b) { return b.timestamp_ns_; }
  static std::vector<uint16_t>& tf(RecordBatch& b) { return b.time_flags_; }
  static std::vector<uint8_t>& flags(RecordBatch& b) { return b.flags_; }
  static std::vector<Span>& raw(RecordBatch& b) { return b.raw_; }
  static std::vector<uint64_t>& offset(RecordBatch& b) { return b.offset_; }
  static std::vector<uint64_t>& line(RecordBatch& b) { return b.line_; }
  static std::vector<uint32_t>& attr_begin(RecordBatch& b) {
    return b.attr_begin_;
  }
  static std::vector<uint32_t>& attr_count(RecordBatch& b) {
    return b.attr_count_;
  }
  static std::vector<Attribute>& attrs(RecordBatch& b) { return b.attributes_; }
  static const char* base(const RecordBatch& b) { return b.base_; }
};

class ResultsAccess {
 public:
  static Status& status(Results& r) { return r.status_; }
  static std::vector<InputResult>& inputs(Results& r) { return r.inputs_; }
  static std::vector<RecordBatch>& batches(Results& r) { return r.batches_; }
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
  explicit ContextCore(const ContextLimits& limits);
  ContextLimits limits;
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
  CompiledFilter filter;
  LiteralSearcher searcher;  // valid() when the prefilter is on.
  SessionSpec opts;          // Filter and parser fields unused.
};

// Counters of one slice or stream.
struct Counters {
  uint64_t seen = 0;
  uint64_t matched = 0;
  uint64_t malformed = 0;
  uint64_t skipped_bytes = 0;
};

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

// Builds batches from the records a parser writes. One per thread.
class SinkCore {
 public:
  SinkCore(const SessionCore* session, bool copy_strings);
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
  void Rebase(size_t row);

  const SessionCore* session_;
  bool copy_;
  bool bypass_filter_ = false;
  bool local_stop_ = false;
  RecordBatch batch_;
  RecordSink sink_;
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

LoadedInput LoadInput(const Input& input, const SessionCore& s);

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
  explicit Impl(const internal::ContextLimits& limits) : ContextCore(limits) {}
};

struct Session::Impl : internal::SessionCore {};

}  // namespace fbmp

#endif  // FBMP_SRC_ENGINE_ENGINE_H_
