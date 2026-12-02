// Author: Ioannis Brant-Ioannidis

// Compiled filters.
//
// Compiling does four things once per Session:
//  1. Pushes every NOT down to the predicates (negation normal form).
//  2. Sorts the children of AND / OR so cheap tests run first (time
//     before text, text before regex).
//  3. Finds literals that every matching record must contain, for the SIMD
//     prefilter (see LiteralSearcher).
//  4. Lists the record parts the filter reads, so the parser can be told
//     whether it must fill the timestamp and the attributes.

#ifndef FBMP_SRC_ENGINE_FILTER_COMPILE_H_
#define FBMP_SRC_ENGINE_FILTER_COMPILE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "fbmp/filter.h"
#include "fbmp/parser.h"
#include "fbmp/record.h"
#include "fbmp/status.h"

namespace fbmp::internal {

class Regex;  // PCRE2 wrapper (regex.cc).

class CompiledFilter {
 public:
  CompiledFilter();
  ~CompiledFilter();
  CompiledFilter(CompiledFilter&&) noexcept;
  CompiledFilter& operator=(CompiledFilter&&) noexcept;

  // With `parser`, an equality on an attribute feeds the prefilter the
  // value with its surrounding literals (Parser::RequiredContext).
  static Result<CompiledFilter> Compile(const Filter& filter,
                                        const ParserCaps& caps,
                                        const Parser* parser = nullptr);

  bool match_all() const { return nodes_.empty(); }

  // Does record i of `batch` pass?
  bool Matches(const RecordBatch& batch, size_t i) const {
    return nodes_.empty() || Eval(0, batch, i);
  }

  // Literals every matching record contains (one of them, at least).
  // Empty when there is no such set.
  const std::vector<std::string>& required_literals() const {
    return literals_;
  }
  bool literals_case_insensitive() const { return literals_ci_; }

  // A top-level time range [from, to), if the filter has one.
  bool has_time_range() const { return has_time_range_; }
  int64_t time_from() const { return time_from_; }
  int64_t time_to() const { return time_to_; }

  // Parts of a record the filter reads.
  FieldMask needed_fields() const { return needed_; }

 private:
  struct CNode {
    Filter::Node::Kind kind = Filter::Node::Kind::kAnd;
    bool negate = false;
    uint32_t first_child = 0;  // Index into children_.
    uint32_t child_count = 0;
    int64_t from_ns = 0, to_ns = 0;
    FieldRef::Kind where = FieldRef::Kind::kRaw;
    std::string key;
    TextOp op = TextOp::kContains;
    std::string value;  // Folded to lower case when ci.
    bool ci = false;
    std::shared_ptr<Regex> regex;
    int cost = 0;
  };

  bool Eval(uint32_t node, const RecordBatch& batch, size_t i) const;

  std::vector<CNode> nodes_;        // Node 0 is the root.
  std::vector<uint32_t> children_;  // Child node indices.
  std::vector<std::string> literals_;
  bool literals_ci_ = false;
  bool has_time_range_ = false;
  int64_t time_from_ = 0, time_to_ = 0;
  FieldMask needed_ = 0;
};

// The longest literal a regular expression requires, or "" (conservative:
// alternation, groups and classes are skipped). Sets *ci for "(?i)".
std::string RequiredRegexLiteral(std::string_view pattern, bool* ci);

// ASCII case-insensitive search; `needle` must be lower case.
size_t FindFolded(std::string_view hay, std::string_view needle);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_ENGINE_FILTER_COMPILE_H_
