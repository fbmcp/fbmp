# Custom Parsers and Plugin System

`fbmp` supports four ways to add custom parsers without modifying core engine code.

## 1. Compile-Time Extra Parsers (`FBMP_EXTRA_PARSERS`)

External parser folders can be compiled directly into `libfbmp` via CMake (`cmake/ExtraParsers.cmake`). Each folder contains a `parser.cmake` calling `fbmp_add_parser`:

```cmake
fbmp_add_parser(
  NAME     example_kv
  FACTORY  contrib::CreateExampleKvParser
  HEADER   example_kv.h
  SOURCES  example_kv.cc)
```

Pass one or more folders (relative to the source root or absolute) at CMake configure time:

```bash
cmake --preset release -DFBMP_EXTRA_PARSERS=parsers/contrib/example_kv
```

CMake appends `SOURCES` to `FBMP_SOURCES` and generates `fbmp_extra_parser_headers.inc` and `fbmp_extra_parser_entries.inc` in `${PROJECT_BINARY_DIR}/generated`, which `src/parsers/builtin_list.cc` includes into `kBuiltinParsers`. See `parsers/contrib/example_kv/` for a complete working example.

## 2. In-Process C++ Parsers (`fbmp/parser.h`)

Applications linking `fbmp` with the same C++20 compiler can implement `fbmp::Parser` or `fbmp::LineParser<Impl>`:

- Derive from `fbmp::LineParser<MyParser>` and implement `name()`, `ParseRecord(const RecordText&, const Block&, RecordSink&) const` (returning `bool` or `fbmp::Parsed`), and optionally `caps()` and `IsStart(std::string_view) const` for multiline records.
- `LineParser<Impl>` generates `ParseBlock()` using `ForEachRecord()` (`include/fbmp/lines.h`) without a virtual call per line, and reports newline counts back to the engine via `block.newlines_out`.
- Register a factory with `Registry::Global().Register(name, factory)` (or the `FBMP_REGISTER_PARSER(name, factory)` macro), or pass an unmanaged `const Parser*` directly in `SessionSpec::parser`.
- A `Parser` instance must be immutable after construction because worker threads call `ParseBlock()` and `IsRecordStart()` concurrently. Per-thread scratch goes in `NewThreadState()` and per-input state (such as a parsed header) goes in `BeginInput()`.

## 3. Standalone Shared-Library Plugins (`fbmp/plugin.h` and `fbmp/plugin_sdk.h`)

Parsers distributed as separate `.so`, `.dylib`, or `.dll` modules use the C ABI in `include/fbmp/plugin.h` (`FBMP_PLUGIN_ABI_VERSION = 1`). Plugins do not link against `libfbmp`; host helper functions (`register_parser`, `parse_time`, `parse_uint64`) are passed in `fbmp_host_api` at load time.

### C++ Header-Only SDK (`fbmp/plugin_sdk.h`)

C++ plugin authors include `fbmp/plugin_sdk.h` (exposed as CMake target `fbmp::plugin_sdk`) and derive from `fbmp::plugin::LineParser<Impl>` or `fbmp::plugin::Parser`:

- Configuration is passed as `fbmp::plugin::Config`. The SDK instantiates `T` via `T::Create(const Config&)` if present, then `T(const Config&)`, then `T()`.
- The `FBMP_PLUGIN(FBMP_PLUGIN_PARSER("name", ClassType), ...)` macro exports `fbmp_plugin_abi_version` and `fbmp_plugin_init`.
- Any C++ exception thrown inside a plugin callback is caught at the C boundary (`BeginInput` returns `FBMP_ABORTED`, `Create` returns `FBMP_INVALID_ARGUMENT`, `ParseBlock` stops the block).
- See `examples/plugin_colon/` for a standalone CMake plugin project.

### Plain C or Other Languages (`fbmp/plugin.h`)

A plugin exports `fbmp_plugin_init(const fbmp_host_api* host, fbmp_registrar* registrar)` and optionally `fbmp_plugin_abi_version(void)`. It populates a `fbmp_parser_vtable` (`struct_size`, required `create` and `parse_block`, optional `destroy`, `caps`, `begin_input`, `new_thread_state`, `destroy_state`, `is_record_start`, `release`) and registers it via `host->register_parser`.

Every struct begins with `struct_size` so plugins built against older headers of ABI version 1 remain compatible with newer hosts.

### In-Process C ABI Registration

C, C#, or Python callers in the same process can register a `fbmp_parser_vtable` directly without loading a separate shared library:

- C++: `Registry::Register(name, vtable, user)`
- C: `fbmp_register_parser(name, vtable, user)` and `fbmp_unregister_parser(name)`
- Host helpers for in-process C ABI parsers are accessible via `fbmp_plugin_host()`.

## 4. Loading and Unloading Plugins (`src/plugin/plugin_loader.cc`)

- **Single file**: `Registry::LoadPlugin(path)` / `fbmp_plugin_load(path, &out)` opens the shared library, checks `fbmp_plugin_abi_version` (if exported), invokes `fbmp_plugin_init`, and commits all registered parsers atomically (`RegisterAll`). If any name is empty, already registered, or duplicated, or if `fbmp_plugin_init` returns a non-OK status, nothing is added.
- **Directory**: `Registry::LoadPluginDir(dir)` / `fbmp_plugin_load_dir(dir, &out)` loads all regular files in sorted name order whose filename starts with `fbmp_` and ends with `.dll` (Windows), `.dylib` or `.so` (macOS), or `.so` (other POSIX). Loading is all-or-nothing: a failure in any plugin unloads every plugin loaded earlier in the same call.
- **Unloading**: `Registry::UnloadPlugin(info)` / `fbmp_plugin_unload(p)` unregisters the plugin's parser names. The underlying `DynamicLibrary` stays mapped via reference counting (`std::shared_ptr<const void>`) until every active `Session` using its parsers is destroyed.
