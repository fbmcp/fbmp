// Author: Ioannis Brant-Ioannidis

// The C API over the C++ API.

#include "fbmp/fbmp_c.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "fbmp/fbmp.h"
#include "src/engine/engine.h"
#include "src/license/license.h"
#include "src/plugin/plugin_loader.h"

static_assert(sizeof(fbmp_span) == sizeof(fbmp::Span));
static_assert(offsetof(fbmp_span, offset) == offsetof(fbmp::Span, offset));
static_assert(offsetof(fbmp_span, length) == offsetof(fbmp::Span, length));
static_assert(sizeof(fbmp_attr_span) == sizeof(fbmp::Attribute));
static_assert(offsetof(fbmp_attr_span, key) == offsetof(fbmp::Attribute, key));
static_assert(offsetof(fbmp_attr_span, value) ==
              offsetof(fbmp::Attribute, value));
static_assert(FBMP_LICENSE_EXPIRED ==
              static_cast<int>(fbmp::StatusCode::kLicenseExpired));
static_assert(FBMP_LICENSE_STATE_EXPIRED ==
              static_cast<int>(fbmp::LicenseState::kExpired));

struct fbmp_context {
  fbmp::Context ctx;
  explicit fbmp_context(const fbmp::ContextOptions& options) : ctx(options) {}
};

struct fbmp_filter {
  fbmp::Filter f;
};

struct fbmp_session {
  fbmp::Session s;
};

struct fbmp_results {
  fbmp::Results r;
};

struct fbmp_plugin {
  fbmp::PluginInfo info;
};

struct fbmp_stream {
  fbmp::Stream s;
};

