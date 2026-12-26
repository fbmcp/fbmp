# System Architecture (`fbmcp-suite` Integration)

`fbmp` is a Layer 1 native C++20 engine in `fbmcp-suite`. It provides high-throughput log and structured text parsing to the ingestion agent (`fbmcp-w`), the embedded workflow sandbox in the control plane (`fbmcp-c`), and the local parser MCP server (`fbmp-mcp`).

## Position in `fbmcp-suite`

```
                    ┌──────────────────────────────────────────┐
                    │         fbmcp-l (License Toolchain)      │
                    │   Issues fbmp.lic & integrity artifacts  │
                    └────────────────────┬─────────────────────┘
                                         │ fbmp.lic (FBM1 Ed25519)
                                         ▼
┌─────────────────────────────────────────────────────────────────────────┐
│                      Layer 1: Native C++ Engines                        │
│  fbme (archives) │ fbmp (log/text) │ fbma (HTTP) │ fbmq (DB) │ fbmdr    │
└─────────────────────────┬──────────────────────────────┬────────────────┘
                          │ P/Invoke (libfbmp)           │ P/Invoke (libfbmp)
                          ▼                              ▼
        ┌──────────────────────────────────┐   ┌──────────────────┐
        │     fbmcp-w (Ingestion Agent)    │   │     fbmp-mcp     │
        │  Fbmcp.Native -> bindings/csharp │   │  (Local Engine   │
        │  (NativeAOT binary: fbmcp)       │   │   MCP Server)    │
        └────────┬────────────────┬────────┘   └──────────────────┘
                 │                │
     HTTP(S)     │                │ Embedded at /app/fbmcp-w/fbmcp
     ingest      │                │ (Explain sessions for sandbox)
     segments    ▼                ▼
        ┌──────────────────────────────────┐
        │   fbmcp-c (Control Plane API)    │
        │  PostgreSQL 17 · Workflow Sandbox│
        └──────────────────────────────────┘
```

## Suite Integration Points

### 1. Ingestion Agent (`fbmcp-w` via `Fbmcp.Native`)

`fbmcp-w` is a .NET 10 NativeAOT executable (`fbmcp`) that reads archives, files, web APIs, databases, and external plugs, parses records, evaluates rules via `fbmdr`, emits signed audit records, and pushes ingest segments over HTTP(S) to `fbmcp-c`.

- `fbmcp-w`'s `Fbmcp.Native` layer loads `libfbmp` via the C# bindings in `bindings/csharp/Fbmp` (`Fbmp.csproj`).
- `bindings/csharp/Fbmp/Fbmp.csproj` declares `InternalsVisibleTo` for `Fbmcp.Native.Tests`, which verifies that the C# interop struct layouts match `include/fbmp/fbmp_c.h`.
- `FbmpLibrary` resolves the native library in order: `FBMP_LIBRARY` environment variable, `runtimes/<rid>/native/<libfbmp>` next to the executable, and then standard .NET native library search paths.
- When processing archive entries extracted or indexed by `fbme`, `fbmcp-w` feeds either raw file ranges (`fbmp_session_parse_ranges`), raw deflate-compressed ranges (`fbmp_session_parse_compressed`), or incremental decoded byte chunks (`fbmp_stream_open` / `fbmp_stream_feed` / `fbmp_stream_finish`) directly into `fbmp`.
- `fbmcp-w` can also call `fbmp_attest` to verify the runtime cryptographic integrity and public key identity of the loaded `libfbmp` binary.

### 2. Workflow Sandbox (`fbmcp-c` + Embedded `fbmcp-w`)

`fbmcp-c` embeds the `fbmcp-w` binary (with `libfbmp` under its `runtimes/<rid>/native/` directory) at `/app/fbmcp-w/fbmcp` to run workflow sandbox tests against uploaded sample logs.

- In sandbox mode, `fbmcp-w` opens an `fbmp` explain session (`fbmp_session_create_explain`) with the workflow's filter, match tags, per-condition probes (up to 4,096), and a session-wide `record_limit`.
- Explain sessions disable prefiltering and `assume_sorted` skipping, keep every record (including malformed lines), and return per-record tag masks and probe bitmasks so the control plane and `daph` UI can show exactly which conditions passed or failed on each line.

### 3. Local Engine MCP Server (`fbmp-mcp`)

Within `fbmcp-ai/mcp/fbmp-mcp`, `libfbmp` is loaded directly to expose `fbmp`'s parsers, filtering, and inspection capabilities over the Model Context Protocol for local agent workflows.

### 4. Licensing and Binary Integrity (`fbmcp-l`)

- `fbmcp-l` (`Fbmcp.LicenseTool`) generates signed `FBM1` license tokens for product `"fbmp"` (`fbmp.lic`).
- `libfbmp` verifies tokens offline against its compiled-in Ed25519 production public keys (`src/license/pubkeys.generated.h`) and enforces `max_major >= 4` and the `FBMP_BUILD_EPOCH` clock-skew floor.
- Release packages can be signed and verified with `scripts/sign-manifest.mjs` and `scripts/verify-manifest.mjs`, producing `integrity.json` (`FBMINT1` Ed25519-signed SHA-512 manifest covering all package files).

### 5. Container Packaging (`fbmcp-docker/fbmcp-w/Dockerfile`)

In `fbmcp-docker/fbmcp-w/Dockerfile`:

- The multi-arch Linux build stage (`mcr.microsoft.com/dotnet/sdk:10.0-noble`) installs `build-essential`, `cmake`, `ninja-build`, `clang`, `patchelf`, and `libpcre2-dev`.
- The `fbmp` source tree is copied to `/src/fbmp` alongside `fbme`, `fbma`, `fbmq`, `fbmdr`, and `fbmcp-w`.
- `fbmcp-w/scripts/build-native.sh` builds `libfbmp` (and the other Layer 1 native engines) and places the shared libraries into the NativeAOT publish output under `/out/runtimes/<rid>/native/`.
- The runtime image (`mcr.microsoft.com/dotnet/runtime-deps:10.0-noble`) copies `/out/fbmcp` and `/out/runtimes` into `/opt/fbmcp/` and runs `/opt/fbmcp/fbmcp version --config /opt/fbmcp/smoke.json` as a build-time verification that native libraries load cleanly.
- In `docker-compose.yml`, the `fbmcp-w` container runs with `network_mode: "service:fbmcp-c"` and sends parsed, rule-evaluated ingest segments to `fbmcp-c` over loopback (`http://127.0.0.1:5080`).
