// Author: Ioannis Brant-Ioannidis

#include "src/engine/filter_compile.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "src/engine/regex.h"

namespace fbmp::internal {

namespace {

using Kind = Filter::Node::Kind;

uint8_t Lower(char c) {
  const uint8_t u = static_cast<uint8_t>(c);
  return (u >= 'A' && u <= 'Z') ? static_cast<uint8_t>(u | 0x20) : u;
}

bool EqualsFolded(std::string_view text, std::string_view lower) {
  if (text.size() != lower.size()) return false;
  for (size_t i = 0; i < text.size(); ++i) {
    if (Lower(text[i]) != static_cast<uint8_t>(lower[i])) return false;
  }
  return true;
}

// A node in negation normal form, before flattening.
struct Tmp {
  Kind kind = Kind::kAnd;
  bool negate = false;
  const Filter::Node* src = nullptr;  // Leaves.
  std::vector<Tmp> kids;
  int cost = 0;
};

int LeafCost(const Filter::Node& n) {
  switch (n.kind) {
    case Kind::kTime:
    case Kind::kNone:
      return 1;
    case Kind::kText:
      if (n.op == TextOp::kExists) return 2;
      if (n.op != TextOp::kContains) return 3;
      return 4 + static_cast<int>(std::min<size_t>(n.value.size(), 64) / 16) +
             (n.where.kind() == FieldRef::Kind::kRaw ? 2 : 0);
    case Kind::kRegex:
      return 100;
    default:
      return 0;
  }
}

Status ToNnf(const Filter::Node& n, bool negate, Tmp* out) {
  switch (n.kind) {
    case Kind::kNot:
      if (n.children.size() != 1 || n.children[0] == nullptr) {
        return Status(StatusCode::kInvalidArgument);
      }
      return ToNnf(*n.children[0], !negate, out);
    case Kind::kAnd:
    case Kind::kOr: {
      // De Morgan: NOT(a AND b) = NOT a OR NOT b.
      Kind k = n.kind;
      if (negate) k = k == Kind::kAnd ? Kind::kOr : Kind::kAnd;
      out->kind = k;
      out->negate = false;
      for (const auto& child : n.children) {
        if (child == nullptr) return Status(StatusCode::kInvalidArgument);
        Tmp t;
        Status s = ToNnf(*child, negate, &t);
        if (!s.ok()) return s;
        if (t.kind == k && t.src == nullptr) {
          // Flatten (a AND (b AND c)) into one AND.
          for (Tmp& g : t.kids) out->kids.push_back(std::move(g));
        } else {
          out->kids.push_back(std::move(t));
        }
      }
      if (out->kids.empty()) return Status(StatusCode::kInvalidArgument);
      int cost = 0;
      for (const Tmp& t : out->kids) cost += t.cost;
      out->cost = std::min(cost, 1000);
      // Cheap tests first; stable so equal costs keep the user's order.
      std::stable_sort(
          out->kids.begin(), out->kids.end(),
          [](const Tmp& a, const Tmp& b) { return a.cost < b.cost; });
      return Status::Ok();
    }
    case Kind::kTime:
    case Kind::kNone:
    case Kind::kText:
    case Kind::kRegex:
      out->kind = n.kind;
      out->negate = negate;
      out->src = &n;
      out->cost = LeafCost(n);
      return Status::Ok();
  }
  return Status(StatusCode::kInvalidArgument);
}

// A literal is safe for the prefilter on an attribute only if the value
// is copied from the record as is, and the literal has no byte an escape
// could stand for.
bool FieldLiteralSafe(std::string_view lit, const ParserCaps& caps) {
  if (!caps.raw_field_text) return false;
  for (char c : lit) {
    if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t') {
      return false;
    }
  }
  return true;
}

struct Req {
  bool ok = false;
  std::vector<std::string> lits;
  bool ci = false;
};

size_t MinLen(const Req& r) {
  size_t m = SIZE_MAX;
  for (const std::string& s : r.lits) m = std::min(m, s.size());
  return m;
}

Req Required(const Tmp& t, const ParserCaps& caps, const Parser* parser) {
  Req r;
  if (t.src != nullptr) {
    if (t.negate) return r;
    const Filter::Node& n = *t.src;
    if (n.kind == Kind::kText) {
      if (n.op == TextOp::kExists || n.value.empty()) return r;
      if (n.where.kind() != FieldRef::Kind::kRaw &&
          !FieldLiteralSafe(n.value, caps)) {
        return r;
      }
      r.ok = true;
      r.lits = {n.value};
      r.ci = n.text_case == Case::kInsensitive;
      if (parser != nullptr && n.op == TextOp::kEquals && !r.ci &&
          n.where.kind() == FieldRef::Kind::kAttribute) {
        std::string ctx = parser->RequiredContext(n.where.key(), n.value);
        if (!ctx.empty() && FieldLiteralSafe(ctx, caps))
          r.lits = {std::move(ctx)};
      }
      return r;
    }
    if (n.kind == Kind::kRegex) {
      bool ci = n.text_case == Case::kInsensitive;
      std::string lit = RequiredRegexLiteral(n.value, &ci);
      if (lit.empty()) return r;
      if (n.where.kind() != FieldRef::Kind::kRaw &&
          !FieldLiteralSafe(lit, caps)) {
        return r;
      }
      r.ok = true;
      r.lits = {std::move(lit)};
      r.ci = ci;
      return r;
    }
    return r;
  }
  if (t.kind == Kind::kAnd) {
    // Any child's requirement holds for the AND: take the most selective.
    for (const Tmp& k : t.kids) {
      Req c = Required(k, caps, parser);
      if (!c.ok) continue;
      if (!r.ok || c.lits.size() < r.lits.size() ||
          (c.lits.size() == r.lits.size() && MinLen(c) > MinLen(r))) {
        r = std::move(c);
      }
    }
    return r;
  }
  // OR: every child must require something; the union is required.
  r.ok = true;
  for (const Tmp& k : t.kids) {
    Req c = Required(k, caps, parser);
    if (!c.ok) return Req{};
    r.ci = r.ci || c.ci;
    for (std::string& s : c.lits) r.lits.push_back(std::move(s));
  }
  if (r.lits.size() > 64) return Req{};
  return r;
}

FieldMask Needed(const Tmp& t) {
  if (t.src == nullptr) {
    FieldMask m = 0;
    for (const Tmp& k : t.kids) m |= Needed(k);
    return m;
  }
  const Filter::Node& n = *t.src;
  switch (n.kind) {
    case Kind::kTime:
      return kWantTimestamp;
    case Kind::kText:
    case Kind::kRegex:
      return n.where.kind() == FieldRef::Kind::kAttribute ? kWantAttributes : 0;
    default:
      return 0;
  }
}

}  // namespace

