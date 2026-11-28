// Author: Ioannis Brant-Ioannidis

// Loading parser plugins: Registry::LoadPlugin(), LoadPluginDir() and
// UnloadPlugin(), and the host functions a plugin gets (fbmp/plugin.h).

#include "src/plugin/plugin_loader.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "fbmp/parser.h"
#include "fbmp/plugin.h"
#include "fbmp/text_util.h"
#include "src/platform/dynamic_library.h"
#include "src/plugin/c_parser.h"

// What a plugin's fbmp_plugin_init() registers into. Nothing reaches the
// Registry until init has returned and every name was accepted.
struct fbmp_registrar {
  const fbmp::Registry* registry = nullptr;
  std::shared_ptr<const void> library;
  std::vector<
      std::pair<std::string, std::shared_ptr<const fbmp::ParserProvider>>>
      entries;
  std::vector<std::function<void()>> commits;
  fbmp::Status error;  // The first failed register_parser(), if any.
};

namespace fbmp {

namespace {

// Optional export: the FBMP_PLUGIN_ABI_VERSION the plugin was built with.
// fbmp/plugin_sdk.h exports it; a plugin without it is taken as version 1.
constexpr const char* kAbiSymbol = "fbmp_plugin_abi_version";
using AbiVersionFn = uint32_t (*)();

fbmp_status RegisterParser(fbmp_registrar* r, const char* name,
                           const fbmp_parser_vtable* vtable, void* user) {
  if (r == nullptr) return FBMP_INVALID_ARGUMENT;
  Status st;
  const bool bad_args = name == nullptr || *name == '\0' || vtable == nullptr;
  const bool taken =
      !bad_args &&
      (r->registry->Contains(name) ||
       std::any_of(r->entries.begin(), r->entries.end(),
                   [&](const auto& e) { return e.first == name; }));
  if (bad_args || taken) {
    st = Status(StatusCode::kInvalidArgument);
  } else {
    Result<internal::CParserType> type =
        internal::MakeCParserType(name, *vtable, user, r->library);
    if (type.ok()) {
      r->entries.emplace_back(name, std::move(type->provider));
      r->commits.push_back(std::move(type->commit));
    } else {
      st = type.status();
    }
  }
  if (!st.ok() && r->error.ok()) r->error = st;
  return internal::ToCStatus(st.code());
}

int HostParseTime(const char* text, size_t size, fbmp_time_format format,
                  int default_year, int64_t* ns, uint16_t* flags,
                  size_t* consumed) {
  if (text == nullptr && size != 0) return 0;
  if (format < FBMP_TIME_ISO8601 || format > FBMP_TIME_AUTO) return 0;
  ParsedTime t;
  if (!ParseTime(std::string_view(text, size), static_cast<TimeFormat>(format),
                 default_year, &t)) {
    return 0;
  }
  if (ns != nullptr) *ns = t.ns;
  if (flags != nullptr) *flags = t.flags;
  if (consumed != nullptr) *consumed = t.consumed;
  return 1;
}

int HostParseUint64(const char* text, size_t size, uint64_t* out,
                    size_t* consumed) {
  if (text == nullptr && size != 0) return 0;
  uint64_t v = 0;
  size_t used = 0;
  if (!ParseUint64(std::string_view(text, size), &v, &used)) return 0;
  if (out != nullptr) *out = v;
  if (consumed != nullptr) *consumed = used;
  return 1;
}

const fbmp_host_api kHostApi = {
    sizeof(fbmp_host_api), FBMP_PLUGIN_ABI_VERSION, "0.1.0",
    &RegisterParser,       &HostParseTime,          &HostParseUint64,
};

std::string ToUtf8(const std::filesystem::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

}  // namespace

namespace internal {
const fbmp_host_api& HostApi() { return kHostApi; }
}  // namespace internal

Result<PluginInfo> Registry::LoadPlugin(std::string_view path) {
  Result<std::shared_ptr<internal::DynamicLibrary>> lib =
      internal::DynamicLibrary::Open(path);
  if (!lib.ok()) return lib.status();
  const std::shared_ptr<internal::DynamicLibrary>& library = *lib;

  const auto init = reinterpret_cast<fbmp_plugin_init_fn>(
      library->Symbol(FBMP_PLUGIN_INIT_SYMBOL));
  if (init == nullptr) return Status(StatusCode::kNotFound);
  if (const auto abi =
          reinterpret_cast<AbiVersionFn>(library->Symbol(kAbiSymbol));
      abi != nullptr && abi() != FBMP_PLUGIN_ABI_VERSION) {
    return Status(StatusCode::kUnsupported);
  }

  fbmp_registrar registrar;
  registrar.registry = this;
  registrar.library = library;
  const fbmp_status st = init(&kHostApi, &registrar);
  if (st != FBMP_OK) return internal::FromCStatus(st);
  if (!registrar.error.ok()) return registrar.error;

  PluginInfo info;
  info.path = std::string(path);
  for (const auto& e : registrar.entries) info.parsers.push_back(e.first);
  const Status reg = RegisterAll(std::move(registrar.entries));
  if (!reg.ok()) return reg;
  for (const auto& commit : registrar.commits) commit();
  // Every parser type now holds the library; this function's reference
  // goes away here.
  return info;
}

Result<std::vector<PluginInfo>> Registry::LoadPluginDir(std::string_view dir) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root(std::u8string(dir.begin(), dir.end()));
  if (!fs::is_directory(root, ec)) return Status(StatusCode::kInvalidArgument);
  std::vector<std::string> paths;
  fs::directory_iterator it(root, fs::directory_options::skip_permission_denied,
                            ec);
  if (ec) return Status(StatusCode::kIo, ec.value());
  for (; it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) return Status(StatusCode::kIo, ec.value());
    std::error_code fec;
    if (!it->is_regular_file(fec)) continue;
    const std::string name = ToUtf8(it->path().filename());
    if (name.starts_with("fbmp_") && internal::HasSharedLibrarySuffix(name)) {
      paths.push_back(ToUtf8(it->path()));
    }
  }
  std::sort(paths.begin(), paths.end());  // The same order on every OS.

  std::vector<PluginInfo> loaded;
  for (const std::string& p : paths) {
    Result<PluginInfo> info = LoadPlugin(p);
    if (!info.ok()) {
      for (const PluginInfo& done : loaded) (void)UnloadPlugin(done);
      return info.status();
    }
    loaded.push_back(std::move(*info));
  }
  return loaded;
}

Status Registry::UnloadPlugin(const PluginInfo& plugin) {
  Status result;
  for (const std::string& name : plugin.parsers) {
    const Status st = Unregister(name);
    if (!st.ok() && result.ok()) result = st;
  }
  return result;
}

}  // namespace fbmp
