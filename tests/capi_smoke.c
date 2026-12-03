/* Author: Ioannis Brant-Ioannidis */

/* The C API compiles as C and works end to end. */

#include <string.h>

#include "fbmp/fbmp_c.h"

int fbmp_capi_smoke(void) {
  const char* data =
      "ts=1 level=warn msg=hello user=bob\n"
      "ts=2 level=info msg=quiet\n";
  fbmp_context* ctx = fbmp_context_create(1);
  fbmp_license_info lic;
  memset(&lic, 0, sizeof(lic));
  lic.size = sizeof(lic);
  if (fbmp_context_license_info(ctx, &lic) != FBMP_OK || !lic.usable) {
    fbmp_context_destroy(ctx);
    return 99;
  }
  fbmp_filter* level = fbmp_filter_attribute("level", 1, "warn", 4, 0);
  fbmp_options opts;
  fbmp_options_init(&opts);
  fbmp_session* s = NULL;
  int failures = 0;
  if (fbmp_session_create(ctx, "logfmt", NULL, 0, level, &opts, &s) !=
      FBMP_OK) {
    return 100;
  }
  fbmp_results* r = fbmp_session_parse_memory(s, "m", data, strlen(data), 9);
  if (fbmp_results_status(r) != FBMP_OK) ++failures;
  if (fbmp_results_count(r) != 1) ++failures;
  fbmp_record rec;
  if (fbmp_results_get(r, 0, &rec) != FBMP_OK) ++failures;
  /* logfmt keeps every key except the time key, in order. */
  if (rec.attribute_count != 3 || !(rec.time_flags & 1)) ++failures;
  fbmp_str k, v;
  if (fbmp_results_attribute(r, 0, 1, &k, &v) != FBMP_OK || k.size != 3 ||
      memcmp(k.data, "msg", 3) != 0 || v.size != 5 ||
      memcmp(v.data, "hello", 5) != 0) {
    ++failures;
  }
  if (fbmp_results_attribute(r, 0, 2, &k, &v) != FBMP_OK || k.size != 4 ||
      memcmp(v.data, "bob", 3) != 0) {
    ++failures;
  }
  if (fbmp_results_attribute(r, 0, 3, &k, &v) != FBMP_INVALID_ARGUMENT) {
    ++failures;
  }
  fbmp_results_destroy(r);

  fbmp_stream* st = fbmp_stream_open(s, "stream", 1);
  fbmp_stream_feed(st, data, 10, 0, 0);
  fbmp_stream_feed(st, data + 10, strlen(data) - 10, 10, 1);
  r = fbmp_stream_finish(st);
  if (fbmp_results_count(r) != 1) ++failures;
  fbmp_results_destroy(r);

  fbmp_session_destroy(s);
  fbmp_filter_destroy(level);
  fbmp_context_destroy(ctx);
  return failures;
}
