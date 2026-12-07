// Author: Ioannis Brant-Ioannidis

// Context, Session and the parallel parse of a list of inputs.
//
// A Parse() call runs in windows of inputs:
//  1. Load the window's inputs in parallel (map, read, gather, decode).
//  2. Cut each input into slices at record starts. The cut points depend
//     only on the bytes, so results never depend on thread timing.
//  3. Parse all slices of the window in parallel. Each slice fuses framing,
//     prefilter, parsing and filtering in one pass over its bytes.
//  4. Deliver slice results strictly in order (a sequencer), fixing up line
//     numbers and applying limits and callback actions.

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>

#include "cmake/libdeflate_prefix.h"  // Before libdeflate.h.
#include "libdeflate.h"

#include "fbmp/parsers.h"
#include "src/engine/engine.h"
#include "src/platform/cpu.h"

namespace fbmp {

namespace internal {

namespace {

// libdeflate picks its CPU-specific code on first use and stores it in a
// global. Doing that once here, before any worker runs, keeps two threads
// from racing on the first call.
void WarmLibdeflate() {
  static std::once_flag once;
  std::call_once(once, [] {
    (void)libdeflate_crc32(0, "x", 1);
    libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    if (d != nullptr) {
      uint8_t out[1];
      size_t n = 0;
      const uint8_t empty_block[] = {0x03, 0x00};  // Final, fixed, empty.
      (void)libdeflate_deflate_decompress(d, empty_block, sizeof(empty_block),
                                          out, sizeof(out), &n);
      libdeflate_free_decompressor(d);
    }
  });
}

}  // namespace

// Default memory budget: 25% of RAM, at most this; the fallback when RAM
// can't be read. The same rule as fbme.
constexpr uint64_t kMaxDefaultBudget = uint64_t{16} << 30;
// The same default share as fbme, which feeds fbmp in the same process.
constexpr int kDefaultBudgetPercent = 75;
constexpr uint64_t kFallbackBudget = uint64_t{1} << 30;
// A window holds half the budget in inputs; the rest is for batches, slices
// and per-thread scratch.
constexpr uint64_t kMinWindowBytes = uint64_t{64} << 20;
constexpr uint64_t kMaxWindowBytes = uint64_t{1} << 30;

ContextLimits ResolveContext(const ContextOptions& options,
                             const CpuInfo& cpu) {
  ContextLimits l;
  // 0 (or less) means the default, 100.
  l.max_cpu_percent = options.max_cpu_percent <= 0
                          ? 100
                          : std::min(options.max_cpu_percent, 100);
  int threads = options.threads > 0 ? options.threads : cpu.performance_cores;
  if (l.max_cpu_percent < 100) {
    // ceil(logical cores * percent / 100): the cores the limit allows.
    const int logical = std::max(cpu.logical_cpus, 1);
    threads = std::min(threads, (logical * l.max_cpu_percent + 99) / 100);
    l.busy_cores = logical * l.max_cpu_percent / 100.0;
  }
  l.threads = std::clamp(threads, 1, kMaxThreads);
  if (options.memory_budget != 0) {
    l.memory_budget = options.memory_budget;
  } else if (cpu.physical_memory != 0) {
    const uint64_t percent = static_cast<uint64_t>(
        options.memory_budget_percent <= 0
            ? kDefaultBudgetPercent
            : std::min(options.memory_budget_percent, 100));
    const uint64_t cap = options.max_memory_budget != 0
                             ? options.max_memory_budget
                             : kMaxDefaultBudget;
    // Divide first, so RAM * percent cannot overflow.
    l.memory_budget = std::min(cpu.physical_memory / 100 * percent, cap);
  } else {
    l.memory_budget = kFallbackBudget;
  }
  l.window_bytes =
      std::clamp(l.memory_budget / 2, kMinWindowBytes, kMaxWindowBytes);
  return l;
}

ContextCore::ContextCore(const ContextLimits& limits,
                         license::VerifiedLicense lic)
    : limits(limits),
      license(std::move(lic)),
      pool(limits.threads, limits.busy_cores),
      simd(DetectSimdLevel()),
      count_byte(GetCountByte(simd)) {
  WarmLibdeflate();
}

namespace {

// Inputs fbmp holds in memory at once (decoded, gathered) before it waits
// for a window to finish. The byte limit is ContextLimits::window_bytes.
constexpr size_t kWindowInputs = 1024;
// A slice is cut at a line start even without a record start this far on.
constexpr size_t kMaxSliceBytes = size_t{1} << 30;

struct Slice {
  uint32_t input = 0;
  const char* begin = nullptr;
  const char* end = nullptr;
  bool last_of_input = false;
  bool skip = false;  // assume_sorted: outside the time range.
};

struct SliceOut {
  std::vector<RecordBatch> batches;
  Counters counters;
  uint64_t newlines = 0;  // '\n' in the slice, if it is not the last one.
};

// Start of the line that holds p (p itself if it is after a '\n').
const char* LineStart(const char* floor, const char* p) {
  const char* nl = FindLastNewline(floor, p);
  return nl == nullptr ? floor : nl + 1;
}

// End of the line that holds p: the '\n' or `end`.
const char* LineEnd(const char* p, const char* end) {
  const void* nl = std::memchr(p, '\n', static_cast<size_t>(end - p));
  return nl == nullptr ? end : static_cast<const char*>(nl);
}

std::string_view Trimmed(const char* b, const char* e) {
  if (e > b && e[-1] == '\r') --e;
  return {b, static_cast<size_t>(e - b)};
}

bool Multiline(const SessionCore& s) {
  return s.caps.multiline && s.spec.multiline;
}

// Moves p (a line start) forward to the next line that starts a record.
// Gives up at `limit` and returns the first line start after p0 instead.
const char* NextRecordStart(const SessionCore& s, const char* p,
                            const char* end) {
  if (!Multiline(s)) return p;
  const char* limit =
      p + std::min<size_t>(kMaxSliceBytes, static_cast<size_t>(end - p));
  const char* first = p;
  while (p < end) {
    const char* le = LineEnd(p, end);
    if (s.parser->IsRecordStart(Trimmed(p, le))) return p;
    if (le >= end) return end;  // The rest continues the record before.
    if (le >= limit) return first;
    p = le + 1;
  }
  return end;
}

void MakeSlices(const SessionCore& s, uint32_t index, const LoadedInput& in,
                std::vector<Slice>* out) {
  const char* begin = in.data + in.bom + in.header;
  const char* end = in.data + in.size;
  const size_t target = std::max<size_t>(s.opts.slice_bytes, 64 << 10);
  if (!s.caps.splittable || static_cast<size_t>(end - begin) <= target) {
    out->push_back(Slice{index, begin, end, true, false});
    return;
  }
  const char* p = begin;
  while (p < end) {
    const char* next = end;
    if (static_cast<size_t>(end - p) > target + target / 4) {
      const char* nominal = p + target;
      const char* le = LineEnd(nominal, end);
      next = le < end ? NextRecordStart(s, le + 1, end) : end;
    }
    out->push_back(Slice{index, p, next, next == end, false});
    p = next;
  }
}

// Parses records of [b, e) with the slice's sink. If `newlines_out` is
// non-null, passes it to the parser so built-in parsers can report the
// newline count in one pass (UINT64_MAX if the parser did not report it).
void ParseRegion(const SessionCore& s, const LoadedInput& in,
                 ParserState* thread_state, const char* b, const char* e,
                 uint64_t first_line, RecordSink& sink,
                 uint64_t* newlines_out = nullptr) {
  if (b >= e) {
    if (newlines_out != nullptr) *newlines_out = 0;
    return;
  }
  if (newlines_out != nullptr) *newlines_out = UINT64_MAX;
  Block block;
  block.begin = b;
  block.end = e;
  block.readable_end = in.readable_end;
  block.first_line = first_line;
  block.spec = &s.spec;
  block.thread_state = thread_state;
  block.input_state = in.state.get();
  block.newlines_out = newlines_out;
  s.parser->ParseBlock(block, sink);
}

// The ripgrep trick: search the raw bytes for the filter's literals and
// parse only the records around each hit.
void PrefilterSlice(const SessionCore& s, const LoadedInput& in,
                    ParserState* ts, const Slice& slice, RecordSink& sink,
                    SliceOut* out) {
  const CountByteFn count = s.ctx->count_byte;
  const bool ml = Multiline(s);
  const bool lines = s.opts.line_numbers;
  const char* pos = slice.begin;
  const char* end = slice.end;
  uint64_t line = 1;
  size_t parsed = 0;
  size_t hits = 0;
  while (pos < end && !sink.stopped()) {
    const char* hit = s.searcher.Find(pos, end);
    if (hit == nullptr) {
      out->counters.skipped_bytes += static_cast<size_t>(end - pos);
      if (lines) {
        line += count(reinterpret_cast<const uint8_t*>(pos),
                      static_cast<size_t>(end - pos), '\n');
      }
      pos = end;
      break;
    }
    // Back up to the record's first line.
    const char* rs = LineStart(pos, hit);
    while (ml && rs > pos &&
           !s.parser->IsRecordStart(Trimmed(rs, LineEnd(rs, end)))) {
      rs = LineStart(pos, rs - 1);
    }
    // Forward to the record's end (after its last line).
    const char* re = LineEnd(hit, end);
    if (re < end) ++re;
    while (ml && re < end) {
      const char* le = LineEnd(re, end);
      if (s.parser->IsRecordStart(Trimmed(re, le))) break;
      re = le < end ? le + 1 : end;
    }
    if (lines && rs > pos) {
      line += count(reinterpret_cast<const uint8_t*>(pos),
                    static_cast<size_t>(rs - pos), '\n');
    }
    out->counters.skipped_bytes += static_cast<size_t>(rs - pos);
    uint64_t reg_nl = UINT64_MAX;
    ParseRegion(s, in, ts, rs, re, line, sink, lines ? &reg_nl : nullptr);
    if (lines) {
      line += reg_nl != UINT64_MAX ? reg_nl
                                   : count(reinterpret_cast<const uint8_t*>(rs),
                                           static_cast<size_t>(re - rs), '\n');
    }
    parsed += static_cast<size_t>(re - rs);
    pos = re;
    // Dense hits: the prefilter costs more than it saves. Parse the rest.
    if (++hits >= 64 && parsed > static_cast<size_t>(pos - slice.begin) / 3) {
      uint64_t tail_nl = UINT64_MAX;
      const bool need_tail_nl = lines && !slice.last_of_input;
      ParseRegion(s, in, ts, pos, end, line, sink,
                  need_tail_nl ? &tail_nl : nullptr);
      if (need_tail_nl) {
        line += tail_nl != UINT64_MAX
                    ? tail_nl
                    : count(reinterpret_cast<const uint8_t*>(pos),
                            static_cast<size_t>(end - pos), '\n');
      }
      pos = end;
      break;
    }
  }
  out->newlines = line - 1;
}

// Timestamp of the first record of [b, e), for assume_sorted.
bool ProbeTime(const SessionCore& s, const LoadedInput& in, ParserState* ts,
               SinkCore& probe, const char* b, const char* e, int64_t* out) {
  std::vector<RecordBatch> got;
  VectorConsumer consumer(&got);
  Counters counters;
  probe.Start(b, 0, nullptr, nullptr, 0, &consumer, &counters, nullptr);
  const char* le = LineEnd(b, e);
  ParseRegion(s, in, ts, b, le, 1, probe.sink());
  probe.Flush();
  if (got.empty() || got[0].empty() || !got[0].has_time(0)) return false;
  *out = got[0].timestamp_ns(0);
  return true;
}

// Delivers slice results in order. Invokes on_batch without holding mu_ so
// worker threads are never blocked by user callbacks.
class Sequencer {
 public:
  Sequencer(const SessionCore& s, std::vector<InputResult>* inputs,
            std::vector<RecordBatch>* collect, std::atomic<bool>* stop,
            BatchPool* pool, size_t input_count)
      : s_(s),
        inputs_(inputs),
        collect_(collect),
        stop_(stop),
        pool_(pool),
        line_base_(input_count, 0),
        input_stopped_(std::make_unique<std::atomic<bool>[]>(input_count)),
        started_(input_count, false),
        cancelled_(input_count, false) {
    for (size_t i = 0; i < input_count; ++i) {
      input_stopped_[i].store(false, std::memory_order_relaxed);
    }
  }

