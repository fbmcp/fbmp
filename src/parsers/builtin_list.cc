// Author: Ioannis Brant-Ioannidis

// The list of parsers compiled into the library.
//
// An explicit list, not self-registering static objects: a linker drops
// object files of a static library that nothing refers to, so a parser that
// registers itself from a static initializer could silently be missing.
//
// Parsers outside src/parsers/ are added with the CMake option
// FBMP_EXTRA_PARSERS. CMake writes the two .inc files below from each
// parser folder's parser.cmake (see docs/features/custom-parsers.md), so adding
// one needs no change to this file.

#include "src/parsers/builtin.h"

// #include lines for the extra parsers' headers (generated).
#include "fbmp_extra_parser_headers.inc"

namespace fbmp::internal {

namespace {

// clang-format off: one parser per line.
constexpr BuiltinParser kBuiltinParsers[] = {
    {"lines", &CreateLinesParser},
    {"pattern", &CreatePatternParser},
    {"jsonl", &CreateJsonlParser},
    {"syslog", &CreateSyslogParser},
    {"logfmt", &CreateLogfmtParser},
    {"csv", &CreateCsvParser},
    {"xml", &CreateXmlParser},
// {"name", &factory}, entries for the extra parsers (generated).
#include "fbmp_extra_parser_entries.inc"
};
// clang-format on

}  // namespace

std::span<const BuiltinParser> BuiltinParsers() { return kBuiltinParsers; }

}  // namespace fbmp::internal
