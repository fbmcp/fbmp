# SIMD kernels and runtime dispatch

fbmp's hot loops work on 16, 32 or 64 bytes at a time instead of one byte.
Each kernel has a scalar version and a NEON (ARM64) or AVX2 (x86-64) version (`src/simd/`).

## Dispatch once, not per byte

`DetectSimdLevel()` (`src/simd/simd_dispatch.cc`) picks the best level once, when a Context is made (`ctx.simd()` returns `"neon"`, `"avx2"` or `"scalar"`).
The kernels are then called through a plain function pointer once per buffer, never per byte.
The line framer in `include/fbmp/lines.h` is a header instead, so it inlines into the parser that uses it; it picks NEON or SSE2 at compile time.

## The kernels

| Kernel | Used for | Method |
|---|---|---|
| Line framing (`lines.h:48`, `EqMask64`) | finding every `\n` in `LineParser` and the CSV parser | 64 bytes become one 64-bit mask of newline positions (NEON: compare, AND with bit weights, pairwise adds; SSE2: `movemask`). The set bits are walked with count-trailing-zeros. This is simdjson's "stage 1" idea. |
| Byte count (`CountByte`) | line numbers of skipped bytes, slice newline counts | Compare and subtract into per-byte counters, widened before they can overflow (NEON every 63 rounds with `vaddlvq`, `simd_neon.cc:28`; AVX2 with `vpsadbw`, `simd_avx2.cc:40`). Scalar: eight bytes at a time with a SWAR zero-byte test. |
| One literal (`FindPair`) | the prefilter with one literal | "Packed pair" from Rust's memchr crate: pick the two rarest bytes of the literal with a byte-frequency table, compare both at 16 (NEON) or 32 (AVX2) positions at once, then verify each candidate (`simd_neon.cc:53`). Case-insensitive search ORs `0x20` only into bytes that are letters. |
| 2–64 literals (`FindTeddy`) | the prefilter with several literals | Teddy from Hyperscan: the literals go into 8 buckets; nibble lookup tables (`vqtbl1q` / `pshufb`) on the first 1–3 bytes give a bucket bitmask per position; candidates are verified exactly. |
| CSV structure (`src/parsers/csv.cc`) | the CSV parser | simdcsv's method: masks of quotes, delimiters and newlines per 64 bytes; a prefix XOR of the quote mask marks the bytes inside quotes, which removes delimiters and newlines there. |

Every candidate is verified, so the search results are exact.

## Padding

SIMD loads may read past the last byte. Every buffer fbmp owns has 64 zero bytes after the data (`kPadding`, `src/engine/engine.h`), and parsers get `Block::readable_end` to know how far they may read.
Where that is not possible (a memory map that ends at a page), the scalar tail or a padded copy is used (see [parsers.md](parsers.md) for JSONL).

## Checked by tests

`tests/simd_test.cc` compares each kernel with a naive version on random and adversarial input: block edges, every offset, case variants, and an all-newline buffer for counter overflow. `fuzz/search_fuzzer.cc` does the same with random input.

## Effect

The newline-count kernel runs at 54 GB/s on one Apple M4 core, in memory ([benchmarks.md](benchmarks.md)).
