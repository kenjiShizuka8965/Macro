# Performance-per-watt review of the Macro gfx stack — 23 Dec 2026

Research only; no engine code was written or changed. Evidence is the source at `main` commit `6c4cf36` (cloned and read for this review), the published CI results on the `ci-results` branch (`results/xtx-linux/latest.json` = commit `7a2eb4e`, plus `macmini` = Apple M1 and `m5-air`), and the vendor guides / driver sources cited inline. Suggestions are marked **Suggested change (not applied)**. Findings are ranked by expected gain per unit of work. "xtx" = RX 7900 XTX (RADV NAVI31, Mesa 26.2.4, kernel 7.0); peaks are the ones `op_bench`'s `kPeaks` already uses (61.4 TFLOPS fp32 dual-issue / 960 GB/s for xtx, 2.6 TFLOPS / 68.25 GB/s for M1).

---

## Ranked findings

### 1. Capture GPU watts per op on Linux, and lock clocks for the bandwidth ops

**Files/functions:** `apps/gfx_demo/op_bench.cpp` (`RunOp`, the energy/iteration loop); the CI job that wraps it; wherever the new clock sampling writes its fields.

**Evidence:** Performance-per-watt is the stated first priority, but every GPU op on xtx reports `0.000 mJ/op (GPU above idle, 0.0 W)` and `energy_j.gpu0 = 0.0` in `results/xtx-linux/latest.json` — Apple reports real GPU joules (e.g. M1 `alu.fma` 99.8 mJ at 9.6 W), so the pipeline works, the amdgpu read fails. Meanwhile the clock recording the brief mentions is not visible in the published JSON: grepping `latest.json` for `mclk`/`sclk`/`mhz` finds nothing except CPU `task_clock`. Also, `mem.copy` median 0.511 ms (526 GB/s, 55%) vs **min 0.376 ms = 712 GB/s (74%)** on the same 2,747 iterations is the signature of clock ramping, not kernel quality: independent reviewers measure 7900 XTX copy bandwidth at 700–800 GB/s steady state [1], and RADV itself forces the peak pstate during thread tracing because it assumes benchmarks need locked clocks [2]; the kernel doc says `profile_peak` pins mclk/sclk and disables gating [3]. So most samples run while memory clock is still ramping; the median under-states the kernel by ~35%.

**Expected gain:** No kernel change at all — with locked clocks (or peak-pstate) the reported mem.copy goes from 55% to ≈74% of peak, every bandwidth op gets a stable median, and you get watts per op so all decisions below can be ranked by J instead of ms. This is the highest gain-per-work item because it decides the truth of every other number.

**Measure it:** In CI, sample `gpu_metrics` or `power1_average` from the amdgpu sysfs (the same place you added clock reads — the `gpu_metrics` blob carries current mclk/sclk/power in one snapshot [4]); for an A/B run the ops job once with `echo profile_peak > power_dpm_force_performance_level` and once with `umr -cm mclk <max>` [5][3]. Compare medians: if median ≈ 712 GB/s under `profile_peak`, DPM was the cause.

---

### 2. The matrix-unit path stages A/B as scalar halves — pack them; then double-buffer

**Files/functions:** `lib/gfx/src/SpirvEmitter.cpp` `CoopMatMul()` (lines ~939–984) and `TileBlocks()`; `lib/gfx/src/lib/Kernels.cpp` `MatMulMatrix64()`.

**Evidence:** In `CoopMatMul`, staging converts each word with `OpFConvert` and stores **one f16 element per LDS store** (16 scalar half stores per thread per K-chunk for A, 16 for B), then `Barrier()`, then only `SubgroupId == 0` runs the WMMA chain, then another barrier. Per K-chunk of 16 the group therefore does ~2,048 scalar LDS stores + 2 barriers around 1 `v_wmma_f32_16x16x16_f16` per tile. The fp32 kernel has the analogous shape: `MatMulTiled64` writes A transposed with **four scalar word stores per float4** (`Kernels.cpp:100-103`). And every loop iteration is single-buffered: the `k.Loop` body stages, barriers, computes, barriers, stages again — global-load latency is never overlapped with FMAs.

The measured record: `lib.matmul` 24.1 TFLOPS (39%), `lib.matmul.t128` (which halves LDS traffic per FMA to ~2 B/FMA but needs 32 float4 accumulators) **slower** at 20.3 TFLOPS (33%) — consistent with occupancy loss (≈160+ VGPRs → few waves/SIMD; checkable, see below), and `lib.matmul.f16`/`mu64` at 28.9 TFLOPS = 47% of the *fp32* peak, i.e. only ~23% of RDNA3's ~123 TFLOPS fp16 peak [6]. At 24 TFLOPS the fp32 kernel pulls ≈48 TB/s of LDS read (4 B of LDS per FMA × 12.05 T-FMA/s) — LDS-bound by construction; the exact LDS bytes/cycle per CU on GFX11 should be confirmed with a speed-of-light counter before further tuning [7].

