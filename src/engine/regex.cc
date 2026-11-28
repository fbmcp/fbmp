// Author: Ioannis Brant-Ioannidis

#include "src/engine/regex.h"

#if defined(FBMP_WITH_PCRE2)
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#endif

namespace fbmp::internal {

#if defined(FBMP_WITH_PCRE2)

namespace {

// One match-data block per thread, reused for every search.
struct MatchData {
  pcre2_match_data* data = pcre2_match_data_create(1, nullptr);
  ~MatchData() { pcre2_match_data_free(data); }
};

pcre2_match_data* ThreadMatchData() {
  thread_local MatchData md;
  return md.data;
}

}  // namespace

Result<std::shared_ptr<Regex>> Regex::Compile(std::string_view pattern,
                                              bool case_insensitive) {
  int error = 0;
  PCRE2_SIZE offset = 0;
  uint32_t options = PCRE2_UTF | PCRE2_MATCH_INVALID_UTF;
  if (case_insensitive) options |= PCRE2_CASELESS;
  pcre2_code* code =
      pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()),
                    pattern.size(), options, &error, &offset, nullptr);
  if (code == nullptr) return Status(StatusCode::kInvalidArgument, error);
  // JIT is best effort: without it the interpreter still works.
  pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
  std::shared_ptr<Regex> re(new Regex);
  re->code_ = code;
  return re;
}

Regex::~Regex() { pcre2_code_free(static_cast<pcre2_code*>(code_)); }

bool Regex::Search(std::string_view text) const {
  const int rc = pcre2_match(static_cast<const pcre2_code*>(code_),
                             reinterpret_cast<PCRE2_SPTR>(text.data()),
                             text.size(), 0, 0, ThreadMatchData(), nullptr);
  return rc >= 0;
}

#else

Result<std::shared_ptr<Regex>> Regex::Compile(std::string_view pattern,
                                              bool case_insensitive) {
  (void)pattern;
  (void)case_insensitive;
  return Status(StatusCode::kUnsupported);
}

Regex::~Regex() = default;

bool Regex::Search(std::string_view text) const {
  (void)text;
  return false;
}

#endif

}  // namespace fbmp::internal
