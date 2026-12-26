# Documentation Index

Map of all documentation in the `fbmp` repository.

## Overview and Agent Rules

- [README.md](./README.md) — Starter overview of what `fbmp` does, prerequisites, and build/test commands.
- [AGENTS.md](./AGENTS.md) — Mandatory rules for agents modifying or documenting `fbmp`, including repository layout and build/test/lint commands.

## Architecture

- [docs/architecture.md](./docs/architecture.md) — Internal architecture of `fbmp`: engine pipeline, parser registry, vendored dependencies, SIMD kernels, streaming, C ABI, licensing, and build hardening.
- [docs/system-architecture.md](./docs/system-architecture.md) — How `fbmp` integrates into `fbmcp-suite` across `fbmcp-w`, `fbmp-mcp`, `fbmcp-c`, `fbmcp-l`, and `fbmcp-docker`.

## Features

- [docs/features/builtin-parsers.md](./docs/features/builtin-parsers.md) — Built-in parsers (`lines`, `pattern`, `jsonl`, `syslog`, `logfmt`, `csv`, `xml`), their configuration keys, capabilities, and emitted attributes.
- [docs/features/custom-parsers.md](./docs/features/custom-parsers.md) — Extending `fbmp` with `FBMP_EXTRA_PARSERS`, in-process registration, the C plugin ABI (`fbmp/plugin.h`), and the header-only C++ plugin SDK (`fbmp/plugin_sdk.h`).
- [docs/features/filtering-and-tags.md](./docs/features/filtering-and-tags.md) — Filter expressions, compilation passes, PCRE2 regex support, SIMD literal prefiltering, sorted-input skipping, and match tags.
- [docs/features/explain-sessions.md](./docs/features/explain-sessions.md) — Explain sessions, per-record probe evaluation (up to 4,096 probes), malformed-record retention, and session-wide record limits.
- [docs/features/inputs-and-streaming.md](./docs/features/inputs-and-streaming.md) — Batch input types (files, folders, memory, archive ranges, deflate-compressed ranges, custom decoders) and incremental `Stream` processing.
- [docs/features/encodings-and-timestamps.md](./docs/features/encodings-and-timestamps.md) — Character encoding detection and transcoding to UTF-8, timestamp parsing formats, strftime layouts, and IANA/offset time zones.
- [docs/features/native-interop.md](./docs/features/native-interop.md) — C11 ABI (`fbmp_c.h`), zero-copy columnar batch views, NativeAOT-compatible C# bindings (`bindings/csharp/Fbmp`), and usage examples.
- [docs/features/licensing-and-integrity.md](./docs/features/licensing-and-integrity.md) — Offline Ed25519 `FBM1` license verification, runtime attestation (`fbmp_attest`), and `FBMINT1` package manifest signing and verification.
- [docs/features/resource-controls.md](./docs/features/resource-controls.md) — Thread pool sizing, memory budgets, `CpuGovernor` CPU capping, record/input limits, cancellation tokens, and callback flow control.
