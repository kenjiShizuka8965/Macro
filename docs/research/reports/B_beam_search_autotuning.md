# B. Runtime kernel search ("BEAM") and autotuning

*Report for MacroEngine research, 16 Dec 2026. Local engine facts tagged [LOCAL]; web facts tagged [S#]; own arithmetic ESTIMATE. The tinygrad action table is quoted under MIT (≤12 lines) [S1].*

## 1. How tinygrad's BEAM search works (MIT)

`beam_search()` lives in `tinygrad/codegen/opt/search.py` [S1]; without BEAM the heuristic path is `hand_coded_optimizations()` [S28]. BEAM is off by default (`ContextVar("BEAM", 0)` [S2]); the MNIST tutorial opts in with `Context(BEAM=2)` and says "the results are cached so you won't have to search next time" [S6].

**Search space** — the axes are: iterations folded into one thread (UPCAST = tinygrad's unroll), the workgroup split (LOCAL), tensor-core use (TC) and loop-order swaps (SWAP). Candidates are dropped when the upcast product exceeds `BEAM_UPCAST_MAX` (256) or the local product exceeds `BEAM_LOCAL_MAX` (1024) [S1]. ESTIMATE: 209 actions with `BEAM_PADTO` off.

**How a round works:** the beam starts as the untuned kernel; each round applies every action to every beam member, compiles all candidates in a worker pool, times them and keeps the best `amt`; it stops when nothing compiled, when the best time is below the threshold (`BEAM_MIN_PROGRESS`/1e6 = 1e-8 s), or when a round gains less than that [S1]. **There is no cost model** — every candidate passing three static sanity filters is compiled and timed: fewer than 3,000 micro-ops, estimated op count at most 1000× the cheapest candidate, and a compiled library not identical to one already timed; compiles abort after 10 s [S1].

**Timing** (`_time_program`): 3 runs, `min` of them; a candidate is dropped as soon as its best run exceeds 3× the beam leader; grids above 65,536 threads are halved to fit and the time scaled back; the L2 cache is invalidated before each run (or flushed with a 1024² tensor of ones) [S1][S4].

**Cache:** the winning *action list* (not the time) is stored under `diskcache_put("beam_search", key, ...)` with key `{ast, amt, allow_test_size, device, suffix}` — kernel AST hash, beam width, test-size flag, device string, renderer suffix; one SQLite file `cache.db` under `~/.cache/tinygrad/`; survives restarts; `IGNORE_BEAM_CACHE=1` bypasses [S1][S2]. **No driver version is hashed** by any of the three tools surveyed [S1][S10][S16].

**Reported benefit: none published.** The tutorial only claims that afterwards "tinygrad is usually speed competitive with PyTorch" [S6]. No speed-up number was found anywhere opened.

## 2. Comparison with other autotuners

**Ansor (TVM, Apache-2.0 [S9])** — two-level space: rule-derived "sketches" (loop structures; <10 per subgraph) plus randomly sampled "annotations" (tile sizes etc.); fine-tuning is evolutionary with mutations (tile size with product preserved, unroll pragma, computation location) and crossover merging rewriting histories; the cost model is a gradient-boosted tree over arithmetic/memory features retrained each round; a task scheduler allocates measurement budget to dominant subgraphs [S8]. Numbers (arXiv 2006.06762v5): up to 3.8× (Intel CPU), 2.6× (ARM), 1.7× (V100) over the best alternative; 3.3-88.6× fewer measurements than AutoTVM; "typically several hours" per DNN [S8].

**Triton autotune (MIT [S12])** — configs are block sizes + `num_warps`/`num_stages`/`num_ctas`; optional pruning via `perf_model` and `early_config_prune`; timing uses `quantiles=(0.5, 0.2, 0.8)` (median first) with `do_bench`: ~25 ms warm-up + ~100 ms measurement per config, L2 cleared before every run, device events bracket each run; `reset_to_zero`/`restore_value` protect correctness of timed kernels; disk cache is opt-in (`~/.triton/cache` as `.autotune.json`, key = SHA-256 over source hash, backend hash, tuning key, config strings) [S10][S11][S13].

**Kernel Tuner (Apache-2.0 [S17])** — 20 strategies (brute force, annealing variants, genetic, PSO, firefly, Bayesian…); each config timed 7 iterations; results carry time + compile_time + verification_time; built-in metrics from time/energy to GFLOP/J; JSON cache validated against device name, kernel name, problem size, parameters, resumable; a failure raises an error naming the configuration [S15][S16][S18].

**Evidence for our knobs.** Register-blocking and work-per-thread: on an RTX A6000 the matmul worklog reports naive 309 GFLOP/s → warp tiling 21,779 (93.7% of cuBLAS); autotuning *only the tile parameters* moved 18,237 → 19,721 GFLOP/s (ESTIMATE 1.08×) [S20]. Memory-bound reduction on G80: interleaved 8.054 ms → sequential addressing 1.722 ms → fully unrolled 0.381 ms → multiple elements per thread 0.268 ms (62.7 GB/s = ESTIMATE 72.5% of peak; "On G80, best perf with 64-256 blocks of 128 threads", 1024-4096 elements per thread) [S21].

## 3. Design for our IR

**Knobs that exist today** (no IR change): `U` loop unroll factor of `Loop` {1,2,4,8} (trip count 4096/U must stay exact or be masked); `O` outputs per thread {1,2,4} (float4 accumulators); `R` rows per thread; `S` K-split: threads sharing one output set, partials combined with `Atomic` {1,2,4}; `G` workgroup size {64 = 8×8, 128, 256} — today fixed `kKernelGroupSize = 8` ("8x8 threads per group", `SpirvEmitter.hpp:26`), dispatch `ceil(w/8)·ceil(h/8)·1` (`VulkanBackend.cpp:1150`), so G needs a backend change [LOCAL]. Later, with workgroup-shared tiling (section C), the BM/BN/BK tile triple joins.

**Should the search run at build time, first launch or background?** Build time is wrong (target device unknown); first launch hitches (see below). The defensible answer for a game: **background search with a per-frame budget**, like UE5's async PSO precaching [S22] — compile and time a few candidates per frame behind a loading screen or while idle; keep the best-so-far variant live; switch only when a challenger wins by more than the noise threshold (tinygrad's 3-run min + 3×-leader early-out is the sanity model [S1]). ESTIMATE: with the 93 ms uncached RX 7900 XTX compile reported in our docs, one full round of 418 compiles ≈ 38.9 s; with the program cache ≈ 2.1 s; at a 2 ms/frame budget that is ~19,400 vs ~1,050 frames. Timing itself is negligible: 3 runs of a 10 µs kernel × 418 candidates = 12.5 ms GPU time.

**Cache key:** hash the kernel graph, the dispatch shape, the buffer sizes the kernel sees, the backend, the device name, **the driver version** (none of the surveyed tools does this — a real gap: driver updates change shader compilation) and the emitter version. Store the winning knob vector and its time; keep the binary in the existing program cache.

**Timing without hitching:** Triton's protocol [S11]: restore input buffers before each candidate (`restore_value`), flush/invalidate L2 before every run, device-sync around each run, take the min of a few runs (one preemption cannot misrank), abort candidates already >3× the leader, and time a shrunk grid scaled back only when cost is linear in grid size. On a single time-sliced queue (game + search), a candidate must be timed between frames or in an idle period, never during a vsync window.

**Expected gain on our two kernels (ESTIMATE, hypotheses for the search to test — extrapolated from [S20][S21], not measured on our hardware):**
- *Dense layer (width 96, 4 outputs/thread):* 24 threads busy out of 64 = 37.5% of one group; latency-bound, weights cached. K-split=4 → 96 threads × 24-iteration loops at the cost of 384 atomic adds; unroll ↑ loads in flight. Plausible 1.0-1.4×.
- *BVH traversal (LoopWhile, divergent exit):* unrolling does not apply (data-dependent trip count); the knobs are group size (how many rays wait for a straggler) and rays/thread. Harris's latency-hiding evidence [S21] is the closest analogue (regular access, though). Plausible 1.0-1.3×.

Both numbers are what the search exists to confirm or refute, not promises.

## 4. Costs reported by the sources

| Item | Value | Source |
|---|---|---|
| tinygrad default BEAM | 0; tutorial uses 2 | [S2][S6] |
| tinygrad per-candidate caps | 10 s compile; 3000 uops; 3 runs; abort at 3× leader; stop under 0.01 µs gain | [S1] |
| Ansor end-to-end | up to 3.8× Intel CPU, 2.6× ARM, 1.7× V100; several hours per DNN | [S8] |
| Triton timing budget | ~25 ms warm-up + ~100 ms measurement per config | [S11] |
| Kernel Tuner | 7 iterations/config; JSON cache, resumable, device-validated | [S15][S16] |
| Tile-only autotuning | 1.08× on A6000 matmul | [S20] |
| Vulkan pipeline cache (warm start) | 50.4 ms → 24.4 ms creation (2.07×) | [S26] |
| UE5 PSO precache | 5-10 ms and one 117 ms miss hitches; 20 ms hitch threshold; ≤1 min cold compile; ≤2 GB per compile thread | [S22] |

## 5. Sources

- [S1] tinygrad `codegen/opt/search.py` — https://raw.githubusercontent.com/tinygrad/tinygrad/master/tinygrad/codegen/opt/search.py — **MIT** (quoted ≤12 lines, the action list). [S2] tinygrad `helpers.py` — MIT. [S3] tinygrad LICENSE — MIT. [S4] tinygrad `engine/realize.py` — MIT. [S5] tinygrad env-vars docs — https://docs.tinygrad.org/env_vars — no code. [S6] MNIST tutorial — https://docs.tinygrad.org/mnist — no code. [S7] `codegen/compile.py` — MIT. [S28] `codegen/opt/heuristic.py` — MIT.
- [S8] Ansor, OSDI 2020 — https://arxiv.org/pdf/2006.06762 — paper. [S9] apache/tvm LICENSE — Apache-2.0.
- [S10] Triton `runtime/autotuner.py` — https://raw.githubusercontent.com/triton-lang/triton/main/python/triton/runtime/autotuner.py — **MIT** [S12]. [S11] Triton `testing.py` (do_bench) — MIT. [S13] Triton `knobs.py` — MIT. [S14] Triton `runtime/cache.py` — MIT.
- [S15] Kernel Tuner `core.py` — https://raw.githubusercontent.com/KernelTuner/kernel_tuner/master/kernel_tuner/core.py — **Apache-2.0** [S17]. [S16] `util.py` — Apache-2.0. [S18] strategies listing — Apache-2.0.
- [S20] Boehm, "How to Optimize a CUDA Matmul Kernel for cuBLAS-like Performance" — https://siboehm.com/articles/22/CUDA-MMM — article. [S21] Harris, "Optimizing Parallel Reduction in CUDA" — https://developer.download.nvidia.com/compute/cuda/1.1-Beta/x86_website/projects/reduction/doc/reduction.pdf — NVIDIA deck.
- [S22] Epic, UE5 "PSO Precaching" — https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine — docs, proprietary, reference only.
- [S23]-[S27] Khronos Vulkan-Guide pipeline-cache + pitfalls chapters (CC-BY-4.0), Vulkan-Samples pipeline_cache README (Apache-2.0) — https://raw.githubusercontent.com/KhronosGroup/Vulkan-Guide/main/chapters/pipeline_cache.adoc — opened.
- Full URLs for every source are in `research/B_dossier.md`; no copyleft source was used; the only quoted code is tinygrad's MIT action list.

## NOT OPENED / unverified

Volkov's thesis (not needed here); llama.cpp/ggml autotuning discussions; historical tinygrad `benchmark()` helper (absent from master); Epic "Bundled PSO caches"; Kernel Tuner docs pages; Triton backend benchmarker; AMD RDNA workgroup-size guidance; whether our `Atomic` op supports floating-point add (needed for the K-split; the IR docs say `AtomicOp::Add` — Min/Max are unsigned, Add type unchecked [LOCAL]). No published BEAM speed-up exists in opened sources; treat any such claim as unverified.
