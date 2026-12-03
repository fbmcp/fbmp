# CPU and memory limits

A `Context` has limits that every session made from it shares.
They are resolved once by `ResolveContext` (`src/engine/session.cc:64`); `ctx.threads()`, `ctx.memory_budget()` and `ctx.max_cpu_percent()` return the resolved values.

| `ContextOptions` (C: `fbmp_context_options`) | Default | Meaning |
|---|---|---|
| `threads` | performance cores | Threads per `Parse()` call, the caller included. At most 64. |
| `max_cpu_percent` | 100 | Share of all logical cores fbmp may keep busy, 1–100. |
| `memory_budget` | see below | Bytes fbmp may hold at once for decoded and gathered inputs and its buffers. |
| `memory_budget_percent` | 75 | Share of RAM for the default budget. |
| `max_memory_budget` | 16 GB | Upper bound of the default budget. |

## Threads

The default is the number of performance cores: on Apple silicon `hw.perflevel0.physicalcpu`, on Windows the cores of the highest efficiency class, elsewhere all logical CPUs (`src/platform/cpu.cc`).
The pool is created once per Context and reused by every call ([../performance/parallelism.md](../performance/parallelism.md)).

## Memory budget

The default budget is `memory_budget_percent` of RAM, at most `max_memory_budget`, or 1 GB if RAM cannot be read.
It is used in two places:

- **Windows of inputs.** `Parse()` takes the inputs in windows: at most 1024 inputs, and at most half the budget (clamped to 64 MB – 1 GB) of inputs that fbmp must hold in memory (deflate-decoded, decoder output, several gathered ranges). A window is loaded, parsed and delivered before the next one is loaded (`session.cc:480`). Memory-mapped files and in-place ranges do not count, because the OS can drop their pages.
- **Per-input limit.** An input that fbmp would have to hold in memory and that is larger than `limits.max_input_bytes` (default: the budget) fails with `LimitExceeded` instead of exhausting RAM.

The 75% default matches fbme, which feeds fbmp in the same process.

## CPU limit

`max_cpu_percent` caps fbmp's own threads, not other programs. It works in two steps:

1. **Fewer threads.** The pool gets at most `ceil(logical cores × percent / 100)` threads.
2. **Pacing.** The thread count alone overshoots: 90% of 4 cores is 3.6 cores, but only 3 or 4 threads can run. So the pool shares a credit of CPU time (`src/platform/cpu_governor.h`):
   - The credit grows with wall time at 3.6 core-seconds per second, up to 100 ms worth, so idle time cannot be saved up for a long burst.
   - Each job's run time is taken from the credit. A thread that finds the credit below zero sleeps until it is back at zero.
   - Jobs are slices of about 16 MB (milliseconds each), so the pauses are short and no check is needed inside the parsers.
   - Run time is wall time around each job (a steady clock), the same on every OS. Time a job spends waiting on I/O counts as busy, so real CPU use can only be lower than the limit.

At 100%, or when the allowed cores are not fewer than the threads, the pool has no governor at all (`src/platform/thread_pool.cc:46`).

## Example

```cpp
fbmp::Context ctx({.max_cpu_percent = 50, .memory_budget = uint64_t{2} << 30});
```

```c
fbmp_context_options o;
fbmp_context_options_init(&o);
o.max_cpu_percent = 50;
o.memory_budget = 2ull << 30;
fbmp_context* ctx = fbmp_context_create_with(&o);
```
