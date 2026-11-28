// Author: Ioannis Brant-Ioannidis

// "csv": delimited records, read 64 bytes at a time (simdcsv's method).
//
// For each 64-byte block, three SIMD compares give bit masks of quotes,
// delimiters and newlines. A prefix XOR over the quote mask gives the bytes
// inside quotes; delimiters and newlines there are ignored. What is left
// are exactly the field and record boundaries, found without a branch per
// byte.

#include <algorithm>
#include <bit>
#include <cstring>
#include <string>
#include <vector>

#include "fbmp/lines.h"
#include "fbmp/parsers.h"
#include "fbmp/text_util.h"
#include "src/parsers/builtin.h"
#include "src/parsers/keymap.h"

namespace fbmp {

namespace {

using internal::Slot;

// Bit i of the result is the XOR of bits 0..i of x: 1 inside quotes.
inline uint64_t PrefixXor(uint64_t x) {
  x ^= x << 1;
  x ^= x << 2;
  x ^= x << 4;
  x ^= x << 8;
  x ^= x << 16;
  x ^= x << 32;
  return x;
}

struct Column {
  Slot slot = Slot::kNone;
  std::string name;  // Attribute key for kNone.
};

// One entry of CsvOptions::columns: "name=column".
struct Mapping {
  Slot slot = Slot::kNone;  // kTime for "ts=...".
  std::string name;         // Attribute key for kNone.
  bool by_index = false;
  size_t index = 0;    // by_index.
  std::string column;  // !by_index: the header name.
};

struct CsvInputState final : ParserState {
  std::vector<Column> columns;
};

class CsvParser final : public Parser {
 public:
  explicit CsvParser(const CsvOptions& o) : o_(o), keys_(o.keys) {}

  Status Init() {
    for (const std::string& m : o_.columns) {
      const size_t eq = m.find('=');
      if (eq == std::string::npos || eq == 0 || eq + 1 == m.size()) {
        return Status(StatusCode::kInvalidArgument);
      }
      Mapping map;
      map.name = m.substr(0, eq);
      map.slot = internal::IsTimeName(map.name) ? Slot::kTime : Slot::kNone;
      if (map.slot == Slot::kTime) has_time_mapping_ = true;
      const std::string col = m.substr(eq + 1);
      uint64_t index = 0;
      size_t used = 0;
      if (ParseUint64(col, &index, &used) && used == col.size()) {
        map.by_index = true;
        map.index = static_cast<size_t>(index);
      } else if (o_.header) {
        map.column = col;
      } else {
        return Status(StatusCode::kInvalidArgument);  // Names need a header.
      }
      mappings_.push_back(std::move(map));
    }
    return Status::Ok();
  }

  std::string_view name() const override { return "csv"; }
  ParserCaps caps() const override {
    ParserCaps c;
    c.splittable = !o_.quoted_newlines;
    return c;
  }

  Result<size_t> BeginInput(
      std::string_view head, const ParseSpec&,
      std::unique_ptr<ParserState>* state) const override {
    auto st = std::make_unique<CsvInputState>();
    size_t skip = 0;
    std::vector<std::string> names;
    if (o_.header) {
      // The header is the first record.
      const size_t nl = head.find('\n');
      std::string_view line = head.substr(0, nl);
      skip = nl == std::string_view::npos ? head.size() : nl + 1;
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      SplitHeader(line, &names);
    }
    const size_t n = std::max(names.size(), MaxIndex() + 1);
    st->columns.resize(n);
    for (size_t i = 0; i < n; ++i) {
      Column& c = st->columns[i];
      const std::string header =
          i < names.size() ? names[i] : "c" + std::to_string(i);
      c.name = header;
      if (!has_time_mapping_) c.slot = keys_.Find(header);
      for (const Mapping& m : mappings_) {
        if (m.by_index ? m.index != i : m.column != header) continue;
        c.slot = m.slot;
        if (m.slot == Slot::kNone) c.name = m.name;
      }
    }
    *state = std::move(st);
    return skip;
  }

