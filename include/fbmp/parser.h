// Author: Ioannis Brant-Ioannidis

// The parser contract: how to add a log format to fbmp.
//
// A Parser turns blocks of input bytes into records. The engine does the
// rest: reading files, cutting big inputs into slices for the threads, the
// SIMD prefilter, filtering, batching and ordering.
//
// A Parser is immutable once built, so one instance serves every thread and
// every request at the same time. Settings (a pattern, key names) are given
// when it is built. Per-thread or per-input scratch state goes into a
// ParserState that the engine creates and keeps for the parser.
//
// The easy way to write one is LineParser<Impl>: write ParseRecord() for one
// record, and the per-line loop is generated around it with no virtual call
// per line:
//
//   class MyParser : public fbmp::LineParser<MyParser> {
//    public:
//     std::string_view name() const override { return "my"; }
//     bool ParseRecord(const fbmp::RecordText& r, const fbmp::Block& b,
//                      fbmp::RecordSink& sink) const {
//       if (sink.wants_attributes()) {
//         sink.AddAttributeFixedKey("message", r.first_line, false);
//       }
//       return true;  // false: the line is malformed
//     }
//   };
//   FBMP_REGISTER_PARSER("my", [](const fbmp::ParserConfig&)
//       -> fbmp::Result<std::unique_ptr<fbmp::Parser>> {
//     return std::unique_ptr<fbmp::Parser>(new MyParser);
//   });
//
// The parser decides which attributes a record gets and what their keys
// are. Document them, so clients know what to look up and filter on.
//
// This C++ contract is for parsers built together with fbmp (in this
// repository, or in an application that links fbmp with the same compiler).
// A parser in its own plugin file (.dll / .dylib / .so) uses the C ABI in
// fbmp/plugin.h instead, most easily through fbmp/plugin_sdk.h, and is
// loaded with Registry::LoadPlugin(). See docs/features/custom-parsers.md.

#ifndef FBMP_INCLUDE_FBMP_PARSER_H_
#define FBMP_INCLUDE_FBMP_PARSER_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "fbmp/export.h"
#include "fbmp/lines.h"
#include "fbmp/plugin.h"
#include "fbmp/record.h"
#include "fbmp/status.h"

namespace fbmp {

// What the engine needs to know about a parser.
struct ParserCaps {
  // Lines for which IsRecordStart() is false belong to the record before
  // them. Only used when ParseSpec::multiline is on.
  bool multiline = false;
  // A big input may be cut into slices at record starts and parsed by
  // several threads. False for formats where a newline can be inside a
  // record without a way to tell (CSV with quoted newlines).
  bool splittable = true;
  // Attribute values are copied from the record bytes as they are (no
  // escapes undone, nothing computed), so a value literal must also be in
  // the raw record. This lets attribute predicates feed the SIMD
  // prefilter. False for JSON.
  bool raw_field_text = true;
};

// What the engine asks of the parser for this request.
struct ParseSpec {
  FieldMask fields = kWantAll;  // Projection.
  bool multiline = true;        // Use multi-line records, if the parser can.
  size_t max_record_bytes = size_t{16} << 20;
  int default_year = 1970;  // For formats without a year.
  bool wants_time() const { return (fields & kWantTimestamp) != 0; }
  bool wants_attributes() const { return (fields & kWantAttributes) != 0; }
};

// Scratch state the engine keeps for a parser: one per thread
// (Parser::NewThreadState) and one per input (Parser::BeginInput).
class ParserState {
 public:
  virtual ~ParserState() = default;
};

// A block of whole records handed to Parser::ParseBlock().
struct Block {
  const char* begin = nullptr;
  const char* end = nullptr;
  // Bytes in [end, readable_end) may be read but are not part of the block:
  // fast paths can load past `end` (simdjson needs 64 such bytes).
  const char* readable_end = nullptr;
  uint64_t first_line = 1;  // Line number of the first line (see note).
  const ParseSpec* spec = nullptr;
  ParserState* thread_state = nullptr;
  ParserState* input_state = nullptr;
  // Optional: if non-null and the parser walks the whole block without
  // stopping early, it may store the number of '\n' bytes in [begin, end)
  // here so the engine can skip a second pass to count lines.
  uint64_t* newlines_out = nullptr;
  // Line numbers given to RecordSink::Begin() are counted from first_line;
  // the engine turns them into line numbers in the input.
  std::string_view text() const {
    return {begin, static_cast<size_t>(end - begin)};
  }
};

namespace internal {
class SinkCore;
}

// Where a parser writes records. Begin() a record, set its timestamp and
// add its attributes, then Commit() it: the filter decides whether it is
// kept. Text given to AddAttribute() must lie inside the current block;
// text the parser made itself (unescaped strings, fixed key names) goes
// through AddAttributeOwned(), which copies it.
class FBMP_API RecordSink {
 public:
  explicit RecordSink(internal::SinkCore* core);