namespace {

fbmp_status ToC(const fbmp::Status& s) {
  return static_cast<fbmp_status>(s.code());
}

void CopyCString(char* dst, size_t dst_size, std::string_view src) {
  if (dst_size == 0) return;
  const size_t n = std::min(src.size(), dst_size - 1);
  if (n > 0) std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

void ToCLicenseInfo(const fbmp::LicenseInfo& info, fbmp_license_info& c) {
  c.state = static_cast<int32_t>(info.state);
  c.usable = info.usable ? 1 : 0;
  c.in_grace = info.in_grace ? 1 : 0;
  c.expiring_soon = info.expiring_soon ? 1 : 0;
  c.status = ToC(info.status);
  c.max_major = info.max_major;
  c.expires_at = info.expires_at;
  c.grace_ends_at = info.grace_ends_at;
  CopyCString(c.customer, sizeof(c.customer), info.customer);
  CopyCString(c.license_id, sizeof(c.license_id), info.license_id);
}

fbmp_str Str(std::string_view v) { return fbmp_str{v.data(), v.size()}; }

fbmp::FieldRef Where(const char* key) {
  return key == nullptr ? fbmp::FieldRef::Raw() : fbmp::FieldRef::Attr(key);
}

fbmp::Case CaseOf(int ci) {
  return ci != 0 ? fbmp::Case::kInsensitive : fbmp::Case::kSensitive;
}

fbmp_filter* Wrap(fbmp::Filter f) {
  return new (std::nothrow) fbmp_filter{std::move(f)};
}

fbmp_results* WrapResults(fbmp::Results r) {
  return new (std::nothrow) fbmp_results{std::move(r)};
}

}  // namespace

extern "C" {

void fbmp_options_init(fbmp_options* o) {
  *o = fbmp_options{};
  o->line_numbers = 1;
  o->multiline = 1;
}

const char* fbmp_version(void) { return "4.0.0"; }

int fbmp_attest(const uint8_t nonce[32], uint8_t out_mac[64]) {
  return fbmp::license::Attest(fbmp_version(), nonce, out_mac)
             ? FBMP_OK
             : FBMP_INVALID_ARGUMENT;
}

const char* fbmp_status_name(fbmp_status status) {
  static const char* const kNames[] = {"Ok",
                                       "InvalidArgument",
                                       "NotFound",
                                       "OutOfMemory",
                                       "Io",
                                       "Truncated",
                                       "Corrupt",
                                       "ChecksumMismatch",
                                       "Unsupported",
                                       "LimitExceeded",
                                       "Cancelled",
                                       "Aborted",
                                       "DecoderFailed",
                                       "LicenseMissing",
                                       "LicenseInvalid",
                                       "LicenseExpired"};
  const unsigned i = static_cast<unsigned>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "Unknown";
}

fbmp_context* fbmp_context_create(int threads) {
  fbmp::ContextOptions o;
  o.threads = threads;
  return new (std::nothrow) fbmp_context(o);
}

void fbmp_context_options_init(fbmp_context_options* o) {
  *o = fbmp_context_options{};
  o->max_cpu_percent = 100;
}

fbmp_context* fbmp_context_create_with(const fbmp_context_options* options) {
  fbmp_context_options c;
  fbmp_context_options_init(&c);
  if (options != nullptr) c = *options;
  fbmp::ContextOptions o;
  o.threads = c.threads;
  o.memory_budget = c.memory_budget;
  o.max_cpu_percent = c.max_cpu_percent;
  o.memory_budget_percent = c.memory_budget_percent;
  o.max_memory_budget = c.max_memory_budget;
  if (c.license_path != nullptr) o.license_path = c.license_path;
  if (c.license_text != nullptr) o.license_text = c.license_text;
  return new (std::nothrow) fbmp_context(o);
}

int fbmp_context_threads(const fbmp_context* ctx) { return ctx->ctx.threads(); }

uint64_t fbmp_context_memory_budget(const fbmp_context* ctx) {
  return ctx->ctx.memory_budget();
}

int fbmp_context_max_cpu_percent(const fbmp_context* ctx) {
  return ctx->ctx.max_cpu_percent();
}

fbmp_status fbmp_context_license_info(const fbmp_context* ctx,
                                      fbmp_license_info* out) {
  if (ctx == nullptr || out == nullptr) return FBMP_INVALID_ARGUMENT;
  fbmp_license_info c = {};
  const size_t n = std::min<size_t>(out->size, sizeof(c));
  c.size = out->size;
  ToCLicenseInfo(ctx->ctx.license_info(), c);
  std::memcpy(out, &c, n);
  return FBMP_OK;
}

fbmp_status fbmp_verify_license(const char* token, fbmp_license_info* out) {
  if (out == nullptr) return FBMP_INVALID_ARGUMENT;
  fbmp_license_info c = {};
  const size_t n = std::min<size_t>(out->size, sizeof(c));
  c.size = out->size;
  ToCLicenseInfo(fbmp::VerifyLicense(token != nullptr ? std::string_view(token)
                                                      : std::string_view()),
                 c);
  std::memcpy(out, &c, n);
  return FBMP_OK;
}

void fbmp_context_destroy(fbmp_context* ctx) { delete ctx; }

fbmp_filter* fbmp_filter_all(void) { return Wrap(fbmp::Filter::All()); }

fbmp_filter* fbmp_filter_time_range(int64_t from_ns, int64_t to_ns) {
  return Wrap(fbmp::Filter::TimeRange(from_ns, to_ns));
}

fbmp_filter* fbmp_filter_none(void) { return Wrap(fbmp::Filter::None()); }

fbmp_filter* fbmp_filter_text(int text_op, const char* value, size_t value_size,
                              int case_insensitive) {
  if (text_op < 0 || text_op > 3) return nullptr;
  return Wrap(fbmp::Filter::Text(
      fbmp::FieldRef::Raw(), static_cast<fbmp::TextOp>(text_op),
      std::string_view(value, value_size), CaseOf(case_insensitive)));
}

fbmp_filter* fbmp_filter_attribute(const char* key, int text_op,
                                   const char* value, size_t value_size,
                                   int case_insensitive) {
  if (key == nullptr || text_op < 0 || text_op > 3) return nullptr;
  return Wrap(fbmp::Filter::Text(
      fbmp::FieldRef::Attr(key), static_cast<fbmp::TextOp>(text_op),
      std::string_view(value, value_size), CaseOf(case_insensitive)));
}

fbmp_filter* fbmp_filter_regex(const char* key, const char* pattern,
                               int case_insensitive) {
  if (pattern == nullptr) return nullptr;
  return Wrap(
      fbmp::Filter::Regex(pattern, Where(key), CaseOf(case_insensitive)));
}

fbmp_filter* fbmp_filter_and(const fbmp_filter* a, const fbmp_filter* b) {
  if (a == nullptr || b == nullptr) return nullptr;
  return Wrap(a->f && b->f);
}

fbmp_filter* fbmp_filter_or(const fbmp_filter* a, const fbmp_filter* b) {
  if (a == nullptr || b == nullptr) return nullptr;
  return Wrap(a->f || b->f);
}

fbmp_filter* fbmp_filter_not(const fbmp_filter* a) {
  if (a == nullptr) return nullptr;
  return Wrap(!a->f);
}

void fbmp_filter_destroy(fbmp_filter* f) { delete f; }

fbmp_status fbmp_session_create(fbmp_context* ctx, const char* parser_name,
                                const char* const* config, size_t pairs,
                                const fbmp_filter* filter,
                                const fbmp_options* options,
                                fbmp_session** out) {
  return fbmp_session_create_tagged(ctx, parser_name, config, pairs, filter,
                                    nullptr, 0, options, out);
}

namespace {

// Shared by the session constructors; `probes` is null except for explain.
fbmp_status CreateSession(fbmp_context* ctx, const char* parser_name,
                          const char* const* config, size_t pairs,
                          const fbmp_filter* filter,
                          const fbmp_filter* const* tags, size_t tag_count,
                          const fbmp_filter* const* probes, size_t probe_count,
                          bool explain, uint64_t record_limit,
                          const fbmp_options* options, fbmp_session** out) {
  if (ctx == nullptr || parser_name == nullptr || out == nullptr ||
      (pairs != 0 && config == nullptr) ||
      (tag_count != 0 && tags == nullptr) ||
      (probe_count != 0 && probes == nullptr)) {
    return FBMP_INVALID_ARGUMENT;
  }
  fbmp::SessionSpec spec;
  spec.parser_name = parser_name;
  for (size_t i = 0; i < pairs; ++i) {
    if (config[2 * i] == nullptr || config[2 * i + 1] == nullptr) {
      return FBMP_INVALID_ARGUMENT;
    }
    spec.parser_config.emplace_back(config[2 * i], config[2 * i + 1]);
  }
  if (filter != nullptr) spec.filter = filter->f;
  spec.tags.reserve(tag_count);
  for (size_t k = 0; k < tag_count; ++k) {
    if (tags[k] == nullptr) return FBMP_INVALID_ARGUMENT;
    spec.tags.push_back(tags[k]->f);
  }
  if (options != nullptr) {
    spec.copy_strings = options->copy_strings != 0;
    spec.line_numbers = options->line_numbers != 0;
    spec.multiline = options->multiline != 0;
    spec.keep_malformed = options->keep_malformed != 0;
    spec.assume_sorted = options->assume_sorted != 0;
    spec.default_year = options->default_year;
    spec.limits.max_records = options->max_records;
    if (options->encoding < FBMP_ENCODING_AUTO ||
        options->encoding > FBMP_ENCODING_ISO_8859_15) {
      return FBMP_INVALID_ARGUMENT;
    }
    spec.encoding = static_cast<fbmp::Encoding>(options->encoding);
  }
  fbmp::Result<fbmp::Session> s = [&]() -> fbmp::Result<fbmp::Session> {
    if (!explain) return fbmp::Session::Create(ctx->ctx, std::move(spec));
    std::vector<fbmp::Filter> list;
    list.reserve(probe_count);
    for (size_t k = 0; k < probe_count; ++k) {
      if (probes[k] == nullptr) {
        return fbmp::Status(fbmp::StatusCode::kInvalidArgument);
      }
      list.push_back(probes[k]->f);
    }
    return fbmp::Session::CreateExplain(ctx->ctx, std::move(spec),
                                        std::move(list), record_limit);
  }();
  if (!s.ok()) return ToC(s.status());
  *out = new (std::nothrow) fbmp_session{std::move(*s)};
  return *out != nullptr ? FBMP_OK : FBMP_OUT_OF_MEMORY;
}

}  // namespace

fbmp_status fbmp_session_create_tagged(
    fbmp_context* ctx, const char* parser_name, const char* const* config,
    size_t pairs, const fbmp_filter* filter, const fbmp_filter* const* tags,
    size_t tag_count, const fbmp_options* options, fbmp_session** out) {
  return CreateSession(ctx, parser_name, config, pairs, filter, tags, tag_count,
                       nullptr, 0, false, 0, options, out);
}

fbmp_status fbmp_session_create_explain(
    fbmp_context* ctx, const char* parser_name, const char* const* config,
    size_t pairs, const fbmp_filter* filter, const fbmp_filter* const* tags,
    size_t tag_count, const fbmp_filter* const* probes, size_t probe_count,
    uint64_t record_limit, const fbmp_options* options, fbmp_session** out) {
  return CreateSession(ctx, parser_name, config, pairs, filter, tags, tag_count,
                       probes, probe_count, true, record_limit, options, out);
}

size_t fbmp_session_probe_count(const fbmp_session* s) {
  return s == nullptr ? 0 : s->s.impl()->probe_filters.size();
}

int fbmp_session_is_explain(const fbmp_session* s) {
  return s != nullptr && s->s.impl()->explain ? 1 : 0;
}

size_t fbmp_session_tag_count(const fbmp_session* s) {
  if (s == nullptr) return 0;
  const size_t parts = s->s.impl()->tag_filters.size();
  return parts == 0 ? 0 : parts - 1;  // The first part is the filter.
}

void fbmp_session_destroy(fbmp_session* s) { delete s; }

fbmp_status fbmp_register_parser(const char* name,
                                 const fbmp_parser_vtable* vtable, void* user) {
  if (name == nullptr || vtable == nullptr) return FBMP_INVALID_ARGUMENT;
  return ToC(fbmp::Registry::Global().Register(name, *vtable, user));
}

const fbmp_host_api* fbmp_plugin_host(void) {
  return &fbmp::internal::HostApi();
}

fbmp_status fbmp_unregister_parser(const char* name) {
  if (name == nullptr) return FBMP_INVALID_ARGUMENT;
  return ToC(fbmp::Registry::Global().Unregister(name));
}

int fbmp_parser_exists(const char* name) {
  return name != nullptr && fbmp::Registry::Global().Contains(name) ? 1 : 0;
}

fbmp_status fbmp_plugin_load(const char* path, fbmp_plugin** out) {
  if (path == nullptr || out == nullptr) return FBMP_INVALID_ARGUMENT;
  *out = nullptr;
  fbmp::Result<fbmp::PluginInfo> info =
      fbmp::Registry::Global().LoadPlugin(path);
  if (!info.ok()) return ToC(info.status());
  *out = new (std::nothrow) fbmp_plugin{*info};
  if (*out == nullptr) {
    (void)fbmp::Registry::Global().UnloadPlugin(*info);
    return FBMP_OUT_OF_MEMORY;
  }
  return FBMP_OK;
}

fbmp_status fbmp_plugin_load_dir(const char* dir, fbmp_plugin** out) {
  if (dir == nullptr || out == nullptr) return FBMP_INVALID_ARGUMENT;
  *out = nullptr;
  fbmp::Result<std::vector<fbmp::PluginInfo>> infos =
      fbmp::Registry::Global().LoadPluginDir(dir);
  if (!infos.ok()) return ToC(infos.status());
  fbmp::PluginInfo all;
  all.path = dir;
  for (const fbmp::PluginInfo& i : *infos) {
    all.parsers.insert(all.parsers.end(), i.parsers.begin(), i.parsers.end());
  }
  *out = new (std::nothrow) fbmp_plugin{std::move(all)};
  if (*out == nullptr) {
    for (const fbmp::PluginInfo& i : *infos) {
      (void)fbmp::Registry::Global().UnloadPlugin(i);
    }
    return FBMP_OUT_OF_MEMORY;
  }
  return FBMP_OK;
}

size_t fbmp_plugin_parser_count(const fbmp_plugin* p) {
  return p == nullptr ? 0 : p->info.parsers.size();
}

const char* fbmp_plugin_parser_name(const fbmp_plugin* p, size_t index) {
  if (p == nullptr || index >= p->info.parsers.size()) return nullptr;
  return p->info.parsers[index].c_str();
}

void fbmp_plugin_unload(fbmp_plugin* p) {
  if (p == nullptr) return;
  (void)fbmp::Registry::Global().UnloadPlugin(p->info);
  delete p;
}

fbmp_results* fbmp_session_parse_file(const fbmp_session* s, const char* path,
                                      uint64_t source_id) {
  if (s == nullptr || path == nullptr) return nullptr;
  fbmp::Input in = fbmp::Input::File(path);
  in.Id(source_id);
  return WrapResults(s->s.Parse(std::move(in)));
}

fbmp_results* fbmp_session_parse_files(const fbmp_session* s,
                                       const char* const* paths, size_t count) {
  if (s == nullptr || (count != 0 && paths == nullptr)) return nullptr;
  std::vector<fbmp::Input> inputs;
  inputs.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    fbmp::Input in = fbmp::Input::File(paths[i]);
    in.Id(i);
    inputs.push_back(std::move(in));
  }
  return WrapResults(s->s.Parse(std::move(inputs)));
}

fbmp_results* fbmp_session_parse_memory(const fbmp_session* s, const char* name,
                                        const void* data, size_t size,
                                        uint64_t source_id) {
  if (s == nullptr || (size != 0 && data == nullptr)) return nullptr;
  fbmp::Input in = fbmp::Input::Memory(
      name != nullptr ? name : "",
      fbmp::ByteView(static_cast<const uint8_t*>(data), size));
  in.Id(source_id);
  return WrapResults(s->s.Parse(std::move(in)));
}

fbmp_results* fbmp_session_parse_ranges(const fbmp_session* s,
                                        const char* archive_path,
                                        const uint64_t* offsets,
                                        const uint64_t* lengths, size_t count,
                                        uint64_t source_id) {
  if (s == nullptr || archive_path == nullptr || offsets == nullptr ||
      lengths == nullptr) {
    return nullptr;
  }
  std::vector<fbmp::ByteRange> ranges(count);
  for (size_t i = 0; i < count; ++i) ranges[i] = {offsets[i], lengths[i]};
  fbmp::Input in = fbmp::Input::Ranges(archive_path, std::move(ranges));
  in.Id(source_id);
  return WrapResults(s->s.Parse(std::move(in)));
}

fbmp_results* fbmp_session_parse_compressed(
    const fbmp_session* s, const char* archive_path, uint64_t offset,
    uint64_t length, int codec, uint64_t uncompressed_size, uint32_t crc32,
    uint64_t source_id) {
  if (s == nullptr || archive_path == nullptr || codec < 0 || codec > 1) {
    return nullptr;
  }
  fbmp::Input in = fbmp::Input::Compressed(archive_path, {offset, length},
                                           static_cast<fbmp::Codec>(codec),
                                           uncompressed_size, crc32);
  in.Id(source_id);
  return WrapResults(s->s.Parse(std::move(in)));
}

fbmp_results* fbmp_session_parse_inputs(const fbmp_session* s,
                                        const fbmp_input_desc* inputs,
                                        size_t count) {
  if (s == nullptr || (count != 0 && inputs == nullptr)) return nullptr;
  std::vector<fbmp::Input> vec;
  vec.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const fbmp_input_desc& d = inputs[i];
    if (d.path == nullptr) return nullptr;
    switch (d.kind) {
      case FBMP_INPUT_FILE: {
        fbmp::Input in = fbmp::Input::File(d.path);
        in.Id(d.source_id);
        vec.push_back(std::move(in));
        break;
      }
      case FBMP_INPUT_RANGES: {
        if (d.range_count != 0 &&
            (d.offsets == nullptr || d.lengths == nullptr)) {
          return nullptr;
        }
        std::vector<fbmp::ByteRange> ranges(d.range_count);
        for (size_t j = 0; j < d.range_count; ++j) {
          ranges[j] = {d.offsets[j], d.lengths[j]};
        }
        fbmp::Input in = fbmp::Input::Ranges(d.path, std::move(ranges));
        in.Id(d.source_id);
        vec.push_back(std::move(in));
        break;
      }
      case FBMP_INPUT_COMPRESSED: {
        if (d.codec < 0 || d.codec > 1) return nullptr;
        fbmp::Input in = fbmp::Input::Compressed(
            d.path, {d.offset, d.length}, static_cast<fbmp::Codec>(d.codec),
            d.uncompressed_size, d.crc32);
        in.Id(d.source_id);
        vec.push_back(std::move(in));
        break;
      }
      default:
        return nullptr;
    }
  }
  return WrapResults(s->s.Parse(std::move(vec)));
}