  void ParseBlock(const Block& b, RecordSink& sink) const override {
    const auto* st = static_cast<const CsvInputState*>(b.input_state);
    const uint8_t quote = static_cast<uint8_t>(o_.quote);
    const uint8_t delim = static_cast<uint8_t>(o_.delimiter);
    const uint8_t* p0 = reinterpret_cast<const uint8_t*>(b.begin);
    const uint8_t* end = reinterpret_cast<const uint8_t*>(b.end);
    const size_t n = static_cast<size_t>(end - p0);

    uint64_t line = b.first_line;
    uint64_t record_line = line;
    size_t record_begin = 0;
    size_t field_begin = 0;
    size_t field = 0;
    uint64_t inside_carry = 0;
    bool started = false;

    auto begin_record = [&](size_t at) {
      record_begin = at;
      field_begin = at;
      field = 0;
      record_line = line;
      started = false;
    };
    auto end_field = [&](size_t at) {
      if (!started) {
        // Begin lazily, so blank lines make no record.
        sink.Begin(std::string_view(b.begin + record_begin, 0), record_line);
        started = true;
      }
      PutField(st, field, b.begin + field_begin, b.begin + at, b, sink);
      ++field;
      field_begin = at + 1;
    };
    auto end_record = [&](size_t at) {
      size_t e = at;
      if (e > record_begin && b.begin[e - 1] == '\r') --e;
      if (e == record_begin && field == 0) return;  // Blank line.
      end_field(e);
      sink.SetRaw(std::string_view(b.begin + record_begin, e - record_begin));
      sink.Commit();
      started = false;
    };
    // Never leave a begun record behind when stopping early.
    auto stop = [&] {
      if (started) sink.Discard();
    };

    begin_record(0);
    for (size_t base = 0; base < n; base += 64) {
      if (sink.stopped()) return stop();
      uint8_t tmp[64];
      const uint8_t* blk = p0 + base;
      const size_t left = n - base;
      uint64_t valid = ~uint64_t{0};
      if (left < 64) {
        std::memset(tmp, 0, sizeof(tmp));
        std::memcpy(tmp, blk, left);
        blk = tmp;
        valid = ~uint64_t{0} >> (64 - left);
      }
      const uint64_t q = lines_detail::EqMask64(blk, quote) & valid;
      const uint64_t d = lines_detail::EqMask64(blk, delim) & valid;
      const uint64_t nl = lines_detail::EqMask64(blk, '\n') & valid;
      uint64_t inside = PrefixXor(q) ^ inside_carry;
      // With quoted newlines, a newline inside quotes is data (it still
      // counts as a line). Without, every newline ends the record and the
      // quote state starts fresh after it.
      if (o_.quoted_newlines) {
        line += static_cast<uint64_t>(std::popcount(nl & inside));
      }
      uint64_t pending = valid;
      for (;;) {
        uint64_t cuts = d & ~inside;
        cuts |= o_.quoted_newlines ? (nl & ~inside) : nl;
        cuts &= pending;
        if (cuts == 0) break;
        const int bit = std::countr_zero(cuts);
        const uint64_t above = bit == 63 ? 0 : ~uint64_t{0} << (bit + 1);
        pending &= above;
        const size_t at = base + static_cast<size_t>(bit);
        if (b.begin[at] == '\n') {
          if (!o_.quoted_newlines && ((inside >> bit) & 1) != 0) {
            inside ^= above;  // Close an unbalanced quote at the line end.
          }
          end_record(at);
          ++line;
          begin_record(at + 1);
          if (sink.stopped()) return;
        } else {
          end_field(at);
        }
      }
      inside_carry = static_cast<uint64_t>(static_cast<int64_t>(inside) >> 63);
    }
    if (record_begin < n) end_record(n);
  }

