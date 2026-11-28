// Author: Ioannis Brant-Ioannidis

// Filters: which records come back.
//
// A filter is a tree of predicates joined with &&, || and !. Build it once;
// a Session compiles it once and then reuses it for every input.
//
//   using fbmp::Filter;
//   Filter f = Filter::AttrEquals("level", "error", fbmp::Case::kInsensitive)
//   &&
//              (Filter::Contains("timeout") || Filter::Contains("refused")) &&
//              !Filter::AttrEquals("app", "healthcheck");
//
// Attribute keys are the ones the parser writes (see fbmp/parsers.h).
//
// When compiling, fbmp finds literals that every matching record must
// contain ("timeout" or "refused" above). It then searches the raw input
// for those literals with SIMD code and only parses the records around a
// hit. Records without a hit are never parsed.

#ifndef FBMP_INCLUDE_FBMP_FILTER_H_
#define FBMP_INCLUDE_FBMP_FILTER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "fbmp/export.h"
#include "fbmp/record.h"

namespace fbmp {

enum class Case : uint8_t {
  kSensitive,
  kInsensitive,  // ASCII letters only.
};

// The text a predicate looks at.
class FBMP_API FieldRef {
 public:
  enum class Kind : uint8_t { kRaw, kAttribute };

  // The whole record as it is in the input (all its lines).
  static FieldRef Raw() { return FieldRef(Kind::kRaw, {}); }
  // The value of the attribute with this key (the first one, if repeated).
  // A record without the attribute is seen as "".
  static FieldRef Attr(std::string_view key) {
    return FieldRef(Kind::kAttribute, std::string(key));
  }

  Kind kind() const { return kind_; }
  const std::string& key() const { return key_; }

 private:
  FieldRef(Kind kind, std::string key) : kind_(kind), key_(std::move(key)) {}
  Kind kind_;
  std::string key_;
};

enum class TextOp : uint8_t {
  kContains,
  kEquals,
  kPrefix,
  kExists,  // The text is not empty (value ignored).
};

class FBMP_API Filter {
 public:
  struct Node;

  // Matches every record.
  Filter();
  static Filter All() { return Filter(); }

  // Records with a timestamp in [from_ns, to_ns), in ns since 1970 (UTC).
  // Records without a timestamp do not match.
  static Filter TimeRange(int64_t from_ns, int64_t to_ns);
  // Matches no record.
  static Filter None();

  // Text predicates.
  static Filter Text(FieldRef where, TextOp op, std::string_view value,
                     Case c = Case::kSensitive);
  // The raw record contains `literal`.
  static Filter Contains(std::string_view literal, Case c = Case::kSensitive) {
    return Text(FieldRef::Raw(), TextOp::kContains, literal, c);
  }
  // The raw record contains at least one of `literals`.
  static Filter ContainsAny(const std::vector<std::string>& literals,
                            Case c = Case::kSensitive);
  static Filter AttrContains(std::string_view key, std::string_view value,
                             Case c = Case::kSensitive) {
    return Text(FieldRef::Attr(key), TextOp::kContains, value, c);
  }
  static Filter AttrEquals(std::string_view key, std::string_view value,
                           Case c = Case::kSensitive) {
    return Text(FieldRef::Attr(key), TextOp::kEquals, value, c);
  }
  static Filter Exists(FieldRef where) {
    return Text(std::move(where), TextOp::kExists, {});
  }

  // A Perl-compatible regular expression (PCRE2 with JIT), searched in the
  // text. Needs a build with FBMP_WITH_PCRE2; otherwise compiling the
  // filter fails with kUnsupported. Literals the pattern requires are
  // used for the SIMD prefilter like Contains().
  static Filter Regex(std::string_view pattern,
                      FieldRef where = FieldRef::Raw(),
                      Case c = Case::kSensitive);

  friend FBMP_API Filter operator&&(const Filter& a, const Filter& b);
  friend FBMP_API Filter operator||(const Filter& a, const Filter& b);
  friend FBMP_API Filter operator!(const Filter& a);

  // True for the filter that matches everything.
  bool is_all() const { return node_ == nullptr; }
  const std::shared_ptr<const Node>& node() const { return node_; }

 private:
  explicit Filter(std::shared_ptr<const Node> node) : node_(std::move(node)) {}
  std::shared_ptr<const Node> node_;  // nullptr: match all.
};

// The filter tree. Public so tools can inspect it; built with Filter.
struct Filter::Node {
  enum class Kind : uint8_t {
    kAnd,
    kOr,
    kNot,
    kTime,
    kNone,  // Matches nothing.
    kText,
    kRegex,
  };
  Kind kind = Kind::kAnd;
  std::vector<std::shared_ptr<const Node>> children;  // kAnd, kOr, kNot.
  int64_t from_ns = 0;                                // kTime.
  int64_t to_ns = 0;
  FieldRef where = FieldRef::Raw();  // kText, kRegex.
  TextOp op = TextOp::kContains;     // kText.
  std::string value;                 // kText: value; kRegex: pattern.
  Case text_case = Case::kSensitive;
};

}  // namespace fbmp

#endif  // FBMP_INCLUDE_FBMP_FILTER_H_