fbmp_stream* fbmp_stream_open(const fbmp_session* s, const char* name,
                              uint64_t source_id) {
  if (s == nullptr) return nullptr;
  fbmp::InputInfo info;
  info.name = name != nullptr ? name : "";
  info.source_id = source_id;
  return new (std::nothrow) fbmp_stream{s->s.OpenStream(std::move(info))};
}

fbmp_action fbmp_stream_feed(fbmp_stream* st, const void* data, size_t size,
                             uint64_t offset, int last) {
  if (st == nullptr || (size != 0 && data == nullptr)) return FBMP_STOP_ALL;
  return static_cast<fbmp_action>(
      st->s.Feed(fbmp::ByteView(static_cast<const uint8_t*>(data), size),
                 offset, last != 0));
}

fbmp_results* fbmp_stream_finish(fbmp_stream* st) {
  if (st == nullptr) return nullptr;
  fbmp_results* r = WrapResults(st->s.Finish());
  delete st;
  return r;
}

void fbmp_stream_abort(fbmp_stream* st) {
  if (st == nullptr) return;
  st->s.Abort();
  delete st;
}

fbmp_status fbmp_results_status(const fbmp_results* r) {
  if (r == nullptr) return FBMP_INVALID_ARGUMENT;
  return ToC(r->r.status());
}

