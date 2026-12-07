// Author: Ioannis Brant-Ioannidis

// The unified record: one shape for every log format.
//
// A record has one slot, the timestamp, because ordering and time ranges
// need it in every format. Everything else a log line holds (message,
// level, host, thread, ...) is an attribute: a key/value pair whose key the
// parser chooses. Each parser documents its keys (see fbmp/parsers.h), so
// no format is forced into fields it does not have.
//
// Records are stored in batches, column by column ("structure of arrays"),
// so a client can scan one column (all timestamps) without touching the
// rest. Text is not copied when it can be avoided: a text slot
// is a Span, an offset and a length into the input bytes. Text that had to
// be changed (unescaped JSON strings, for example) lives in the batch's own
// buffer instead. RecordBatch::Text() resolves both kinds.

#ifndef FBMP_INCLUDE_FBMP_RECORD_H_
#define FBMP_INCLUDE_FBMP_RECORD_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "fbmp/export.h"

namespace fbmp {

// Which parts of a record are wanted (projection). A parser may skip work
// for parts that are not wanted; those parts are then empty.
using FieldMask = uint32_t;
inline constexpr FieldMask kWantTimestamp = FieldMask{1} << 0;
inline constexpr FieldMask kWantAttributes = FieldMask{1} << 1;
inline constexpr FieldMask kWantAll = 0xFFFFFFFFu;

// Flags of a timestamp.
enum TimeFlags : uint16_t {
  kTimeNone = 0,
  kTimePresent = 1 << 0,       // timestamp_ns holds a value.
  kTimeHasZone = 1 << 1,       // The log gave a zone or offset ('Z', +02:00).
  kTimeYearInferred = 1 << 2,  // The log had no year (RFC 3164 syslog).
  kTimeEpoch = 1 << 3,         // Written as a number since 1970.
};

// Flags of a record.
enum RecordFlags : uint8_t {
  kRecordNone = 0,
  kRecordMalformed = 1 << 0,  // The parser could not read it; only `raw`
                              // and the position are set.
  kRecordTruncated = 1 << 1,  // Longer than Limits::max_record_bytes; the
                              // continuation lines were cut.
};

// A piece of text inside a batch. Resolve it with RecordBatch::Text().
struct Span {
  uint32_t offset = 0;  // High bit set: in the batch's own buffer.
  uint32_t length = 0;
  bool empty() const { return length == 0; }
};

struct Attribute {
  Span key;
  Span value;
};

class RecordView;

// Where a record batch came from. Copied from the Input.
struct InputInfo {
  uint64_t source_id = 0;
  std::string name;
  std::string container;   // Archive path, if the input came from one.
  std::string inner_path;  // Path inside that archive.
};

// Up to RecordBatch::kCapacity records of one input, column by column.
class FBMP_API RecordBatch {
 public:
  static constexpr size_t kCapacity = 4096;

  RecordBatch() = default;
  RecordBatch(RecordBatch&&) noexcept = default;
  RecordBatch& operator=(RecordBatch&&) noexcept = default;
  RecordBatch(const RecordBatch&) = delete;
  RecordBatch& operator=(const RecordBatch&) = delete;

  size_t size() const { return timestamp_ns_.size(); }
  bool empty() const { return timestamp_ns_.empty(); }

  // Index of the input in the request (or 0 for a Stream).
  uint32_t input_index() const { return input_index_; }
  const InputInfo& input() const;

  // Columns.
  std::span<const int64_t> timestamps() const { return timestamp_ns_; }
  std::span<const uint16_t> time_flags() const { return time_flags_; }
  std::span<const uint8_t> record_flags() const { return flags_; }
  std::span<const Span> raw_column() const { return raw_; }
  std::span<const uint64_t> byte_offsets() const { return offset_; }
  std::span<const uint64_t> line_numbers() const { return line_; }
  // The tag masks (SessionSpec::tags). Empty when the session has no tags.
  std::span<const uint64_t> tag_masks() const { return tags_; }
  // Explain sessions only (Session::CreateExplain): probe_words() words per
  // record; bit k % 64 of word k / 64 is set when probe k passed. Empty and
  // 0 in every other session.
  size_t probe_words() const { return probe_words_; }
  std::span<const uint64_t> probe_bits() const { return probes_; }

