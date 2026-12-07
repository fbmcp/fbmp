// Author: Ioannis Brant-Ioannidis

// Names of enums and the version string.

#include "fbmp/fbmp.h"
#include "fbmp/status.h"

namespace fbmp {

std::string_view Version() { return "3.0.0"; }

std::string_view StatusCodeName(StatusCode code) {
  switch (code) {
    case StatusCode::kOk:
      return "Ok";
    case StatusCode::kInvalidArgument:
      return "InvalidArgument";
    case StatusCode::kNotFound:
      return "NotFound";
    case StatusCode::kOutOfMemory:
      return "OutOfMemory";
    case StatusCode::kIo:
      return "Io";
    case StatusCode::kTruncated:
      return "Truncated";
    case StatusCode::kCorrupt:
      return "Corrupt";
    case StatusCode::kChecksumMismatch:
      return "ChecksumMismatch";
    case StatusCode::kUnsupported:
      return "Unsupported";
    case StatusCode::kLimitExceeded:
      return "LimitExceeded";
    case StatusCode::kCancelled:
      return "Cancelled";
    case StatusCode::kAborted:
      return "Aborted";
    case StatusCode::kDecoderFailed:
      return "DecoderFailed";
    case StatusCode::kLicenseMissing:
      return "LicenseMissing";
    case StatusCode::kLicenseInvalid:
      return "LicenseInvalid";
    case StatusCode::kLicenseExpired:
      return "LicenseExpired";
  }
  return "Unknown";
}

}  // namespace fbmp
