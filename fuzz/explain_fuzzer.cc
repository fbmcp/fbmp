// Author: Ioannis Brant-Ioannidis

// libFuzzer target: explain sessions (Session::CreateExplain), the workflow
// sandbox's mode, on arbitrary bytes with every built-in parser. Checks that
// nothing crashes, that every span resolves inside its batch, and that:
//  - the probes agree with the filter they were split from (bit 0 of the
//    mask is set exactly when every probe of the AND passed),
//  - the records with a mask other than 0 are exactly the records, masks and
//    positions of a normal session with the same filter and tags,
//  - a Stream fed in pieces gives the same records, masks and probes as one
//    buffer,
//  - a record limit delivers the first records of the unlimited session and
//    no more, over a Parse() and over a Stream.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "fbmp/fbmp.h"

namespace {

constexpr size_t kProbes = 2;

// Every record with its mask and probe bits, one string each (a multi-line
// record holds newlines); `kept_only` leaves out mask 0.
std::vector<std::string> Dump(const fbmp::Results& r, bool probes,
                              bool kept_only = false) {
  std::vector<std::string> list;
  for (fbmp::RecordView v : r) {
    if (kept_only && v.tag_mask() == 0) continue;
    std::string out;
    out += std::to_string(v.tag_mask()) + '#';
    if (probes) {
      for (size_t k = 0; k < kProbes; ++k) {
        out += v.batch().probe_passed(v.index(), k) ? '1' : '0';
      }
      out += '#';
    }
    out += std::to_string(v.timestamp_ns()) + '|';
    out += v.raw();
    for (const fbmp::Attribute& a : v.attributes()) {
      out += '|';
      out += v.Text(a.key);
      out += '=';
      out += v.Text(a.value);
    }
    out += '@' + std::to_string(v.byte_offset()) + ':' +
           std::to_string(v.line_number());
    list.push_back(std::move(out));
  }
  return list;
}

fbmp::Context& Ctx() {
  static fbmp::Context ctx(fbmp::ContextOptions{1});
  return ctx;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 3) return 0;
  const uint8_t selector = data[0];
  const uint8_t piece = static_cast<uint8_t>(data[1] | 1);
  const uint64_t limit = 1 + data[2] % 16;
  data += 3;
  size -= 3;
  static const char* const kParsers[] = {"lines",  "pattern", "jsonl",
                                         "syslog", "logfmt",  "csv"};
  fbmp::SessionSpec spec;
  spec.parser_name = kParsers[selector % 6];
  if (spec.parser_name == "pattern") {
    spec.parser_config = {
        {"pattern", "%{ts} [%{level}] %{thread} %{source}: %{msg}"}};
  }
  spec.copy_strings = true;
  spec.default_year = 2024;
  spec.limits.max_record_bytes = 512;
  spec.multiline = (selector & 0x80) != 0;
  // The filter is an AND of two conditions, each a probe.
  const fbmp::Filter a = fbmp::Filter::Contains("a");
  const fbmp::Filter b =
      (selector & 0x40) != 0
          ? !fbmp::Filter::Contains("b")
          : fbmp::Filter::Contains("E", fbmp::Case::kInsensitive);
  spec.filter = a && b;
  if ((selector & 0x20) != 0) spec.tags = {fbmp::Filter::Contains("1")};

  fbmp::Result<fbmp::Session> e =
      fbmp::Session::CreateExplain(Ctx(), spec, {a, b});
  fbmp::Result<fbmp::Session> n = fbmp::Session::Create(Ctx(), spec);
  if (!e.ok() || !n.ok()) abort();

  const fbmp::Results whole = e->ParseBytes(fbmp::ByteView(data, size));
  const std::vector<std::string> dump = Dump(whole, true);
  const uint64_t total = dump.size();
  for (fbmp::RecordView v : whole) {
    const bool both = v.batch().probe_passed(v.index(), 0) &&
                      v.batch().probe_passed(v.index(), 1);
    const bool malformed = (v.flags() & 1) != 0 && v.tag_mask() == 0;
    if (!malformed && both != ((v.tag_mask() & 1) != 0)) abort();
  }

  // The kept records are a normal session's.
  const fbmp::Results normal = n->ParseBytes(fbmp::ByteView(data, size));
  if (Dump(whole, false, true) != Dump(normal, false)) abort();

  // A stream in pieces gives the same verdicts.
  fbmp::Stream st = e->OpenStream();
  for (size_t at = 0; at < size;) {
    const size_t len = std::min<size_t>(piece, size - at);
    st.Feed(fbmp::ByteView(data + at, len), at, at + len == size);
    at += len;
  }
  if (Dump(st.Finish(), true) != dump) abort();

  // A record limit gives the first records, then nothing: per session.
  fbmp::Result<fbmp::Session> l =
      fbmp::Session::CreateExplain(Ctx(), spec, {a, b}, limit);
  if (!l.ok()) abort();
  const std::vector<std::string> limited =
      Dump(l->ParseBytes(fbmp::ByteView(data, size)), true);
  const uint64_t got = limited.size();
  if (got != std::min(limit, total) ||
      !std::equal(limited.begin(), limited.end(), dump.begin())) {
    abort();
  }
  if (got == limit && l->ParseBytes(fbmp::ByteView(data, size)).size() != 0) {
    abort();
  }
  fbmp::Result<fbmp::Session> ls =
      fbmp::Session::CreateExplain(Ctx(), spec, {a, b}, limit);
  if (!ls.ok()) abort();
  fbmp::Stream lst = ls->OpenStream();
  for (size_t at = 0; at < size;) {
    const size_t len = std::min<size_t>(piece, size - at);
    lst.Feed(fbmp::ByteView(data + at, len), at, at + len == size);
    at += len;
  }
  if (Dump(lst.Finish(), true) != limited) abort();
  return 0;
}
