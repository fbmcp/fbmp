// Author: Ioannis Brant-Ioannidis

// The host function table given to plugins.

#ifndef FBMP_SRC_PLUGIN_PLUGIN_LOADER_H_
#define FBMP_SRC_PLUGIN_PLUGIN_LOADER_H_

#include "fbmp/plugin.h"

namespace fbmp::internal {

const fbmp_host_api& HostApi();

}  // namespace fbmp::internal

#endif  // FBMP_SRC_PLUGIN_PLUGIN_LOADER_H_
