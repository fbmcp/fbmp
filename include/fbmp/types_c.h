// Author: Ioannis Brant-Ioannidis

/* C types shared by the C API (fbmp_c.h) and the plugin ABI (plugin.h).
 * Plain C with no dependency on the library, so a plugin can include it
 * without linking to fbmp. */

#ifndef FBMP_INCLUDE_FBMP_TYPES_C_H_
#define FBMP_INCLUDE_FBMP_TYPES_C_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Same values as fbmp::StatusCode. */
typedef enum fbmp_status {
  FBMP_OK = 0,
  FBMP_INVALID_ARGUMENT,
  FBMP_NOT_FOUND,
  FBMP_OUT_OF_MEMORY,
  FBMP_IO,
  FBMP_TRUNCATED,
  FBMP_CORRUPT,
  FBMP_CHECKSUM_MISMATCH,
  FBMP_UNSUPPORTED,
  FBMP_LIMIT_EXCEEDED,
  FBMP_CANCELLED,
  FBMP_ABORTED,
  FBMP_DECODER_FAILED
} fbmp_status;

/* Text that is not NUL-terminated: use data and size. */
typedef struct fbmp_str {
  const char* data;
  size_t size;
} fbmp_str;

#ifdef __cplusplus
}
#endif

#endif /* FBMP_INCLUDE_FBMP_TYPES_C_H_ */