  void Reset(size_t slices) {
    std::lock_guard<std::mutex> lock(mu_);
    ready_.assign(slices, false);
    outs_ = nullptr;
    next_ = 0;
    delivering_ = false;
  }
  void set_outputs(std::vector<SliceOut>* outs,
                   const std::vector<Slice>* slices) {
    outs_ = outs;
    slices_ = slices;
  }

  // Lines before the first slice (a CSV header).
  void SetLineBase(size_t input, uint64_t lines) { line_base_[input] = lines; }

  bool input_stopped(uint32_t input) const {
    return input_stopped_[input].load(std::memory_order_relaxed);
  }

  void Done(size_t k) {
    std::unique_lock<std::mutex> lock(mu_);
    ready_[k] = true;
    if (delivering_) return;
    delivering_ = true;
    while (next_ < ready_.size() && ready_[next_]) {
      const size_t cur = next_++;
      lock.unlock();
      Deliver(cur);
      lock.lock();
    }
    delivering_ = false;
  }

  uint64_t delivered() const { return delivered_; }
  // True if the request stopped before this input was reached.
  bool cancelled(size_t input) const { return cancelled_[input]; }

 private:
  void Deliver(size_t k) {
    SliceOut& out = (*outs_)[k];
    const Slice& slice = (*slices_)[k];
    InputResult& ir = (*inputs_)[slice.input];
    if (!started_[slice.input]) {
      started_[slice.input] = true;
      if (stop_->load()) cancelled_[slice.input] = true;
    }
    ir.records_seen += out.counters.seen;
    ir.malformed += out.counters.malformed;
    ir.bytes_skipped += out.counters.skipped_bytes;
    const uint64_t base = line_base_[slice.input];
    line_base_[slice.input] += out.newlines;
    const uint64_t limit = s_.opts.limits.max_records;
    for (RecordBatch& b : out.batches) {
      if (input_stopped_[slice.input].load(std::memory_order_relaxed) ||
          stop_->load()) {
        if (pool_ != nullptr) pool_->Put(std::move(b));
        continue;
      }
      if (s_.opts.line_numbers) BatchAccess::AddLineBase(b, base);
      uint64_t kept = KeptCount(b);
      if (limit != 0) {
        const uint64_t left = limit - delivered_;
        if (kept >= left) {
          BatchAccess::Truncate(b, KeptPrefix(b, left));
          kept = left;
          stop_->store(true);
        }
      }
      if (s_.record_limit != 0) {
        const uint64_t got = TakeRecords(s_, b.size());
        if (got < b.size()) {
          BatchAccess::Truncate(b, static_cast<size_t>(got));
          kept = KeptCount(b);
          stop_->store(true);
        }
      }
      if (b.empty()) {
        if (pool_ != nullptr) pool_->Put(std::move(b));
        continue;
      }
      delivered_ += kept;
      const uint64_t tag_only = TagOnlyCount(b);
      ir.records_matched += kept - tag_only;
      ir.records_tagged += tag_only;
      if (s_.opts.on_batch) {
        const Action a = s_.opts.on_batch(b);
        if (pool_ != nullptr) pool_->Put(std::move(b));
        if (a == Action::kSkipRestOfInput) {
          input_stopped_[slice.input].store(true, std::memory_order_relaxed);
        } else if (a == Action::kStopGroup || a == Action::kStopAll) {
          stop_->store(true);
        }
      } else {
        collect_->push_back(std::move(b));
      }
    }
    out.batches.clear();
    out.batches.shrink_to_fit();
  }