  FBMP_INLINE bool wants_time() const { return spec_->wants_time(); }
  FBMP_INLINE bool wants_attributes() const {
    return spec_->wants_attributes();
  }
  const ParseSpec& spec() const { return *spec_; }

  // Starts a record whose bytes are `raw` (inside the block).
  void Begin(std::string_view raw, uint64_t line);
  // Sets the record's bytes when they were not known at Begin() (the
  // record must start where Begin()'s `raw` started).
  void SetRaw(std::string_view raw);

  FBMP_INLINE void SetTime(int64_t ns, uint16_t flags) {
    ts_[row_] = ns;
    tf_[row_] = static_cast<uint16_t>(flags | kTimePresent);
  }
  FBMP_INLINE void AddAttribute(std::string_view key, std::string_view value) {
    attrs_->push_back(Attribute{Ref(key), Ref(value)});
    ++attr_count_[row_];
  }
  void AddAttributeOwned(std::string_view key, bool copy_key,
                         std::string_view value, bool copy_value);
  // For a key the parser chooses: a string literal or a name the parser
  // (or its ParserState) holds, unchanged while it parses. The key is
  // copied once per batch instead of once per record. `value` follows the
  // same rules as AddAttributeOwned().
  void AddAttributeFixedKey(std::string_view key, std::string_view value,
                            bool copy_value);

  // Marks the record as cut at Limits::max_record_bytes.
  void MarkTruncated();
  // Ends the record; the filter decides whether it is kept.
  void Commit();
  // Ends a record the parser could not read. It is counted, and kept (raw
  // text and position only) if the request asks for malformed lines.
  void CommitMalformed();
  // Drops the record (for example a CSV header line).
  void Discard();

  // True when the parser should stop: a limit was hit, the request was
  // cancelled, or a callback asked to stop.
  FBMP_INLINE bool stopped() const {
    return local_stop_ || (stop_flag_ != nullptr &&
                           stop_flag_->load(std::memory_order_relaxed));
  }

 private:
  Span Ref(std::string_view text) const {
    if (text.empty()) return Span{};
    return Span{static_cast<uint32_t>(text.data() - base_),
                static_cast<uint32_t>(text.size())};
  }
  Span Own(std::string_view text);

  internal::SinkCore* core_;
  const ParseSpec* spec_;
  const char* base_;
  // Columns of the batch being filled (owned by the engine; sized for a
  // full batch, so a record is written by index without any bounds work).
  size_t row_ = 0;
  bool local_stop_ = false;
  const std::atomic<bool>* stop_flag_ = nullptr;
  int64_t* ts_;
  uint16_t* tf_;
  std::vector<Attribute>* attrs_;
  uint32_t* attr_count_;

  friend class internal::SinkCore;
};

class FBMP_API Parser {
 public:
  virtual ~Parser() = default;

  virtual std::string_view name() const = 0;
  virtual ParserCaps caps() const { return {}; }