  // One record at a time.
  int64_t timestamp_ns(size_t i) const { return timestamp_ns_[i]; }
  uint16_t time_flag(size_t i) const { return time_flags_[i]; }
  bool has_time(size_t i) const { return time_flags_[i] & kTimePresent; }
  uint8_t flags(size_t i) const { return flags_[i]; }
  std::string_view raw(size_t i) const { return Text(raw_[i]); }
  // Byte offset of the record in the input. For UTF-16 inputs, the offset
  // in the UTF-8 text fbmp made from it (which has no BOM).
  uint64_t byte_offset(size_t i) const { return offset_[i]; }
  // 1-based line of the record's first line; 0 if line numbers are off.
  uint64_t line_number(size_t i) const { return line_[i]; }
  // Which filters the record passed: bit 0 the session's filter, bit k its
  // tag k - 1. Without tags every kept record passed the filter: 1. In an
  // explain session a record that passed nothing is kept too, with mask 0.
  uint64_t tag_mask(size_t i) const { return tags_.empty() ? 1 : tags_[i]; }
  // Did record i pass probe k? Explain sessions only; false otherwise.
  bool probe_passed(size_t i, size_t k) const {
    if (k / 64 >= probe_words_) return false;
    return (probes_[i * probe_words_ + k / 64] >> (k % 64)) & 1;
  }
  std::span<const Attribute> attributes(size_t i) const {
    return {attributes_.data() + attr_begin_[i], attr_count_[i]};
  }
  // The value of the first attribute named `key`, or "" if there is none.
  // A linear scan: for many lookups, walk attributes() once instead.
  std::string_view attribute(size_t i, std::string_view key) const;

  RecordView operator[](size_t i) const;

  // Resolves a span of this batch to text.
  std::string_view Text(Span s) const {
    if (s.offset & kOwnedBit) {
      return {heap_.data() + (s.offset & ~kOwnedBit), s.length};
    }
    return {base_ + s.offset, s.length};
  }

  static constexpr uint32_t kOwnedBit = 0x80000000u;

 private:
  friend class BatchAccess;  // Internal builder.

  std::vector<int64_t> timestamp_ns_;
  std::vector<uint16_t> time_flags_;
  std::vector<uint8_t> flags_;
  std::vector<Span> raw_;
  std::vector<uint64_t> offset_;
  std::vector<uint64_t> line_;
  std::vector<uint32_t> attr_begin_;
  std::vector<uint32_t> attr_count_;
  std::vector<uint64_t> tags_;    // Empty without tags.
  std::vector<uint64_t> probes_;  // [size() * probe_words_]; explain only.
  size_t probe_words_ = 0;
  std::vector<Attribute> attributes_;
  std::vector<char> heap_;  // Text owned by the batch.

  const char* base_ = nullptr;              // Start of the slice in the input.
  std::shared_ptr<const void> keep_alive_;  // Holds the input bytes.
  std::shared_ptr<const InputInfo> info_;
  uint32_t input_index_ = 0;
};

// A view of one record of a batch.
class RecordView {
 public:
  RecordView(const RecordBatch* batch, size_t index)
      : batch_(batch), index_(index) {}

  int64_t timestamp_ns() const { return batch_->timestamp_ns(index_); }
  uint16_t time_flags() const { return batch_->time_flag(index_); }
  bool has_time() const { return batch_->has_time(index_); }
  uint8_t flags() const { return batch_->flags(index_); }
  std::string_view raw() const { return batch_->raw(index_); }
  uint64_t byte_offset() const { return batch_->byte_offset(index_); }
  uint64_t line_number() const { return batch_->line_number(index_); }
  uint64_t tag_mask() const { return batch_->tag_mask(index_); }
  std::span<const Attribute> attributes() const {
    return batch_->attributes(index_);
  }
  std::string_view attribute(std::string_view key) const {
    return batch_->attribute(index_, key);
  }
  std::string_view Text(Span s) const { return batch_->Text(s); }
  const InputInfo& input() const { return batch_->input(); }
  uint32_t input_index() const { return batch_->input_index(); }

  const RecordBatch& batch() const { return *batch_; }
  size_t index() const { return index_; }

 private:
  const RecordBatch* batch_;
  size_t index_;
};

inline RecordView RecordBatch::operator[](size_t i) const {
  return RecordView(this, i);
}

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_RECORD_H_
