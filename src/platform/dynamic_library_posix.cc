// Author: Ioannis Brant-Ioannidis

// DynamicLibrary on POSIX: dlopen / dlsym.

#include <dlfcn.h>

#include <cerrno>

#include "src/platform/dynamic_library.h"

// AddressSanitizer keeps the shadow memory of an unloaded library's
// globals. When another library is later mapped at the same address, ASan
// reports false overflows on its globals. Sanitized builds therefore keep
// libraries mapped.
#if defined(__SANITIZE_ADDRESS__)
#define FBMP_KEEP_LIBRARIES_MAPPED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FBMP_KEEP_LIBRARIES_MAPPED 1
#endif
#endif

namespace fbmp::internal {

Result<std::shared_ptr<DynamicLibrary>> DynamicLibrary::Open(
    std::string_view path) {
  if (path.empty()) return Status(StatusCode::kInvalidArgument);
  std::string p(path);
  // RTLD_LOCAL: a plugin's symbols never replace another plugin's.
  void* handle = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    return Status(StatusCode::kIo, errno != 0 ? errno : ENOENT);
  }
  return std::shared_ptr<DynamicLibrary>(
      new DynamicLibrary(handle, std::move(p)));
}

DynamicLibrary::~DynamicLibrary() {
#if !defined(FBMP_KEEP_LIBRARIES_MAPPED)
  if (handle_ != nullptr) dlclose(handle_);
#endif
}

void* DynamicLibrary::Symbol(const char* name) const {
  return dlsym(handle_, name);
}

bool HasSharedLibrarySuffix(std::string_view file_name) {
#if defined(__APPLE__)
  if (file_name.ends_with(".dylib")) return true;
#endif
  return file_name.ends_with(".so");
}

}  // namespace fbmp::internal