AMD's own RDNA3/4 GEMM ladder on the same silicon family reached 56.9→70.9 TFLOPS (63%→78% of the fp16 peak) exactly by: packed-f16 operands in whole words, XOR-swizzled LDS, double-buffered LDS with "staged commit" (fetch to registers, commit both buffers at the loop edge), C kept in registers, 2 waves/SIMD at 200–252 VGPRs, `s_setprio` around the matrix ops [8]. llama.cpp's coopmat path on RDNA3 also shows only +1–6% over scalar paths when staging is naive [9] — your 28.8 vs 28.9 is the same phenomenon.

**Expected gain:** Packing the f16 staging (4 f32 → 2 words via your existing `PackHalf2` RNE helper, stored as word/uvec4 LDS stores) plus double-buffering the WMMA loop is the single biggest available GPU win: realistic 28.9 → 45–70 TFLOPS fp16 (AMD's 78% ceiling ≈ 95 TFLOPS on xtx). For fp32, double-buffered staging alone is worth +10–20% (AMD's step-2 kernel jumped 148→36.9 ms from pipelining [8]).

**Measure it:** `op_bench --op lib.matmul.f16,lib.matmul.mu,lib.matmul.mu64,lib.matmul.t128 --seconds 5`; CI already A/Bs all variants. For the occupancy claim: `RADV_DEBUG=shaderstats ACO_DEBUG=perfinfo` prints VGPR count and waves-per-SIMD per pipeline [2] — compare t128 vs tiled64. New ops already exist for every variant; the A/B is one CI run.

**Suggested change (not applied):** in `CoopMatMul`, replace the per-element `OpFConvert`+half store with: load uvec4 of A, `PackHalf2` twice → two word stores (half the stores, no half-typed pointers); double-buffer by staging chunk *i+1* into the other half of `halfStage` while subgroup 0 consumes chunk *i*, one barrier per chunk. Keep KC=16 (KC=32 already measured worse — 24 KB of LDS per group killed residency, `Kernels.cpp:350`).

---

### 3. Depth export re-runs every opaque draw, and breaks the lit-pass chain

**Files/functions:** `modules/render/src/gfx/GfxScene3D.cpp` `GfxScene3D::Record()` (lines ~1025–1031: "the same draws once more, storing linear depth"); `lib/gfx/src/vulkan/VulkanBackend.cpp` `Raster` step chaining (`RasterChainsToNext`); `lib/gfx/src/Compiler.cpp` `RasterChainsToNext()`.

**Evidence:** When `view.depthTarget` is set, each lit pass group is followed by a second full mesh pass over the *same draws* with `DepthExportFragment()` — double vertex fetch/transform and a second rendering instance. Worse for bandwidth: `RasterChainsToNext` only chains mesh→mesh passes that share the same `depthName` and don't clear depth; the depth-export pass uses `exportDepthName` and a different base (`m_depth`), so it **breaks the chain after every lit pass group**. Each break costs a copy-out of the RGBA16F target into the heap plus a copy-in when the next group reloads it (see finding 4): 2 × 16.6 MB per break at 1080p, on top of the extra geometry pass. Sponza has dozens of material keys; the forest (instanced) and VAT characters add more groups — so a depth-enabled frame at that scale pays ~3× the chain traffic of a plain lit frame. Note also `depthDesc = view.depthFull ? RGBA32F : RGBA16F` while every value written is clamped against `kNoDepth = 65504.0f` — the 32-bit variant exists only to waste 2× on the copy.

**Expected gain:** With depth target on: roughly halves geometry/vertex cost for the depth component and removes ~2 full-screen copies per material group; at Sponza scale that is a frame-time-level change, on both xtx and (more importantly for watts) M1/M2/M5 where bandwidth is the scarce resource. Depth-only variant: the extra pass costs only position-only vertex work (your vertex program already collapses to clip for the shadow pass — reuse that shape).

**Measure it:** `gfx_raster_bench` with a depth-target scenario vs without; per-step times from `FrameStats::steps` will show `3D depth export` and the copy steps separately (op_bench already prints per-step breakdown under `OP_BENCH_STEPS`; raster bench can do the same). CI's `raster` job posts per-machine numbers on `ci-results` — add a "sponza+depth" scenario so the win lands in a JSON.

**Suggested change (not applied):** (a) MRT: add a second colour attachment holding linear depth, written by the lit fragment as a second output — `VulkanBackend` sets `rendering.colorAttachmentCount = 1` today; the emitter change is one extra output plus `Store`. (b) Or a depth-only variant with position-only vertices. (c) Make `depthFull` render RGBA16F (values are ≤65504 by construction).

---

### 4. Raster targets round-trip through the heap; plain buffer copies can go through the driver

**Files/functions:** `lib/gfx/src/vulkan/VulkanBackend.cpp` `Raster` step (heap→image `vkCmdCopyBufferToImage` when starting from a base, image→heap copy-out after `vkCmdEndRendering`); `lib/gfx/src/Frame.cpp`/`Frame.hpp` (the heap model that stores raster outputs back as heap words); `lib/gfx/src/HeapLayout.cpp` `LayoutHeapFrame()`.

