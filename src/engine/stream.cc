// Author: Ioannis Brant-Ioannidis

// Stream: an input that arrives in pieces.
//
// Incoming bytes are appended to a buffer. After each piece, every record
// that is certainly complete is parsed and dropped from the buffer; the
// unfinished last record stays. A record is complete when a later line
// starts a new record (or, without multi-line records, at each '\n').

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>

#include "src/core/encoding.h"
#include "src/engine/engine.h"

namespace fbmp {

struct Stream::Impl {
  explicit Impl(std::shared_ptr<const Session::Impl> s)
      : session(std::move(s)), core(session.get(), true) {}

  // Collects or hands over batches.
  class Consumer final : public internal::BatchConsumer {
   public:
    explicit Consumer(Impl* impl) : impl_(impl) {}
    void Take(RecordBatch&& batch) override {
      impl_->TakeBatch(std::move(batch));
    }

   private:
    Impl* impl_;
  };

  void TakeBatch(RecordBatch&& batch) {
    const uint64_t limit = session->opts.limits.max_records;
    uint64_t kept = internal::KeptCount(batch);
    if (limit != 0) {
      const uint64_t left = limit - delivered;
      if (kept >= left) {
        BatchAccess::Truncate(batch, internal::KeptPrefix(batch, left));
        kept = left;
        core.set_local_stop(true);
        action = std::max(action, Action::kSkipRestOfInput);
      }
    }
    if (session->record_limit != 0) {
      const uint64_t got = internal::TakeRecords(*session, batch.size());
      if (got < batch.size()) {
        BatchAccess::Truncate(batch, static_cast<size_t>(got));
        kept = internal::KeptCount(batch);
        core.set_local_stop(true);
        action = std::max(action, Action::kSkipRestOfInput);
      }
    }
    if (batch.empty()) return;
    delivered += kept;
    tag_only += internal::TagOnlyCount(batch);
    if (session->opts.on_batch) {
      const Action a = session->opts.on_batch(batch);
      if (a != Action::kContinue) {
        action = std::max(action, a);
        core.set_local_stop(true);
      }
    } else {
      batches.push_back(std::move(batch));
    }
  }

  const char* data() const { return buf.data() + start; }
  size_t size() const { return len - start; }

  void Append(ByteView piece) {
    // Keep kPadding zero bytes after the data for SIMD reads.
    if (len + piece.size() + internal::kPadding > buf.size()) {
      if (start > 0) {
        std::memmove(buf.data(), buf.data() + start, len - start);
        len -= start;
        scanned -= std::min(scanned, start);
        start = 0;
      }
      const size_t need = len + piece.size() + internal::kPadding;
      if (need > buf.size()) buf.resize(std::max(need, buf.size() * 2));
    }
    std::memcpy(buf.data() + len, piece.data(), piece.size());
    len += piece.size();
    std::memset(buf.data() + len, 0, internal::kPadding);
  }

  // Takes the next piece of the input. The first bytes are held until the
  // encoding is known; UTF-16 and single-byte text is turned into UTF-8
  // before it is appended.
  void Take(ByteView piece, bool last) {
    if (!encoding_known) {
      first_bytes.append(reinterpret_cast<const char*>(piece.data()),
                         piece.size());
      if (first_bytes.size() < internal::kDetectBytes && !last) return;
      encoding_known = true;
      const internal::DetectedEncoding enc =
          internal::DetectEncoding(first_bytes, session->opts.encoding);
      std::string first = std::move(first_bytes);
      first_bytes.clear();
      if (internal::IsSingleByte(enc.encoding)) {
        single_byte.emplace(enc.encoding);
      } else if (enc.encoding != Encoding::kUtf8) {
        utf16.emplace(enc.encoding == Encoding::kUtf16Be);
        first.erase(0, enc.bom);
      } else {
        utf8_bom = enc.bom;  // Skipped by Prepare(), like a whole input.
      }
      Put(ByteView(reinterpret_cast<const uint8_t*>(first.data()),
                   first.size()),
          last);
      return;
    }
    Put(piece, last);
  }

  void Put(ByteView bytes, bool last) {
    if (!utf16 && !single_byte) {
      Append(bytes);
      return;
    }
    utf8.clear();
    if (single_byte) {
      single_byte->Feed(bytes.data(), bytes.size(), &utf8);
    } else {
      utf16->Feed(bytes.data(), bytes.size(), last, &utf8);
    }
    Append(
        ByteView(reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size()));
  }

  // Parses what is left and flushes the open batch.
  void Complete() {
    if (done) return;
    done = true;
    if (!aborted && status.ok()) {
      if (Prepare(true)) ParseFront(size());
      core.Flush();
    }
  }

  bool Multiline() const {
    return session->caps.multiline && session->spec.multiline;
  }

