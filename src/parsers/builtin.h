// Factories of the built-in parsers for the registry (config by name).

#ifndef FBMP_SRC_PARSERS_BUILTIN_H_
#define FBMP_SRC_PARSERS_BUILTIN_H_

#include <memory>

#include "fbmp/parser.h"

namespace fbmp::internal {

Result<std::unique_ptr<Parser>> CreatePatternParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateJsonlParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateSyslogParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateLogfmtParser(const ParserConfig& c);
Result<std::unique_ptr<Parser>> CreateCsvParser(const ParserConfig& c);

// "true"/"1"/"yes" -> true, "false"/"0"/"no" -> false, else `fallback`.
bool ConfigBool(const ParserConfig& c, std::string_view key, bool fallback);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_PARSERS_BUILTIN_H_