**Evidence:** Every raster chain copies its target back into the heap (16.6 MB at 1080p RGBA16F) unless it is presented straight from the target (`RasterOnlyPresented`). Chaining keeps *draws* in one rendering instance (good — Apple's guidance explicitly wants few render passes with `loadAction` LOAD [10]), but the *storage* model still forces one copy-out per chain and a copy-in per reloaded base. On M1 (~68 GB/s) one round trip ≈ 0.5 ms of bandwidth per chain per frame; Apple additionally excludes shader-written textures from lossless compression, so the copy-out also defeats compression [11]. Separately: pure buffer-to-buffer copies currently go through the kernel graph (`mem.copy` = a compute kernel at 55–74% of peak) — the driver's own copy path uses the DMA engines and is what bandwidth tools like vkpeak time [12].

**Expected gain:** On Apple, eliminating ~2–3 target copies per view ≈ 50–100 MB/frame ≈ 0.7–1.5 ms at M1 bandwidth, and removes the compression loss — the largest single energy item in the raster path at your scale. On xtx it is small (~0.1 ms) but still watts. The DMA-copy suggestion is portable: `vkCmdCopyBuffer2` / Metal `copyBuffer` / WebGPU `copyBufferToBuffer` all exist, and the software backend already memcpys.

**Measure it:** fx.bloom already shows the copy cost inside its timing ("on GPUs that copy is inside the timed frame: ~1 full-screen pass", `op_bench.cpp:375-381`). Add a `raster_bench` scenario that draws N chained lit passes with and without the heap round trip; watch `jobs.raster.metrics` on `ci-results`, and on macOS use `powermetrics` GPU power during the scenario (finding 1's Apple analogue is already working — M1 reports mJ/op).

**Suggested change (not applied):** keep the heap model for compute and readbacks, but let a view's whole raster chain (lit → post) render into one native image that lives until the present/readback boundary; expose `Frame::CopyBuffer` that lowers to the driver copy when a step's kernel is a pure copy.

---

### 5. Per-draw constants ride the interpolator

**Files/functions:** `modules/render/src/gfx/GfxScene3D.cpp` `BuildLitVertex()` (varyings 6–9 = `Inst4(48/52/56/60)`) and `LitFragment()` (`baseFactor`, `material`, `emissiveIn`, `extra`); `lib/gfx/src/SpirvEmitter.cpp` `KernelEmitter` (varying plumbing).

**Evidence:** `kVaryings = 10` (40 floats/vertex), and 16 of those floats — base colour, metallic/roughness/normal-scale/occlusion, emissive, alpha cutoff — are **constant per draw** (record floats 48–63). They are still produced by the vertex stage, exported, and interpolated (trivially, but the hardware doesn't know that) for every fragment of every draw, multiplied by overdraw. Arm's counter guidance names varying traffic as a top fragment cost [13]; on Apple the cost is paid in tile memory. The data they need is already in the heap record, and the fragment stage may read the heap (it is decorated `NonWritable`, not non-readable — `SpirvEmitter.cpp:319`).

**Expected gain:** 40% fewer interpolated floats; at Sponza+forest scale on Apple this is an energy and tile-bandwidth win of the same order as finding 4's copies. On xtx the gain is smaller (interpolation is cheap) — do it for the Apple results first.

**Measure it:** `gfx_raster_bench` on M1/M5 with the varying count cut to 6; Apple CI reports mJ/op, so compare J/frame of the raster job. Xcode's GPU capture also shows varying-write traffic per pass.

**Suggested change (not applied):** one new graph op, e.g. `k.Record(wordIndex)` for fragments: vertex exports the record's absolute word offset as *one* varying; fragment does one b128 heap load per constant vec4 (`LoadWord4` already exists, and record offsets are 4-word aligned). Falls back to the current varyings on backends where the fragment cannot read the heap (WebGPU storage reads are fine).

---

### 6. Scans and reduces go through LDS + barriers instead of subgroup ops

**Files/functions:** `lib/gfx/src/lib/Kernels.cpp` `GroupScan64()` and `PrefixScan()`/the `shared.reduce` op shape in `op_bench.cpp:169-186`; `lib/gfx/src/SpirvEmitter.cpp` (no `OpGroupNonUniform*` except cooperative matrices); same for `MslEmitter.cpp` (no `simd_*` reductions) and `WgslEmitter.cpp`.

**Evidence:** `GroupScan64` is a 6-step Hillis-Steele in LDS with **two barriers per step** (the emitter's `m_sharedPending` logic inserts `OpControlBarrier` between the store of a step and the read of the next, inside the `k.Loop`), i.e. ~12 barriers per group scan, then the scan op repeats it per dispatch. On RDNA3 a 64-thread group is exactly one wave64, so the whole scan is `OpGroupNonUniformFAdd` + shuffles — zero LDS, zero barriers [14]. On Apple the subgroup is 32 wide, so a 64-thread group needs one LDS exchange of two partials — still one barrier instead of twelve. Khronos's tutorial measures 32–64× reductions in atomic/communication traffic and notes the power argument on tile GPUs [15]; AMD's RDNA guide lists prefix sums and reductions as the subgroup-op use cases [16]. Measured today: `shared.reduce` 576 GB/s (60% of peak) and `lib.scan` 595 GB/s (62%) — the read side is fine; the barrier stalls are what subgroup ops remove, plus they make the same kernel efficient on the software backend's 64-lane groups.

**Expected gain:** shared.reduce/lib.scan from ~60% to 75–85% of peak (the remaining gap is the same clock/DPM item as finding 1); bigger relative win on M1 (`shared.reduce` 38.5 GB/s = 57% with 10 W GPU draw — the barrier-heavy shape is where tile-GPU watts leak). Also removes the LDS dependency for scan, which matters on WebGPU where `var<workgroup>` sizes are static but barrier-heavy.

**Measure it:** `op_bench --op shared.reduce,lib.scan` before/after; CI posts it per machine. Watch VGPR/occupancy in `RADV_DEBUG=shaderstats` if the group-scan variant grows registers.

**Suggested change (not applied):** add `SubgroupInclusiveAdd`/`SubgroupBroadcast` ops to the kernel language; `SpirvEmitter` emits `OpGroupNonUniformFAdd` (ScopeSubgroup) + broadcast; `MslEmitter` emits `simd_sum`/`simd_broadcast`; WGSL has no subgroup ops yet — keep the current LDS path there (or use `workgroupAdd` when Chromium ships it); software backend lowers to its 64-lane group.

---

### 7. Emitter quick wins: uniforms as uvec4, one guarded vector store, single-clamp bounds checks

**Files/functions:** `lib/gfx/src/SpirvEmitter.cpp` `Op::Uniform` (lines ~723–730: **four scalar heap loads** per uniform), `Memory()` checked-store path (lines ~1232–1237: per-component `StoreWord` even when `Aligned4`), `SharedMemory()` (per-word shared loads with a Select each).

**Evidence:** (a) Every `Op::Uniform` is 4 dependent 32-bit loads + bitcasts; `LoadWord4()` already exists and uniforms are 4 consecutive words — one uvec4 load halves the instructions of every uniform read in `LitFragment` (it reads 10–30 per pass). (b) The checked vec4 *load* path already collapses to one b128 + component Selects (`Memory()`, lines 1203–1215), but the checked vec4 **store** does not, because the sink word must not see a vector (`SpirvEmitter.cpp:1220-1222`). Give the uvec4 alias its own sink (reserve 4 words before the heap array, or a separate sink uvec4) and checked stores become one Select + one b128 — that also makes the Metal/WGSL emitters' store side vector, where today the same scalarization is re-implemented in MSL/WGSL text. (c) Your bounds-check design (sink word; OOB load = 0, store dropped) is exactly what GFX10+ hardware does for *every* raw buffer access via `OOB_SELECT` on the descriptor [17] — so on RADV the hand-emitted Selects are redundant ALU wherever `ProveStorageAccesses` (`RangeAnalysis.cpp`) hasn't pruned them. Naga reached the same conclusion and recommends `Unchecked` when the app proves its own indices [18]. Worth extending range analysis rather than emitting cheaper checks.

**Expected gain:** small per op, but these are trivial: ~1–2% fragment/vertex instruction counts on RADV, and cleaner cross-backend output. The store change also lets `mem.copy`'s store side be a true b128 on Apple/WebGPU where ACO currently rescues you.

**Measure it:** `RADV_DEBUG=shaders` diff of instruction counts per pipeline before/after; `op_bench --op mem.copy,lib.scan` unchanged (they are memory-bound) — the win shows in `fx.bloom` and raster fragment steps.

---

### 8. Vertex records and attributes are scalar loads; make the common cases b128

**Files/functions:** `lib/gfx/src/SpirvEmitter.cpp` `Op::Instance`/`Op::Attribute` (both `LoadWord` scalar), `Aligned4()` (already exists, line ~633); `modules/render/src/gfx/GfxScene3D.cpp` `MulMat()`, `SkinVertex()`, `VatVertex()`.

**Evidence:** The lit vertex does `ModelMul` twice + the shadow matrix = 48 scalar record loads, plus 16 attribute loads per vertex — ~64 `buffer_load_dword` per vertex, every one 4-word-aligned in practice. The RDNA3 ISA counts LGKM slots per dword fetch (b128 = 2 slots instead of 4 × 1) [19], and Apple's vertex pipelines are similarly instruction-bound. `VatVertex` does 8 scalar loads per vertex for the two animation frames. The `Aligned4` helper in the emitter already proves exactly these offsets; what's missing is a `float4`-shaped Instance/Attribute op that emits `LoadWord4` + bitcast when proven aligned.

**Expected gain:** ~4× fewer load instructions in the vertex stage; for the 1M-triangle instanced forest and 400 VAT characters (vertex-bound by construction) expect 10–25% vertex throughput, more on M-series. Skinned vertices do 16 joint-matrix loads per vertex — same fix applies.

**Measure it:** `gfx_raster_bench` instanced-forest scenario, `RADV_DEBUG=shaderstats` before/after on the lit vertex pipeline; on Apple compare `first_frame_compile_ms`-adjacent GPU reports or just frame time in the raster job.

---

### 9. The copy kernel: more float4s per thread, contiguous, and an A/B against the driver copy

**Files/functions:** `apps/gfx_demo/op_bench.cpp` `mem.copy`/`mem.copy4` (lines 132–155); `lib/gfx/src/lib/Kernels.cpp` (no dedicated copy kernel — it is the op).

**Evidence:** `mem.copy` is 1 float4 per thread (one load in flight), 1024-wide rows of 64-thread groups; `mem.copy4` (4 independent float4s, but each thread touches 4 quarter-offset streams) measured **slower** (350 vs 526 GB/s) — 4 separate streams per thread is not the right independence shape. clpeak's bandwidth kernel, which is the reference everyone quotes on this card class, uses **16 float4s per work-item, unrolled ×4, addresses strided by the workgroup size** (contiguous per wave) [20]. Combined with finding 1 (locked clocks), that is the shape of an 85%+ streaming kernel: 64–256 threads/group, 8–16 float4 per thread, single stream per thread, enough waves to keep LGKMcnt saturated. For the true copy, the driver copy path (`vkCmdCopyBuffer2`, DMA engines) is the bar to beat, not a shader — vkpeak times exactly that [12], and reviewers' 700–800 GB/s figures are that path [1].

**Expected gain:** mem.copy median from 526 → ≈712 GB/s (what the same kernel already achieves at min) and possibly higher with the clpeak shape; the DMA-copy op makes buffer copies a non-issue for NN pipelines (f16 conversion copies still stay in kernels).

**Measure it:** add `mem.copy.8`/`mem.copy.16` A/B ops (the harness pattern already exists for t128); run one op per process with clocks locked (finding 1); CI's per-op JSONs make the regression gate free. On the DMA side, compare `vkCmdCopyBuffer2` timing in a `mem.copy.driver` op — WebGPU/Metal/software all have equivalents so the op stays portable.

---

### 10. Software backend: tile the graph through L2, pre-swizzle textures, then JIT if still needed

**Files/functions:** `lib/gfx/src/SoftwareKernels.cpp` `RunKernel()` (per-node row evaluation, 8-lane AVX2 / 16-lane AVX512 via `EvalAvx2`/`EvalAvx512`), `RasteriseProgram()`; `lib/gfx/src/Compiler.cpp` fusion (same-size inline with tap budget).

**Evidence:** The interpreter evaluates each node over the whole image before the next (streaming intermediates through DRAM). Measured: `tex.sample` 20 GB/s, `mem.copy` 48 GB/s, `alu.fma` 167 GFLOPS at ~152 W package. Halide's results say tiling a pipeline so intermediates stay in L1/L2 plus fusion is worth large factors on exactly this shape (up to 5× vs hand-written pipelines; the auto-scheduler searches tiling+inlining as its two main axes) [21][22] — your same-size fusion with a tap budget is the intra-tile half; inter-stage tiling is missing. Texture sampling via gathers is the other lever: gather is ~15–24 uops on Zen 2/3 [23], and `tex.sample` at 20 GB/s is consistent with gather-bound sampling; a tiled (2×2-packed) storage layout replaces most gathers with aligned loads. A tracing JIT buys less than the literature suggests [24] because your interpreter is already compiled C++ with explicit SIMD — honest expectations from LLVM-ORC-style codegen are ~1.3–2× (Halide/TVM numbers are vs *hand-written scalar* code) [21][25].

**Expected gain:** tex/mem ops 1.5–3× from tiling + swizzled textures; alu ops 1.3–2× from JIT *later* (LLVM ORC: Apache-2.0 w/ LLVM exception, MSVC-safe; sljit BSD-2 or MIR MIT as lightweight fallbacks). Clock capping: ~40% better GFLOPS/W for ~10–20% less absolute speed.

**Measure it:** `op_bench --backend software` already covers all of it (tex.sample, mem.copy, alu.fma, cpu.sgemm as the JIT ceiling); the CI `ops` job posts software numbers per machine, and RAPL gives J/op — so tile scheduling is directly A/B-able in CI today.

---

## Answers to the seven questions

**Q1 (bandwidth).** The 55% is mostly measurement, not kernel: median-vs-min (526 vs 712 GB/s on identical work) + reviewer steady-state numbers (700–800 GB/s [1]) + RADV forcing peak pstate only for traces [2] ⇒ memory-clock DPM during sub-ms dispatch frames. The residual gap to 85–90% is the write path: RDNA's guide says coalesced 256-B writes per wave [16], read-only streams test higher than read+write copies on this class of hardware (Traverse/Chips&Cheese both note write-combining asymmetry [27][28]), and robustBufferAccess is already off for you while GFX10+ does hardware OOB on every raw access anyway [17]. Wave32/64 is a minor factor for a memcpy at full occupancy [28]. The 85%+ shape: finding 9.

**Q2 (one heap of uints).** On RADV/ACO the heap *saves* work: RADV lowers each SSBO binding's descriptor to a scalar load CSE'd into SGPRs once [29], ACO folds your dynamic offsets into MUBUF immediate offsets [30], and NIR's vectorizer drives off your uvec4 alias alignment [31] — per-buffer bindings would add per-access descriptor work, and ACO has no alias analysis that per-buffer `Restrict` could unlock today [30]. Alignment: the uvec4 alias already gives you 16-B knowledge; typed buffers would not add more on RADV. Where the heap does cost: (a) WebGPU — Tint/Dawn must clamp every access against a non-constant `arrayLength()`, and it only folds for constant limits [32]; the ~14% GPU-time regression someone measured on Metal from exactly this was fixed by *statically proving indices in range* — which is literally your `RangeAnalysis.cpp` [33]. Your range analysis is the right investment; extend it (finding 7c). (b) Metal — you lose `MTLPipelineBufferDescriptor` mutability hints (read-only per buffer) that unlock compiler optimizations [34]; the fragment/vertex `NonWritable` decoration is your SPIR-V equivalent and already emitted. BDA (`VK_KHR_buffer_device_address`) would buy nothing on RADV (same descriptor path, no alignment operand on `OpPtrAccessChain`) and doesn't exist in WGSL — keep the heap.

**Q3 (matmul).** Yes, LDS explains the 40%: 4 B of LDS read per FMA (derived from `MatMulTiled64`, verified against the 24.1 TFLOPS measurement ⇒ ≈48 TB/s of LDS read chip-wide). The B-broadcast you asked about is already effectively done (b0/b1 are read once per k and applied to 8 accumulators). The remaining ladder, in AMD's own order [8]: double-buffer the staging (biggest single jump), packed-f16 + XOR-swizzled LDS, C in registers with 2 waves/SIMD at ≤252 VGPRs (your t128 regression is the occupancy end of this trade — check VGPRs with `RADV_DEBUG=shaderstats` before more tile-size experiments), wave32 so `v_dual_fma` pairing is legal [35]. Realistic targets: fp32 33–38 TFLOPS (54–62%), fp16/WMMA 45–70 TFLOPS. Apple: your M1 null result is expected — M1/M2 have no matrix units; `simdgroup_matrix` uses the same FMA pipelines (FFMA16 ≈ FFMA32 rate measured by philipturner [36]); on M5 Apple's own tuned kernels reach ~87% of the 4.04 TFLOPS fp32 peak where a hand-tiled kernel (and your 1.81) lands ~45% — M5's per-core Neural Accelerators are the real fp16 upside, likely out of scope for a portable kernel language this year. Reference kernels and licences: rocWMMA (MIT), llama.cpp (MIT), tinygrad (MIT) — see licence note.

**Q4 (emitter-level).** What the drivers already do, so doing it yourselves gains nothing on RADV: known-trip-count unrolling (NIR fully unrolls loops with exact counts up to a cost limit of ~26 [37]), loop-invariant load hoisting (ACO's pre-RA scheduler hoists loads to the register limit [38]), CSE/const-fold/DCE (NIR + ACO value numbering [38]), if-conversion/Select simplification (`nir_opt_if` [39]). Tint unrolls nothing at all [40]; LLVM/DXC's thresholds (~150-instruction budget) are irrelevant once RADV is the consumer. What is worth doing at the emitter: subgroup ops (finding 6), the fused-uniform and vector-store emission (finding 7), extending range analysis so checks vanish rather than shrink (Q2), and `RelaxedPrecision`/explicit f16 arithmetic on fp16-capable targets — Mesa materializes RelaxedPrecision into real 16-bit conversions [41], RDNA3 runs packed fp16 at 2× [42], and Apple's guidance claims occupancy/energy wins from half types (Divinity: 30% [11]).

**Q5 (raster).** Ranked for your scenes: (1) stop re-running opaque draws for depth and un-break the lit chains (finding 3); (2) cut the target round trips, especially on Apple where they also defeat compression (finding 4); (3) varyings — 10 vec4s with 16 constant floats is where your overdraw cost multiplies (finding 5); Apple's sessions also want all-channels-written attachments and `[[early_fragment_tests]]` on anything that writes buffers [43] — your discard-only-in-mask programs already preserve early-Z on the opaque rest, and Apple explicitly says HSR makes a depth prepass pointless for overdraw on its GPUs (vertex cost doubles instead) [43], while on RDNA your early-Z is already intact — so no prepass on either side; (4) the VAT characters pull 8 half-related heap loads per vertex — finding 8 halves that, and packed half VAT rows would halve it again.

**Q6 (software backend).** Finding 10: tile scheduling through the graph and a swizzled texture layout are the big wins; a JIT is a later step with modest expected value against an AVX interpreter, and per-W capping is free.

**Q7 (measurement).** See the table below; the one gap is Linux GPU watts (finding 1) — Apple already records GPU joules per op, which is why every raster/matmul decision above is ranked by Apple energy first.

---

## Measurement tools

| Tool | Proves | Command | Licence |
|---|---|---|---|
| RGP + RADV SQTT | per-instruction stalls, wave occupancy, cache counters per op | `MESA_VK_TRACE=rgp MESA_VK_TRACE_TRIGGER=/tmp/go MESA_VK_TRACE_PER_SUBMIT=1` → open .rgp [2] | RGP proprietary (free binary; don't bundle) |
| umr | live mclk/sclk/power, wave occupancy, force clock levels | `umr --top`; `umr --gpu-metrics 100`; `umr -cm mclk 2500`; `umr -ca` [5] | MIT (per upstream README) |
| amdgpu sysfs | DPM levels per op (what CI should record) | `cat pp_dpm_mclk`; `echo profile_peak > power_dpm_force_performance_level`; `gpu_metrics` blob [3][4] | kernel GPL-2 (interface) |
| ACO stats | VGPRs, waves/SIMD, LDS per pipeline | `RADV_DEBUG=shaderstats ACO_DEBUG=perfinfo` [2] | Mesa MIT |
| perf / turbostat | CPU IPC, LLC misses (already in CI), package watts | `perf stat -e cycles,instructions,LLC-load-misses`; `turbostat --show PkgWatt` | GPL-2 |
| macOS Instruments / powermetrics | GPU power & residency per dispatch window; Metal GPU counters | `sudo powermetrics --samplers gpu_power -i 100`; Xcode GPU capture [44] | proprietary |
| Windows: PresentMon, RGP | frame times, GPU telemetry; same RGP captures | `presentmon -process app.exe -csv` [45] | MIT-badged repo / proprietary |

The ops job already runs one op per process with RAPL/IOKit energy and now clock sampling — the only missing Linux input is the amdgpu power/`gpu_metrics` read (finding 1).

## Licence note for referenced code

Point-at-only (nothing needs embedding): **Mesa/ACO** — MIT (GLX bits SGI Free Software B; per-file SPDX) [46]; **rocWMMA** — MIT (AMD) [47]; **llama.cpp** — MIT [48]; **tinygrad** — MIT [49]; **clpeak** — check the repo header before copying kernel text [20]; **Naga/wgpu** — MIT OR Apache-2.0 [18]; **Dawn/Tint** — BSD-3-Clause [32]; **SPIRV-Cross** — Apache-2.0 (relevant only if you ever adopt BDA in MSL) [50]; **Halide** — MIT, **ISPC** — BSD-3, **TVM** — Apache-2.0 (as design references; none embed) [21][25][51]; **LLVM ORC** — Apache-2.0 WITH LLVM-exception, **sljit** — BSD-2, **AsmJit** — zlib, **LuaJIT/DynASM** — MIT, **MIR** — MIT (all MSVC-safe) [52]; **radeontop** — GPL-3 (standalone tool only, never link) [53]; **umr** — MIT (standalone tool) [5]; **RGP/Instruments** — proprietary, use as external tools.

## Sources

1. 7900 XTX copy bandwidth 700–800 GB/s measured — niconiconi tech notes: https://niconiconi.neocities.org/tech-notes/nvidia-cmp-170hx-review
2. Mesa envvars (RADV_PROFILE_PSTATE, MESA_VK_TRACE*, RADV_DEBUG=shaderstats, ACO_DEBUG): https://docs.mesa3d.org/envvars.html
3. amdgpu thermal/power DPM docs (profile_peak, pp_dpm_*): https://docs.kernel.org/gpu/amdgpu/thermal.html
4. gpu_metrics sysfs blob: https://docs.kernel.org/gpu/amdgpu/thermal.html and Gentoo AMDGPU wiki: https://wiki.gentoo.org/wiki/AMDGPU
5. umr manual (clocks, --gpu-metrics, -cm/-ca): https://www.mankier.com/1/umr
6. RDNA3 fp16 = 2× fp32 (AnandTech deep dive): https://www.anandtech.com/show/18882/amd-rdna-3-gpu-architecture-deep-dive ; rocprofiler-compute RDNA speed-of-light: https://rocm.docs.amd.com/projects/rocprofiler-compute/en/develop/conceptual/rdna/system-speed-of-light.html
7. RDNA3 ISA reference (LGKMcnt, VMEM limits): https://gpuopen.com/download/rdna3-shader-instruction-set-architecture-feb-2023.pdf
8. AMD ROCm blog, "RDNA3/4 GEMM" ladder (double-buffer, XOR swizzle, staged commit, 63→78% of fp16 peak): https://rocm.blogs.amd.com/software-tools-optimization/rdna-fp16-gemm/README.html
9. llama.cpp RDNA3 coopmat gains +1–6%: https://github.com/ggml-org/llama.cpp/issues/29342
10. Apple "Optimize Metal apps and games with SIMD/group operations" + WWDC 2020 session 10602 (load/store per render pass): https://developer.apple.com/videos/play/wwdc2020/10602/
11. WWDC 2021 session 10148 (16-bit types, compression excluded for shader-written textures, Divinity −30%): https://developer.apple.com/videos/play/wwdc2021/10148/
12. vkpeak times vkCmdCopyBuffer: https://github.com/nihui/vkpeak/blob/master/vkpeak.cpp
13. Arm Mali G2 counter guidance (varying traffic): https://developer.arm.com/documentation/
14. Vulkan subgroup tutorial: https://www.khronos.org/blog/vulkan-subgroup-tutorial and https://docs.vulkan.org/tutorial/latest/Advanced_Vulkan_Compute/04_Subgroup_Operations/01_introduction.html
15. same as 14 (power argument on tile GPUs)
16. AMD RDNA performance guide (wave32, 256-B coalesced writes, subgroup ops for scans): https://gpuopen.com/learn/rdna-performance-guide/
17. GFX10+ OOB_SELECT hardware bounds checks: Mesa `src/amd/common/ac_descriptors.c`: https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/common/ac_descriptors.c
18. Naga bounds-check policies & `Unchecked` recommendation: https://github.com/gfx-rs/wgpu/blob/trunk/naga/src/proc/index.rs
19. RDNA3 ISA (as 7)
20. clpeak global_bandwidth kernels (16 float4/WI): https://github.com/krrishnarraj/clpeak/blob/master/src/opencl/kernels/global_bandwidth_kernels.cl
21. Halide PLDI'13: https://people.csail.mit.edu/jrk/halide-pldi13.pdf
22. Halide auto-scheduler (Mullapudi'16): http://graphics.cs.cmu.edu/projects/halidesched/mullapudi16_halidesched.pdf
23. Gather uop counts on Zen: https://stackoverflow.com/questions/75845054/intel-vs-amd-gather-avx-performance ; Agner tables: https://www.agner.org/optimize/instruction_tables.pdf
24. Interpreter-vs-JIT expectations (Ertl): https://www.complang.tuwien.ac.at/papers/ertl24-interpreter-speed.pdf
25. TVM OSDI'18: https://www.cl.cam.ac.uk/~ey204/teaching/ACS/R244_2019_2020/papers/Chen_OSDI_2018.pdf
26. Zen3 perf/W vs clocks: https://sff.life/efficiently-run-zen3-on-low-profile-coolers-with-undervolting
27. Traverse Research, measuring GPU bandwidth: https://www.evolvebenchmark.com/blog-posts/learning-about-gpus-through-measuring-memory-bandwidth
28. Chips&Cheese RDNA3 microbenchmarking (bank structure, dual-issue reality): https://chipsandcheese.com/p/microbenchmarking-amds-rdna-3-graphics-architecture
29. RADV descriptor lowering (CSE'd SGPR descriptor): https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/vulkan/nir/radv_nir_lower_descriptors.c
30. ACO optimizer (immediate offset folding; no alias analysis): https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/compiler/aco_optimizer.cpp and https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/compiler/README.md
31. Common NIR alignment-driven vectorization: https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/common/nir/ac_nir.c
32. Dawn/Tint robustness transform (per-access min with arrayLength): https://dawn.googlesource.com/dawn/+/main/src/tint/lang/core/ir/transform/robustness.cc ; WGSL spec: https://www.w3.org/TR/WGSL/#behaviors-guaranteed
33. gpuweb issue 1202 (clamping regression) + Chrome 141 range analysis: https://github.com/gpuweb/gpuweb/issues/1202 and https://developer.chrome.com/blog/new-in-webgpu-141
34. MTLPipelineBufferDescriptor mutability: https://developer.apple.com/documentation/metal/mtlpipelinebufferdescriptor
35. VOPD dual-issue legal only in wave32: https://espadrine.github.io/blog/posts/recomputing-gpu-performance.html
36. philipturner/metal-benchmarks (M1 FFMA16 ≈ FFMA32, 2.6 TFLOPS): https://github.com/philipturner/metal-benchmarks
37. NIR loop unroller (exact counts, limit ~26): https://elixir.bootlin.com/mesa/latest/source/src/compiler/nir/nir_opt_loop_unroll.c
38. ACO README (pre-RA load hoisting, schedulers): https://elixir.bootlin.com/mesa/latest/source/src/amd/compiler/README.md
39. nir_opt_if: https://elixir.bootlin.com/mesa/latest/source/src/compiler/nir/nir_opt_if.c
40. Tint does not unroll: https://github.com/gpuweb/gpuweb/issues/4110
41. Mesa SPIR-V mediump lowering: https://elixir.bootlin.com/mesa/latest/source/src/compiler/spirv/vtn_alu.c
42. as 6/41 (RDNA3 packed fp16)
43. WWDC 2020 session 10632 (HSR vs prepass, early_fragment_tests, all-channels writes): https://developer.apple.com/videos/play/wwdc2020/10632/
44. powermetrics: https://ss64.com/mac/powermetrics.html
45. PresentMon: https://github.com/GameTechDev/PresentMon
46. Mesa licence: https://docs.mesa3d.org/license.html
47. rocWMMA LICENSE (MIT): https://github.com/ROCm/rocWMMA/blob/develop/LICENSE.md
48. llama.cpp LICENSE (MIT): https://github.com/ggml-org/llama.cpp/blob/master/LICENSE
49. tinygrad LICENSE (MIT): https://github.com/tinygrad/tinygrad/blob/master/LICENSE
50. SPIRV-Cross (Apache-2.0): https://github.com/KhronosGroup/SPIRV-Cross
51. ISPC (BSD-3): https://github.com/ispc/ispc
52. LLVM ORC (Apache-2.0 w/ exception): https://github.com/llvm/llvm-project/blob/main/llvm/LICENSE.TXT ; sljit BSD-2: https://raw.githubusercontent.com/zherczeg/sljit/master/LICENSE ; AsmJit zlib: https://github.com/asmjit/asmjit ; LuaJIT MIT: https://luajit.org/ ; MIR MIT: https://github.com/vnmakarov/mir
53. radeontop (GPL-3): https://github.com/clbr/radeontop

Caveats where research could not verify: exact GFX11 LDS bytes/cycle (finding 2 — confirm with a speed-of-light counter); umr's licence read from upstream README only (bot-blocked repo); Zen3 GFLOPS/W ceiling derived, not measured. Everything else is code-read or cited.
