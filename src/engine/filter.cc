// Author: Ioannis Brant-Ioannidis

// Filter builders.

#include "fbmp/filter.h"

#include <utility>

namespace fbmp {

namespace {

using Node = Filter::Node;

std::shared_ptr<Node> NewNode(Node::Kind kind) {
  auto n = std::make_shared<Node>();
  n->kind = kind;
  return n;
}

}  // namespace

Filter::Filter() = default;

Filter Filter::TimeRange(int64_t from_ns, int64_t to_ns) {
  auto n = NewNode(Node::Kind::kTime);
  n->from_ns = from_ns;
  n->to_ns = to_ns;
  return Filter(std::move(n));
}

Filter Filter::None() { return Filter(NewNode(Node::Kind::kNone)); }

Filter Filter::Text(FieldRef where, TextOp op, std::string_view value, Case c) {
  auto n = NewNode(Node::Kind::kText);
  n->where = std::move(where);
  n->op = op;
  n->value = std::string(value);
  n->text_case = c;
  return Filter(std::move(n));
}

Filter Filter::ContainsAny(const std::vector<std::string>& literals, Case c) {
  if (literals.empty()) return None();
  auto n = NewNode(Node::Kind::kOr);
  for (const std::string& lit : literals) {
    n->children.push_back(Contains(lit, c).node_);
  }
  return Filter(std::move(n));
}

Filter Filter::Regex(std::string_view pattern, FieldRef where, Case c) {
  auto n = NewNode(Node::Kind::kRegex);
  n->where = std::move(where);
  n->value = std::string(pattern);
  n->text_case = c;
  return Filter(std::move(n));
}

Filter operator&&(const Filter& a, const Filter& b) {
  if (a.is_all()) return b;
  if (b.is_all()) return a;
  auto n = NewNode(Node::Kind::kAnd);
  n->children = {a.node_, b.node_};
  return Filter(std::move(n));
}

Filter operator||(const Filter& a, const Filter& b) {
  if (a.is_all()) return a;
  if (b.is_all()) return b;
  auto n = NewNode(Node::Kind::kOr);
  n->children = {a.node_, b.node_};
  return Filter(std::move(n));
}

Filter operator!(const Filter& a) {
  if (a.is_all()) return Filter::None();
  auto n = NewNode(Node::Kind::kNot);
  n->children = {a.node_};
  return Filter(std::move(n));
}

}  // namespace fbmp