  const SessionCore& s_;
  std::vector<InputResult>* inputs_;
  std::vector<RecordBatch>* collect_;
  std::atomic<bool>* stop_;
  BatchPool* pool_;
  std::vector<uint64_t> line_base_;
  std::unique_ptr<std::atomic<bool>[]> input_stopped_;
  std::vector<bool> started_;
  std::vector<bool> cancelled_;
  std::mutex mu_;
  bool delivering_ = false;
  std::vector<bool> ready_;
  std::vector<SliceOut>* outs_ = nullptr;
  const std::vector<Slice>* slices_ = nullptr;
  size_t next_ = 0;
  uint64_t delivered_ = 0;
};

// Per-thread state of one Parse() call, cache-line aligned to avoid false
// sharing between workers.
struct alignas(64) ThreadSlot {
  std::unique_ptr<SinkCore> sink;
  std::unique_ptr<ParserState> parser_state;
  bool made = false;
};

Results RunParse(const SessionCore& s, std::vector<Input> inputs,
                 bool use_pool) {
  Results results;
  std::vector<InputResult>& irs = ResultsAccess::inputs(results);
  irs.resize(inputs.size());
  std::vector<std::shared_ptr<const InputInfo>> infos(inputs.size());
  for (size_t i = 0; i < inputs.size(); ++i) {
    irs[i].info = inputs[i].info();
    irs[i].bytes = inputs[i].size();
    infos[i] = std::make_shared<InputInfo>(inputs[i].info());
  }
  if (RecordLimitReached(s)) {
    for (InputResult& ir : irs) ir.status = Status(StatusCode::kCancelled);
    ResultsAccess::Seal(results);
    return results;
  }
  std::atomic<bool> stop{false};
  const int threads = use_pool ? s.ctx->pool.parallelism() : 1;
  // Only pool batches on single-threaded callback runs to avoid cross-core
  // mutex contention and cache-line migration; multi-threaded runs rely on
  // SinkCore's per-thread attr_hint_/heap_hint_ pre-reservation.
  BatchPool batch_pool(8);
  BatchPool* pool_ptr =
      (s.opts.on_batch && threads == 1) ? &batch_pool : nullptr;
  MappingCache map_cache;
  Sequencer seq(s, &irs, &ResultsAccess::batches(results), &stop, pool_ptr,
                inputs.size());
  std::vector<ThreadSlot> slots(static_cast<size_t>(threads));
  auto slot = [&]() -> ThreadSlot& {
    const int w = use_pool ? ThreadPool::CurrentWorkerIndex() : 0;
    ThreadSlot& ts = slots[static_cast<size_t>(w)];
    if (!ts.made) {
      ts.sink = std::make_unique<SinkCore>(&s, s.opts.copy_strings, pool_ptr);
      ts.parser_state = s.parser->NewThreadState();
      ts.made = true;
    }
    return ts;
  };
  auto parallel_for = [&](size_t n, auto&& fn) {
    if (use_pool) {
      s.ctx->pool.ParallelFor(n, fn);
    } else {
      for (size_t i = 0; i < n; ++i) fn(i);
    }
  };

  size_t next = 0;
  while (next < inputs.size()) {
    // Window of inputs.
    size_t end = next;
    uint64_t owned = 0;
    while (end < inputs.size() && end - next < kWindowInputs) {
      const Input& in = inputs[end];
      const bool holds =
          in.kind() == Input::Kind::kCompressed ||
          in.kind() == Input::Kind::kDecoded ||
          (in.kind() == Input::Kind::kRanges && in.ranges().size() > 1);
      if (holds && end > next &&
          owned + in.size() > s.ctx->limits.window_bytes) {
        break;
      }
      if (holds) owned += in.size();
      ++end;
    }
    const size_t count = end - next;
    if (stop.load() || s.opts.cancel.cancelled()) {
      for (size_t i = next; i < inputs.size(); ++i) {
        irs[i].status = Status(StatusCode::kCancelled);
      }
      break;
    }

    std::vector<LoadedInput> loaded(count);
    parallel_for(count, [&](size_t i) {
      loaded[i] = LoadInput(inputs[next + i], s, &map_cache);
      BeginInput(s, &loaded[i]);
    });

    std::vector<Slice> slices;
    for (size_t i = 0; i < count; ++i) {
      if (!loaded[i].status.ok()) {
        irs[next + i].status = loaded[i].status;
        continue;
      }
      irs[next + i].bytes = loaded[i].input_bytes;
      if (loaded[i].header != 0 && s.opts.line_numbers) {
        seq.SetLineBase(
            next + i,
            s.ctx->count_byte(reinterpret_cast<const uint8_t*>(loaded[i].data +
                                                               loaded[i].bom),
                              static_cast<size_t>(loaded[i].header), '\n'));
      }
      MakeSlices(s, static_cast<uint32_t>(next + i), loaded[i], &slices);
    }

    // assume_sorted: skip slices that cannot hold records in the range.
    if (s.opts.assume_sorted && s.filter.has_time_range()) {
      ThreadSlot& ts = slot();
      SinkCore probe(&s, false);
      probe.set_bypass_filter(true);
      std::vector<int64_t> first(slices.size());
      std::vector<bool> known(slices.size());
      for (size_t k = 0; k < slices.size(); ++k) {
        const LoadedInput& in = loaded[slices[k].input - next];
        int64_t t = 0;
        known[k] = ProbeTime(s, in, ts.parser_state.get(), probe,
                             slices[k].begin, slices[k].end, &t);
        first[k] = t;
      }
      for (size_t k = 0; k < slices.size(); ++k) {
        if (!known[k]) continue;
        if (first[k] >= s.filter.time_to()) slices[k].skip = true;
        if (!slices[k].last_of_input && k + 1 < slices.size() && known[k + 1] &&
            first[k + 1] < s.filter.time_from()) {
          slices[k].skip = true;
        }
      }
    }

    std::vector<SliceOut> outs(slices.size());
    seq.Reset(slices.size());
    seq.set_outputs(&outs, &slices);
    parallel_for(slices.size(), [&](size_t k) {
      const Slice& slice = slices[k];
      SliceOut& out = outs[k];
      const LoadedInput& in = loaded[slice.input - next];
      const bool cancelled = s.opts.cancel.cancelled();
      if (cancelled) stop.store(true);
      if (!stop.load(std::memory_order_relaxed) &&
          !seq.input_stopped(slice.input)) {
        ThreadSlot& ts = slot();
        VectorConsumer consumer(&out.batches);
        ts.sink->Start(
            slice.begin, static_cast<uint64_t>(slice.begin - in.data), in.keep,
            infos[slice.input], slice.input, &consumer, &out.counters, &stop);
        const size_t bytes = static_cast<size_t>(slice.end - slice.begin);
        if (slice.skip) {
          out.counters.skipped_bytes += bytes;
          if (s.opts.line_numbers && !slice.last_of_input) {
            out.newlines = s.ctx->count_byte(
                reinterpret_cast<const uint8_t*>(slice.begin), bytes, '\n');
          }
        } else if (s.searcher.valid() && s.caps.splittable) {
          PrefilterSlice(s, in, ts.parser_state.get(), slice, ts.sink->sink(),
                         &out);
        } else {
          const bool need_nl = s.opts.line_numbers && !slice.last_of_input;
          uint64_t nl = UINT64_MAX;
          ParseRegion(s, in, ts.parser_state.get(), slice.begin, slice.end, 1,
                      ts.sink->sink(), need_nl ? &nl : nullptr);
          if (need_nl) {
            out.newlines =
                nl != UINT64_MAX
                    ? nl
                    : s.ctx->count_byte(
                          reinterpret_cast<const uint8_t*>(slice.begin), bytes,
                          '\n');
          }
        }
        ts.sink->Flush();
      }
      seq.Done(k);
    });
    next = end;
  }
  for (size_t i = 0; i < irs.size(); ++i) {
    if (irs[i].status.ok() && seq.cancelled(i)) {
      irs[i].status = Status(StatusCode::kCancelled);
    }
  }
  ResultsAccess::Seal(results);
  return results;
}

}  // namespace

}  // namespace internal

// ---------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------

Context::Context(ContextOptions options)
    : impl_(std::make_unique<Impl>(
          internal::ResolveContext(options, internal::GetCpuInfo()),
          license::ResolveAndVerify(options.license_text,
                                    options.license_path))) {}

Context::~Context() = default;

int Context::threads() const { return impl_->pool.parallelism(); }

uint64_t Context::memory_budget() const { return impl_->limits.memory_budget; }

int Context::max_cpu_percent() const { return impl_->limits.max_cpu_percent; }

std::string_view Context::simd() const {
  return internal::SimdLevelName(impl_->simd);
}

LicenseInfo Context::license_info() const {
  LicenseInfo info = impl_->license.info;
  const Status current = license::CheckCachedLicense(impl_->license);
  if (!current.ok() && info.usable) {
    info.state = LicenseState::kExpired;
    info.usable = false;
    info.in_grace = false;
    info.expiring_soon = false;
    info.status = current;
  }
  return info;
}

Status Context::license_status() const {
  return license::CheckCachedLicense(impl_->license);
}

LicenseInfo VerifyLicense(std::string_view token) {
  const std::vector<license::PublicKeyEntry> keys =
      license::DefaultPublicKeys();
  return license::VerifyToken(token, "fbmp", kVersionMajor, keys,
                              license::CurrentUnixSeconds(),
                              license::BuildEpochUnix(), license::RevokedJtis())
      .info;
}

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

Session::Session(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}
Session::Session(Session&&) noexcept = default;
Session& Session::operator=(Session&&) noexcept = default;
Session::~Session() = default;

Result<Session> Session::Create(Context& ctx, SessionSpec spec) {
  return Build(ctx, std::move(spec), nullptr);
}

Result<Session> Session::CreateExplain(Context& ctx, SessionSpec spec,
                                       std::vector<Filter> probes,
                                       uint64_t record_limit) {
  if (probes.size() > kMaxProbes) return Status(StatusCode::kInvalidArgument);
  return Build(ctx, std::move(spec), &probes, record_limit);
}

Result<Session> Session::Build(Context& ctx, SessionSpec spec,
                               const std::vector<Filter>* probes,
                               uint64_t record_limit) {
  if (Status lic = license::CheckCachedLicense(ctx.impl()->license);
      !lic.ok()) {
    return lic;
  }
  auto impl = std::make_shared<Impl>();
  impl->ctx = ctx.impl();
  if (spec.parser != nullptr) {
    impl->parser = spec.parser;
  } else {
    if (spec.parser_name.empty()) return Status(StatusCode::kInvalidArgument);
    Result<std::unique_ptr<Parser>> p =
        (spec.registry != nullptr ? *spec.registry : Registry::Global())
            .Create(spec.parser_name, spec.parser_config);
    if (!p.ok()) return p.status();
    impl->owned_parser = std::move(*p);
    impl->parser = impl->owned_parser.get();
  }
  impl->caps = impl->parser->caps();
  if (spec.tags.size() > kMaxTags) {
    return Status(StatusCode::kInvalidArgument);
  }
  impl->explain = probes != nullptr;
  impl->record_limit = record_limit;
  if (spec.tags.empty() && !impl->explain) {
    Result<internal::CompiledFilter> cf = internal::CompiledFilter::Compile(
        spec.filter, impl->caps, impl->parser);
    if (!cf.ok()) return cf.status();
    impl->filter = std::move(*cf);
  } else {
    // Each part is compiled on its own to set the record's bits. Their OR
    // decides the prefilter literals, the fields to parse and the time range
    // assume_sorted may skip by: a record is kept when any part passes.
    Filter any = spec.filter;
    impl->tag_filters.reserve(spec.tags.size() + 1);
    for (size_t k = 0; k <= spec.tags.size(); ++k) {
      const Filter& part = k == 0 ? spec.filter : spec.tags[k - 1];
      Result<internal::CompiledFilter> cf =
          internal::CompiledFilter::Compile(part, impl->caps, impl->parser);
      if (!cf.ok()) return cf.status();
      impl->tag_filters.push_back(std::move(*cf));
      if (k != 0) any = any || part;
    }
    Result<internal::CompiledFilter> cf =
        internal::CompiledFilter::Compile(any, impl->caps, impl->parser);
    if (!cf.ok()) return cf.status();
    impl->filter = std::move(*cf);
  }

  impl->spec.fields = spec.fields | impl->filter.needed_fields();
  if (impl->explain) {
    impl->probe_filters.reserve(probes->size());
    for (const Filter& probe : *probes) {
      Result<internal::CompiledFilter> cf =
          internal::CompiledFilter::Compile(probe, impl->caps, impl->parser);
      if (!cf.ok()) return cf.status();
      impl->spec.fields |= cf->needed_fields();
      impl->probe_filters.push_back(std::move(*cf));
    }
    impl->probe_words = (probes->size() + 63) / 64;
    // Nothing may be skipped: every record must be parsed and explained.
    spec.assume_sorted = false;
  }
  if (spec.assume_sorted) impl->spec.fields |= kWantTimestamp;
  impl->spec.multiline = spec.multiline;
  impl->spec.max_record_bytes = spec.limits.max_record_bytes;
  impl->spec.default_year =
      spec.default_year != 0 ? spec.default_year : internal::CurrentYear();

  if (!impl->explain && !impl->filter.required_literals().empty()) {
    impl->searcher.Build(impl->filter.required_literals(),
                         impl->filter.literals_case_insensitive(),
                         impl->ctx->simd);
  }
  if (spec.slice_bytes == 0) spec.slice_bytes = size_t{16} << 20;
  if (spec.limits.max_input_bytes == 0) {
    spec.limits.max_input_bytes = impl->ctx->limits.memory_budget;
  }
  spec.filter = Filter();
  spec.parser = nullptr;
  spec.parser_config.clear();
  impl->opts = std::move(spec);
  return Session(std::move(impl));
}

Results Session::Parse(std::vector<Input> inputs) const {
  if (Status lic = license::CheckCachedLicense(impl_->ctx->license);
      !lic.ok()) {
    Results r;
    ResultsAccess::status(r) = lic;
    return r;
  }
  return internal::RunParse(*impl_, std::move(inputs), true);
}

Results Session::Parse(Input input) const {
  if (Status lic = license::CheckCachedLicense(impl_->ctx->license);
      !lic.ok()) {
    Results r;
    ResultsAccess::status(r) = lic;
    return r;
  }
  std::vector<Input> v;
  v.push_back(std::move(input));
  return internal::RunParse(*impl_, std::move(v), true);
}

Results Session::ParseBytes(ByteView data, InputInfo info) const {
  if (Status lic = license::CheckCachedLicense(impl_->ctx->license);
      !lic.ok()) {
    Results r;
    ResultsAccess::status(r) = lic;
    return r;
  }
  Input in = Input::Memory(info.name, data);
  in.Id(info.source_id)
      .Container(std::move(info.container))
      .InnerPath(std::move(info.inner_path));
  std::vector<Input> v;
  v.push_back(std::move(in));
  return internal::RunParse(*impl_, std::move(v), false);
}

Results Parse(Context& ctx, SessionSpec spec, std::vector<Input> inputs) {
  Result<Session> session = Session::Create(ctx, std::move(spec));
  if (!session.ok()) {
    Results r;
    ResultsAccess::status(r) = session.status();
    return r;
  }
  return session->Parse(std::move(inputs));
}

}  // namespace fbmp