  // Called once per input with its first bytes (up to 64 KB). May build a
  // per-input state (a CSV header's column map). Returns how many bytes to
  // skip before the first record (the header), or an error.
  virtual Result<size_t> BeginInput(std::string_view head,
                                    const ParseSpec& spec,
                                    std::unique_ptr<ParserState>* state) const {
    (void)head;
    (void)spec;
    (void)state;
    return size_t{0};
  }

  // Scratch state for one thread, made once per thread per request.
  virtual std::unique_ptr<ParserState> NewThreadState() const {
    return nullptr;
  }

  // True if `line` (without '\r\n') starts a record. Only used for
  // multi-line parsers. Must be cheap: it runs on every line.
  virtual bool IsRecordStart(std::string_view line) const {
    (void)line;
    return true;
  }

  // Parses every record of the block into `sink`. One call covers many
  // records, so the virtual call is paid once per block, not per line.
  virtual void ParseBlock(const Block& block, RecordSink& sink) const = 0;

  // Text every record whose attribute `attr` equals `value` must contain,
  // longer than `value` itself: the value with the literal text the format
  // always puts around it (a pattern's "<T>" and "</T>"). The SIMD prefilter
  // then skips records without it before they are parsed. "" when unknown.
  virtual std::string RequiredContext(std::string_view attr,
                                      std::string_view value) const {
    (void)attr;
    (void)value;
    return {};
  }
};

// What LineParser::ParseRecord found.
enum class Parsed : uint8_t {
  kOk,         // A record: it is committed (the filter decides).
  kMalformed,  // Not readable: counted, kept only if asked for.
  kSkip,       // Not a record (a blank line): dropped silently.
};

// Helper base: a parser that reads one record (a line, plus continuation
// lines when multi-line) at a time. Impl provides
//   bool ParseRecord(const RecordText&, const Block&, RecordSink&) const;
// (true: kOk, false: kMalformed), or the same returning Parsed, and, for
// multi-line formats, `bool IsStart(std::string_view line) const`.
template <typename Impl>
class LineParser : public Parser {
 public:
  bool IsStart(std::string_view line) const {
    (void)line;
    return true;
  }

  bool IsRecordStart(std::string_view line) const final {
    return static_cast<const Impl&>(*this).IsStart(line);
  }

  void ParseBlock(const Block& block, RecordSink& sink) const final {
    const Impl& self = static_cast<const Impl&>(*this);
    const bool multiline = block.spec->multiline && self.caps().multiline;
    const uint64_t lines = ForEachRecord(
        block.begin, block.end, block.first_line, multiline,
        block.spec->max_record_bytes,
        [&self](std::string_view line) { return self.IsStart(line); },
        [&](const RecordText& r) {
          sink.Begin(r.raw, r.line);
          const auto result = self.ParseRecord(r, block, sink);
          Parsed parsed;
          if constexpr (std::is_same_v<decltype(result), const bool>) {
            parsed = result ? Parsed::kOk : Parsed::kMalformed;
          } else {
            parsed = result;
          }
          if (parsed == Parsed::kOk) {
            if (r.truncated) sink.MarkTruncated();
            sink.Commit();
          } else if (parsed == Parsed::kMalformed) {
            sink.CommitMalformed();
          } else {
            sink.Discard();
          }
          return !sink.stopped();
        });
    if (block.newlines_out != nullptr && !sink.stopped()) {
      const bool no_trailing_nl =
          lines > 0 && block.end > block.begin && block.end[-1] != '\n';
      *block.newlines_out = no_trailing_nl ? (lines - 1) : lines;
    }
  }
};

// Settings for a parser made by name: key/value pairs, the same for the
// C++ registry and the C API.
using ParserConfig = std::vector<std::pair<std::string, std::string>>;

// The value of `key` in `config`, or `fallback`.
FBMP_API std::string_view ConfigValue(const ParserConfig& config,
                                      std::string_view key,
                                      std::string_view fallback = {});

using ParserFactory = Result<std::unique_ptr<Parser>> (*)(const ParserConfig&);

// Makes parsers of one type from their settings. Register one with a
// Registry to make the type available by name. Create() may be called from
// many threads at once.
class FBMP_API ParserProvider {
 public:
  virtual ~ParserProvider() = default;
  virtual Result<std::unique_ptr<Parser>> Create(
      const ParserConfig& config) const = 0;
};

// A plugin file loaded into a Registry, and the parser names it added.
struct PluginInfo {
  std::string path;
  std::vector<std::string> parsers;
};

// Parsers by name. The global registry holds the built-in parsers:
// "lines", "pattern", "jsonl", "syslog", "logfmt", "csv", plus any compiled
// in with the CMake option FBMP_EXTRA_PARSERS. A Session uses the global
// registry unless SessionSpec::registry names another one.
class FBMP_API Registry {
 public:
  enum class Builtins : uint8_t {
    kInclude,  // Start with the built-in parsers.
    kExclude,  // Start empty.
  };

