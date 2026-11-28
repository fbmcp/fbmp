// Author: Ioannis Brant-Ioannidis

// Loading shared libraries (.dll / .dylib / .so) at run time.

#ifndef FBMP_SRC_PLATFORM_DYNAMIC_LIBRARY_H_
#define FBMP_SRC_PLATFORM_DYNAMIC_LIBRARY_H_

#include <memory>
#include <string>
#include <string_view>

#include "fbmp/status.h"

namespace fbmp::internal {

// A loaded library. Unloaded when the last reference goes away.
class DynamicLibrary {
 public:
  // Loads `path` (UTF-8). kIo with the OS error number as detail if the
  // file cannot be loaded.
  static Result<std::shared_ptr<DynamicLibrary>> Open(std::string_view path);

  ~DynamicLibrary();
  DynamicLibrary(const DynamicLibrary&) = delete;
  DynamicLibrary& operator=(const DynamicLibrary&) = delete;

  // The address of an exported symbol, or nullptr.
  void* Symbol(const char* name) const;
  const std::string& path() const { return path_; }

 private:
  DynamicLibrary(void* handle, std::string path)
      : handle_(handle), path_(std::move(path)) {}

  void* handle_;
  std::string path_;
};

// True if a file name ends like a shared library of this OS: ".dll" on
// Windows, ".dylib" or ".so" on macOS (CMake MODULE libraries end in
// ".so" there), ".so" elsewhere.
bool HasSharedLibrarySuffix(std::string_view file_name);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_PLATFORM_DYNAMIC_LIBRARY_H_
