// Author: Ioannis Brant-Ioannidis

// The parsers compiled into the library, for the registry (config by name).

#ifndef FBMP_SRC_PARSERS_BUILTIN_H_
#define FBMP_SRC_PARSERS_BUILTIN_H_

#include <memory>
#include <span>
#include <string_view>

#include "fbmp/parser.h"

namespace fbmp::internal {

Result<std::unique_ptr<Parser>> CreateLinesParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreatePatternParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateJsonlParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateSyslogParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateLogfmtParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateCsvParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateXmlParser(const ParserConfig& c);

// "true"/"1"/"yes" -> true, "false"/"0"/"no" -> false, else `fallback`.
bool ConfigBool(const ParserConfig& c, std::string_view key, bool fallback);

// One parser compiled into the library.
struct BuiltinParser {
  std::string_view name;
  ParserFactory factory;
};

// Every parser compiled into the library: the built-ins, then those added
// with the CMake option FBMP_EXTRA_PARSERS (src/parsers/builtin_list.cc).
std::span<const BuiltinParser> BuiltinParsers();

}  // namespace fbmp::internal

#endif  // FBMP_SRC_PARSERS_BUILTIN_H_