  static Registry& Global();

  explicit Registry(Builtins builtins = Builtins::kInclude);
  ~Registry();
  Registry(const Registry&) = delete;
  Registry& operator=(const Registry&) = delete;

  // Adds a parser type. kInvalidArgument if the name is empty or taken.
  Status Register(std::string_view name, ParserFactory factory);
  Status Register(std::string_view name,
                  std::shared_ptr<const ParserProvider> provider);
  // Adds a parser type written against the C ABI (fbmp/plugin.h), from the
  // same process: C, C#, Python, ... The vtable is copied.
  Status Register(std::string_view name, const fbmp_parser_vtable& vtable,
                  void* user);
  // Removes a parser type. Parsers already made from it keep working.
  // kNotFound if there is none.
  Status Unregister(std::string_view name);

  bool Contains(std::string_view name) const;
  Result<std::unique_ptr<Parser>> Create(std::string_view name,
                                         const ParserConfig& config = {}) const;
  std::vector<std::string> Names() const;

  // Loads a plugin file (UTF-8 path) and registers its parsers. All or
  // nothing: if the plugin fails or a name is taken, nothing is added.
  //   kIo: the file could not be loaded (detail: the OS error number);
  //   kNotFound: it does not export fbmp_plugin_init;
  //   kUnsupported: it was built for another FBMP_PLUGIN_ABI_VERSION;
  //   kInvalidArgument: a name is taken or a vtable is incomplete;
  //   or the status its fbmp_plugin_init returned.
  // The file stays loaded while any parser made from it lives.
  Result<PluginInfo> LoadPlugin(std::string_view path);
  // Loads every plugin file in a folder, in name order: names that start
  // with "fbmp_" and end in ".dll" (Windows), ".dylib" or ".so" (macOS) or
  // ".so" (others). All or nothing, like LoadPlugin().
  Result<std::vector<PluginInfo>> LoadPluginDir(std::string_view dir);
  // Removes the plugin's parser types (see Unregister()).
  Status UnloadPlugin(const PluginInfo& plugin);

 private:
  using Entry = std::pair<std::string, std::shared_ptr<const ParserProvider>>;
  // Adds every entry, or none if a name is empty or taken.
  Status RegisterAll(std::vector<Entry> entries);

  struct Impl;
  std::unique_ptr<Impl> impl_;
};

#define FBMP_CONCAT_INNER(a, b) a##b
#define FBMP_CONCAT(a, b) FBMP_CONCAT_INNER(a, b)
// Registers a factory at program start (in the client's own code).
#define FBMP_REGISTER_PARSER(name, factory)                   \
  static const bool FBMP_CONCAT(fbmp_registered_, __LINE__) = \
      ::fbmp::Registry::Global().Register((name), (factory)).ok()

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_PARSER_H_
