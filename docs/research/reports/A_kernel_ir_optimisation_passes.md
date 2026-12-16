# A. Kernel-IR optimisation passes (compile time)

*Report for MacroEngine research, 16 Dec 2026. Scope: compiler techniques that fit a small float4 SSA IR whose backends (SPIR-V/driver, MSL, WGSL/Tint) run their own shader compilers. Every fact carries a source tag [S#]; source list at the end. Own arithmetic is marked ESTIMATE; own re-implementations are marked DERIVATION.*

## 1. What the downstream compilers already do

Do not duplicate this work at our level:

- **spirv-opt** is "a collection of code transforms, or 'passes'" (67 at the time of the README) including conditional constant propagation, if-conversion, loop unroll, loop fusion, loop-invariant code motion, dead-branch and dead-instruction elimination, local load/store elimination and exhaustive inlining, with recipes `spirv-opt -Os` (size) and `-O` (performance); the README warns the transforms "are not guaranteed to actually improve any given metric" [S21]. AMD and Mesa drivers run their own optimisers after that (Mesa NIR, MIT-licensed [S13]); Apple optimises MSL under the language's fast-math defaults [S9]; Dawn/Tint run WebGPU-specific passes over WGSL [S24 licence only, transform list not opened].
- What they **cannot** do for us: fold at the level of our *graph* semantics (our bounds-checked loads, our Loop trip counts, our bit-cast integer ops), because that information is gone once SPIR-V/MSL/WGSL is emitted. Passes that need graph-level facts (range analysis seeded by our loop counters, guard removal on bounds-checked loads) must run in our IR; passes that only rewrite instruction sequences (algebraic identities, constant folding) will be redone downstream and only pay off as expression simplification for the downstream compiler.

## 2. The techniques, ranked for our workloads

### 2.1 Integer division and modulo by constants (magic numbers)

Granlund–Montgomery (PLDI 1994): if `2^(N+l) ≤ m·d ≤ 2^(N+l) + 2^l` then `floor(n/d) = floor(m·n / 2^(N+l))` for all `0 ≤ n < 2^N` [S1]. Even divisors pre-shift the dividend; a magic ≥ 2^N uses the add-back form. Cost: one multiply-high, two adds, two shifts; `n/10` uses `m = (2^34+1)/5` with shift 3; `n mod 10` costs one multiply, four shifts, two bit operations and two subtracts [S1]. Lemire–Kaser–Kurz compute remainders directly: `d` divides `n` exactly when `(c·n) mod 2^(N+L) < c` [S2]. LLVM keeps the recipe in `DivisionByConstantInfo`, documented as "Taken from Hacker's Delight, chapter 10" [S3].

Our IR has no integer divide op at all, so this matters only if the front end ever lowers one (or a modulo). DERIVATION: our 32-bit-only IR can build the high multiply from four wrapping `IMul`s plus shifts/masks (about 22 integer ops per high multiply, verified bit-exact on 1M random pairs), and a magic division then costs about 26 ops — cheaper than a ~32-step shift-subtract loop [S1]. Worth having as a `lib` helper if modulo-by-constant appears in kernels (e.g. wrap-around indexing in fluid grids). Powers of two and exact multiples should go through shifts and modular inverses first [S1].

### 2.2 Float division by a constant as a reciprocal multiply

LLVM rewrites `fdiv X, c` to `fmul X, 1/c` only if `1/c` is exact, or the `arcp` fast-math flag is set [S5]; without fast-math, LLVM is bit-identical at every level [S8]. Metal fast math (default) allows the reciprocal rewrite and 1-ulp errors [S9]; WGSL "does not specify a rounding mode" and allows reassociation when at least as accurate [S10]. DERIVATION (2M inputs per constant, binary32): `x·(1/c)` differs from `x/c` by exactly 1 ulp for ~33-55% of inputs at c = 3, 7, 10, 100, 0.1, 1.7, π, and for *zero* inputs at c = 1024, 0.5 (powers of two).

**For us:** keep the engine's existing rule (never rewrite) for bit-exactness; the only safe rewrite is power-of-two constants. If we ever relax it, do it in the IR before emission so every backend, and the CPU interpreter, applies the identical transformation [S5][S9].

### 2.3 Value-range and known-bits analysis (the biggest win)

LLVM's `computeKnownBits` + `ConstantRange` (half-open intervals on the wrapping ring, transfer functions for add/mul/and/or/xor/shift, look-ups capped at depth 10) prove divisors non-zero and indices in range [S11][S12]. Mesa NIR keeps a float class mask, signed interval and unsigned upper bound per value, with rules like "`iand` with a constant is bounded by that constant" [S13]. tinygrad keeps `vmin/vmax` per node and folds comparisons from ranges [S17].

**Seeded with our static facts** (DERIVATION): a `Loop` has a compile-time trip count, so its counter is exactly `[0, trip-1]`; a `LoopWhile` counter is always in `[0, 4095]` (12 significant bits, 20 known leading zeros). That bounds every float4 index `i*4` by 16,380, and proves a bounds-checked `Load(buffer + i*4)` in range whenever the buffer holds ≥ 16,384 float4 elements — which deletes the `Select(i < N, load, 0)` guard the WGSL emitter currently emits per component (verified present in `WgslEmitter.cpp` lines 77-80: `select(0u, heap[o + t·i + c], ok)`). This kills real per-component ALU in every particle, cloth, fluid and image kernel. Keep queries in a hash table, non-recursive, seeded at loop headers (avoids NIR's fallback-to-unknown) [S13][S11].

### 2.4 Strength reduction, LICM, rematerialisation

LLVM's LSR rewrites induction-variable users into add/recurrences and counts registers against a cost model [S14]; LICM hoists invariant code to a preheader and leaves "rematerialization of hoisted instructions" to the backend [S15]. Volkov's latency model (Maxwell: 6-cycle ALU latency, 368-cycle memory latency, 24 arithmetic or 30 memory instructions in flight per SM) says ILP lets fewer warps reach the same concurrency [S16].

**For us:** without addressing modes, strength reduction turns `base + i·stride` into one value incremented by `stride` per iteration (one multiply saved, one more live value). Rematerialisation is the opposite trade: keep only `i` live, recompute the address. Volkov's model decides which: a latency-bound kernel (BVH walk) wants fewer live values; a throughput-bound one does not gain from more warps [S16].

### 2.5 Algebraic simplification tables

LLVM splits combining across ~15 files by instruction class [S18]; `InstructionSimplify` folds `and x,0 → 0`, `and x,x → x`, `add 1,1 → 2` [S18]. tinygrad stores patterns as `(UPat, callable)` pairs indexed by root op, tries all operand permutations, applies the first match [S17]; its generic phase folds `x+0`, `x^0`, `x*1`, `x<x → False`, `x^x → 0`, and folds `x*0 → 0` for ints but "not for floats: inf*0 and nan*0 are nan" [S17]. Our engine's refusal to fold float `x*0` matches tinygrad exactly. **Summary, not copied**: maintain a table of (pattern, replacement) pairs keyed by op; on fold, hash-cons the result (our CSE already does this). Worth adding: `min(x,x)→x`, `min(x,+inf)→x`, `select(c,x,x)→x`, `x&0→0`, `x-x(f)->NaN` stays.

### 2.6 Fusing consecutive elementwise dispatches

PyTorch Inductor's scheduler plans "a reduction plus a sub-parent pointwise epilogue" and emits fused nodes as one buffer with a `ReductionHint` [S20]. Halide/TVM fusion numbers could not be opened [NOT OPENED]. ESTIMATE for us: a 1920×1080 float4 intermediate is 33.2 MB; writing and re-reading it at 224 GB/s costs 0.296 ms per boundary on that class of GPU [S16]. Our frame compiler already fuses passes that read with compatible tiles (Renderer.md layer-2 "fuses" is a design goal); the compile-time rule for elementwise chains (no texture reads, no neighbourhood) is the cheap version to implement first.

## 3. What does not apply / is blocked

- Anything needing `select`-free control flow, wide-vector packing or shared memory — the IR has no workgroup memory, so no load/store elimination across threads; local load/store elimination (spirv-opt) applies only within one thread's expression [S21].
- Cross-backend bit-exactness forbids: reciprocal rewrites (except powers of two), float reassociation, `x*0` folding, FMA contraction unless emitted explicitly as an op. MSVC, Metal fast-math and WebGPU's "at least as accurate" clause [S10][S9] all behave differently.
- Magic division is only worth it if an integer divide/modulo op is added; today the front end can avoid it (loops over aligned storage use shifts).

## 4. Ranking for our workloads (ESTIMATE)

1. **Range analysis seeded with loop-counter facts → delete bounds guards**: pays in *every* kernel with storage access; the guard is per-component ALU today.
2. **LICM + strength reduction of index arithmetic in loops**: dense layers, BVH traversal, particle loops all recompute `base + i·stride`.
3. **Constant folding + algebraic table with known-bits/intervals** for divisor/mask/stride constants (needed by 1 anyway).
4. **Elementwise dispatch fusion**: ~0.3 ms per 1080p float4 boundary at 224 GB/s-class bandwidth — the frame-compiler level already plans this; keep the compile-time pair rule too.
5. **Magic division/modulo helper** in `lib` (Granlund–Montgomery recipe, software high-multiply) — only when an integer divide appears.
6. **Reciprocal multiplies**: smallest win; keep behind an explicit precision flag.

## 5. Sources

- [S1] Granlund & Montgomery, "Division by Invariant Integers using Multiplication", PLDI 1994 — https://gmplib.org/~tege/divcnst-pldi94.pdf — paper, no code, no licence statement.
- [S2] Lemire, Kaser, Kurz, "Faster Remainder by Direct Computation", arXiv:1902.01961 — https://arxiv.org/pdf/1902.01961 — paper.
- [S3] LLVM `DivisionByConstantInfo.h` — https://raw.githubusercontent.com/llvm/llvm-project/main/llvm/include/llvm/Support/DivisionByConstantInfo.h — Apache-2.0 WITH LLVM-exception.
- [S5] LLVM `DAGCombiner.cpp` — https://raw.githubusercontent.com/llvm/llvm-project/main/llvm/lib/CodeGen/SelectionDAG/DAGCombiner.cpp — Apache-2.0 WITH LLVM-exception.
- [S7] libdivide README + LICENSE — https://raw.githubusercontent.com/ridiculousfish/libdivide/master/LICENSE.txt — zlib OR Boost (permissive; runtime-generated divisors).
- [S8] LLVM LangRef — https://raw.githubusercontent.com/llvm/llvm-project/main/llvm/docs/LangRef.md — Apache-2.0 WITH LLVM-exception.
- [S9] Metal Shading Language Specification 4.1 (Apple) — https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf — proprietary spec, reference only.
- [S10] W3C WGSL spec — https://www.w3.org/TR/WGSL/ — W3C document, reference only.
- [S11] LLVM `ValueTracking.h` — https://raw.githubusercontent.com/llvm/llvm-project/main/llvm/include/llvm/Analysis/ValueTracking.h — Apache-2.0 WITH LLVM-exception.
- [S12] LLVM `ConstantRange.h` — https://raw.githubusercontent.com/llvm/llvm-project/main/llvm/include/llvm/IR/ConstantRange.h — Apache-2.0 WITH LLVM-exception.
- [S13] Mesa `nir_range_analysis.c` + licence — https://raw.githubusercontent.com/chaotic-cx/mesa-mirror/main/src/compiler/nir/nir_range_analysis.c — MIT (core Mesa).
- [S14] LLVM `LoopStrengthReduce.cpp` — Apache-2.0 WITH LLVM-exception.
- [S15] LLVM `LICM.cpp` — Apache-2.0 WITH LLVM-exception.
- [S16] Volkov, "Understanding Latency Hiding on GPUs", UC Berkeley EECS-2016-143 — https://www2.eecs.berkeley.edu/Pubs/TechRpts/2016/EECS-2016-143.pdf — thesis.
- [S17] tinygrad `uop/ops.py`, `symbolic.py`, `codegen/simplify.py` — https://raw.githubusercontent.com/tinygrad/tinygrad/master/tinygrad/codegen/simplify.py — MIT.
- [S18] LLVM InstCombine files, `InstructionSimplify.cpp` — Apache-2.0 WITH LLVM-exception.
- [S20] PyTorch `torch/_inductor/scheduler.py` — https://raw.githubusercontent.com/pytorch/pytorch/main/torch/_inductor/scheduler.py — BSD-style (licence file opened; name from repo licence page, "PyTorch BSD-style"; treat as PyTorch's standard BSD licence).
- [S21] SPIRV-Tools README + LICENSE — https://raw.githubusercontent.com/KhronosGroup/SPIRV-Tools/main/README.md — Apache-2.0.
- Full LLVM file URLs and the S22-S24 licence files (LLVM, Slang Apache-2.0-with-exception, Dawn BSD-style) are in `research/A_dossier.md`, all opened.

**Licence notes:** all code opened is permissive (Apache-2.0/LLVM-exception, MIT, zlib/Boost dual, BSD-style) or pure papers/specs (reference only); nothing was copied; formulas are re-derived in own words. tinygrad pattern-matcher behaviour is summarised, not copied.

## NOT OPENED / unverified

Halide `compute_inline` docs and the PLDI 2013 paper; TVM compute_inline API page (no fusion speed-up numbers obtained); spirv-opt per-pass docs (`docs/passes.md` 404); AMDVLK (licence not verified, no source read); Dawn/Tint transform list (licence only); Monniaux's revised division paper (anti-bot wall); Hacker's Delight ch. 10 (cited only through LLVM); Briggs et al. rematerialisation paper (404s; appears via LLVM's LICM comment only); Markstein and Boldo–Melquiond papers.
