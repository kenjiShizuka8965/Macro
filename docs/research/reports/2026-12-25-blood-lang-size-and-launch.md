# Blood (anomalyco/blood): where its size / speed claims come from, and what Macro takes from it

25 Dec 2026. Not a language evaluation - the question was which of Blood's binary-size, launch-time and speed wins
are ideas we can use in C++.

## What Blood publishes (as of this date)

- Compiler source not released yet ("drops next week"); pre-alpha. Since v0.0.15 release builds are **LLVM -O3**,
  optional ThinLTO; built for **x86-64-v3** (AVX2 always on, no runtime dispatch); a WebAssembly target.
- Language: value semantics + lexical ownership, no GC, no `unsafe`, typed effects (`needs Fs, Net ...`), explicit
  SIMD types (`std.simd.u8x32`), slab allocators in the runtime (`std/rt_slab`), scoped concurrency.
- Benchmarks (their own harness, cloud VM, marked exploratory): of 6 measured headline suites, 1 qualified win (4K
  PNG decode 3.24x libpng), 1 directional (zlib 1.27x libdeflate), the rest inconclusive; losses listed (spectral
  norm 0.83x, compile-scale 0.08x). Tool claims (bfd 1.88x fd, bjq 7.3x jaq) are vendor-reported.
- Binary sizes: 115 KiB (small kernels) to 1.15 MiB (image tool); a 6-workload wasm module 1.36x smaller than the
  Rust equivalent after gzip. **No startup-time numbers anywhere.**

## Where the wins actually come from (our reading)

1. **Small standard library, nothing linked that is not called.** No iostream/locale/exception machinery, a
   runtime written for the language. Same backend as clang, so the code generator is not the difference.
2. **A fixed modern ISA baseline** (x86-64-v3): every loop may use AVX2 without dispatch code or scalar fallbacks.
3. **Purpose-written decoders** (their PNG/zlib/JSON are written for these tools, not wrapped C libraries), with
   explicit SIMD and slab allocation. The 3.24x PNG win is "our decoder vs libpng", not "language vs C".
4. Effects make dependencies explicit, so a program that never `needs Net` never initialises networking - the
   launch-time story is "you only start what you use".

## What we measured in Macro

| Item | Before | After |
|---|---|---|
| Start-up: system codec libraries (libavif pulls AV1 encoders, abseil, libjxl, FFmpeg...) opened at Initialize | 55 ms to window (strace), ~25 ms wall on llvmpipe | opened on first decode (LazyPosixCodecs): 7 ms |
| `-ffunction-sections -fdata-sections` (linker drops uncalled functions) | drive_range 8.17 MB, lab3d 11.08, editor 7.62, model_viewer 10.03 | 7.22 / 9.75 / 6.88 / 8.93 MB (-10 to -12 %) |
| Process start with `--help` | 2 ms | (static initialisation is not a cost) |
| First frame on llvmpipe | ~0.5 s GL, ~1.3 s Vulkan | dominated by driver shader compilation (mesa cache) |

## Next steps taken / proposed

- Done: lazy codec libraries; function/data sections. Both in commit history 25 Dec.
- Proposed: an `-Dcpu-baseline=x86_64_v3` option for shipping builds (we already dispatch SIMD at run time in hot
  kernels; a fixed baseline would remove dispatch and let the compiler auto-vectorise everything) - measure first.
- Proposed: per-app module lists (an app that never plays video does not link the video path), the same idea as
  Blood's effects; and ThinLTO for release builds (zig: `-flto=thin` on the libraries) - measure size and speed.
- Proposed: shader warm-up off the critical path (compile pipelines on a job thread / cache them), since first-frame
  time is driver compilation, not our code.

Sources: github.com/anomalyco/blood (README), blood-lang.org, github.com/anomalyco/blood-benchmarks (README,
results/v0.0.17).
