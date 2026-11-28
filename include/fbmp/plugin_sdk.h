// Author: Ioannis Brant-Ioannidis

// The C++ SDK for parser plugins: write a parser in its own .dll / .dylib /
// .so with the same LineParser<Impl> style as fbmp/parser.h.
//
// This header is all a plugin needs. It is header-only and sits on top of
// the C ABI in fbmp/plugin.h, so no C++ type crosses into the fbmp library:
// the plugin may use another compiler, C++ standard library or C runtime,
// and it links to nothing from fbmp.
//
//   #include "fbmp/plugin_sdk.h"
//
//   class ColonParser final : public fbmp::plugin::LineParser<ColonParser> {
//    public:
//     fbmp::plugin::ParserCaps caps() const override { return {.multiline =
//     true}; } bool IsStart(std::string_view line) const { return line[0] != '
//     '; } bool ParseRecord(const fbmp::RecordText& r, const
//     fbmp::plugin::Block&,
//                      fbmp::plugin::RecordSink& sink) const {
//       const size_t colon = r.first_line.find(": ");
//       if (colon == std::string_view::npos) return false;  // malformed
//       sink.AddAttribute(r.first_line.substr(0, colon),
//                         r.first_line.substr(colon + 2));
//       return true;
//     }
//   };
//
//   FBMP_PLUGIN(FBMP_PLUGIN_PARSER("colon", ColonParser))
//
// Moving a parser between the library and a plugin means changing the
// include and the base class namespace (fbmp:: vs fbmp::plugin::); the
// methods keep their names and meaning. Differences:
//   - The parser's name is the one given to FBMP_PLUGIN_PARSER.
//   - BeginInput() returns an fbmp_status and sets *skip.
//   - Settings come as a Config. A parser class gets them through, in this
//     order of preference: `static std::unique_ptr<T> Create(const Config&)`
//     (nullptr: invalid settings), a constructor taking `const Config&`, or
//     its default constructor.
//   - A C++ exception thrown from a callback is caught at the boundary:
//     BeginInput() then fails with FBMP_ABORTED, ParseBlock() stops the
//     block, and creating the parser fails with FBMP_INVALID_ARGUMENT.

#ifndef FBMP_INCLUDE_FBMP_PLUGIN_SDK_H_
#define FBMP_INCLUDE_FBMP_PLUGIN_SDK_H_

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <new>
#include <string_view>
#include <type_traits>

#include "fbmp/lines.h"
#include "fbmp/plugin.h"

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#define FBMP_SDK_TRY try
#define FBMP_SDK_CATCH(...) \
  catch (...) {             \
    __VA_ARGS__;            \
  }
#else
#define FBMP_SDK_TRY
#define FBMP_SDK_CATCH(...)
#endif

namespace fbmp::plugin {

// The host functions, set when the plugin is loaded. A parser class
// registered from the same process instead (fbmp_register_parser() with
// Vtable<T>()) sets it first: HostSlot() = fbmp_plugin_host().
inline const fbmp_host_api*& HostSlot() {
  static const fbmp_host_api* host = nullptr;
  return host;
}
inline const fbmp_host_api* Host() { return HostSlot(); }

// fbmp::ParserCaps.
struct ParserCaps {
  bool multiline = false;
  bool splittable = true;
  bool raw_field_text = true;
};

// fbmp::ParseSpec.
struct ParseSpec {
  explicit ParseSpec(const fbmp_parse_spec* s) : c(s) {}
  uint32_t fields() const { return c->fields; }
  bool multiline() const { return c->multiline != 0; }
  size_t max_record_bytes() const {
    return static_cast<size_t>(c->max_record_bytes);
  }
  int default_year() const { return c->default_year; }
  bool wants_time() const { return (c->fields & FBMP_WANT_TIMESTAMP) != 0; }
  bool wants_attributes() const {
    return (c->fields & FBMP_WANT_ATTRIBUTES) != 0;
  }
  const fbmp_parse_spec* c;
};

// fbmp::ParserState: per-thread or per-input scratch of the parser.
class ParserState {
 public:
  virtual ~ParserState() = default;
};

// fbmp::Block.
struct Block {
  const char* begin = nullptr;
  const char* end = nullptr;
  const char* readable_end = nullptr;
  uint64_t first_line = 1;
  ParseSpec spec;
  ParserState* thread_state = nullptr;
  ParserState* input_state = nullptr;
  std::string_view text() const {
    return {begin, static_cast<size_t>(end - begin)};
  }
};

// fbmp::RecordSink, through the host's function table.
class RecordSink {
 public:
  RecordSink(const fbmp_sink_api* api, fbmp_sink* sink, const ParseSpec& spec)
      : api_(api),
        sink_(sink),
        spec_(spec),
        wants_time_(spec.wants_time()),
        wants_attributes_(spec.wants_attributes()) {}

  bool wants_time() const { return wants_time_; }
  bool wants_attributes() const { return wants_attributes_; }
  const ParseSpec& spec() const { return spec_; }