size_t fbmp_results_count(const fbmp_results* r) {
  return r == nullptr ? 0 : r->r.size();
}

fbmp_status fbmp_results_get(const fbmp_results* r, size_t index,
                             fbmp_record* out) {
  if (r == nullptr || out == nullptr || index >= r->r.size()) {
    return FBMP_INVALID_ARGUMENT;
  }
  const fbmp::RecordView v = r->r.at(index);
  out->timestamp_ns = v.timestamp_ns();
  out->time_flags = v.time_flags();
  out->flags = v.flags();
  out->raw = Str(v.raw());
  out->byte_offset = v.byte_offset();
  out->line_number = v.line_number();
  out->input_index = v.input_index();
  out->attribute_count = static_cast<uint32_t>(v.attributes().size());
  return FBMP_OK;
}

fbmp_status fbmp_results_attribute(const fbmp_results* r, size_t index,
                                   size_t attribute, fbmp_str* key,
                                   fbmp_str* value) {
  if (r == nullptr || index >= r->r.size() || key == nullptr ||
      value == nullptr) {
    return FBMP_INVALID_ARGUMENT;
  }
  const fbmp::RecordView v = r->r.at(index);
  const auto attrs = v.attributes();
  if (attribute >= attrs.size()) return FBMP_INVALID_ARGUMENT;
  *key = Str(v.Text(attrs[attribute].key));
  *value = Str(v.Text(attrs[attribute].value));
  return FBMP_OK;
}

