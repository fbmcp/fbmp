// Author: Ioannis Brant-Ioannidis

// "example_kv": an example of a parser compiled into fbmp from outside
// src/parsers/ (CMake option FBMP_EXTRA_PARSERS).
//
// Lines look like "2024-05-01T12:00:00Z|level=warn|msg=disk full": an
// ISO 8601 timestamp, then '|'-separated key=value pairs.
// Attributes: one per pair, with its key as written.
// Settings: "separator" (one character, default "|").

#ifndef FBMP_PARSERS_CONTRIB_EXAMPLE_KV_EXAMPLE_KV_H_
#define FBMP_PARSERS_CONTRIB_EXAMPLE_KV_EXAMPLE_KV_H_

#include <memory>

#include "fbmp/parser.h"

namespace contrib {

fbmp::Result<std::unique_ptr<fbmp::Parser>> CreateExampleKvParser(
    const fbmp::ParserConfig& config);

}  // namespace contrib

#endif  // FBMP_PARSERS_CONTRIB_EXAMPLE_KV_EXAMPLE_KV_H_