  void Begin(std::string_view raw, uint64_t line) {
    api_->begin(sink_, raw.data(), raw.size(), line);
  }
  void SetRaw(std::string_view raw) {
    api_->set_raw(sink_, raw.data(), raw.size());
  }
  void SetTime(int64_t ns, uint16_t flags) { api_->set_time(sink_, ns, flags); }
  void AddAttribute(std::string_view key, std::string_view value) {
    api_->add_attribute(sink_, key.data(), key.size(), value.data(),
                        value.size());
  }
  void AddAttributeOwned(std::string_view key, bool copy_key,
                         std::string_view value, bool copy_value) {
    api_->add_attribute_owned(sink_, key.data(), key.size(), copy_key ? 1 : 0,
                              value.data(), value.size(), copy_value ? 1 : 0);
  }
  void AddAttributeFixedKey(std::string_view key, std::string_view value,
                            bool copy_value) {
    api_->add_attribute_fixed_key(sink_, key.data(), key.size(), value.data(),
                                  value.size(), copy_value ? 1 : 0);
  }
  // `pairs` key/value pairs inside the block, in one call.
  void AddAttributes(const fbmp_str* kv, size_t pairs) {
    api_->add_attributes(sink_, kv, pairs);
  }
  void MarkTruncated() { api_->mark_truncated(sink_); }
  void Commit() { api_->commit(sink_); }
  void CommitMalformed() { api_->commit_malformed(sink_); }
  void Discard() { api_->discard(sink_); }
  bool stopped() const { return api_->stopped(sink_) != 0; }

 private:
  const fbmp_sink_api* api_;
  fbmp_sink* sink_;
  const ParseSpec& spec_;
  bool wants_time_;
  bool wants_attributes_;
};

// A parser's settings (key/value pairs, the same as fbmp::ParserConfig).
class Config {
 public:
  Config(const fbmp_str* kv, size_t pairs) : kv_(kv), pairs_(pairs) {}
  size_t size() const { return pairs_; }
  std::string_view key(size_t i) const { return S(kv_[2 * i]); }
  std::string_view value(size_t i) const { return S(kv_[2 * i + 1]); }
  // The value of `key`, or `fallback`.
  std::string_view Get(std::string_view key,
                       std::string_view fallback = {}) const {
    for (size_t i = 0; i < pairs_; ++i) {
      if (this->key(i) == key) return value(i);
    }
    return fallback;
  }

 private:
  static std::string_view S(const fbmp_str& s) {
    return s.data == nullptr ? std::string_view()
                             : std::string_view(s.data, s.size);
  }
  const fbmp_str* kv_;
  size_t pairs_;
};

// A timestamp, as fbmp::ParsedTime.
struct ParsedTime {
  int64_t ns = 0;
  uint16_t flags = 0;
  size_t consumed = 0;
};

// fbmp::ParseTime, run by the host.
inline bool ParseTime(std::string_view text, fbmp_time_format format,
                      int default_year, ParsedTime* out) {
  const fbmp_host_api* h = Host();
  if (h == nullptr) return false;
  ParsedTime t;
  if (h->parse_time(text.data(), text.size(), format, default_year, &t.ns,
                    &t.flags, &t.consumed) == 0) {
    return false;
  }
  *out = t;
  return true;
}

// fbmp::ParseUint64, run by the host.
inline bool ParseUint64(std::string_view text, uint64_t* out,
                        size_t* consumed) {
  const fbmp_host_api* h = Host();
  return h != nullptr &&
         h->parse_uint64(text.data(), text.size(), out, consumed) != 0;
}

// fbmp::Parser. Immutable once made: called from many threads at once.
class Parser {
 public:
  virtual ~Parser() = default;
  virtual ParserCaps caps() const { return {}; }
  virtual fbmp_status BeginInput(std::string_view head, const ParseSpec& spec,
                                 std::unique_ptr<ParserState>* state,
                                 size_t* skip) const {
    (void)head;
    (void)spec;
    (void)state;
    *skip = 0;
    return FBMP_OK;
  }
  virtual std::unique_ptr<ParserState> NewThreadState() const {
    return nullptr;
  }
  virtual bool IsRecordStart(std::string_view line) const {
    (void)line;
    return true;
  }
  virtual void ParseBlock(const Block& block, RecordSink& sink) const = 0;
};

// fbmp::Parsed.
enum class Parsed : uint8_t { kOk, kMalformed, kSkip };

// fbmp::LineParser: write ParseRecord() for one record (and IsStart() for
// multi-line formats); the line loop is generated around it.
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
    const bool multiline = block.spec.multiline() && self.caps().multiline;
    ForEachRecord(
        block.begin, block.end, block.first_line, multiline,
        block.spec.max_record_bytes(),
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
  }
};

