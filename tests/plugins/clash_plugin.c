/* Author: Ioannis Brant-Ioannidis */

/* A test plugin in plain C that registers "clash_other" and then "colon",
 * a name the colon plugin already took: loading it must add nothing. */

#include "fbmp/plugin.h"

static fbmp_status Create(void* user, const fbmp_str* config, size_t pairs,
                          void** self) {
  (void)user;
  (void)config;
  (void)pairs;
  *self = (void*)1;
  return FBMP_OK;
}

static void ParseBlock(const void* self, const fbmp_block* block,
                       const fbmp_sink_api* api, fbmp_sink* sink) {
  (void)self;
  (void)block;
  (void)api;
  (void)sink;
}

FBMP_PLUGIN_EXPORT fbmp_status fbmp_plugin_init(const fbmp_host_api* host,
                                                fbmp_registrar* registrar) {
  fbmp_parser_vtable vt = {0};
  fbmp_status st;
  vt.struct_size = sizeof(vt);
  vt.create = &Create;
  vt.parse_block = &ParseBlock;
  st = host->register_parser(registrar, "clash_other", &vt, NULL);
  if (st != FBMP_OK) return st;
  return host->register_parser(registrar, "colon", &vt, NULL);
}
