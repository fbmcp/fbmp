// Author: Ioannis Brant-Ioannidis

// CParser: a Parser whose work is done by C callbacks (fbmp/plugin.h).

#include "src/plugin/c_parser.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace fbmp::internal {

namespace {

// ---------------------------------------------------------------------------
// The sink: C calls forwarded to RecordSink.
// ---------------------------------------------------------------------------

RecordSink& S(fbmp_sink* sink) { return *reinterpret_cast<RecordSink*>(sink); }

std::string_view V(const char* data, size_t size) { return {data, size}; }

const fbmp_sink_api kSinkApi = {
    sizeof(fbmp_sink_api),
    /*begin=*/
    [](fbmp_sink* s, const char* raw, size_t n, uint64_t line) {
      S(s).Begin(V(raw, n), line);
    },
    /*set_raw=*/
    [](fbmp_sink* s, const char* raw, size_t n) { S(s).SetRaw(V(raw, n)); },
    /*set_time=*/
    [](fbmp_sink* s, int64_t ns, uint16_t flags) { S(s).SetTime(ns, flags); },
    /*add_attribute=*/
    [](fbmp_sink* s, const char* k, size_t kn, const char* v, size_t vn) {
      S(s).AddAttribute(V(k, kn), V(v, vn));
    },
    /*add_attribute_owned=*/
    [](fbmp_sink* s, const char* k, size_t kn, int copy_key, const char* v,
       size_t vn, int copy_value) {
      S(s).AddAttributeOwned(V(k, kn), copy_key != 0, V(v, vn),
                             copy_value != 0);
    },
    /*add_attribute_fixed_key=*/
    [](fbmp_sink* s, const char* k, size_t kn, const char* v, size_t vn,
       int copy_value) {
      S(s).AddAttributeFixedKey(V(k, kn), V(v, vn), copy_value != 0);
    },
    /*add_attributes=*/
    [](fbmp_sink* s, const fbmp_str* kv, size_t pairs) {
      RecordSink& sink = S(s);
      for (size_t i = 0; i < pairs; ++i) {
        sink.AddAttribute(V(kv[2 * i].data, kv[2 * i].size),
                          V(kv[2 * i + 1].data, kv[2 * i + 1].size));
      }
    },
    /*mark_truncated=*/[](fbmp_sink* s) { S(s).MarkTruncated(); },
    /*commit=*/[](fbmp_sink* s) { S(s).Commit(); },
    /*commit_malformed=*/[](fbmp_sink* s) { S(s).CommitMalformed(); },
    /*discard=*/[](fbmp_sink* s) { S(s).Discard(); },
    /*stopped=*/
    [](const fbmp_sink* s) -> int {
      return reinterpret_cast<const RecordSink*>(s)->stopped() ? 1 : 0;
    },
};

fbmp_parse_spec ToCSpec(const ParseSpec& spec) {
  fbmp_parse_spec c{};
  c.struct_size = sizeof(c);
  c.fields = spec.fields;
  c.multiline = spec.multiline ? 1 : 0;
  c.default_year = spec.default_year;
  c.max_record_bytes = spec.max_record_bytes;
  return c;
}

// ---------------------------------------------------------------------------
// The parser type, shared by its provider and every parser made from it.
// ---------------------------------------------------------------------------

struct CType {
  CType(std::string n, const fbmp_parser_vtable& v, void* u,
        std::shared_ptr<const void> keep)
      : keep_alive(std::move(keep)), name(std::move(n)), vt(v), user(u) {}
  ~CType() {
    if (owns_user.load() && vt.release != nullptr) vt.release(user);
    // keep_alive (the library) is released after this, as the last member.
  }
  CType(const CType&) = delete;
  CType& operator=(const CType&) = delete;

  std::shared_ptr<const void> keep_alive;  // Destroyed last.
  std::string name;
  fbmp_parser_vtable vt;
  void* user;
  mutable std::atomic<bool> owns_user{false};
};

// A state the C parser made, freed through its destroy_state().
class CState final : public ParserState {
 public:
  CState(std::shared_ptr<const CType> type, const void* self, void* state)
      : type_(std::move(type)), self_(self), state_(state) {}
  ~CState() override {
    if (type_->vt.destroy_state != nullptr) {
      type_->vt.destroy_state(self_, state_);
    }
  }
  void* get() const { return state_; }

 private:
  std::shared_ptr<const CType> type_;
  const void* self_;
  void* state_;
};

void* Raw(ParserState* s) {
  return s == nullptr ? nullptr : static_cast<CState*>(s)->get();
}

class CParser final : public Parser {
 public:
  CParser(std::shared_ptr<const CType> type, void* self)
      : type_(std::move(type)), self_(self) {
    fbmp_parser_caps c{};
    c.struct_size = sizeof(c);
    c.multiline = 0;
    c.splittable = 1;
    c.raw_field_text = 1;
    if (type_->vt.caps != nullptr) type_->vt.caps(self_, &c);
    caps_.multiline = c.multiline != 0;
    caps_.splittable = c.splittable != 0;
    caps_.raw_field_text = c.raw_field_text != 0;
  }
  ~CParser() override {
    if (type_->vt.destroy != nullptr) type_->vt.destroy(self_);
  }
  CParser(const CParser&) = delete;
  CParser& operator=(const CParser&) = delete;