size_t fbmp_results_batch_count(const fbmp_results* r) {
  return r == nullptr ? 0 : fbmp::ResultsAccess::batches(r->r).size();
}

fbmp_status fbmp_results_batch(const fbmp_results* r, size_t batch_index,
                               fbmp_batch_view* out) {
  if (r == nullptr || out == nullptr) return FBMP_INVALID_ARGUMENT;
  const auto& batches = fbmp::ResultsAccess::batches(r->r);
  if (batch_index >= batches.size()) return FBMP_INVALID_ARGUMENT;
  const fbmp::RecordBatch& b = batches[batch_index];
  const auto ts = b.timestamps();
  const auto tf = b.time_flags();
  const auto rf = b.record_flags();
  const auto raw = b.raw_column();
  const auto offsets = b.byte_offsets();
  const auto lines = b.line_numbers();
  const auto& attr_begin = fbmp::BatchAccess::attr_begin(b);
  const auto& attr_count = fbmp::BatchAccess::attr_count(b);
  const auto& attrs = fbmp::BatchAccess::attrs(b);
  const auto& heap = fbmp::BatchAccess::heap(b);

  out->count = b.size();
  out->input_index = b.input_index();
  out->timestamps_ns = ts.empty() ? nullptr : ts.data();
  out->time_flags = tf.empty() ? nullptr : tf.data();
  out->record_flags = rf.empty() ? nullptr : rf.data();
  out->raw =
      raw.empty() ? nullptr : reinterpret_cast<const fbmp_span*>(raw.data());
  out->byte_offsets = offsets.empty() ? nullptr : offsets.data();
  out->line_numbers = lines.empty() ? nullptr : lines.data();
  out->attr_begin = attr_begin.empty() ? nullptr : attr_begin.data();
  out->attr_count = attr_count.empty() ? nullptr : attr_count.data();
  out->attributes = attrs.empty()
                        ? nullptr
                        : reinterpret_cast<const fbmp_attr_span*>(attrs.data());
  out->attribute_total = attrs.size();
  out->base = fbmp::BatchAccess::base(b);
  out->heap = heap.empty() ? nullptr : heap.data();
  return FBMP_OK;
}

