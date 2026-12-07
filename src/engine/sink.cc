// Author: Ioannis Brant-Ioannidis

// SinkCore and RecordSink: building record batches.

#include <algorithm>
#include <cstring>

#include "src/core/compiler.h"
#include "src/engine/engine.h"

namespace fbmp {

// ---------------------------------------------------------------------------
// RecordBatch / Results helpers
// ---------------------------------------------------------------------------

namespace {
const InputInfo kNoInfo;
}  // namespace

const InputInfo& RecordBatch::input() const {
  return info_ != nullptr ? *info_ : kNoInfo;
}

std::string_view RecordBatch::attribute(size_t i, std::string_view key) const {
  for (const Attribute& a : attributes(i)) {
    if (Text(a.key) == key) return Text(a.value);
  }
  return {};
}

void BatchAccess::Reset(RecordBatch& b, size_t reserve) {
  b.timestamp_ns_.clear();
  b.time_flags_.clear();
  b.flags_.clear();
  b.raw_.clear();
  b.offset_.clear();
  b.line_.clear();
  b.attr_begin_.clear();
  b.attr_count_.clear();
  b.tags_.clear();
  b.probes_.clear();
  b.attributes_.clear();
  b.heap_.clear();
  if (reserve != 0) {
    b.timestamp_ns_.reserve(reserve);
    b.time_flags_.reserve(reserve);
    b.flags_.reserve(reserve);
    b.raw_.reserve(reserve);
    b.offset_.reserve(reserve);
    b.line_.reserve(reserve);
    b.attr_begin_.reserve(reserve);
    b.attr_count_.reserve(reserve);
  }
}

void BatchAccess::SetSource(RecordBatch& b, const char* base,
                            std::shared_ptr<const void> keep,
                            std::shared_ptr<const InputInfo> info,
                            uint32_t input_index) {
  b.base_ = base;
  b.keep_alive_ = std::move(keep);
  b.info_ = std::move(info);
  b.input_index_ = input_index;
}

void BatchAccess::ResizeRows(RecordBatch& b, size_t n) {
  b.timestamp_ns_.resize(n);
  b.time_flags_.resize(n);
  b.flags_.resize(n);
  b.raw_.resize(n);
  b.offset_.resize(n);
  b.line_.resize(n);
  b.attr_begin_.resize(n);
  b.attr_count_.resize(n);
  // The tag column exists only in sessions with tags (SinkCore::NewBatch).
  if (!b.tags_.empty()) b.tags_.resize(n);
  if (b.probe_words_ != 0) b.probes_.resize(n * b.probe_words_);
}

void BatchAccess::Truncate(RecordBatch& b, size_t n) {
  if (n >= b.size()) return;
  const size_t attrs = n == 0 ? 0 : b.attr_begin_[n];
  b.timestamp_ns_.resize(n);
  b.time_flags_.resize(n);
  b.flags_.resize(n);
  b.raw_.resize(n);
  b.offset_.resize(n);
  b.line_.resize(n);
  b.attr_begin_.resize(n);
  b.attr_count_.resize(n);
  if (!b.tags_.empty()) b.tags_.resize(n);
  if (b.probe_words_ != 0) b.probes_.resize(n * b.probe_words_);
  b.attributes_.resize(attrs);
}

void BatchAccess::AddLineBase(RecordBatch& b, uint64_t base) {
  if (base == 0) return;
  for (uint64_t& l : b.line_) {
    if (l != 0) l += base;
  }
}

void ResultsAccess::Seal(Results& r) {
  r.starts_.clear();
  r.starts_.reserve(r.batches_.size());
  size_t total = 0;
  for (const RecordBatch& b : r.batches_) {
    r.starts_.push_back(total);
    total += b.size();
  }
  r.total_ = total;
}

Results::Results() = default;
Results::~Results() = default;
Results::Results(Results&&) noexcept = default;
Results& Results::operator=(Results&&) noexcept = default;

bool Results::ok() const {
  if (!status_.ok()) return false;
  for (const InputResult& in : inputs_) {
    if (!in.status.ok()) return false;
  }
  return true;
}

RecordView Results::at(size_t i) const {
  const auto it = std::upper_bound(starts_.begin(), starts_.end(), i);
  const size_t b = static_cast<size_t>(it - starts_.begin()) - 1;
  return RecordView(&batches_[b], i - starts_[b]);
}

// ---------------------------------------------------------------------------
// RecordSink
// ---------------------------------------------------------------------------

RecordSink::RecordSink(internal::SinkCore* core)
    : core_(core),
      spec_(nullptr),
      base_(nullptr),
      ts_(nullptr),
      tf_(nullptr),
      attrs_(nullptr),
      attr_count_(nullptr) {}

void RecordSink::Begin(std::string_view raw, uint64_t line) {
  core_->Begin(raw, line);
}

void RecordSink::AddAttributeOwned(std::string_view key, bool copy_key,
                                   std::string_view value, bool copy_value) {
  const Span k = copy_key ? Own(key) : Ref(key);
  const Span v = copy_value ? Own(value) : Ref(value);
  attrs_->push_back(Attribute{k, v});
  ++attr_count_[row_];
}

void RecordSink::AddAttributeFixedKey(std::string_view key,
                                      std::string_view value, bool copy_value) {
  const Span k = core_->FixedKey(key);
  const Span v = copy_value ? Own(value) : Ref(value);
  attrs_->push_back(Attribute{k, v});
  ++attr_count_[row_];
}

Span RecordSink::Own(std::string_view text) { return core_->Own(text); }

void RecordSink::SetRaw(std::string_view raw) {
  BatchAccess::raw(core_->batch())[row_] = Ref(raw);
}

void RecordSink::MarkTruncated() { core_->MarkTruncated(); }
void RecordSink::Commit() { core_->Commit(false); }
void RecordSink::CommitMalformed() { core_->Commit(true); }
void RecordSink::Discard() { core_->Pop(); }

}  // namespace fbmp

