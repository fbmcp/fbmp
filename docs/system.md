# The fbmcp system, and where fbmp fits

fbmcp turns archives of log files on many machines into filtered rows and charts in a web portal.
It is made of seven repositories that sit side by side (`../fbme`, `../fbmp`, ...).

## The seven parts

| Repository | Language | What it does |
|---|---|---|
| **fbme** | C++20, C API | Extracts the wanted files from ZIP, CAB and nested ZIP/CAB archives. It reports where each file's bytes are (Locations), hands the decoded bytes to a callback (whole or in pieces), or writes the files to a folder. |
| **fbmp** (this repository) | C++20, C API | Parses log files of any format into one record shape, and keeps only the records that pass a filter. |
| **fbmdr** | C++17, C API | Reads JSON or NDJSON records and reports them to CSV, JSON, XLSX, SQLite, DuckDB or any HTTP API. |
| **fbmcp-w** | .NET 10 | The worker ("agent"). It runs a workflow: fbme, then fbmp, then fbmdr, in one process. It has a CLI, an audit trail, and a `serve` mode that takes work from fbmcp-c. |
| **fbmcp-c** | ASP.NET Core, PostgreSQL | The central server. It hands out work to agents, stores workflow configs, run events, audit copies, and the rows and summaries that agents report. |
| **daph** | Angular | The portal. It shows charts of the rows and summaries and edits workflows, all through fbmcp-c. |
| **fbmcp-ai** | ASP.NET Core, C# MCP SDK | AI access. Its MCP server, fbmcp-query, answers questions such as "errors per terminal last week" from fbmcp-c's data. Read-only, keeps no data. |

A separate repository, `fbmcp-l`, issues the signed license tokens that fbmp and fbme check (see [features/licensing.md](features/licensing.md)).

## How they talk

```mermaid
flowchart LR
  subgraph agent["fbmcp-w process (one machine)"]
    W[fbmcp-w .NET] -- P/Invoke, C API --> E[fbme]
    W -- P/Invoke, C API --> P[fbmp]
    W -- P/Invoke, C API --> R[fbmdr]
  end
  W -- "HTTPS agent API: config, work, leases, run events, audit" --> C[fbmcp-c]
  R -- "HTTPS ingest API: rows and summaries (http reporter)" --> C
  D[daph portal] -- "HTTPS operator API /api/v1 + event stream" --> C
  A[fbmcp-query, fbmcp-ai] -- "HTTPS operator API /api/v1, GET only" --> C
  AI[AI assistants] -- MCP --> A
```

- **Libraries.** fbme, fbmp and fbmdr do not know each other. Each has a C API (`include/fbmp/fbmp_c.h` here). fbmcp-w loads all three as native libraries and calls them through P/Invoke (`fbmcp-w/src/Fbmcp.Native/Fbmp/`).
- **fbme → fbmp.** fbmcp-w is the glue. Depending on how fbme delivered a file, it calls a different fbmp input:
  - a stored file in Locations mode → `fbmp_session_parse_ranges` (parsed in place from the archive) or `fbmp_session_parse_compressed` with the stored codec (to check the CRC);
  - a deflate file in Locations mode → `fbmp_session_parse_compressed` (fbmp decodes it and checks the CRC);
  - a file fbme decodes in pieces (MSZIP, LZX, nested archives) → one `fbmp_stream` per file, fed with `fbmp_stream_feed`; fbmp's action goes back to fbme as its callback action;
  - a file written to a folder → `fbmp_session_parse_files`.
  The same mapping exists in C++ in this repository as an example: `examples/fbme_bridge.h`.
- **fbmp → fbmdr.** fbmcp-w reads the records from fbmp's results, writes each as one NDJSON line, and feeds the lines to fbmdr.
- **AI access.** fbmcp-query, the MCP server in fbmcp-ai, only reads fbmcp-c's operator API. It keeps no data, never talks to agents, and calls fbmcp-c as the signed-in user: Keycloak exchanges the user's token for one meant for fbmcp-c, so fbmcp-c still decides what each user may read. See [fbmcp-query](../../fbmcp-ai/mcp/fbmcp-query).
- **HTTP.** Only fbmcp-w, fbmdr's `http` reporter, daph and fbmcp-query make network calls. fbmp makes none.

## Where fbmp fits

fbmp is the middle stage of a workflow: **bytes of a log file in, filtered records out**.
It reads files, byte ranges inside an archive, deflate-compressed ranges, memory, or a stream of pieces.
It returns columnar batches of records in memory to its caller.
It writes no files and has no configuration file: the caller passes a parser name, its settings, a filter and options.

Inside fbmcp-w, the workflow's `parse` section becomes fbmp calls: the parser name and settings, the filter tree, `fbmp_options` and `fbmp_context_options`, and plugin files to load.

See [architecture.md](architecture.md) for the inside of fbmp, and [data-flow.md](data-flow.md) for one input followed end to end.
