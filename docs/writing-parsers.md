<!-- Author: Ioannis Brant-Ioannidis -->

# Writing your own parser

fbmp has six built-in parsers. When your logs have another format, you write a parser for it. This page shows the ways to add one, and how to choose.

## Which way to choose

| Way | The parser lives | Built with | Speed | Use it when |
|---|---|---|---|---|
| **A. In-process C++** | in your application's code | the same compiler as fbmp, linked with fbmp | fastest | your application links fbmp and you build both together |
| **B. Compiled into fbmp** | in a folder of its own, compiled into the fbmp library | the fbmp build (`FBMP_EXTRA_PARSERS`) | fastest | the parser should ship inside the fbmp library, available by name to every user (C++, C, C#, ...) |
| **C. Plugin file** | in its own `.dll` / `.dylib` / `.so`, next to the fbmp library | any compiler, against the fbmp headers only | about 1 ns more per record | you use a released fbmp binary and do not want to rebuild it, or several teams ship parsers on their own schedule |
| **D. Another language (C#, ...)** | in your application, in its own language | your language's tools; fbmp is used through its C API | depends on the language; C#: see [below](#d-a-parser-in-c) | your application is not C++, for example a .NET application |

All three give the same records to the client. The engine treats every parser the same way: slicing, threads, the prefilter, streams and filters all work unchanged.

Ways C and D use the same C function tables (`fbmp/plugin.h`), so both work with a released fbmp binary.

You can write a C++ parser class once and use it in ways A, B and C. Only the include and the base class namespace change (`fbmp::` for A and B, `fbmp::plugin::` for C).

## How the parts fit together

```
  A / B: C++ parser                         C: plugin file (any compiler)
  class X : fbmp::LineParser<X>             class X : fbmp::plugin::LineParser<X>
          │                                         │  fbmp/plugin_sdk.h (header-only)
          │                                         ▼
          │                                 C function tables (fbmp/plugin.h)
          │                                         │  only C crosses the boundary
          │                                         ▼
          │                                 adapter inside fbmp: a normal Parser
          ▼                                         ▼
                ParserProvider ──► Registry ──► Session
```

- **`Parser`** (`fbmp/parser.h`) is the one contract the engine knows.
- **`ParserProvider`** makes parsers of one type from their settings. The registry holds one provider per name.
- **`Registry`** maps names to providers. `Registry::Global()` is used unless `SessionSpec::registry` names another one. Make your own with `Registry(Registry::Builtins::kExclude)` for tests, or to keep sets of parsers apart.
- **The plugin ABI** (`fbmp/plugin.h`) is plain C. A plugin file gives fbmp a table of functions, and fbmp wraps it in a normal `Parser`.

## The rules for every parser

- **Immutable.** One parser instance serves every thread at once. Settings are read when it is made. Scratch data goes into a per-thread state (`NewThreadState()`) or a per-input state (`BeginInput()`).
- **You choose the attribute keys.** Document them, so clients know what to look up and filter on.
- **Text you add must point into the block.** Text you made yourself (an unescaped string) goes through `AddAttributeOwned()`, which copies it.
- **Fixed keys** (a string literal, a header name) go through `AddAttributeFixedKey()`. The key is then copied once per batch instead of once per record.
- **`caps()`** tells the engine about the format: `multiline` (continuation lines), `splittable` (big inputs may be cut at record starts) and `raw_field_text` (attribute values appear as they are in the input, so attribute filters can use the fast prefilter).

## A. In-process C++

Write a class, then register it by name, or give an instance to the session directly.

```cpp
#include "fbmp/fbmp.h"
#include "fbmp/parser.h"

class ColonParser final : public fbmp::LineParser<ColonParser> {
 public:
  std::string_view name() const override { return "colon"; }
  fbmp::ParserCaps caps() const override { return {.multiline = true}; }
  bool IsStart(std::string_view line) const { return !line.starts_with(' '); }
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::Block&,
                   fbmp::RecordSink& sink) const {
    const size_t colon = r.first_line.find(": ");
    if (colon == std::string_view::npos) return false;  // malformed
    if (sink.wants_attributes()) {
      sink.AddAttribute(r.first_line.substr(0, colon),
                        r.first_line.substr(colon + 2));
      if (!r.rest.empty()) sink.AddAttributeFixedKey("more", r.rest, false);
    }
    return true;
  }
};

// By name, from anywhere in the program:
FBMP_REGISTER_PARSER("colon", [](const fbmp::ParserConfig&)
    -> fbmp::Result<std::unique_ptr<fbmp::Parser>> {
  return std::unique_ptr<fbmp::Parser>(new ColonParser);
});
```

Settings arrive in the factory. Read them with `fbmp::ConfigValue(config, "key", "fallback")`.

For a factory that needs state (a cache, a connection to a schema service), implement `fbmp::ParserProvider` and register it with `Registry::Register(name, std::shared_ptr<const ParserProvider>)`.

> **Static libraries.** `FBMP_REGISTER_PARSER` runs at program start. If the parser is inside a static library, the linker drops it when nothing else in that object file is used. Then call `Registry::Global().Register(...)` from your `main()` instead, or use way B.

## B. Compiled into fbmp

The parser lives in its own folder, and the fbmp build compiles it in. No fbmp file is edited.

1. Make a folder with the parser, a header that declares its factory, and a `parser.cmake`. The example is [`parsers/contrib/example_kv/`](../parsers/contrib/example_kv):

   ```cmake
   # parsers/contrib/example_kv/parser.cmake
   fbmp_add_parser(
     NAME     example_kv                      # the registry name
     FACTORY  contrib::CreateExampleKvParser  # fully qualified
     HEADER   example_kv.h                    # declares the factory
     SOURCES  example_kv.cc)                  # relative to the folder
   ```

   The factory has the `ParserFactory` signature: `fbmp::Result<std::unique_ptr<fbmp::Parser>>(const fbmp::ParserConfig&)`.

2. Configure fbmp with the folder (a `;` list for several; relative paths start at the fbmp source root):

   ```sh
   cmake --preset release -DFBMP_EXTRA_PARSERS=parsers/contrib/example_kv
   ```

3. The parser is now in `Registry::Global()`, by name, in the static and the shared library. C and C# clients use it with `fbmp_session_create(ctx, "example_kv", ...)`.

The folder can be anywhere: inside this repository (`parsers/contrib/`), or in your own repository with an absolute path.

CMake writes the list of parsers to two generated files that `src/parsers/builtin_list.cc` includes. An explicit list is used, not self-registration, so the linker can never drop a parser.

## C. A plugin file

A plugin is a shared library with one exported function. It is built against the fbmp **headers only** and links to nothing from fbmp. So:
- it works with a released fbmp binary;
- it may use another compiler, C++ standard library or C runtime (for example a Debug plugin in a Release application on Windows);
- one plugin binary loads into any fbmp with the same plugin ABI version.

### Writing it in C++

Use [`fbmp/plugin_sdk.h`](../include/fbmp/plugin_sdk.h). The class looks like way A, with `fbmp::plugin::` types. The full example is [`examples/plugin_colon/`](../examples/plugin_colon):

```cpp
#include "fbmp/plugin_sdk.h"

class ColonParser final : public fbmp::plugin::LineParser<ColonParser> {
 public:
  explicit ColonParser(const fbmp::plugin::Config& config)
      : time_key_(config.Get("time_key", "at")) {}
  fbmp::plugin::ParserCaps caps() const override { return {.multiline = true}; }
  bool IsStart(std::string_view line) const { return !line.starts_with(' '); }
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::plugin::Block& block,
                   fbmp::plugin::RecordSink& sink) const {
    // ... the same as in way A ...
  }
 private:
  std::string time_key_;
};

FBMP_PLUGIN(FBMP_PLUGIN_PARSER("colon", ColonParser))
```

Differences from way A:

| | Way A (`fbmp::`) | Plugin (`fbmp::plugin::`) |
|---|---|---|
| Name | `name()` | the name given to `FBMP_PLUGIN_PARSER` |
| Settings | the factory gets a `ParserConfig` | `static std::unique_ptr<T> Create(const Config&)` (nullptr: bad settings), or a constructor taking `const Config&`, or the default constructor |
| Header | `Result<size_t> BeginInput(...)` | `fbmp_status BeginInput(..., size_t* skip)` |
| Time and numbers | `fbmp::ParseTime`, `fbmp::ParseUint64` | `fbmp::plugin::ParseTime`, `fbmp::plugin::ParseUint64` (run by the host) |
| Line framing | `fbmp/lines.h` | the same header: SIMD framing is compiled into the plugin |

One plugin file may hold several parsers: `FBMP_PLUGIN(FBMP_PLUGIN_PARSER("a", A), FBMP_PLUGIN_PARSER("b", B))`.

A C++ exception that leaves a callback is caught at the boundary: creating the parser then fails, `BeginInput()` fails with `FBMP_ABORTED`, and `ParseBlock()` stops the block.

### Building it

The plugin's CMake project needs only the `fbmp::plugin_sdk` target from the installed package:

```cmake
cmake_minimum_required(VERSION 3.24)
project(my_plugin LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
find_package(fbmp REQUIRED)
add_library(fbmp_colon MODULE colon_plugin.cc)
target_link_libraries(fbmp_colon PRIVATE fbmp::plugin_sdk)
set_target_properties(fbmp_colon PROPERTIES PREFIX "")
```

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/fbmp-install
cmake --build build
```

Name the file `fbmp_<something>` so `LoadPluginDir()` finds it.

### Loading it

```cpp
// C++
fbmp::Result<fbmp::PluginInfo> p = fbmp::Registry::Global().LoadPlugin("plugins/fbmp_colon.dll");
fbmp::Result<std::vector<fbmp::PluginInfo>> all = fbmp::Registry::Global().LoadPluginDir("plugins");
```

```c
/* C */
fbmp_plugin* p = NULL;
fbmp_plugin_load("plugins/fbmp_colon.dll", &p);    /* or fbmp_plugin_load_dir */
/* ... fbmp_session_create(ctx, "colon", ...) ... */
fbmp_plugin_unload(p);
```

What fbmp checks when it loads a plugin:

| Problem | Result |
|---|---|
| The file cannot be loaded | `kIo`, with the OS error number as detail |
| It does not export `fbmp_plugin_init` | `kNotFound` |
| It was built for another plugin ABI version | `kUnsupported` |
| A parser name is already taken, or a function table lacks `create` / `parse_block` | `kInvalidArgument` |
| Its `fbmp_plugin_init` returned an error | that error |

Loading is **all or nothing**: when anything fails, no parser of that plugin is added. `LoadPluginDir()` is all or nothing for the whole folder.

fbmp never loads plugins on its own. Your application decides which files to load, because a plugin runs with the application's rights.

### Unloading

`UnloadPlugin()` (C: `fbmp_plugin_unload()`) removes the plugin's names from the registry. Sessions made before keep working: each parser holds the plugin file, which is unloaded only after the last parser made from it is gone.

### Writing it in C, or another language

The plugin ABI in [`fbmp/plugin.h`](../include/fbmp/plugin.h) is plain C. Fill a `fbmp_parser_vtable` and register it:

```c
#include "fbmp/plugin.h"

static fbmp_status Create(void* user, const fbmp_str* config, size_t pairs, void** self);
static void ParseBlock(const void* self, const fbmp_block* block,
                       const fbmp_sink_api* api, fbmp_sink* sink);

FBMP_PLUGIN_EXPORT fbmp_status fbmp_plugin_init(const fbmp_host_api* host,
                                                fbmp_registrar* registrar) {
  fbmp_parser_vtable vt = {0};
  vt.struct_size = sizeof(vt);
  vt.create = &Create;
  vt.parse_block = &ParseBlock;   /* the others are optional */
  return host->register_parser(registrar, "my", &vt, NULL);
}
```

In `ParseBlock`, walk the lines of `[block->begin, block->end)` and for each record call `api->begin`, then `api->set_time` / `api->add_attribute...`, then `api->commit` (or `commit_malformed`, `discard`). Stop when `api->stopped(sink)` is non-zero.

The same function table also works **without a plugin file**, from the running process. That is how C#, Python or other languages add a parser through the C API:

```c
fbmp_register_parser("my", &vt, user);   /* C API, global registry */
```

```cpp
registry.Register("my", vt, user);        // C++, any registry
```

### ABI rules

- Every struct starts with `struct_size`. fbmp reads only the fields inside it, so a plugin built against an older header keeps working with a newer fbmp of the same `FBMP_PLUGIN_ABI_VERSION`.
- Whoever allocates frees: fbmp calls `destroy()` for a parser instance, `destroy_state()` for states, and `release()` for `user`.
- `release(user)` runs only if registration succeeded. If registration fails, you still own `user`.
- No exception, `longjmp` or panic may leave a callback.
- All callbacks may run on many threads at once with the same `self`.

## D. A parser in C#

A .NET application uses fbmp through its C API (`fbmp/fbmp_c.h`) with P/Invoke. A parser written in C# joins in the same way: it fills the C function table of `fbmp/plugin.h` with `[UnmanagedCallersOnly]` methods and registers it with `fbmp_register_parser()`. fbmp then calls the C# parser from its own worker threads, like any other parser. Slicing, threads, the prefilter and filters all work.

The example in [`examples/csharp/`](../examples/csharp) has three parts:

| File | What it is |
|---|---|
| `Interop.cs` | C# declarations of the C API and the plugin ABI. Every struct is blittable, so nothing is marshalled. |
| `LineParser.cs` | The C# counterpart of `plugin_sdk.h`: a `LineParser` base class, a `RecordSink`, and `ParserRegistration.Register()`. |
| `Program.cs` | A parser for `2024-05-01T12:00:00Z;level=warn;msg=disk full`, registered and used from C#. |

A C# parser looks like this:

```csharp
sealed class SemicolonKvParser : LineParser
{
    public SemicolonKvParser(IReadOnlyDictionary<string, string> settings) { /* read settings */ }

    public override Parsed ParseRecord(ReadOnlySpan<byte> line, int defaultYear, ref RecordSink sink)
    {
        int cut = line.IndexOf((byte)';');
        if (!ParseIsoTime(line[..cut], defaultYear, out long ns, out ushort flags)) return Parsed.Malformed;
        sink.SetTime(ns, flags);
        // ... for each key=value pair:
        sink.AddAttribute(key, value);   // spans into fbmp's buffer: nothing is copied
        return Parsed.Ok;
    }
}

ParserRegistration.Register("semicolon_kv", settings => new SemicolonKvParser(settings));
// Now fbmp_session_create(ctx, "semicolon_kv", ...) works, from C# or any other caller.
```

Run it:

```sh
FBMP_LIBRARY=/path/to/libfbmp.dylib dotnet run --project examples/csharp -c Release
```

How it maps onto the ABI:
- **Ownership.** The factory is kept alive by a `GCHandle` passed as `user`; fbmp frees it through `release()`. Each parser instance is a `GCHandle` passed as `self`, freed through `destroy()`.
- **No copies.** `ReadOnlySpan<byte>` values point into fbmp's input buffer, so `AddAttribute()` passes pointers only. Keys from UTF-8 literals (`"level"u8`) are static data and work as fixed keys.
- **Exceptions** never cross into fbmp: an exception in the constructor makes the session fail with "invalid argument", and an exception in `ParseRecord` ends that block early.
- **Threads.** `ParseRecord` runs on fbmp's threads at the same time. Like every parser, a C# parser must not change its own fields after it is made.

Measured on an Apple M4, 4 threads, 1 million records (49 MB):

| | Time | Throughput |
|---|---|---|
| Every line parsed in C# | 17.7 ms | 2.77 GB/s |
| With `level == "warn"` (fbmp's prefilter skips most lines before C# sees them) | 3.7 ms | 13.4 GB/s |

**As a plugin file.** A C# parser can also be built as a plugin file with .NET Native AOT, by exporting `fbmp_plugin_init` with `[UnmanagedCallersOnly(EntryPoint = "fbmp_plugin_init")]`. The ABI allows it, but this repository does not build or test that setup yet. The tested way is the one above: registering from a running .NET application.

The same approach works for other languages that can export C callbacks: Python (`ctypes` / `cffi`), Rust, Go (cgo), Java (FFM API).

## Speed

Ways A and B call the parser once per block, and `RecordSink` calls are inlined. A plugin pays one indirect call per sink call.

Measured on an Apple M4, one thread, the same "colon" parser in C++ and as a plugin, 7.8 million records (256 MB):

| | Throughput | Per record |
|---|---|---|
| C++ (way A) | 2.06 GB/s | 16.7 ns |
| Plugin (way C) | 1.94 GB/s | 17.7 ns |

To keep the cost low in a plugin, add all attributes of a record with one `AddAttributes()` call (`add_attributes` in C) instead of one call each.

## Testing a parser

- Give the session its own registry, so tests do not share global state:
  ```cpp
  fbmp::Registry registry(fbmp::Registry::Builtins::kExclude);
  registry.LoadPlugin(path);          // or registry.Register(...)
  spec.registry = &registry;
  ```
- Check that the results are the same for 1 and many threads and for small `slice_bytes`, with and without a filter. `tests/plugin_test.cc` does this for the example plugin.
- `fuzz/parsers_fuzzer.cc` runs the example plugin's parser through the plugin ABI; add yours the same way.