namespace fbmp::internal {

SinkCore::SinkCore(const SessionCore* session, bool copy_strings,
                   BatchPool* pool)
    : session_(session),
      pool_(pool),
      copy_(copy_strings),
      has_filter_(!session->filter.match_all() ||
                  !session->tag_filters.empty()),
      has_tags_(!session->tag_filters.empty()),
      explain_(session->explain),
      line_numbers_(session->opts.line_numbers),
      sink_(this) {
  sink_.spec_ = &session->spec;
  NewBatch();
}

void SinkCore::NewBatch() {
  if (pool_ == nullptr || !pool_->Take(&batch_)) {
    batch_ = RecordBatch();
  }
  BatchAccess::ResizeRows(batch_, RecordBatch::kCapacity);
  if (has_tags_) BatchAccess::tags(batch_).resize(RecordBatch::kCapacity);
  BatchAccess::set_probe_words(batch_, session_->probe_words);
  if (session_->probe_words != 0) {
    BatchAccess::probes(batch_).resize(RecordBatch::kCapacity *
                                       session_->probe_words);
  }
  if (attr_hint_ != 0 && BatchAccess::attrs(batch_).capacity() < attr_hint_) {
    BatchAccess::attrs(batch_).reserve(attr_hint_);
  }
  if (heap_hint_ != 0 && BatchAccess::heap(batch_).capacity() < heap_hint_) {
    BatchAccess::heap(batch_).reserve(heap_hint_);
  }
  BatchAccess::SetSource(batch_, base_, keep_, info_, input_index_);
  row_ = 0;
  key_count_ = 0;
  Bind();
}

void SinkCore::Bind() {
  sink_.base_ = base_;
  sink_.row_ = row_;
  sink_.ts_ = BatchAccess::ts(batch_).data();
  sink_.tf_ = BatchAccess::tf(batch_).data();
  sink_.attrs_ = &BatchAccess::attrs(batch_);
  sink_.attr_count_ = BatchAccess::attr_count(batch_).data();
  flags_ = BatchAccess::flags(batch_).data();
  raw_ = BatchAccess::raw(batch_).data();
  offset_ = BatchAccess::offset(batch_).data();
  line_ = BatchAccess::line(batch_).data();
  tags_ = has_tags_ ? BatchAccess::tags(batch_).data() : nullptr;
  probes_ =
      session_->probe_words != 0 ? BatchAccess::probes(batch_).data() : nullptr;
  attr_begin_ = BatchAccess::attr_begin(batch_).data();
}

void SinkCore::Start(const char* base, uint64_t base_offset,
                     std::shared_ptr<const void> keep,
                     std::shared_ptr<const InputInfo> info,
                     uint32_t input_index, BatchConsumer* out,
                     Counters* counters, const std::atomic<bool>* stop) {
  const bool same_input =
      info_ == info && input_index_ == input_index && out_ == out;
  if (row_ != 0 && (!same_input || (!copy_ && base != base_))) Flush();
  base_ = base;
  base_offset_ = base_offset;
  keep_ = std::move(keep);
  info_ = std::move(info);
  input_index_ = input_index;
  out_ = out;
  counters_ = counters;
  stop_ = stop;
  sink_.base_ = base_;
  sink_.stop_flag_ = stop;
  key_count_ = 0;  // Key addresses may belong to another input's state.
  // The filter reads the open batch, so it must resolve spans already.
  BatchAccess::SetSource(batch_, base_, keep_, info_, input_index_);
}

void SinkCore::Flush() {
  if (row_ == 0) return;
  const size_t attrs = BatchAccess::attrs(batch_).size();
  const size_t heap = BatchAccess::heap(batch_).size();
  if (attrs > attr_hint_) {
    attr_hint_ = std::min(attrs + attrs / 8, size_t{1} << 20);
  }
  if (heap > heap_hint_) {
    heap_hint_ = std::min(heap + heap / 8, size_t{4} << 20);
  }
  BatchAccess::ResizeRows(batch_, row_);
  BatchAccess::SetSource(batch_, copy_ ? nullptr : base_,
                         copy_ ? nullptr : keep_, info_, input_index_);
  RecordBatch full = std::move(batch_);
  NewBatch();
  out_->Take(std::move(full));
}

void SinkCore::Begin(std::string_view raw, uint64_t line) {
  // Keep both owned text and unowned offsets addressable in 31 bits.
  size_t rel = static_cast<size_t>(raw.data() - base_);
  if (rel + raw.size() > (size_t{1} << 30) ||
      BatchAccess::heap(batch_).size() > (size_t{1} << 30)) [[unlikely]] {
    const bool need_rebase = rel + raw.size() > (size_t{1} << 30);
    Flush();
    if (need_rebase) {
      base_offset_ += rel;
      base_ = raw.data();
      sink_.base_ = base_;
      BatchAccess::SetSource(batch_, base_, keep_, info_, input_index_);
      rel = 0;
    }
  }
  const size_t r = row_;
  heap_mark_ = BatchAccess::heap(batch_).size();
  attr_mark_ = sink_.attrs_->size();
  key_mark_ = key_count_;
  sink_.ts_[r] = 0;
  sink_.tf_[r] = kTimeNone;
  flags_[r] = kRecordNone;
  raw_[r] = Span{static_cast<uint32_t>(rel), static_cast<uint32_t>(raw.size())};
  offset_[r] = base_offset_ + rel;
  line_[r] = line_numbers_ ? line : 0;
  attr_begin_[r] = static_cast<uint32_t>(attr_mark_);
  sink_.attr_count_[r] = 0;
}

void SinkCore::MarkTruncated() { flags_[row_] |= kRecordTruncated; }

void SinkCore::Pop() {
  // The open row is simply not counted; drop what it appended.
  std::vector<Attribute>& attrs = BatchAccess::attrs(batch_);
  if (attrs.size() != attr_mark_) attrs.resize(attr_mark_);
  std::vector<char>& heap = BatchAccess::heap(batch_);
  if (heap.size() != heap_mark_) heap.resize(heap_mark_);
  // Keys copied during this record were in the bytes just dropped.
  key_count_ = key_mark_;
}

Span SinkCore::FixedKey(std::string_view key) {
  for (size_t i = 0; i < key_count_; ++i) {
    const KeyEntry& e = keys_[i];
    if (e.data == key.data() && e.size == key.size()) return e.span;
  }
  const Span span = Own(key);
  if (key_count_ < kMaxKeys) {
    keys_[key_count_++] = {key.data(), key.size(), span};
  }
  return span;
}

Span SinkCore::Own(std::string_view text) {
  std::vector<char>& heap = BatchAccess::heap(batch_);
  const size_t at = heap.size();
  heap.insert(heap.end(), text.begin(), text.end());
  return Span{static_cast<uint32_t>(at) | RecordBatch::kOwnedBit,
              static_cast<uint32_t>(text.size())};
}

void SinkCore::Rebase(size_t row) {
  // Copy the raw record once and point every span inside it at the copy.
  const Span raw = BatchAccess::raw(batch_)[row];
  const std::string_view raw_text(base_ + raw.offset, raw.length);
  const Span copy = Own(raw_text);
  const uint32_t at = copy.offset & ~RecordBatch::kOwnedBit;
  auto fix = [&](Span& s) {
    if (s.length == 0) {
      s.offset = 0;
      return;
    }
    if (s.offset & RecordBatch::kOwnedBit) return;
    if (s.offset >= raw.offset &&
        s.offset + uint64_t{s.length} <= uint64_t{raw.offset} + raw.length) {
      s.offset = (s.offset - raw.offset + at) | RecordBatch::kOwnedBit;
    } else {
      s = Own(std::string_view(base_ + s.offset, s.length));
    }
  };
  std::vector<Attribute>& attrs = BatchAccess::attrs(batch_);
  for (size_t a = attr_mark_; a < attrs.size(); ++a) {
    fix(attrs[a].key);
    fix(attrs[a].value);
  }
  BatchAccess::raw(batch_)[row] = copy;
}

void SinkCore::Commit(bool malformed) {
  const size_t row = row_;
  ++counters_->seen;
  if (malformed) [[unlikely]] {
    ++counters_->malformed;
    if (explain_ && !session_->opts.keep_malformed) {
      // Explain keeps it anyway, so the caller can say why it is missing:
      // flagged, mask 0, no probe passed. Nothing else reads it.
      flags_[row] |= kRecordMalformed;
      sink_.tf_[row] = kTimeNone;
      Pop();
      sink_.attr_count_[row] = 0;
      tags_[row] = 0;
      if (probes_ != nullptr) {
        std::memset(probes_ + row * session_->probe_words, 0,
                    session_->probe_words * sizeof(uint64_t));
      }
      if (copy_) Rebase(row);
      sink_.row_ = ++row_;
      if (row_ == RecordBatch::kCapacity) [[unlikely]]
        Flush();
      return;
    }
    if (!session_->opts.keep_malformed) {
      Pop();
      return;
    }
    // Keep only the position and the raw text.
    flags_[row] |= kRecordMalformed;
    sink_.tf_[row] = kTimeNone;
    Pop();  // Drops the attributes and owned text the parser had added.
    sink_.attr_count_[row] = 0;
  }
  // has_filter_ is also set with tags, so a session with neither pays one
  // test here, as before tags existed.
  if (explain_) [[unlikely]] {
    // Every record is kept; its mask and probe bits say what it passed.
    const bool kept = Tag(row);
    if (probes_ != nullptr) Probe(row);
    if (kept) ++counters_->matched;
  } else {
    if (has_filter_ && !bypass_filter_) {
      const bool keep =
          has_tags_ ? Tag(row) : session_->filter.Matches(batch_, row);
      if (!keep) {
        Pop();
        return;
      }
    }
    ++counters_->matched;
  }
  if (copy_) Rebase(row);
  sink_.row_ = ++row_;
  if (row_ == RecordBatch::kCapacity) [[unlikely]]
    Flush();
}

// Kept out of Commit() so the path without tags stays as small as before.
FBMP_NOINLINE bool SinkCore::Tag(size_t row) {
  // Every part is tested, so the mask lists all a record passed.
  const std::vector<CompiledFilter>& parts = session_->tag_filters;
  uint64_t mask = 0;
  for (size_t k = 0; k < parts.size(); ++k) {
    if (parts[k].Matches(batch_, row)) mask |= uint64_t{1} << k;
  }
  tags_[row] = mask;
  return mask != 0;
}

FBMP_NOINLINE void SinkCore::Probe(size_t row) {
  const std::vector<CompiledFilter>& probes = session_->probe_filters;
  uint64_t* bits = probes_ + row * session_->probe_words;
  std::memset(bits, 0, session_->probe_words * sizeof(uint64_t));
  for (size_t k = 0; k < probes.size(); ++k) {
    if (probes[k].Matches(batch_, row)) bits[k / 64] |= uint64_t{1} << (k % 64);
  }
}

uint64_t TagOnlyCount(const RecordBatch& batch) {
  uint64_t n = 0;
  for (uint64_t mask : batch.tag_masks()) {
    n += mask != 0 && (mask & 1) == 0 ? 1 : 0;
  }
  return n;
}

uint64_t KeptCount(const RecordBatch& batch) {
  if (batch.tag_masks().empty()) return batch.size();
  uint64_t n = 0;
  for (uint64_t mask : batch.tag_masks()) n += mask != 0 ? 1 : 0;
  return n;
}

uint64_t TakeRecords(const SessionCore& s, uint64_t n) {
  if (s.record_limit == 0 || n == 0) return n;
  uint64_t used = s.records_delivered.load(std::memory_order_relaxed);
  for (;;) {
    const uint64_t take =
        used >= s.record_limit ? 0 : std::min(n, s.record_limit - used);
    if (take == 0) return 0;
    if (s.records_delivered.compare_exchange_weak(used, used + take,
                                                  std::memory_order_relaxed)) {
      return take;
    }
  }
}

size_t KeptPrefix(const RecordBatch& batch, uint64_t n) {
  const std::span<const uint64_t> masks = batch.tag_masks();
  if (masks.empty())
    return n < batch.size() ? static_cast<size_t>(n) : batch.size();
  uint64_t kept = 0;
  for (size_t i = 0; i < masks.size(); ++i) {
    if (masks[i] != 0 && ++kept == n) return i + 1;
  }
  return masks.size();
}

}  // namespace fbmp::internal