size_t FindFolded(std::string_view hay, std::string_view needle) {
  if (needle.empty()) return 0;
  if (hay.size() < needle.size()) return std::string_view::npos;
  const uint8_t first = static_cast<uint8_t>(needle[0]);
  const bool alpha = first >= 'a' && first <= 'z';
  const size_t last = hay.size() - needle.size();
  for (size_t i = 0; i <= last; ++i) {
    const uint8_t c = static_cast<uint8_t>(hay[i]);
    if ((alpha ? static_cast<uint8_t>(c | 0x20) : c) != first) continue;
    if (EqualsFolded(hay.substr(i, needle.size()), needle)) return i;
  }
  return std::string_view::npos;
}

std::string RequiredRegexLiteral(std::string_view p, bool* ci) {
  if (p.substr(0, 4) == "(?i)") {
    *ci = true;
    p.remove_prefix(4);
  }
  // Alternation anywhere could be at the top level: give up.
  for (size_t i = 0; i < p.size(); ++i) {
    if (p[i] == '\\') {
      ++i;
      continue;
    }
    if (p[i] == '|') return {};
    // Inline options later in the pattern ("a(?i)b") change how the rest
    // matches: give up too.
    if (p[i] == '(' && i + 1 < p.size() && p[i + 1] == '?') return {};
  }
  std::string best;
  std::string run;
  auto end_run = [&] {
    if (run.size() > best.size()) best = run;
    run.clear();
  };
  int depth = 0;
  for (size_t i = 0; i < p.size(); ++i) {
    const char c = p[i];
    if (c == '(') {
      end_run();
      ++depth;
      continue;
    }
    if (c == ')') {
      end_run();
      if (depth > 0) --depth;
      continue;
    }
    if (depth > 0) {
      if (c == '\\') ++i;
      continue;
    }
    if (c == '[') {
      end_run();
      // Skip the class; ']' right after '[' or '[^' is a member.
      size_t j = i + 1;
      if (j < p.size() && p[j] == '^') ++j;
      if (j < p.size() && p[j] == ']') ++j;
      while (j < p.size() && p[j] != ']') {
        if (p[j] == '\\') ++j;
        ++j;
      }
      i = j;
      continue;
    }
    if (c == '*' || c == '?' || c == '{') {
      // The atom before is optional: drop it.
      if (!run.empty()) run.pop_back();
      end_run();
      if (c == '{') {
        while (i < p.size() && p[i] != '}') ++i;
      }
      continue;
    }
    if (c == '+') {
      end_run();
      continue;
    }
    if (c == '.' || c == '^' || c == '$') {
      end_run();
      continue;
    }
    if (c == '\\') {
      if (i + 1 >= p.size()) break;
      const char e = p[++i];
      const bool word = (e >= 'a' && e <= 'z') || (e >= 'A' && e <= 'Z') ||
                        (e >= '0' && e <= '9');
      if (word) {
        // \d \w \s \b \x41 \Q ... : not a plain literal.
        end_run();
        continue;
      }
      run.push_back(e);
      continue;
    }
    run.push_back(c);
  }
  end_run();
  if (*ci) {
    for (char& c : best) c = static_cast<char>(Lower(c));
  }
  return best;
}

CompiledFilter::CompiledFilter() = default;
CompiledFilter::~CompiledFilter() = default;
CompiledFilter::CompiledFilter(CompiledFilter&&) noexcept = default;
CompiledFilter& CompiledFilter::operator=(CompiledFilter&&) noexcept = default;

