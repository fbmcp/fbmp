# Your own parser

A log format the built-in parsers do not cover gets its own parser.
The engine does the rest (reading, slicing, threads, prefilter, filtering, batching), so a parser only turns a block of records into calls on a `RecordSink`.
There are four ways to add one; the engine treats them all as `fbmp::Parser`.

| Way | Where the code lives | Interface |
|---|---|---|
| 1. In the client's C++ code | The application, linked with fbmp by the same compiler | `fbmp::Parser` / `fbmp::LineParser<T>` (`include/fbmp/parser.h`) |
| 2. Compiled into the library | A folder of its own, built with `FBMP_EXTRA_PARSERS` | same as 1 |
| 3. A plugin file (`.dll` / `.dylib` / `.so`) | Built apart, loaded at run time | the C ABI (`include/fbmp/plugin.h`), most easily through the header-only C++ SDK `include/fbmp/plugin_sdk.h` |
| 4. Another language in the same process (C, C#, Python) | The application | the same C ABI, registered with `fbmp_register_parser` |

## The contract

A parser is immutable once built, so one instance serves every thread at once.

| Member | Purpose |
|---|---|
| `name()` | The name. |
| `caps()` | `multiline` (continuation lines join the record before), `splittable` (big inputs may be cut at record starts), `raw_field_text` (attribute values are copied from the bytes unchanged, so attribute filters may feed the prefilter). |
| `ParseBlock(block, sink)` | Parses every record in `[block.begin, block.end)`. Called once per block of many records. Bytes up to `block.readable_end` may be read (SIMD loads past the end). |
| `IsRecordStart(line)` | For multi-line parsers: does this line start a record? Runs on every line, so it must be cheap. |
| `BeginInput(head, spec, &state)` | Optional. Sees the first 64 KB of each input; may build per-input state and return how many header bytes to skip (CSV). |
| `NewThreadState()` | Optional. Per-thread scratch (simdjson's parser, for example). |
| `RequiredContext(attr, value)` | Optional. The text around an attribute value that every matching record contains, for the prefilter (the `pattern` parser returns `[ERROR]` for `level = ERROR` in `[%{level}]`). |

A record is written like this: `sink.Begin(raw, line)`, `sink.SetTime(ns, flags)`, `sink.AddAttribute(key, value)` for text inside the block, `AddAttributeOwned` for text the parser made (copied), `AddAttributeFixedKey` for a constant key (copied once per batch), then `Commit()`, `CommitMalformed()` or `Discard()`.

## 1. `LineParser<T>`: the easy way

`LineParser<T>` generates the per-line loop around one `ParseRecord` call, with no virtual call per line (`parser.h:261`). It frames lines with the SIMD line finder in `include/fbmp/lines.h`.

```cpp
class MyParser : public fbmp::LineParser<MyParser> {
 public:
  std::string_view name() const override { return "my"; }
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::Block&,
                   fbmp::RecordSink& sink) const {
    if (sink.wants_attributes()) sink.AddAttributeFixedKey("message", r.first_line, false);
    return true;  // false: malformed
  }
};
FBMP_REGISTER_PARSER("my", [](const fbmp::ParserConfig&)
    -> fbmp::Result<std::unique_ptr<fbmp::Parser>> { return std::unique_ptr<fbmp::Parser>(new MyParser); });
```

`ParseRecord` may also return `fbmp::Parsed::kSkip` to drop a line silently (a blank line). A multi-line parser adds `bool IsStart(std::string_view line) const` and sets `caps().multiline`.
A session may also use a parser instance directly: `SessionSpec::parser = &my_parser`.

## 2. Compiled into the library

A folder with a `parser.cmake`:

```cmake
fbmp_add_parser(
  NAME     example_kv
  FACTORY  contrib::CreateExampleKvParser
  HEADER   example_kv.h
  SOURCES  example_kv.cc)
```

```sh
cmake --preset release -DFBMP_EXTRA_PARSERS=parsers/contrib/example_kv
```

`cmake/ExtraParsers.cmake` writes two generated include files that `src/parsers/builtin_list.cc` includes, so no core file is edited.
The built-in list is explicit, not self-registering static objects, because a linker drops unused object files from a static library and a self-registering parser could silently disappear.

## 3. Plugin files

A plugin exports one C function, `fbmp_plugin_init(host, registrar)`, and registers its parsers through the host's function table.
Only C types and function pointers cross the boundary, so the plugin may use any compiler or C++ runtime, and it links to nothing from fbmp.
`examples/plugin_colon/` is a complete plugin built with `fbmp::plugin_sdk`.

```cpp
fbmp::Registry::Global().LoadPlugin("plugins/fbmp_colon.dylib");   // one file
fbmp::Registry::Global().LoadPluginDir("plugins");                 // every fbmp_*.dylib / .so / .dll
```

C: `fbmp_plugin_load`, `fbmp_plugin_load_dir`, `fbmp_plugin_unload`.

- **All or nothing.** If init fails or a name is taken, nothing is registered.
- **Versioning.** fbmp refuses a plugin whose exported `fbmp_plugin_abi_version` is another major version (`Unsupported`). Every struct starts with `struct_size`, so a plugin built against an older header keeps working with a newer host of the same major version.
- **Isolation.** POSIX loads with `RTLD_NOW | RTLD_LOCAL`, so one plugin's symbols never replace another's (`src/platform/dynamic_library_posix.cc:30`). Windows uses `LoadLibraryExW` and searches the plugin's own folder first.
- **Lifetime.** Unloading removes the parser names. The file stays mapped until the last session that uses one of its parsers is gone.
- **Cost.** Each sink call from a plugin is one indirect call through `fbmp_sink_api` (`src/plugin/c_parser.cc`). `add_attributes` writes all pairs of a record in one call.

## 4. Another language in the process

`fbmp_register_parser(name, &vtable, user)` adds a parser written against `plugin.h` from the running process.
`examples/csharp/` registers a parser written in C# this way, then parses with it through the C API (run: `FBMP_LIBRARY=$PWD/build/release/libfbmp.dylib dotnet run --project examples/csharp -c Release`).

The global registry is process-wide, and the C API always uses it. Two callers that register different parsers under one name in the same process conflict; register once at start-up. In C++, a session can look names up in a registry of its own instead (`SessionSpec::registry`, `Registry(Registry::Builtins::kExclude)` for an empty one).