  // Parses [data(), data() + n) and drops it from the buffer. With a
  // filter that names literals every match contains, only the records
  // around each literal are parsed, as for whole inputs (PrefilterSlice).
  void ParseFront(size_t n) {
    if (n == 0) return;
    const char* b = data();
    core.Start(b, buf_offset, nullptr, info, 0, &consumer, &counters, nullptr);
    if (session->searcher.valid() && session->caps.splittable) {
      PrefilterFront(b, b + n);
    } else {
      ParseRegion(b, b + n);
    }
    start += n;
    buf_offset += n;
    scanned = std::max(scanned, start);
  }

  // Parses the whole records in [b, e); `line` follows.
  void ParseRegion(const char* b, const char* e) {
    if (b >= e) return;
    uint64_t nl = UINT64_MAX;
    Block block;
    block.begin = b;
    block.end = e;
    block.readable_end = buf.data() + len + internal::kPadding;
    block.first_line = line;
    block.spec = &session->spec;
    block.thread_state = thread_state.get();
    block.input_state = input_state.get();
    block.newlines_out = session->opts.line_numbers ? &nl : nullptr;
    session->parser->ParseBlock(block, core.sink());
    if (session->opts.line_numbers) {
      line += nl != UINT64_MAX ? nl
                               : session->ctx->count_byte(
                                     reinterpret_cast<const uint8_t*>(b),
                                     static_cast<size_t>(e - b), '\n');
    }
  }

  // Skips [b, e): counted, never parsed.
  void Skip(const char* b, const char* e) {
    if (b >= e) return;
    counters.skipped_bytes += static_cast<size_t>(e - b);
    if (session->opts.line_numbers) {
      line += session->ctx->count_byte(reinterpret_cast<const uint8_t*>(b),
                                       static_cast<size_t>(e - b), '\n');
    }
  }

  static const char* LineEndOf(const char* p, const char* end) {
    const void* nl = std::memchr(p, '\n', static_cast<size_t>(end - p));
    return nl == nullptr ? end : static_cast<const char*>(nl);
  }

  static const char* LineStartOf(const char* floor, const char* p) {
    const char* nl = internal::FindLastNewline(floor, p);
    return nl == nullptr ? floor : nl + 1;
  }

  static std::string_view TrimmedLine(const char* b, const char* e) {
    if (e > b && e[-1] == '\r') --e;
    return {b, static_cast<size_t>(e - b)};
  }

  // The ripgrep trick on a stream: [b, e) holds whole records only.
  void PrefilterFront(const char* b, const char* e) {
    const bool ml = Multiline();
    const char* pos = b;
    size_t parsed = 0;
    size_t hits = 0;
    while (pos < e && !core.sink().stopped()) {
      const char* hit = session->searcher.Find(pos, e);
      if (hit == nullptr || hit >= e) {
        Skip(pos, e);
        return;
      }
      // Back up to the record's first line, then forward past its last.
      const char* rs = LineStartOf(pos, hit);
      while (
          ml && rs > pos &&
          !session->parser->IsRecordStart(TrimmedLine(rs, LineEndOf(rs, e)))) {
        rs = LineStartOf(pos, rs - 1);
      }
      const char* re = LineEndOf(hit, e);
      if (re < e) ++re;
      while (ml && re < e) {
        const char* le = LineEndOf(re, e);
        if (session->parser->IsRecordStart(TrimmedLine(re, le))) break;
        re = le < e ? le + 1 : e;
      }
      Skip(pos, rs);
      ParseRegion(rs, re);
      parsed += static_cast<size_t>(re - rs);
      pos = re;
      // Dense hits: the prefilter costs more than it saves. Parse the rest.
      if (++hits >= 64 && parsed > static_cast<size_t>(pos - b) / 3) {
        ParseRegion(pos, e);
        return;
      }
    }
  }

  // Bytes at the front that hold only complete records.
  size_t CompleteBytes(bool last) const {
    const char* b = data();
    const char* e = buf.data() + len;
    if (last) return size();
    // A format whose records cannot be told apart from a piece (CSV with
    // newlines in quotes) is parsed once, at the end.
    if (!session->caps.splittable) return 0;
    const char* from = buf.data() + std::max(scanned, start);
    const char* nl = internal::FindLastNewline(from, e);
    if (nl == nullptr) return 0;
    if (!Multiline()) return static_cast<size_t>(nl + 1 - b);
    // Walk complete lines backwards from the last one; the first that
    // starts a record ends the complete part. Lines fully before `from`
    // were checked by earlier calls.
    const char* line_end = nl;
    for (;;) {
      const char* prev = internal::FindLastNewline(b, line_end);
      const char* ls = prev == nullptr ? b : prev + 1;
      if (ls == b) return 0;  // The first line: its record is open.
      std::string_view text(ls, static_cast<size_t>(line_end - ls));
      if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
      if (session->parser->IsRecordStart(text)) {
        return static_cast<size_t>(ls - b);
      }
      if (prev < from) return 0;
      line_end = prev;
    }
  }

