// Author: Ioannis Brant-Ioannidis

// "xml": one record per element at a chosen path.
//
// An XML document cannot be cut into slices at a line, so the parser is not
// splittable: the engine hands it the whole document as one block. It reads
// the block once into a compact element tree (offsets into the block, no
// copies) and then emits one record per element at `record_path`, with the
// fields of chosen ancestors copied down (`inherit`). Reading the whole
// tree first means an ancestor's fields that come after its repeated
// children (a total after the lines) are inherited too. Inherited fields
// are keyed under the ancestor's name ("Reservation.Total").
//
// Safety: a document type declaration (<!DOCTYPE ...>) is refused, so no
// entity is ever defined or fetched. Only the five predefined entities and
// numeric character references are expanded. Depth, attributes per element
// and name length are limited.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "fbmp/parsers.h"
#include "fbmp/text_util.h"
#include "fbmp/time_reader.h"
#include "src/parsers/builtin.h"
#include "src/parsers/keymap.h"

namespace fbmp {

namespace {

using internal::Slot;

constexpr uint32_t kNone = UINT32_MAX;
constexpr size_t kMaxAttributes = 256;
constexpr size_t kMaxName = 256;

// A piece of text in the block: character data (entities still written as
// in the document) or a CDATA section (taken as it is).
struct Piece {
  uint32_t off;
  uint32_t len;
  bool cdata;
};

struct Attr {
  uint32_t name_off;  // Local name: namespace prefix stripped.
  uint32_t name_len;
  uint32_t value_off;
  uint32_t value_len;
};

struct Node {
  uint32_t parent = kNone;
  uint32_t first_child = kNone;
  uint32_t last_child = kNone;
  uint32_t next_sibling = kNone;
  uint32_t name_off = 0;  // Local name.
  uint32_t name_len = 0;
  uint32_t attr_begin = 0;
  uint32_t attr_count = 0;
  uint32_t piece_begin = 0;  // Pieces of this element's own text.
  uint32_t piece_count = 0;
  uint32_t begin = 0;  // '<' of the start tag.
  uint32_t end = 0;    // Just past the end tag; 0 while open.
  uint32_t depth = 0;  // The root element is 1.
  uint64_t line = 0;
  // Its path matches the first `depth` steps of record_path.
  bool on_path = false;
};

// Pieces are added to their element only while it is the innermost open
// one, so each element's pieces are not contiguous: they are kept apart.
struct Tree {
  std::vector<Node> nodes;
  std::vector<Attr> attrs;
  std::vector<std::vector<Piece>> pieces;  // Per node.
  uint32_t error_at = kNone;  // Where reading stopped, or kNone.
};

bool IsSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsNameEnd(char c) {
  return IsSpace(c) || c == '>' || c == '/' || c == '=' || c == '\0';
}

// The name without its namespace prefix ("ota:Guest" -> "Guest").
std::string_view LocalName(std::string_view qname) {
  const size_t colon = qname.rfind(':');
  return colon == std::string_view::npos ? qname : qname.substr(colon + 1);
}

// Appends `cp` as UTF-8.
void PutUtf8(uint32_t cp, std::string* out) {
  if (cp < 0x80) {
    out->push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// Appends `text` with the predefined entities and character references
// expanded. Any other '&' stays as written.
void Unescape(std::string_view text, std::string* out) {
  size_t i = 0;
  while (i < text.size()) {
    const size_t amp = text.find('&', i);
    if (amp == std::string_view::npos) {
      out->append(text.substr(i));
      return;
    }
    out->append(text.substr(i, amp - i));
    const size_t semi = text.find(';', amp);
    if (semi == std::string_view::npos || semi - amp > 12) {
      out->push_back('&');
      i = amp + 1;
      continue;
    }
    const std::string_view ref = text.substr(amp + 1, semi - amp - 1);
    bool done = true;
    if (ref == "lt") {
      out->push_back('<');
    } else if (ref == "gt") {
      out->push_back('>');
    } else if (ref == "amp") {
      out->push_back('&');
    } else if (ref == "quot") {
      out->push_back('"');
    } else if (ref == "apos") {
      out->push_back('\'');
    } else if (ref.size() >= 2 && ref[0] == '#') {
      const bool hex = ref[1] == 'x' || ref[1] == 'X';
      const std::string_view digits = ref.substr(hex ? 2 : 1);
      uint32_t cp = 0;
      bool ok = !digits.empty();
      for (char c : digits) {
        uint32_t d;
        if (c >= '0' && c <= '9') {
          d = static_cast<uint32_t>(c - '0');
        } else if (hex && c >= 'a' && c <= 'f') {
          d = static_cast<uint32_t>(c - 'a' + 10);
        } else if (hex && c >= 'A' && c <= 'F') {
          d = static_cast<uint32_t>(c - 'A' + 10);
        } else {
          ok = false;
          break;
        }
        cp = cp * (hex ? 16 : 10) + d;
        if (cp > 0x10FFFF) {
          ok = false;
          break;
        }
      }
      if (ok && cp != 0 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
        PutUtf8(cp, out);
      } else {
        done = false;
      }
    } else {
      done = false;
    }
    if (done) {
      i = semi + 1;
    } else {
      out->push_back('&');
      i = amp + 1;
    }
  }
}

std::string_view Trim(std::string_view s) {
  while (!s.empty() && IsSpace(s.front())) s.remove_prefix(1);
  while (!s.empty() && IsSpace(s.back())) s.remove_suffix(1);
  return s;
}

// A path written in the settings: "/Reservations/Reservation" -> its local
// names. Empty on a malformed path.
std::vector<std::string> SplitPath(std::string_view path) {
  path = Trim(path);
  std::vector<std::string> out;
  if (path.size() < 2 || path.front() != '/') return out;
  path.remove_prefix(1);
  while (true) {
    const size_t slash = path.find('/');
    const std::string_view step = Trim(path.substr(0, slash));
    if (step.empty() || step.size() > kMaxName) return {};
    out.emplace_back(LocalName(step));
    if (slash == std::string_view::npos) break;
    path.remove_prefix(slash + 1);
  }
  return out;
}

struct XmlInputState final : ParserState {
  // Field keys made while parsing ("Guest.Country"): stable addresses, as
  // RecordSink::AddAttributeFixedKey() needs.
  std::unordered_set<std::string> keys;

  std::string_view Intern(std::string key) {
    return *keys.insert(std::move(key)).first;
  }
};

class XmlParser final : public Parser {
 public:
  explicit XmlParser(const XmlOptions& o) : o_(o), keys_(o.keys) {}

  Status Init() {
    record_ = SplitPath(o_.record_path);
    if (record_.empty()) return Status(StatusCode::kInvalidArgument);
    for (const std::string& p : o_.inherit) {
      const std::vector<std::string> steps = SplitPath(p);
      // An ancestor of the records: a strict prefix of record_path.
      if (steps.empty() || steps.size() >= record_.size() ||
          !std::equal(steps.begin(), steps.end(), record_.begin())) {
        return Status(StatusCode::kInvalidArgument);
      }
      inherit_depths_.push_back(static_cast<uint32_t>(steps.size()));
    }
    std::sort(inherit_depths_.begin(), inherit_depths_.end());
    inherit_depths_.erase(
        std::unique(inherit_depths_.begin(), inherit_depths_.end()),
        inherit_depths_.end());
    if (o_.max_depth < 1 || o_.max_depth > 1024 ||
        static_cast<size_t>(o_.max_depth) < record_.size()) {
      return Status(StatusCode::kInvalidArgument);
    }
    Result<TimeReader> time = TimeReader::Make(o_.keys.time);
    if (!time.ok()) return time.status();
    time_ = std::move(*time);
    return Status::Ok();
  }

  std::string_view name() const override { return "xml"; }

  ParserCaps caps() const override {
    ParserCaps c;
    c.splittable = false;      // A document is read whole.
    c.raw_field_text = false;  // Values are unescaped; inherited ones lie
                               // outside the record's text.
    return c;
  }

  Result<size_t> BeginInput(
      std::string_view head, const ParseSpec&,
      std::unique_ptr<ParserState>* state) const override {
    // The prolog comes first: a document type declaration is refused before
    // anything is read.
    if (FindDoctype(head)) return Status(StatusCode::kInvalidArgument);
    *state = std::make_unique<XmlInputState>();
    return size_t{0};
  }

  void ParseBlock(const Block& b, RecordSink& sink) const override {
    auto* st = static_cast<XmlInputState*>(b.input_state);
    XmlInputState local;
    if (st == nullptr) st = &local;
    const std::string_view doc = b.text();
    if (doc.size() >= kNone) {
      sink.Begin(doc.substr(0, 0), b.first_line);
      sink.CommitMalformed();
      return;
    }
    Tree tree;
    Read(doc, b.first_line, &tree);
    for (uint32_t i = 0; i < tree.nodes.size(); ++i) {
      if (sink.stopped()) return;
      const Node& n = tree.nodes[i];
      if (!n.on_path || n.depth != record_.size()) continue;
      if (n.end == 0) break;  // Cut by the error: not a whole record.
      Emit(doc, tree, i, b, *st, sink);
    }
    if (tree.error_at != kNone && !sink.stopped()) {
      // The rest of the document could not be read.
      sink.Begin(doc.substr(tree.error_at), LineAt(doc, b.first_line,
                                                   tree.error_at));
      sink.CommitMalformed();
    }
    if (b.newlines_out != nullptr && !sink.stopped()) {
      *b.newlines_out =
          static_cast<uint64_t>(std::count(doc.begin(), doc.end(), '\n'));
    }
  }

 private:
  static bool FindDoctype(std::string_view text) {
    for (size_t p = text.find("<!"); p != std::string_view::npos;
         p = text.find("<!", p + 2)) {
      std::string_view rest = text.substr(p + 2);
      if (rest.size() >= 7) {
        std::string word(rest.substr(0, 7));
        for (char& c : word) c = static_cast<char>(std::toupper(c));
        if (word == "DOCTYPE") return true;
      }
    }
    return false;
  }

  static uint64_t LineAt(std::string_view doc, uint64_t first, size_t at) {
    return first + static_cast<uint64_t>(
                       std::count(doc.begin(), doc.begin() + at, '\n'));
  }

  // Reads `doc` into `tree`. Stops at the first error, with error_at set.
  void Read(std::string_view doc, uint64_t first_line, Tree* tree) const {
    const char* const base = doc.data();
    const size_t n = doc.size();
    size_t p = 0;
    uint64_t line = first_line;
    size_t line_at = 0;  // `line` counts the newlines before here.
    uint32_t open = kNone;
    bool seen_root = false;
    auto line_of = [&](size_t at) {
      line += static_cast<uint64_t>(
          std::count(base + line_at, base + at, '\n'));
      line_at = at;
      return line;
    };
    auto fail = [&](size_t at) { tree->error_at = static_cast<uint32_t>(at); };
    auto text_until = [&](size_t from, size_t to, bool cdata) {
      if (open == kNone || to <= from) return;
      tree->pieces[open].push_back(Piece{static_cast<uint32_t>(from),
                                         static_cast<uint32_t>(to - from),
                                         cdata});
    };
    while (p < n) {
      const char* lt = static_cast<const char*>(std::memchr(base + p, '<', n - p));
      const size_t at = lt == nullptr ? n : static_cast<size_t>(lt - base);
      if (at > p) {
        if (open != kNone) {
          text_until(p, at, false);
        } else if (!Trim(doc.substr(p, at - p)).empty()) {
          return fail(p);  // Text outside the root element.
        }
      }
      if (at >= n) break;
      p = at;
      const std::string_view rest = doc.substr(p);
      if (rest.starts_with("<!--")) {
        const size_t close = doc.find("-->", p + 4);
        if (close == std::string_view::npos) return fail(p);
        p = close + 3;
        continue;
      }
      if (rest.starts_with("<![CDATA[")) {
        const size_t close = doc.find("]]>", p + 9);
        if (close == std::string_view::npos || open == kNone) return fail(p);
        text_until(p + 9, close, true);
        p = close + 3;
        continue;
      }
      if (rest.starts_with("<!")) return fail(p);  // DOCTYPE and the like.
      if (rest.starts_with("<?")) {
        const size_t close = doc.find("?>", p + 2);
        if (close == std::string_view::npos) return fail(p);
        p = close + 2;
        continue;
      }
      if (rest.starts_with("</")) {
        size_t q = p + 2;
        while (q < n && !IsNameEnd(base[q])) ++q;
        const std::string_view qname = doc.substr(p + 2, q - p - 2);
        while (q < n && IsSpace(base[q])) ++q;
        if (open == kNone || q >= n || base[q] != '>') return fail(p);
        Node& node = tree->nodes[open];
        if (LocalName(qname) != doc.substr(node.name_off, node.name_len)) {
          return fail(p);
        }
        node.end = static_cast<uint32_t>(q + 1);
        open = node.parent;
        p = q + 1;
        continue;
      }
      // A start tag.
      if (open == kNone && seen_root) return fail(p);  // A second root.
      size_t q = p + 1;
      while (q < n && !IsNameEnd(base[q])) ++q;
      const std::string_view qname = doc.substr(p + 1, q - p - 1);
      if (qname.empty() || qname.size() > kMaxName) return fail(p);
      const uint32_t depth =
          open == kNone ? 1 : tree->nodes[open].depth + 1;
      if (depth > static_cast<uint32_t>(o_.max_depth)) return fail(p);
      const std::string_view local = LocalName(qname);
      Node node;
      node.parent = open;
      node.name_off = static_cast<uint32_t>(local.data() - base);
      node.name_len = static_cast<uint32_t>(local.size());
      node.begin = static_cast<uint32_t>(p);
      node.depth = depth;
      node.line = line_of(p);
      const bool parent_on_path = open == kNone || tree->nodes[open].on_path;
      node.on_path = parent_on_path && depth <= record_.size() &&
                     local == record_[depth - 1];
      node.attr_begin = static_cast<uint32_t>(tree->attrs.size());
      // Attributes.
      bool self_closing = false;
      for (;;) {
        while (q < n && IsSpace(base[q])) ++q;
        if (q >= n) return fail(p);
        if (base[q] == '>') {
          ++q;
          break;
        }
        if (base[q] == '/') {
          if (q + 1 >= n || base[q + 1] != '>') return fail(p);
          self_closing = true;
          q += 2;
          break;
        }
        const size_t a = q;
        while (q < n && !IsNameEnd(base[q])) ++q;
        const std::string_view aname = doc.substr(a, q - a);
        if (aname.empty() || aname.size() > kMaxName) return fail(p);
        while (q < n && IsSpace(base[q])) ++q;
        if (q >= n || base[q] != '=') return fail(p);
        ++q;
        while (q < n && IsSpace(base[q])) ++q;
        if (q >= n || (base[q] != '"' && base[q] != '\'')) return fail(p);
        const char quote = base[q++];
        const char* close =
            static_cast<const char*>(std::memchr(base + q, quote, n - q));
        if (close == nullptr) return fail(p);
        const size_t vend = static_cast<size_t>(close - base);
        // Namespace declarations are not data.
        if (aname != "xmlns" && !aname.starts_with("xmlns:")) {
          if (node.attr_count >= kMaxAttributes) return fail(p);
          const std::string_view alocal = LocalName(aname);
          tree->attrs.push_back(
              Attr{static_cast<uint32_t>(alocal.data() - base),
                   static_cast<uint32_t>(alocal.size()),
                   static_cast<uint32_t>(q),
                   static_cast<uint32_t>(vend - q)});
          ++node.attr_count;
        }
        q = vend + 1;
      }
      const uint32_t id = static_cast<uint32_t>(tree->nodes.size());
      if (open != kNone) {
        Node& parent = tree->nodes[open];
        if (parent.last_child == kNone) {
          parent.first_child = id;
        } else {
          tree->nodes[parent.last_child].next_sibling = id;
        }
        parent.last_child = id;
      }
      if (self_closing) node.end = static_cast<uint32_t>(q);
      tree->nodes.push_back(node);
      tree->pieces.emplace_back();
      seen_root = true;
      if (!self_closing) open = id;
      p = q;
    }
    if (open != kNone) fail(tree->nodes[open].begin);  // Not closed.
  }

  // The text of an element: its pieces joined, unescaped and trimmed. Plain
  // text is a view of the block; anything else is built in `scratch`.
  static std::string_view TextOf(std::string_view doc, const Tree& tree,
                                 uint32_t id, std::string* scratch,
                                 bool* owned) {
    const std::vector<Piece>& pieces = tree.pieces[id];
    *owned = false;
    if (pieces.empty()) return {};
    if (pieces.size() == 1) {
      const std::string_view raw =
          Trim(doc.substr(pieces[0].off, pieces[0].len));
      if (pieces[0].cdata || raw.find('&') == std::string_view::npos) {
        return raw;
      }
    }
    scratch->clear();
    for (const Piece& piece : pieces) {
      const std::string_view raw = doc.substr(piece.off, piece.len);
      if (piece.cdata) {
        scratch->append(raw);
      } else {
        Unescape(raw, scratch);
      }
    }
    *owned = true;
    return Trim(*scratch);
  }

  // Adds a field, or sets the time when `key` is a time key that reads.
  void Put(std::string_view key, std::string_view value, bool owned,
           const Block& b, bool* timed, RecordSink& sink) const {
    if (keys_.Find(key) == Slot::kTime) {
      if (*timed || !sink.wants_time()) return;
      ParsedTime t;
      if (time_.Read(value, b.spec->default_year, &t)) {
        sink.SetTime(t.ns, t.flags);
        *timed = true;
      }
      return;
    }
    if (sink.wants_attributes()) sink.AddAttributeFixedKey(key, value, owned);
  }

  // The fields of element `id` and of its descendants, keyed by their path
  // from `id` ("Guest.Country"; an attribute "Guest.type"). The element's
  // own text is keyed by its name and its own attributes by theirs.
  // Descendants on the way to the records are skipped when `skip_path`.
  void Fields(std::string_view doc, const Tree& tree, uint32_t id,
              const std::string& prefix, bool skip_path, const Block& b,
              XmlInputState& st, bool* timed, RecordSink& sink) const {
    const Node& n = tree.nodes[id];
    std::string scratch;
    for (uint32_t a = n.attr_begin; a < n.attr_begin + n.attr_count; ++a) {
      const Attr& attr = tree.attrs[a];
      const std::string_view aname = doc.substr(attr.name_off, attr.name_len);
      const std::string_view raw = doc.substr(attr.value_off, attr.value_len);
      const std::string_view key =
          st.Intern(prefix.empty() ? std::string(aname)
                                   : prefix + "." + std::string(aname));
      if (raw.find('&') == std::string_view::npos) {
        Put(key, raw, false, b, timed, sink);
      } else {
        scratch.clear();
        Unescape(raw, &scratch);
        Put(key, scratch, true, b, timed, sink);
      }
    }
    bool owned = false;
    const std::string_view text = TextOf(doc, tree, id, &scratch, &owned);
    const bool leaf = n.first_child == kNone;
    if (!text.empty() || (leaf && n.attr_count == 0)) {
      const std::string_view name = doc.substr(n.name_off, n.name_len);
      const std::string_view key =
          st.Intern(prefix.empty() ? std::string(name) : prefix);
      Put(key, text, owned, b, timed, sink);
    }
    for (uint32_t c = n.first_child; c != kNone; c = tree.nodes[c].next_sibling) {
      const Node& child = tree.nodes[c];
      if (skip_path && child.on_path) continue;
      const std::string_view cname = doc.substr(child.name_off, child.name_len);
      Fields(doc, tree, c,
             prefix.empty() ? std::string(cname)
                            : prefix + "." + std::string(cname),
             false, b, st, timed, sink);
    }
  }

  void Emit(std::string_view doc, const Tree& tree, uint32_t id,
            const Block& b, XmlInputState& st, RecordSink& sink) const {
    const Node& r = tree.nodes[id];
    sink.Begin(doc.substr(r.begin, r.end - r.begin), r.line);
    bool timed = false;
    // Inherited ancestors, the outermost first.
    if (!inherit_depths_.empty()) {
      std::vector<uint32_t> chain;
      for (uint32_t a = r.parent; a != kNone; a = tree.nodes[a].parent) {
        chain.push_back(a);
      }
      std::reverse(chain.begin(), chain.end());
      for (uint32_t a : chain) {
        if (std::binary_search(inherit_depths_.begin(), inherit_depths_.end(),
                               tree.nodes[a].depth)) {
          // Keyed under the ancestor's name ("Reservation.Total"), so they
          // never collide with the record's own fields.
          const Node& an = tree.nodes[a];
          Fields(doc, tree, a, std::string(doc.substr(an.name_off, an.name_len)),
                 true, b, st, &timed, sink);
        }
      }
    }
    Fields(doc, tree, id, std::string(), false, b, st, &timed, sink);
    sink.Commit();
  }

  XmlOptions o_;
  internal::KeyMap keys_;
  TimeReader time_;
  std::vector<std::string> record_;
  std::vector<uint32_t> inherit_depths_;
};

}  // namespace

Result<std::unique_ptr<Parser>> MakeXmlParser(const XmlOptions& o) {
  auto p = std::make_unique<XmlParser>(o);
  Status st = p->Init();
  if (!st.ok()) return st;
  return std::unique_ptr<Parser>(std::move(p));
}

namespace internal {

Result<std::unique_ptr<Parser>> CreateXmlParser(const ParserConfig& c) {
  XmlOptions o;
  o.record_path = std::string(ConfigValue(c, "record_path"));
  o.inherit = SplitList(ConfigValue(c, "inherit"));
  const std::string_view depth = ConfigValue(c, "max_depth");
  if (!depth.empty()) {
    uint64_t v = 0;
    size_t used = 0;
    if (!ParseUint64(depth, &v, &used) || used != depth.size() || v > 1024) {
      return Status(StatusCode::kInvalidArgument);
    }
    o.max_depth = static_cast<int>(v);
  }
  if (Status st = ApplyKeyConfig(c, &o.keys); !st.ok()) return st;
  return MakeXmlParser(o);
}

}  // namespace internal

}  // namespace fbmp
