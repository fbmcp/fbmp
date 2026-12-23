// Author: Ioannis Brant-Ioannidis

// libFuzzer target: every built-in parser, and the example plugin parser
// through the C plugin ABI (registered in this process), on arbitrary bytes.
// Checks that nothing crashes, that every span resolves inside its batch, and
// that a Stream fed in pieces gives the same records as one buffer, with and
// without the SIMD prefilter. With match tags, the records a tag marks must
// be the records a session with that tag as its filter returns.

#include <cstdint>
#include <cstdlib>
#include <string>

#include "fbmp/fbmp.h"
#include "fbmp/fbmp_c.h"

// The example plugin's source: its ColonParser and plugin exports.
#include "examples/plugin_colon/colon_plugin.cc"

namespace {

// Every record, or only those whose tag mask has every bit of `bits`.
std::string Dump(const fbmp::Results& r, uint64_t bits = 0) {
  std::string out;
  for (fbmp::RecordView v : r) {
    if (v.tag_mask() == 0) abort();
    if ((v.tag_mask() & bits) != bits) continue;
    out += std::to_string(v.tag_mask()) + '#';
    out += std::to_string(v.timestamp_ns()) + '|';
    out += v.raw();
    for (const fbmp::Attribute& a : v.attributes()) {
      out += '|';
      out += v.Text(a.key);
      out += '=';
      out += v.Text(a.value);
    }
    out += '@' + std::to_string(v.byte_offset()) + ':' +
           std::to_string(v.line_number()) + '\n';
  }
  return out;
}

bool RegisterPluginParser() {
  fbmp::plugin::HostSlot() = fbmp_plugin_host();
  return fbmp::Registry::Global()
      .Register("colon", fbmp::plugin::Vtable<ColonParser>(), nullptr)
      .ok();
}

fbmp::Context& Ctx() {
  static fbmp::Context ctx(fbmp::ContextOptions{1});
  return ctx;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) return 0;
  const uint8_t selector = data[0];
  const uint8_t piece = static_cast<uint8_t>(data[1] | 1);
  data += 2;
  size -= 2;
  static const bool kRegistered = RegisterPluginParser();
  if (!kRegistered) abort();
  static const char* const kParsers[] = {"lines",  "pattern", "jsonl", "syslog",
                                         "logfmt", "csv",     "colon", "xml"};
  fbmp::SessionSpec spec;
  spec.parser_name = kParsers[selector % 8];
  if (spec.parser_name == "pattern") {
    spec.parser_config = {
        {"pattern", "%{ts} [%{level}] %{thread} %{source}: %{msg}"}};
  }
  if (spec.parser_name == "xml") {
    spec.parser_config = {{"record_path", "/a/r"}, {"inherit", "/a"}};
    // Single-byte input, as an XML declaration or an explicit encoding asks.
    if ((selector & 0x40) != 0) spec.encoding = fbmp::Encoding::kWindows1253;
  }
  if (spec.parser_name == "csv" && (selector & 0x40) != 0) {
    spec.parser_config = {{"quoted_newlines", "true"}};
  }
  spec.copy_strings = true;
  spec.keep_malformed = (selector & 0x80) != 0;
  spec.default_year = 2024;
  spec.limits.max_record_bytes = 512;
  if ((selector & 0x20) != 0) spec.filter = fbmp::Filter::Contains("a");
  const bool tagged = (selector & 0x10) != 0 && (selector & 0x08) != 0;
  const fbmp::Filter tag =
      fbmp::Filter::Contains("b") ||
      fbmp::Filter::Contains("E", fbmp::Case::kInsensitive);
  if (tagged) spec.tags = {tag};
  fbmp::Result<fbmp::Session> s = fbmp::Session::Create(Ctx(), spec);
  if (!s.ok()) abort();

  const fbmp::Results whole = s->ParseBytes(fbmp::ByteView(data, size));
  const std::string a = Dump(whole);

  fbmp::Stream st = s->OpenStream();
  for (size_t at = 0; at < size;) {
    const size_t n = std::min<size_t>(piece, size - at);
    st.Feed(fbmp::ByteView(data + at, n), at, at + n == size);
    at += n;
  }
  const fbmp::Results streamed = st.Finish();
  if (Dump(streamed) != a) abort();

  if (tagged) {
    // Bit 1 marks what the tag alone keeps (its masks are all 1).
    fbmp::SessionSpec alone = spec;
    alone.filter = tag;
    alone.tags.clear();
    fbmp::Result<fbmp::Session> t = fbmp::Session::Create(Ctx(), alone);
    if (!t.ok()) abort();
    std::string marked;
    for (fbmp::RecordView v : whole) {
      if ((v.tag_mask() & 2) == 0) continue;
      marked += v.raw();
      marked += '@' + std::to_string(v.line_number()) + '\n';
    }
    std::string expected;
    for (fbmp::RecordView v : t->ParseBytes(fbmp::ByteView(data, size))) {
      expected += v.raw();
      expected += '@' + std::to_string(v.line_number()) + '\n';
    }
    if (marked != expected) abort();
  }
  return 0;
}
