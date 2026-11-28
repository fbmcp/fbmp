/* Author: Ioannis Brant-Ioannidis */

/* A test plugin that says it was built for a future plugin ABI: the host
 * must refuse it before calling fbmp_plugin_init. */

#include "fbmp/plugin.h"

FBMP_PLUGIN_EXPORT uint32_t fbmp_plugin_abi_version(void) {
  return FBMP_PLUGIN_ABI_VERSION + 1;
}

FBMP_PLUGIN_EXPORT fbmp_status fbmp_plugin_init(const fbmp_host_api* host,
                                                fbmp_registrar* registrar) {
  (void)host;
  (void)registrar;
  return FBMP_ABORTED; /* Never reached. */
}