Result<CompiledFilter> CompiledFilter::Compile(const Filter& filter,
                                               const ParserCaps& caps,
                                               const Parser* parser) {
  CompiledFilter cf;
  if (filter.is_all()) return cf;
  Tmp root;
  Status s = ToNnf(*filter.node(), false, &root);
  if (!s.ok()) return s;

  // Flatten into nodes_ / children_.
  struct Flattener {
    CompiledFilter* cf;
    Status status;
    uint32_t Add(const Tmp& t) {
      const uint32_t index = static_cast<uint32_t>(cf->nodes_.size());
      cf->nodes_.emplace_back();
      CNode node;
      node.kind = t.kind;
      node.negate = t.negate;
      node.cost = t.cost;
      if (t.src != nullptr) {
        const Filter::Node& n = *t.src;
        node.from_ns = n.from_ns;
        node.to_ns = n.to_ns;
        node.where = n.where.kind();
        node.key = n.where.key();
        node.op = n.op;
        node.ci = n.text_case == Case::kInsensitive;
        node.value = n.value;
        if (node.ci && n.kind == Kind::kText) {
          for (char& c : node.value) c = static_cast<char>(Lower(c));
        }
        if (n.kind == Kind::kRegex) {
          Result<std::shared_ptr<Regex>> re = Regex::Compile(n.value, node.ci);
          if (!re.ok()) {
            if (status.ok()) status = re.status();
          } else {
            node.regex = std::move(*re);
          }
        }
      } else {
        std::vector<uint32_t> kids;
        kids.reserve(t.kids.size());
        for (const Tmp& k : t.kids) kids.push_back(Add(k));
        node.first_child = static_cast<uint32_t>(cf->children_.size());
        node.child_count = static_cast<uint32_t>(kids.size());
        cf->children_.insert(cf->children_.end(), kids.begin(), kids.end());
      }
      cf->nodes_[index] = std::move(node);
      return index;
    }
  };
  Flattener fl{&cf, Status::Ok()};
  fl.Add(root);
  if (!fl.status.ok()) return fl.status;

  Req req = Required(root, caps, parser);
  if (req.ok && !req.lits.empty()) {
    cf.literals_ = std::move(req.lits);
    cf.literals_ci_ = req.ci;
  }
  cf.needed_ = Needed(root);

  // Top-level time range: the root, or a direct child of a root AND.
  auto take_time = [&cf](const Tmp& t) {
    if (t.src == nullptr || t.negate || t.kind != Kind::kTime) return;
    if (!cf.has_time_range_) {
      cf.has_time_range_ = true;
      cf.time_from_ = t.src->from_ns;
      cf.time_to_ = t.src->to_ns;
    } else {
      cf.time_from_ = std::max(cf.time_from_, t.src->from_ns);
      cf.time_to_ = std::min(cf.time_to_, t.src->to_ns);
    }
  };
  if (root.src != nullptr) {
    take_time(root);
  } else if (root.kind == Kind::kAnd) {
    for (const Tmp& k : root.kids) take_time(k);
  }
  return cf;
}

bool CompiledFilter::Eval(uint32_t index, const RecordBatch& batch,
                          size_t i) const {
  const CNode& n = nodes_[index];
  switch (n.kind) {
    case Kind::kAnd:
      for (uint32_t k = 0; k < n.child_count; ++k) {
        if (!Eval(children_[n.first_child + k], batch, i)) return false;
      }
      return true;
    case Kind::kOr:
      for (uint32_t k = 0; k < n.child_count; ++k) {
        if (Eval(children_[n.first_child + k], batch, i)) return true;
      }
      return false;
    case Kind::kNot:
      return false;  // Removed by ToNnf.
    case Kind::kTime: {
      const bool r = batch.has_time(i) && batch.timestamp_ns(i) >= n.from_ns &&
                     batch.timestamp_ns(i) < n.to_ns;
      return r != n.negate;
    }
    case Kind::kNone:
      return n.negate;
    case Kind::kText:
    case Kind::kRegex: {
      const std::string_view text = n.where == FieldRef::Kind::kAttribute
                                        ? batch.attribute(i, n.key)
                                        : batch.raw(i);
      bool r = false;
      if (n.kind == Kind::kRegex) {
        r = n.regex != nullptr && n.regex->Search(text);
      } else {
        switch (n.op) {
          case TextOp::kExists:
            r = !text.empty();
            break;
          case TextOp::kEquals:
            r = n.ci ? EqualsFolded(text, n.value) : text == n.value;
            break;
          case TextOp::kPrefix:
            r = text.size() >= n.value.size() &&
                (n.ci ? EqualsFolded(text.substr(0, n.value.size()), n.value)
                      : text.substr(0, n.value.size()) == n.value);
            break;
          case TextOp::kContains:
            r = n.ci ? FindFolded(text, n.value) != std::string_view::npos
                     : text.find(n.value) != std::string_view::npos;
            break;
        }
      }
      return r != n.negate;
    }
  }
  return false;
}

}  // namespace fbmp::internal