  bool Prepare(bool last) {
    if (prepared) return true;
    // Wait for a whole first line (CSV headers) or the end. An empty buffer
    // has no data pointer, and memchr must not get a null one.
    const char* nl =
        size() == 0
            ? nullptr
            : static_cast<const char*>(std::memchr(data(), '\n', size()));
    if (nl == nullptr && !last && size() < (size_t{64} << 10)) return false;
    prepared = true;
    // Only the BOM that encoding detection found. After UTF-16 has been
    // turned into UTF-8, a leading EF BB BF is the character U+FEFF of
    // the text (a second BOM), which a whole input keeps too.
    const size_t bom = std::min(utf8_bom, size());
    start += bom;
    buf_offset += bom;
    const std::string_view head(data(),
                                std::min<size_t>(size(), size_t{64} << 10));
    Result<size_t> skip =
        session->parser->BeginInput(head, session->spec, &input_state);
    if (!skip.ok()) {
      status = skip.status();
      return false;
    }
    const size_t h = std::min(*skip, size());
    line += session->ctx->count_byte(reinterpret_cast<const uint8_t*>(data()),
                                     h, '\n');
    start += h;
    buf_offset += h;
    thread_state = session->parser->NewThreadState();
    return true;
  }

  std::shared_ptr<const Session::Impl> session;
  internal::SinkCore core;
  Consumer consumer{this};
  std::shared_ptr<const InputInfo> info;
  std::vector<char> buf;
  size_t start = 0;         // First unparsed byte in buf.
  size_t len = 0;           // Bytes in buf.
  size_t scanned = 0;       // Bytes of buf already searched for record ends.
  uint64_t buf_offset = 0;  // Input offset of buf[start].
  uint64_t next = 0;        // Expected offset of the next piece.
  uint64_t line = 1;
  bool prepared = false;
  bool encoding_known = false;
  std::string first_bytes;  // Held until the encoding is known.
  std::optional<internal::Utf16Decoder> utf16;
  std::optional<internal::SingleByteDecoder> single_byte;
  size_t utf8_bom = 0;    // Bytes of a UTF-8 BOM at the front, not yet skipped.
  std::string utf8;       // The last piece, turned into UTF-8.
  bool done = false;      // Everything parsed.
  bool finished = false;  // Finish() returned the results.
  bool aborted = false;
  Status status;
  Action action = Action::kContinue;
  uint64_t delivered = 0;
  uint64_t tag_only = 0;  // Of delivered: kept only because a tag passed.
  internal::Counters counters;
  std::vector<RecordBatch> batches;
  std::unique_ptr<ParserState> input_state;
  std::unique_ptr<ParserState> thread_state;
};

Stream::Stream(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Stream::Stream(Stream&&) noexcept = default;
Stream& Stream::operator=(Stream&&) noexcept = default;
Stream::~Stream() = default;

Stream Session::OpenStream(InputInfo info) const {
  auto impl = std::make_unique<Stream::Impl>(impl_);
  impl->info = std::make_shared<InputInfo>(std::move(info));
  if (Status lic = license::CheckCachedLicense(impl_->ctx->license);
      !lic.ok()) {
    impl->status = lic;
    impl->action = Action::kStopAll;
  } else if (internal::RecordLimitReached(*impl_)) {
    // An explain session whose record_limit is used up reads nothing more.
    impl->status = Status(StatusCode::kCancelled);
    impl->action = Action::kSkipRestOfInput;
  }
  return Stream(std::move(impl));
}

uint64_t Stream::next_offset() const { return impl_->next; }
Status Stream::status() const { return impl_->status; }

Action Stream::Feed(ByteView data, uint64_t offset, bool last) {
  Impl& s = *impl_;
  if (s.done || s.finished || s.aborted || !s.status.ok()) {
    return Action::kSkipRestOfInput;
  }
  if (offset != s.next) {
    s.status = Status(StatusCode::kTruncated);
    return Action::kSkipRestOfInput;
  }
  if (s.action != Action::kContinue) {
    s.next += data.size();
    return s.action;
  }
  if (s.session->opts.cancel.cancelled()) {
    s.status = Status(StatusCode::kCancelled);
    return Action::kStopAll;
  }
  s.next += data.size();
  s.Take(data, last);
  if (s.Prepare(last)) {
    s.ParseFront(s.CompleteBytes(last));
    s.scanned = s.len;
  }
  if (last) s.Complete();
  return s.action;
}

Results Stream::Finish() {
  Impl& s = *impl_;
  Results results;
  s.Complete();
  s.finished = true;
  InputResult ir;
  ir.info = s.info != nullptr ? *s.info : InputInfo{};
  ir.bytes = s.next;
  ir.records_seen = s.counters.seen;
  ir.records_matched = s.delivered - s.tag_only;
  ir.records_tagged = s.tag_only;
  ir.malformed = s.counters.malformed;
  ir.bytes_skipped = s.counters.skipped_bytes;
  ir.status = s.aborted ? Status(StatusCode::kAborted) : s.status;
  ResultsAccess::inputs(results).push_back(std::move(ir));
  if (!s.aborted) {
    ResultsAccess::batches(results) = std::move(s.batches);
    s.batches.clear();
  }
  ResultsAccess::Seal(results);
  return results;
}

void Stream::Abort() {
  impl_->aborted = true;
  impl_->batches.clear();
}

}  // namespace fbmp
