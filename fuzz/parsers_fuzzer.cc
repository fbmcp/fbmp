// libFuzzer target: every built-in parser on arbitrary bytes. Checks that
// nothing crashes, that every span resolves inside its batch, and that a
// Stream fed in pieces gives the same records as one buffer, with and
// without the SIMD prefilter.

#include <cstdint>
#include <cstdlib>
#include <string>

#include "fbmp/fbmp.h"

namespace {

std::string Dump(const fbmp::Results& r) {
  std::string out;
  for (fbmp::RecordView v : r) {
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
  static const char* kParsers[] = {"lines",  "pattern", "jsonl",
                                   "syslog", "logfmt",  "csv"};
  fbmp::SessionSpec spec;
  spec.parser_name = kParsers[selector % 6];
  if (spec.parser_name == "pattern") {
    spec.parser_config = {
        {"pattern", "%{ts} [%{level}] %{thread} %{source}: %{msg}"}};
  }
  if (spec.parser_name == "csv" && (selector & 0x40) != 0) {
    spec.parser_config = {{"quoted_newlines", "true"}};
  }
  spec.copy_strings = true;
  spec.keep_malformed = (selector & 0x80) != 0;
  spec.default_year = 2024;
  spec.limits.max_record_bytes = 512;
  if ((selector & 0x20) != 0) spec.filter = fbmp::Filter::Contains("a");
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
  return 0;
}