const uint64_t* fbmp_results_batch_tags(const fbmp_results* r,
                                        size_t batch_index) {
  if (r == nullptr) return nullptr;
  const auto& batches = fbmp::ResultsAccess::batches(r->r);
  if (batch_index >= batches.size()) return nullptr;
  const auto tags = batches[batch_index].tag_masks();
  return tags.empty() ? nullptr : tags.data();
}

const uint64_t* fbmp_results_batch_probes(const fbmp_results* r,
                                          size_t batch_index, size_t* words) {
  if (words != nullptr) *words = 0;
  if (r == nullptr) return nullptr;
  const auto& batches = fbmp::ResultsAccess::batches(r->r);
  if (batch_index >= batches.size()) return nullptr;
  const fbmp::RecordBatch& b = batches[batch_index];
  if (b.probe_words() == 0 || b.empty()) return nullptr;
  if (words != nullptr) *words = b.probe_words();
  return b.probe_bits().data();
}

uint64_t fbmp_results_tag_mask(const fbmp_results* r, size_t index) {
  if (r == nullptr || index >= r->r.size()) return 0;
  return r->r.at(index).tag_mask();
}

size_t fbmp_results_input_count(const fbmp_results* r) {
  return r == nullptr ? 0 : r->r.inputs().size();
}

fbmp_status fbmp_results_input_status(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) {
    return FBMP_INVALID_ARGUMENT;
  }
  return ToC(r->r.inputs()[input].status);
}

uint64_t fbmp_results_input_matched(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) return 0;
  return r->r.inputs()[input].records_matched;
}

uint64_t fbmp_results_input_bytes(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) return 0;
  return r->r.inputs()[input].bytes;
}

uint64_t fbmp_results_input_seen(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) return 0;
  return r->r.inputs()[input].records_seen;
}

uint64_t fbmp_results_input_malformed(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) return 0;
  return r->r.inputs()[input].malformed;
}

uint64_t fbmp_results_input_bytes_skipped(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) return 0;
  return r->r.inputs()[input].bytes_skipped;
}

uint64_t fbmp_results_input_tagged(const fbmp_results* r, size_t input) {
  if (r == nullptr || input >= r->r.inputs().size()) return 0;
  return r->r.inputs()[input].records_tagged;
}

void fbmp_results_destroy(fbmp_results* r) { delete r; }

}  // extern "C"
