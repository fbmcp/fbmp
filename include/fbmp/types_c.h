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
  FBMP_DECODER_FAILED,
  FBMP_LICENSE_MISSING,
  FBMP_LICENSE_INVALID,
  FBMP_LICENSE_EXPIRED
} fbmp_status;

/* Same values as fbmp::LicenseState. */
typedef enum fbmp_license_state {
  FBMP_LICENSE_STATE_VALID = 0,
  FBMP_LICENSE_STATE_EXPIRING_SOON = 1,
  FBMP_LICENSE_STATE_GRACE_PERIOD = 2,
  FBMP_LICENSE_STATE_MISSING = 3,
  FBMP_LICENSE_STATE_INVALID_FORMAT = 4,
  FBMP_LICENSE_STATE_UNKNOWN_KEY = 5,
  FBMP_LICENSE_STATE_INVALID_SIGNATURE = 6,
  FBMP_LICENSE_STATE_WRONG_PRODUCT = 7,
  FBMP_LICENSE_STATE_UNSUPPORTED_VERSION = 8,
  FBMP_LICENSE_STATE_REVOKED = 9,
  FBMP_LICENSE_STATE_CLOCK_SKEW = 10,
  FBMP_LICENSE_STATE_NOT_YET_VALID = 11,
  FBMP_LICENSE_STATE_EXPIRED = 12
} fbmp_license_state;

/* Text that is not NUL-terminated: use data and size. */
typedef struct fbmp_str {
  const char* data;
  size_t size;
} fbmp_str;

#ifdef __cplusplus
}
#endif

#endif /* FBMP_INCLUDE_FBMP_TYPES_C_H_ */
