# Build settings for speed

How the library is compiled matters as much as the code.
The flags are in `cmake/FbmpFlags.cmake` and `cmake/Pgo.cmake`.

| Setting | Effect |
|---|---|
| `-O3` (MSVC `/O2 /Oi /Ob3`) | Full optimisation in `Release` and `RelWithDebInfo`. |
| `FBMP_LTO=ON` (default) | Link-time optimisation, so calls across files (engine → parser → sink) can inline. Off for sanitizer builds. |
| `-fno-exceptions -fno-rtti` (MSVC `/EHs-c- /GR-`) | No unwind tables or type info in the library. Errors travel as `Status` and `Result<T>` (`include/fbmp/status.h`). simdjson is built with `SIMDJSON_EXCEPTIONS=0`. |
| Hidden visibility | Only `FBMP_API` symbols are exported, which lets the compiler optimise the rest freely. |
| `FBMP_INLINE` (`always_inline` / `__forceinline`) | Forces the hot sink calls and the line framer inline. |
| PGO | Optional profile-guided build, trained on the benchmark. |

## Profile-guided build

```sh
cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
cmake --preset pgo-use && cmake --build --preset pgo-use
```

`pgo-train` runs `fbmp_bench 64` with profiling on and merges the profile with `llvm-profdata`; `pgo-use` builds with it. The profile covers the library and the vendored libdeflate.
The benchmark needs a usable license (see [benchmarks.md](benchmarks.md)). The `pgo-gen` preset turns tests off, which also leaves out the test license key, and the production key list (`src/license/pubkeys.generated.h`) is empty today. So `pgo-train` only works once a production key is compiled in, or with `-DFBMP_ENABLE_TEST_LICENSE_KEY=ON` added for the training build and `FBMP_LICENSE` set.

## Third-party code

simdjson and libdeflate are vendored unchanged and compiled with the library. libdeflate's symbols are renamed to `fbmp_libdeflate_*` (`cmake/libdeflate_prefix.h`), so they cannot clash with fbme's copy in the same process.
libdeflate picks its CPU-specific code on first use; fbmp warms it up once when a Context is made, so two worker threads never race on that first call (`WarmLibdeflate`, `src/engine/session.cc:35`).
