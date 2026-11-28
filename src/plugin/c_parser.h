// Author: Ioannis Brant-Ioannidis

// Adapts parser types written against the C ABI (fbmp/plugin.h) to the C++
// Parser contract, so the engine treats them like any other parser.

#ifndef FBMP_SRC_PLUGIN_C_PARSER_H_
#define FBMP_SRC_PLUGIN_C_PARSER_H_

#include <functional>
#include <memory>
#include <string_view>

#include "fbmp/parser.h"
#include "fbmp/plugin.h"

namespace fbmp::internal {

// A C parser type ready to register.
struct CParserType {
  std::shared_ptr<const ParserProvider> provider;
  // Call once the provider is registered. From then on the host owns
  // `user`: release(user) runs when the provider and every parser made
  // from it are gone. Without this call the caller still owns `user`.
  std::function<void()> commit;
};

// Makes parsers through `vtable` (copied). `keep_alive` (the plugin's
// library, or null) is held until the provider and every parser made from
// it are gone. kInvalidArgument if the vtable lacks create or parse_block.
Result<CParserType> MakeCParserType(std::string_view name,
                                    const fbmp_parser_vtable& vtable,
                                    void* user,
                                    std::shared_ptr<const void> keep_alive);

// The sink function table given to C parsers. fbmp_sink* is a RecordSink*.
const fbmp_sink_api& CSinkApi();

// The C status for a C++ one and back.
fbmp_status ToCStatus(StatusCode code);
Status FromCStatus(fbmp_status status);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_PLUGIN_C_PARSER_H_