 private:
  size_t MaxIndex() const {
    size_t m = 0;
    for (const Mapping& map : mappings_) {
      if (map.by_index) m = std::max(m, map.index);
    }
    return m;
  }

  void SplitHeader(std::string_view line, std::vector<std::string>* out) const {
    std::string cur;
    bool in_quotes = false;
    for (size_t i = 0; i < line.size(); ++i) {
      const char c = line[i];
      if (c == o_.quote) {
        if (in_quotes && i + 1 < line.size() && line[i + 1] == o_.quote) {
          cur.push_back(c);
          ++i;
        } else {
          in_quotes = !in_quotes;
        }
      } else if (c == o_.delimiter && !in_quotes) {
        out->push_back(std::move(cur));
        cur.clear();
      } else {
        cur.push_back(c);
      }
    }
    out->push_back(std::move(cur));
  }

  void PutField(const CsvInputState* st, size_t index, const char* fb,
                const char* fe, const Block& b, RecordSink& sink) const {
    std::string_view v(fb, static_cast<size_t>(fe - fb));
    bool owned = false;
    std::string unq;
    if (!v.empty() && v.front() == o_.quote) {
      v.remove_prefix(1);
      if (!v.empty() && v.back() == o_.quote) v.remove_suffix(1);
      const char dq[2] = {o_.quote, o_.quote};
      if (v.find(std::string_view(dq, 2)) != std::string_view::npos) {
        for (size_t i = 0; i < v.size(); ++i) {
          unq.push_back(v[i]);
          if (v[i] == o_.quote && i + 1 < v.size() && v[i + 1] == o_.quote) ++i;
        }
        owned = true;
      }
    }
    const std::string_view value = owned ? std::string_view(unq) : v;
    const Column* col = st != nullptr && index < st->columns.size()
                            ? &st->columns[index]
                            : nullptr;
    const Slot slot = col != nullptr ? col->slot : Slot::kNone;
    switch (slot) {
      case Slot::kTime: {
        ParsedTime t;
        if (sink.wants_time() &&
            ParseTime(value, o_.time_format, b.spec->default_year, &t)) {
          sink.SetTime(t.ns, t.flags);
        }
        return;
      }
      case Slot::kNone: {
        if (!sink.wants_attributes()) return;
        if (col != nullptr) {
          sink.AddAttributeFixedKey(col->name, value, owned);
        } else {
          // A column the header did not have: a key made per record.
          sink.AddAttributeOwned("c" + std::to_string(index), true, value,
                                 owned);
        }
        return;
      }
    }
  }

  CsvOptions o_;
  internal::KeyMap keys_;
  std::vector<Mapping> mappings_;
  bool has_time_mapping_ = false;
};

}  // namespace

Result<std::unique_ptr<Parser>> MakeCsvParser(const CsvOptions& o) {
  auto p = std::make_unique<CsvParser>(o);
  Status st = p->Init();
  if (!st.ok()) return st;
  return std::unique_ptr<Parser>(std::move(p));
}

namespace internal {

Result<std::unique_ptr<Parser>> CreateCsvParser(const ParserConfig& c) {
  CsvOptions o;
  const std::string_view d = ConfigValue(c, "delimiter");
  if (d == "tab" || d == "\\t") {
    o.delimiter = '\t';
  } else if (d.size() == 1) {
    o.delimiter = d[0];
  } else if (!d.empty()) {
    return Status(StatusCode::kInvalidArgument);
  }
  const std::string_view q = ConfigValue(c, "quote");
  if (q.size() == 1) {
    o.quote = q[0];
  } else if (!q.empty()) {
    return Status(StatusCode::kInvalidArgument);
  }
  o.header = ConfigBool(c, "header", true);
  o.quoted_newlines = ConfigBool(c, "quoted_newlines", false);
  o.columns = SplitList(ConfigValue(c, "columns"));
  ApplyKeyConfig(c, &o.keys);
  return MakeCsvParser(o);
}

}  // namespace internal

}  // namespace fbmp