  std::string_view name() const override { return type_->name; }
  ParserCaps caps() const override { return caps_; }

  Result<size_t> BeginInput(
      std::string_view head, const ParseSpec& spec,
      std::unique_ptr<ParserState>* state) const override {
    if (type_->vt.begin_input == nullptr) return size_t{0};
    const fbmp_parse_spec cspec = ToCSpec(spec);
    void* raw = nullptr;
    size_t skip = 0;
    const fbmp_status st = type_->vt.begin_input(
        self_, head.data(), head.size(), &cspec, &raw, &skip);
    if (raw != nullptr) *state = std::make_unique<CState>(type_, self_, raw);
    if (st != FBMP_OK) return FromCStatus(st);
    return std::min(skip, head.size());
  }

  std::unique_ptr<ParserState> NewThreadState() const override {
    if (type_->vt.new_thread_state == nullptr) return nullptr;
    void* raw = type_->vt.new_thread_state(self_);
    if (raw == nullptr) return nullptr;
    return std::make_unique<CState>(type_, self_, raw);
  }

  bool IsRecordStart(std::string_view line) const override {
    if (type_->vt.is_record_start == nullptr) return true;
    return type_->vt.is_record_start(self_, line.data(), line.size()) != 0;
  }

  void ParseBlock(const Block& block, RecordSink& sink) const override {
    const fbmp_parse_spec cspec = ToCSpec(*block.spec);
    fbmp_block b{};
    b.struct_size = sizeof(b);
    b.begin = block.begin;
    b.end = block.end;
    b.readable_end = block.readable_end;
    b.first_line = block.first_line;
    b.spec = &cspec;
    b.thread_state = Raw(block.thread_state);
    b.input_state = Raw(block.input_state);
    type_->vt.parse_block(self_, &b, &kSinkApi,
                          reinterpret_cast<fbmp_sink*>(&sink));
  }

 private:
  std::shared_ptr<const CType> type_;
  void* self_;
  ParserCaps caps_;
};

class CProvider final : public ParserProvider {
 public:
  explicit CProvider(std::shared_ptr<const CType> type)
      : type_(std::move(type)) {}

  Result<std::unique_ptr<Parser>> Create(
      const ParserConfig& config) const override {
    std::vector<fbmp_str> kv;
    kv.reserve(config.size() * 2);
    for (const auto& [k, v] : config) {
      kv.push_back(fbmp_str{k.data(), k.size()});
      kv.push_back(fbmp_str{v.data(), v.size()});
    }
    void* self = nullptr;
    const fbmp_status st =
        type_->vt.create(type_->user, kv.data(), config.size(), &self);
    if (st != FBMP_OK) {
      if (self != nullptr && type_->vt.destroy != nullptr) {
        type_->vt.destroy(self);
      }
      return FromCStatus(st);
    }
    return std::unique_ptr<Parser>(new CParser(type_, self));
  }

 private:
  std::shared_ptr<const CType> type_;
};

}  // namespace

const fbmp_sink_api& CSinkApi() { return kSinkApi; }

fbmp_status ToCStatus(StatusCode code) {
  return static_cast<fbmp_status>(code);
}

Status FromCStatus(fbmp_status status) {
  if (status == FBMP_OK) return Status::Ok();
  if (status < FBMP_OK || status > FBMP_DECODER_FAILED) {
    return Status(StatusCode::kAborted);
  }
  return Status(static_cast<StatusCode>(status));
}

Result<CParserType> MakeCParserType(std::string_view name,
                                    const fbmp_parser_vtable& vtable,
                                    void* user,
                                    std::shared_ptr<const void> keep_alive) {
  // The required fields must be inside what the caller says it filled.
  constexpr size_t kRequired =
      offsetof(fbmp_parser_vtable, parse_block) + sizeof(vtable.parse_block);
  if (vtable.struct_size < kRequired) {
    return Status(StatusCode::kInvalidArgument);
  }
  // Fields past the caller's struct_size stay null (an older header).
  fbmp_parser_vtable vt{};
  std::memcpy(&vt, &vtable, std::min<size_t>(vtable.struct_size, sizeof(vt)));
  vt.struct_size = sizeof(vt);
  if (vt.create == nullptr || vt.parse_block == nullptr) {
    return Status(StatusCode::kInvalidArgument);
  }
  auto type = std::make_shared<const CType>(std::string(name), vt, user,
                                            std::move(keep_alive));
  CParserType out;
  out.commit = [type] { type->owns_user.store(true); };
  out.provider = std::make_shared<CProvider>(std::move(type));
  return out;
}

}  // namespace fbmp::internal
