// Author: Ioannis Brant-Ioannidis

// DynamicLibrary on Windows: LoadLibraryExW / GetProcAddress.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "src/platform/dynamic_library.h"
#include "src/platform/win_path.h"

namespace fbmp::internal {

Result<std::shared_ptr<DynamicLibrary>> DynamicLibrary::Open(
    std::string_view path) {
  std::wstring wide;
  if (!Utf8ToWidePath(path, wide)) {
    return Status(StatusCode::kInvalidArgument);
  }
  // Look for the plugin's own dependencies next to it first. That flag
  // needs an absolute path; a relative one is loaded the classic way.
  HMODULE module = LoadLibraryExW(
      wide.c_str(), nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (module == nullptr && GetLastError() == ERROR_INVALID_PARAMETER) {
    module = LoadLibraryExW(wide.c_str(), nullptr, 0);
  }
  if (module == nullptr) {
    return Status(StatusCode::kIo, static_cast<int64_t>(GetLastError()));
  }
  return std::shared_ptr<DynamicLibrary>(
      new DynamicLibrary(module, std::string(path)));
}

DynamicLibrary::~DynamicLibrary() {
  if (handle_ != nullptr) FreeLibrary(static_cast<HMODULE>(handle_));
}

void* DynamicLibrary::Symbol(const char* name) const {
  return reinterpret_cast<void*>(
      GetProcAddress(static_cast<HMODULE>(handle_), name));
}

bool HasSharedLibrarySuffix(std::string_view file_name) {
  if (file_name.size() < 4) return false;
  const std::string_view ext = file_name.substr(file_name.size() - 4);
  return ext.size() == 4 && ext[0] == '.' && (ext[1] | 0x20) == 'd' &&
         (ext[2] | 0x20) == 'l' && (ext[3] | 0x20) == 'l';
}

}  // namespace fbmp::internal
