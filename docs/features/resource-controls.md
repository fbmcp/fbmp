# Resource Controls, Limits, and Flow Control

`fbmp` bounds CPU usage, thread count, memory consumption, record size, record count, and execution lifetime through `ContextOptions`, `Limits`, `CancelToken`, and `BatchCallback`.

## Context-Level Controls (`ContextOptions`, `src/engine/session.cc`)

`ContextOptions` (C: `fbmp_context_options`) is resolved once in `ResolveContext` when constructing a `Context`:

- **`threads`** (default `0`): Worker thread count per `Parse()` call (including the caller). `0` selects the system's performance core count (`CpuInfo::performance_cores`). Clamped to `[1, kMaxThreads]`.
- **`max_cpu_percent`** (default `100`): Share of all logical CPU cores (`1`–`100`; `0` means `100`; values `> 100` are clamped to `100`). When `< 100`:
  - Thread count is capped at `min(threads, ceil(logical_cpus * max_cpu_percent / 100))`.
  - `ThreadPool` attaches a `CpuGovernor` (`src/platform/cpu_governor.cc`) configured with `busy_cores = logical_cpus * max_cpu_percent / 100.0` and a 100 ms credit window. Before each job, a worker calls `CpuGovernor::Wait()`, sleeping if credit is below zero; after each job, it charges wall-clock execution duration via `CpuGovernor::Charge(busy)`.
- **`memory_budget`** (default `0`): Total memory budget in bytes for decoded/gathered inputs and internal buffers.
  - When `0`, computed as `min(physical_memory / 100 * memory_budget_percent, max_memory_budget)` using `memory_budget_percent` (default `75`, clamped `1`–`100`) and `max_memory_budget` (default `16 GB`).
  - If physical RAM cannot be queried, falls back to `1 GB`.
- **`window_bytes`** (internal, derived from `memory_budget`): `clamp(memory_budget / 2, 64 MB, 1 GB)`. `Session::Parse` processes inputs in windows bounded by both `window_bytes` and `1024` inputs so large multi-file batches stay within budget.

Resolved values can be inspected via `Context::threads()`, `Context::memory_budget()`, `Context::max_cpu_percent()`, and `Context::simd()` (C: `fbmp_context_threads`, `fbmp_context_memory_budget`, `fbmp_context_max_cpu_percent`).

## Session-Level Limits (`Limits`, `include/fbmp/fbmp.h`)

Configured on `SessionSpec::limits`:

- **`max_record_bytes`** (default `16 MB` / `16 << 20`): Maximum byte length of a multi-line record. Continuation lines that would exceed this limit are dropped and the record is marked with `RecordFlags::kRecordTruncated`.
- **`max_input_bytes`** (default `0`): Maximum byte size for inputs that `fbmp` allocates (decoded, gathered multi-range, decompressed, or transcoded from UTF-16 / single-byte to UTF-8). `0` uses the `Context`'s `memory_budget`. Larger inputs fail with `StatusCode::kLimitExceeded`.
- **`max_records`** (default `0`): Maximum number of matching (or tagged) records returned in a single `Parse()` call or `Stream` (`0` = unlimited). The input where the limit is reached finishes with `StatusCode::kOk` (truncated at the exact record); subsequent inputs in the same `Parse()` receive `StatusCode::kCancelled`.

## Cancellation and Callback Flow Control

- **`CancelToken`** (`SessionSpec::cancel`): Thread-safe shared `std::atomic<bool>`. Calling `Cancel()` from any thread stops an in-progress `Parse()` call; uncompleted inputs receive `StatusCode::kCancelled`.
- **`BatchCallback` and `Action`** (`SessionSpec::on_batch`): When set, `Session::Parse` and `Stream` deliver each `RecordBatch` in strict input and file order to `on_batch` on one thread at a time (without retaining batches in `Results`). Returning an `Action` controls execution:
  - `Action::kContinue` (`FBMP_CONTINUE`): Continue parsing.
  - `Action::kSkipRestOfInput` (`FBMP_SKIP_REST_OF_INPUT`): Stop parsing the current input and move to the next input.
  - `Action::kStopGroup` (`FBMP_STOP_GROUP`): Stop the current `Parse()` call (same as `kStopAll` within one `Parse()`).
  - `Action::kStopAll` (`FBMP_STOP_ALL`): Stop all remaining work immediately.
