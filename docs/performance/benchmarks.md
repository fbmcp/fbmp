# Benchmarks

`bench/bench_main.cc` builds `fbmp_bench`, a harness that measures fbmp on generated logs.

## Run

```sh
cmake --preset release && cmake --build --preset release
export FBMP_LICENSE="$(cat ../fbmcp-l/fbmp/issued/fbmcp-ci.lic)"   # a real fbmp license
build/release/bench/fbmp_bench 128            # [size_mb] [data_dir]
```

Every build trusts only real keys. Without a usable license every session fails and the harness exits with `session failed`.

## What it measures

1. **Data.** For each format (`pattern`, `logfmt`, `jsonl`, `syslog`, `csv`) it writes `size_mb` MB of synthetic log with a fixed random seed into `data_dir` (default: the temp folder), once. Levels are INFO, DEBUG, WARN or ERROR; about 0.5% of messages contain `deadlock`; 1 in 50 `pattern` records has a 3-line Java stack trace.
2. **Runs.** Each run parses the file from the page cache in callback mode, counting records. Each is timed 3 times and the best is printed as GB/s of input and million records per second.
3. **Two contexts.** Every workload runs on 1 thread and on all performance cores.

| Row | What it shows |
|---|---|
| `kernel: count newlines (in memory)` | The raw SIMD byte counter on a buffer: the memory-bandwidth ceiling. |
| `lines: frame + build, keep none` | Framing every line and building a record, with nothing projected and a filter that rejects all: the per-record floor. |
| `pattern: Contains("deadlock")` | A selective literal filter: the prefilter case. |
| `pattern: AttrEquals(level, ERROR)` | An attribute filter that feeds the prefilter through `[ERROR]`. |
| `pattern: ERROR + tags deadlock, WARN` | The same filter with two match tags ([../features/filters.md](../features/filters.md#match-tags)): what tags cost. The prefilter now also looks for `deadlock` and `[WARN]`, and about 1 in 3 records is kept (ERROR or WARN). |
| `<format>: full parse, keep all` | Every record parsed and kept. |
| `baseline: rg / grep -c -F deadlock` | The same literal count with ripgrep and grep, when installed. |

## Last recorded numbers

From the previous README (Apple M4, 128 MB per format, page cache). They were not re-measured for this page, and the code has changed since (for example the license check), so treat them as indicative.

| Workload | 1 core | 4 P-cores |
|---|---|---|
| Newline-count kernel (in memory) | 54 GB/s | |
| `Contains("deadlock")` (0.5% match) | 10.0 GB/s | 19.1 GB/s |
| `rg -c -F deadlock` on the same file | 7.1 GB/s | |
| `AttrEquals("level", "ERROR")` (17% match) | 2.96 GB/s | 8.4 GB/s |
| `pattern`, full parse | 1.38 GB/s (12.5 M rec/s) | 4.2 GB/s |
| `logfmt`, full parse | 1.23 GB/s | 4.0 GB/s |
| `jsonl`, full parse | 1.28 GB/s | 4.3 GB/s |
| `syslog`, full parse | 1.62 GB/s | 4.8 GB/s |
| `csv`, full parse | 1.56 GB/s | 4.6 GB/s |
| `lines`, build each record then drop it | 6.9 GB/s | 15.4 GB/s |

## What the numbers mean

- The kernel row is far above every parse row: parsing is limited by per-record work, not by reading memory.
- The selective filter beats a full parse by about 7× and beats `rg -F`, because only records around a hit are parsed ([prefilter.md](prefilter.md)).
- The level filter is slower than the literal filter because 17% of records match, so far more records are parsed; it is still about twice a full parse.
- `lines` at 6.9 GB/s is the cost of framing plus building a record (about 15 ns per record on this data). Going faster would need column-wise batch filtering instead of per-row work.
- Full parses scale about 3.0–3.3× on 4 cores ([parallelism.md](parallelism.md)).

## Fuzzing

`fuzz/parsers_fuzzer.cc` and `fuzz/search_fuzzer.cc` are libFuzzer targets (`cmake --preset fuzz`). On Apple clang they need Homebrew LLVM's fuzzer runtime (`brew install llvm`).