namespace detail {

inline const Parser* P(const void* self) {
  return static_cast<const Parser*>(self);
}

template <typename T>
fbmp_status Create(void* user, const fbmp_str* kv, size_t pairs, void** self) {
  (void)user;
  static_assert(std::is_base_of_v<Parser, T>,
                "a plugin parser derives from fbmp::plugin::Parser");
  FBMP_SDK_TRY {
    const Config config(kv, pairs);
    Parser* p = nullptr;
    if constexpr (requires { T::Create(config); }) {
      std::unique_ptr<T> made = T::Create(config);
      if (made == nullptr) return FBMP_INVALID_ARGUMENT;
      p = made.release();
    } else if constexpr (std::is_constructible_v<T, const Config&>) {
      p = new (std::nothrow) T(config);
    } else {
      p = new (std::nothrow) T();
    }
    if (p == nullptr) return FBMP_OUT_OF_MEMORY;
    *self = p;
    return FBMP_OK;
  }
  FBMP_SDK_CATCH(return FBMP_INVALID_ARGUMENT)
}

inline void Destroy(void* self) { delete static_cast<Parser*>(self); }

inline void Caps(const void* self, fbmp_parser_caps* c) {
  const ParserCaps caps = P(self)->caps();
  c->multiline = caps.multiline ? 1 : 0;
  c->splittable = caps.splittable ? 1 : 0;
  c->raw_field_text = caps.raw_field_text ? 1 : 0;
}

inline fbmp_status BeginInput(const void* self, const char* head, size_t size,
                              const fbmp_parse_spec* spec, void** state,
                              size_t* skip) {
  FBMP_SDK_TRY {
    std::unique_ptr<ParserState> st;
    const fbmp_status r = P(self)->BeginInput(std::string_view(head, size),
                                              ParseSpec(spec), &st, skip);
    *state = st.release();
    return r;
  }
  FBMP_SDK_CATCH(return FBMP_ABORTED)
}

inline void* NewThreadState(const void* self) {
  FBMP_SDK_TRY { return P(self)->NewThreadState().release(); }
  FBMP_SDK_CATCH(return nullptr)
}

inline void DestroyState(const void* self, void* state) {
  (void)self;
  delete static_cast<ParserState*>(state);
}

inline int IsRecordStart(const void* self, const char* line, size_t size) {
  return P(self)->IsRecordStart(std::string_view(line, size)) ? 1 : 0;
}

inline void ParseBlock(const void* self, const fbmp_block* b,
                       const fbmp_sink_api* api, fbmp_sink* sink) {
  FBMP_SDK_TRY {
    const Block block{b->begin,
                      b->end,
                      b->readable_end,
                      b->first_line,
                      ParseSpec(b->spec),
                      static_cast<ParserState*>(b->thread_state),
                      static_cast<ParserState*>(b->input_state)};
    RecordSink s(api, sink, block.spec);
    P(self)->ParseBlock(block, s);
  }
  FBMP_SDK_CATCH()
}

}  // namespace detail

// The C function table for parser class T.
template <typename T>
fbmp_parser_vtable Vtable() {
  fbmp_parser_vtable vt{};
  vt.struct_size = sizeof(vt);
  vt.create = &detail::Create<T>;
  vt.parse_block = &detail::ParseBlock;
  vt.destroy = &detail::Destroy;
  vt.caps = &detail::Caps;
  vt.begin_input = &detail::BeginInput;
  vt.new_thread_state = &detail::NewThreadState;
  vt.destroy_state = &detail::DestroyState;
  vt.is_record_start = &detail::IsRecordStart;
  return vt;
}

// One parser of a plugin: FBMP_PLUGIN_PARSER(name, Type).
struct ParserEntry {
  const char* name;
  fbmp_parser_vtable (*vtable)();
};

namespace detail {

inline fbmp_status Init(const fbmp_host_api* host, fbmp_registrar* registrar,
                        std::initializer_list<ParserEntry> parsers) {
  if (host == nullptr || host->abi_version != FBMP_PLUGIN_ABI_VERSION ||
      host->struct_size < sizeof(fbmp_host_api)) {
    return FBMP_UNSUPPORTED;
  }
  HostSlot() = host;
  for (const ParserEntry& p : parsers) {
    const fbmp_parser_vtable vt = p.vtable();
    const fbmp_status st =
        host->register_parser(registrar, p.name, &vt, nullptr);
    if (st != FBMP_OK) return st;
  }
  return FBMP_OK;
}

}  // namespace detail

}  // namespace fbmp::plugin

#define FBMP_PLUGIN_PARSER(name, Type) \
  ::fbmp::plugin::ParserEntry { (name), &::fbmp::plugin::Vtable<Type> }

// Defines the plugin's exported functions and registers its parsers.
// Use once per plugin, at global scope.
#define FBMP_PLUGIN(...)                                                 \
  extern "C" FBMP_PLUGIN_EXPORT uint32_t fbmp_plugin_abi_version(void) { \
    return FBMP_PLUGIN_ABI_VERSION;                                      \
  }                                                                      \
  extern "C" FBMP_PLUGIN_EXPORT fbmp_status fbmp_plugin_init(            \
      const fbmp_host_api* host, fbmp_registrar* registrar) {            \
    return ::fbmp::plugin::detail::Init(host, registrar, {__VA_ARGS__}); \
  }

#endif  // FBMP_INCLUDE_FBMP_PLUGIN_SDK_H_
