# Parallel parsing with ordered output

fbmp parses one big file on many cores, yet returns records in file order and with the same result for any thread count.
The code is `RunParse` in `src/engine/session.cc:439` and the pool in `src/platform/thread_pool.h`.

## Slices cut at record starts

An input larger than `slice_bytes` (16 MB by default) is cut into slices (`MakeSlices`, `session.cc:170`):

- A cut point at 16 MB moves forward to the next line start, then to the next line where `IsRecordStart()` is true, so a multi-line record (a stack trace) is never split.
- If no record start is found within 1 GB, the cut falls back to a line start.
- The last slice takes the rest when it is at most 1.25 slices long, so no tiny slice is left at the end.
- Cut points depend only on the bytes, so results never depend on thread timing. `tests/engine_test.cc` checks this for 1–8 threads and several slice sizes.
- A format that cannot be cut (CSV with `quoted_newlines`) is one slice.

Small inputs are one slice each, so a list of many small files spreads over the threads the same way.

## One pass per slice

Each slice is read once while its bytes are in the CPU cache: line framing, the SIMD prefilter, parsing and filtering all happen in that pass (operator fusion, as in ggml).
A record that fails the filter is dropped in `Commit()` before the next one is written, so no rejected record ever leaves the worker.

## The thread pool

- **One pool per Context**, made once and reused by every call.
- **Caller runs.** The thread that calls `Parse()` works on the batch too; the pool starts `threads - 1` workers.
- **One atomic counter** hands out the next slice (`batch.next.fetch_add`, `thread_pool.cc:68`), so there is no locked queue on the hot path. Fast threads simply take more slices (ggml's dynamic chunking).
- **Spin, then sleep.** An idle worker spins about 20–50 µs (2000 iterations with a CPU `yield`) before it waits on an atomic, so back-to-back small batches do not pay a thread wake-up each time (`thread_pool.cc:17`).
- **Several callers.** Sessions on different threads may submit at the same time; workers serve the oldest batch first.
- **Per-thread state** (a `SinkCore` and the parser's thread state) lives in a slot per worker, aligned to 64 bytes to avoid false sharing (`ThreadSlot`, `session.cc:433`).

## The sequencer: in-order delivery without waiting

Workers finish slices in any order. The `Sequencer` (`session.cc:305`) marks each slice ready; whichever thread completes the next expected slice delivers it, and any following ready ones, without holding the lock during the callback.
On delivery it:

1. adds the newline count of earlier slices of the same input to the record line numbers (each slice counts from 1),
2. applies `max_records`, truncating the batch that reaches it,
3. calls `on_batch`, or appends the batch to the results,
4. records `kSkipRestOfInput` / `kStopAll`, which make workers skip slices not yet started.

## Skipping slices by time

With `assume_sorted` and a top-level time range, the first record of each slice is parsed first, and slices that cannot hold a match are skipped entirely ([../features/filters.md](../features/filters.md)).

## Loading in parallel

Inputs of a window are loaded in parallel too (`session.cc:506`): memory maps, reads, deflate decoding and UTF-16 conversion run on the pool before slicing.

## Effect

Full parses scale about 3.0–3.3× on 4 Apple M4 performance cores ([benchmarks.md](benchmarks.md)).
The CPU limit ([../features/limits.md](../features/limits.md)) paces this pool without any check inside the parsers.
