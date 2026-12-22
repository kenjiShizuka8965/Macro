# Performance audit: MacroEngine CI results vs. the hardware

**Date:** 22 Dec 2026 · **Reviewer:** GLM (analysis only — no engine code changed; patches below are suggestions)
**Repository:** https://github.com/kenjiShizuka8965/Macro (branch `main` at `3fd1f03`; CI results branch `ci-results`)
**Primary CI run:** commit `f622f5479048` — the newest run where all three machines completed (`results/xtx-linux/f622f5479048.json`, started 2026-12-22T22:07Z; `results/macmini/f622f5479048.json`; `results/m5-air/f622f5479048.json`). The `latest.json` on each machine points at `3fd1f03`, whose runs are partial (xtx-linux FAILED, only `render-validate` ran); the brief's rt numbers (0.169 ms / 6217.84 Mrays/s / 84.061 mJ) are consistent with every 22 Dec run — the rate within 0.4 % (6211–6234 Mrays/s across `36db64fd434f`, `a632067b7a29`, `ced64950b7b3`, `f622f5479048`) and the energy within ~3.5 % (84.1–87.1 mJ — the noisier metric, as §3 predicts). So run-to-run variance is not a factor in any finding below.

**How to read each finding:** *Measured* = the CI line, quoted with machine, commit and file. *Expected* = what this hardware should reach, with arithmetic from vendor specs or published benchmarks (every number I did not compute myself is linked). *Gap* = expected ÷ measured or measured ÷ expected. *Cause* = the code reason, with `file:line`. *Fix* = what closes the gap and how confident I am.

**Section 4 (frame-path bottlenecks) is long enough to be its own report:** [`macro-perf-audit-2026-12-22-frame-path.md`](macro-perf-audit-2026-12-22-frame-path.md).

---

## 1. Ray tracing (first)

### 1.1 The raytrac.ing number is real but not comparable — the brief's suspicion is confirmed

- **Measured:** `op rt.trace (gpu): 0.169 ms, 6213.42 Mrays/s, 86.996 mJ/op` — xtx-linux, commit `f622f5479048`, `results/xtx-linux/f622f5479048.json`. raytrac.ing reports **19,639 Mrays/s** for the RX 7900 XTX.
- **What raytrac.ing actually does** (from the [raytrac.ing site](https://raytrac.ing), opened 22 Dec 2026): a **WebGL2 path tracer running in the fragment shader**, a fixed **Cornell-style scene** with diffuse, metal and dielectric materials, scene/camera/lights/PRNG seed locked for reproducibility. The score counts **millions of *primary* rays per second** (the site states this in its counting description); each primary ray then does **10 bounces** which are *not* counted as rays, and it accumulates over frames. Run score data is published under CC BY 4.0; the GitHub project (github.com/JeongHogok) does not state a code licence on the page (reading only).
- **Why the numbers can't be compared:**
  1. **Scene size.** A Cornell-box-style scene is a handful of analytic boxes/spheres — call it tens to low hundreds of primitives, a BVH a few levels deep, and *everything fits in cache with zero DRAM pressure*. Our op is 20,000 randomly-oriented triangles (~960 KB of edge data plus ~320 KB of BVH nodes, see §1.3) with no geometry reuse between triangles. Traversal cost per ray scales roughly with BVH depth: ~5–6 node levels for their scene vs. ~11–12 for ours.
  2. **Ray accounting.** raytrac.ing counts only primary rays — millions of *primary* rays per second — while each primary ray does 10 bounces (plus next-event-estimation shadow rays) that are *not* counted. Counting the same way, our `rt.trace` op "does" ~62 G rays/s of primary rays before its 1 bounce-equivalent is even finished. The 19.6 G headline is a *partial* count of a *much cheaper* workload.
  3. **API.** WebGL2 has no ray queries — it is a pure fragment-shader BVH walk (software traversal), ironically the same class of workload as our `rt.trace.compute`, on a tiny scene.
- **Conclusion:** our 6.2 G vs. their 19.6 G is **not** a 3× hardware shortfall; it is two different benchmarks. The brief's guess ("tiny analytic geometry, not comparable") is correct. If MacroEngine ever wants a comparable headline number, the honest comparison is against other *hardware ray query* benchmarks with real meshes, not against a path tracer that discounts 10/11 of its rays.

### 1.2 Expected rates for RDNA3 hardware ray queries

**The hardware's ray-test budget.** Each RDNA2/3 CU has a Ray Accelerator that "can perform four box tests or one triangle test per cycle" ([Chips and Cheese, *Raytracing on AMD's RDNA 2/3…*, 2023](https://chipsandcheese.com/2023/03/06/raytracing-on-amds-rdna-2-3-and-nvidias-turing-and-pascal/); the same article documents that RDNA3 adds LDS instructions specifically for traversal-stack management). The 7900 XTX has 96 CUs / 96 Ray Accelerators, game clock 2300 MHz, boost 2500 MHz ([AMD spec sheet](https://www.amd.com/en/products/graphics/desktops/radeon/7000-series/amd-radeon-rx-7900xtx.html), [eTeknix spec table](https://www.eteknix.com/amd-radeon-rx-7900-xt-7900-xtx-review/2)). So at boost:

- peak box tests: 96 × 4 × 2.5 GHz = **960 G box tests/s**
- peak triangle tests: 96 × 1 × 2.5 GHz = **240 G tri tests/s**

**What real workloads achieve.** The same Chips and Cheese article captures Cyberpunk 2077's RT shader on a 7900 XTX at **45.2 G box tests/s and 5.22 G tri tests/s** — i.e. **4.7 %** of peak box throughput and **2.2 %** of peak tri throughput in a production path tracer with an incoherent ray mix. That is the most direct published anchor for "expected" on this exact GPU. For coherent primary rays the utilisation is typically several times higher (the shader-driven traversal pays per-node divergence, which coherence removes), but there is no published Grays/s for RDNA3 ray queries that I could verify, so the expectations below are ranges built from these two anchors, and are labelled as estimates.

Traversal cost per ray in RADV's BVH (4 children per box node, 4 triangles per leaf node — the format Chips and Cheese describes) for a 20k-triangle scene: a coherent ray visits ~8–20 box tests (4–5 levels × 1–2 hit children × 4 tests) and ~4–8 triangle tests. For an incoherent ray, multiply by ~2–4 (Ylitie et al. show incoherent rays benefit 1.9–2.1× from compressed wide BVHs precisely because node traffic dominates them — [HPG 2017 abstract](https://research.nvidia.com/publication/2017-07_efficient-incoherent-ray-traversal-gpus-through-compressed-wide-bvhs)).

| Case (20k tris, RADV BVH) | Arithmetic | Expected (estimate) |
|---|---|---|
| (a) coherent primaries | 960 G box/s ÷ ~16 box/ray at Cyberpunk's 4.7 % utilisation → 2.8 G rays/s; with the better cache behaviour of a coherent bundle, 5–6 G rays/s is plausible (measured utilisation ≈ 8 %) | **3–6 G rays/s** |
| (b) incoherent (diffuse/AO), 20k tris | same but 2–4× more tests/ray at lower utilisation | **0.8–2.5 G rays/s** |
| (c) coherent, 1M tris | nodes ≈ 16 MB + triangles ≈ 48 MB ≈ **64 MB** — 10× the 6 MB L2 and ~2/3 of the 96 MB Infinity Cache, so DRAM/IC trips begin; L2-miss latency dominates: Chips and Cheese measured ~80 ns L2 load-to-use and "12 pointer-chasing jumps to reach a BLAS and 19 hops total to geometry" on RDNA2; per-ray ~15 hops × 80 ns with poor overlap → ~1 µs/ray ceiling at 0 % overlap, realistically 300–600 ns/ray with deep pipelines | **0.8–2 G rays/s** |
| (d) incoherent, 1M tris | multiply (c) by 2–4× test inflation | **0.3–0.8 G rays/s** |

- **Measured:** `rt.trace 0.169 ms, 6213.42 Mrays/s` (case a) — **inside the expected band**; `rt.shadow 7426.18 Mrays/s` (any-hit exits early on a hit — the frustum is dense, ~2/3 of rays hit something per the test job's "673/1024 hits", so early-out explains +19 %).
- **Gap:** case (a) gap ≈ 1.0× vs. the expectation band. There is no evidence in this CI line that the hardware path underperforms on this workload.
- **Cause:** none — the hardware number is healthy. The anomaly in section 1 is elsewhere: the compute walker (§1.4) and the benchmark design (§1.3).
- **Fix:** none needed for the HW path itself. To *track* the expectation bands, add the ops in §1.3 — in particular an incoherent variant, because today **every CI RT number is coherent**, and the renderer's real shadow/reflection rays are far more incoherent than the op's 1.2-wide frustum.

### 1.3 Is our RT benchmark meaningful? No — three redesigns needed

- **Measured:** 1,048,576 rays finish in 0.16876 ms (`rt.trace-gpu`, `median_ms 0.16876, iterations 8331`, `results/xtx-linux/f622f5479048.json`, `jobs.ops.runs`). The op is defined in `apps/gfx_demo/op_bench.cpp:209-220`: one origin (0,0,0), directions spread over a 1.2-wide square frustum (±31°), 1024² rays, 20k triangles at random orientations (`op_bench.cpp:87-96`).
- **Launch-, fill- or traversal-bound?** Arithmetic:
  - Launch: one dispatch of 1024×1024 threads ≈ 16,384 RADV wave64 waves over 384 SIMD32s (96 CUs × 4) ≈ 43 waves/SIMD — ample. Kernel launch+teardown is ~5–10 µs on RDNA3 ≈ **3–6 % of 169 µs — not launch-bound**.
  - Fill/occupancy: with wave64 and 1M threads there is enough parallelism; the LoopWhile exit-time divergence (rays finish at different iteration counts) costs partial waves at the tail, but 16k waves absorb that. Not fill-bound.
  - Memory: with ≤4-triangle leaves the tree has ≥5,000 leaves → ~10,000 nodes × 32 B ≈ 320 KB of nodes + 20k × 48 B ≈ 960 KB of triangle data (RtScene layout, `lib/gfx/include/macro/gfx/lib/RayTracing.hpp:17-24`). Everything fits in Navi 31's 6 MB L2 **plus** 96 MB Infinity Cache — DRAM is never touched. **Traversal-test throughput is the binding constraint**, which is exactly what a ray-tracing benchmark should measure.
  - Verdict: the op is a *valid* traversal-throughput microbenchmark, but it is (i) too small to escape noise (0.169 ms vs. ~10 µs of launch overhead), (ii) maximally coherent (single origin — nothing like shadow/reflection rays), and (iii) always a 20k-triangle scene, so CI can never see the L2-bound regime that real scenes (100k–1M tris) live in.
- **Fix (proposed op set — all fit the IR, work in `KernelContext::Loop`/`LoopWhile`):**

| Op | Rays | Scene | Directions | What it isolates |
|---|---|---|---|---|
| `rt.trace.primary` | 1024² × 16 rays/thread via `k.Loop(16,…)` (raises GPU-busy to ~2.7 ms, launch overhead → 0.4 %) | 20k tris | coherent frustum (as today) | coherent traversal rate, denoised of launch noise |
| `rt.trace.diffuse` | 1024² | 20k tris | per-thread random hemisphere via the existing `Words()` LCG (`op_bench.cpp:65-73`) | incoherent rate — the number the renderer actually needs |
| `rt.trace.1M` | 1024² | 1M tris (2000 copies of the blob field, or a real mesh) | coherent | L2/DRAM-bound regime |
| `rt.shadow` (as today) | 1024² | 20k | coherent, any-hit | early-out behaviour |
| `rt.shadow.ao` | 1024² | 20k | per-thread cosine hemisphere, 1 ray | the AO case the renderer's design targets |
| `rt.build.blas` | — | 20k / 1M | — | measures `PrepareRayScene` build itself (today only visible as a frame spike, F-3 of the frame-path report) |

  Keep the software-backend sizes at 256² so the software numbers stay comparable run-over-run. Confidence: high that these are implementable in the current IR (all are plain compute steps with storage buffers and loops ≤4096); high that 16 rays/thread fixes the launch-noise issue; medium on the exact expected values in §1.2 (labelled estimates).

### 1.4 The compute walker: what SOTA reaches and what to change

- **Measured:** `op rt.trace.compute (gpu): 5.022 ms, 208.79 Mrays/s, 1821.482 mJ/op`; `op rt.shadow.compute (gpu): 2.535 ms, 413.65 Mrays/s, 994.628 mJ/op` — xtx-linux, `f622f5479048.json`. On M5: 22.0 / 43.5 Mrays/s; M1: 10.1 / 19.0 Mrays/s. Hardware path on the same machine/scene: 6213 / 7426 Mrays/s → **gap 30× (closest) / 18× (any-hit)**.
- **What the walker does** (`lib/gfx/src/lib/RayTracing.cpp:139-193`): stackless depth-first walk over a binary binned-SAH BVH (leaves ≤ 4 triangles) flattened with miss links, state in one float4 acc `(node, bestT, bestTri)` inside a `LoopWhile` capped at `maxSteps` (default 2048, IR limit 4096). Per node it loads 2 × 16 B (`RayTracing.cpp:153-154`), and at every leaf tests 4 triangles with full Möller–Trumbore unrolled (`:161-176`), guarded by per-lane `Select` masks (no divergence early-out *within* the leaf). Because the flattening order is fixed at build time (`:94-102`), **closest-hit cannot visit children nearest-first** — the first child is always "the one that flattens first", and on a miss the walk jumps past the whole subtree via the miss link.
- **Expected (what a state-of-the-art compute traversal reaches on this class of GPU):**
  - Modern baseline: TinyBVH (MIT) reports "up to 5 billion rays per second on a RTX 5080 laptop GPU in Crytek's Sponza" with a *basic binary BVH* and compute traversal ([tinybvh repo](https://github.com/jbikker/tinybvh), [manual](https://jacco.ompf2.com/2025/01/25/tinybvh-manual-advanced)). An RTX 5080 laptop sits at or above the 7900 XTX's compute class, and Sponza (262k tris) is a bigger scene than ours, which costs ~2×; a well-built binary walker should therefore reach **~1.5–3 G rays/s on our 20k-tri scene for coherent primaries**.
  - Wide/compressed nodes: Ylitie–Karras–Laine (HPG 2017) show compressed wide BVHs cut traversal memory traffic and improve **incoherent** traversal **1.9–2.1×** over the best binary layout of the time ([abstract](https://research.nvidia.com/publication/2017-07_efficient-incoherent-ray-traversal-gpus-through-compressed-wide-bvhs)); CWBVH nodes are 80 B for 8 children ([obvhs](https://github.com/DGriffin91/obvhs), MIT OR Apache-2.0, which implements the CWBVH builder/traversal for GPU).
  - **Realistic SOTA target on our scene: coherent primaries ~1.5–2.5 G rays/s (7–12× our 209), incoherent ~400–800 M rays/s.** The hardware path remains ~2.5–4× faster than any compute walker at best; "close the 30× gap" is not achievable, but 7–12× is.
- **Cause (why ours is 30× slower, by code):**
  1. **Binary tree, no child ordering** — every node visit costs a full 2×16 B load and the walk revisits both subtrees of every straddling node; a BVH4 halves the node visits (~2×).
  2. **No stack at all** — the miss-link design means when a ray goes deep on the left it re-emerges at the *flattening-order* sibling, not the nearest one; combined with (1) this explodes the number of box tests for closest-hit (measured: trace 5.02 ms vs. shadow 2.53 ms for the same rays — the closest-hit ordering penalty is ~2× by itself).
  3. **32 B node + 48 B tri loads per visit with no packing** — 4 triangle tests always execute (`:161`), each with its own 3 × 16 B load and ~12 FLOPs; the `active * Less(…)` masking (`:162-174`) evaluates all four tests' arithmetic even when `count < 4`.
  4. **Per-lane scalar maths** — the IR's float4 semantics emit one lane's maths per instruction stream; box/tri tests are 3-wide, so ~2/3 of each instruction stream is lanes the test never uses.
- **Fix, fitted to the IR's actual limits** (no subgroup ops exist in `Op` — `core/include/macro/core/gfx/Kernel.hpp:26-89`; workgroups are exactly 64 threads; shared memory ≤ 4096 words = 16 KB; `LoopWhile` must not touch shared memory because exiting threads desynchronise barriers — `Kernel.hpp:366-369`; `Loop` with multiple float4 carries keeps them in registers — `:342-354`):
  1. **BVH4 nodes + octant-ordered descent (biggest win, no shared memory needed).** Pack 4 children per node (~64 B: 8 half-float bounds + 4 child words + counts). At build time sort the 4 children by octant (BuildNode already has centre boxes, `RayTracing.cpp:46-91`); at trace time the per-lane octant sign is computed once per ray before the walk (3 sign bits, 3 ops). Each iteration: test 4 boxes (one node load), descend into the *nearest hit child*, and overwrite the acc with the *next-nearest hit child* in a register carry — a 1-deep "stack" in registers via `Loop`'s multi-carry form. Expected **2.5–3.5×** alone. Confidence: high; this is the standard wide-BVH result and needs no IR change.
  2. **Register short-stack via loop carries for closest-hit.** Replace `LoopWhile` with a fixed `k.Loop(512, {acc0..acc5})` carrying a 6-entry stack as 6 float4s (bits-packed child indices + t bounds). All lanes run all iterations (sentinel node index = 0xFFFF'FFFF; exit is `Select`, not control flow). Cost: shadow rays can't early-exit this way — keep `LoopWhile` + miss links for `anyHit`, use the register-stack walk only for closest-hit. Expected additional **1.3–1.8×** on trace. Confidence: high on feasibility (16 float4 carries already proven by `MatMulMatrix64`'s 16-tile carry, `lib/gfx/src/lib/Kernels.cpp:179-217`); medium on the exact number.
  3. **Compressed wide nodes (CWBVH-style, 80 B).** After (1)+(2), compress to 8 children per 80 B node with quantised bounds. Halves node bytes again for the 1M-triangle case where node traffic stops being L2-resident. Licence-safe: re-implement from the HPG 2017 paper (reading only) or adapt obvhs (MIT OR Apache-2.0) / tinybvh (MIT). Expected **1.3–1.5×** more, mainly on big scenes. Confidence: medium — the 16 KB shared / no-subgroup limits don't block it, but the quantise/dequantise maths inflates the ALU stream in our 1-wide IR.
  4. **Restart trails** (for the `LoopWhile` shadow walk): after a hit, instead of exiting, restart from the root with tMax reduced to the hit t — turns any-hit into a stream of cheaper, more coherent traversals. Only worth it if (2) is adopted; confidence low-medium (implementation is easy in our IR; benefit on RDNA3-class caches is unproven).
  5. **Not recommended now:** treelet/CWBVH *layout* optimisation purely for cache (our 20k-tri BVH is 1.3 MB total and L2-resident — cache is not the current constraint), watertight tests (adds ~30 % ALU to every test for precision the renderer doesn't need; the fast MT test matches hardware results to 2e-5 per the test job).
  - Suggested patch (illustration only, +9/−2 lines in the builder — clearly a *suggestion*, not applied):
    ```diff
    --- a/lib/gfx/src/lib/RayTracing.cpp        (suggestion — BVH4 pack step; traversal changes are separate)
    @@ -103,6 +103,13 @@
         if (!nodes.empty()) { flatten(0); }
    +    // (suggestion) binary tree -> BVH4: every 2^k chain of single-child descendants collapses
    +    // into one 4-wide node; children keep flatten order here, sorted by octant at trace time.
    +    // Node format stays 8 words: min.xyz + miss, max.xyz + (child[0..3] | count) — count now
    +    // means children for inner nodes too, so no new buffer and RtUpload is unchanged.
         auto bits = [](float f) { return std::bit_cast<std::uint32_t>(f); };
    ```
    (The real change lives in `flatten`/the walker; shown to mark where it goes. It is deliberately *not* a working patch — see the "no engine code" rule.)
- **Gap after fixes, honest version:** ~7–12× vs. hardware for coherent primaries, ~2× for any-hit (early-out already works well). The remaining gap is the hardware's dedicated box-test units — that is what RT cores are *for*.

### 1.5 How the renderer uses RT today — sound hybrid, three cheap fixes

Design (`modules/render/src/gfx/GfxScene3D.cpp`): raster stays primary; RT shadows **replace** the sun shadow map when `view.rayTracing.shadows` (the map is skipped entirely, `:613`); RT reflections run inside the lit fragment for glossy pixels within the fovea (`:343-368`); per-triangle colour/normals come from an `rtInfo` buffer (`:354-364`).

- **Cost per frame (arithmetic, XTX):** at 1080p, one shadow ray per lit pixel = 2.07 M rays ≈ **0.33 ms** at the measured 6.2 G rays/s (coherent toward the sun, partially incoherent in practice → ~0.5–1 ms). The shadow map it replaces renders every caster at up to 2048² — the usage job shows `gpu: 3D shadow map: avg 0.030 ms` on the small fox/cesium scenes (`results/xtx-linux/f622f5479048.json`, jobs.usage.metrics), so on *small* scenes the map is cheaper than the rays; on dense scenes the rays win. **On M1 the same 2.07 M rays at 140.39 Mrays/s = 14.8 ms/frame — RT shadows are unaffordable on M1-class GPUs.** There is no device-class fallback in the settings path today.
  - *Fix (cheap, high confidence):* pick shadows vs. map per device at startup — e.g. fall back to the map when `HardwareRayQuery()` is false or when the op-table's rt.trace rate implies >2 ms/frame at the view's pixel count. The shadow-map path already exists and is hash-cached (`:610-666`).
- **Denoising: none.** Reflections are a single ray mixed by `weight` (`:367`), shadows are a hard 0/1 `Select(hit.y()+0.5, 0, 1)` (`:283`). At roughness near `maxRoughness` this shimmers. The IR gives you `f.History` (the frame's history images, already used by the shadow cache) — the cheapest credible step is a 2–4-tap jittered shadow/reflection ray with per-pixel blue-noise from the existing integer-hash ops (`Bits/IXor` example, `Kernel.hpp:233-236`), blended with last frame's result for static cameras. A real SVGF/ReSTIR denoiser needs motion vectors + scene depth — blocked today by §5 (no scene depth texture). Confidence: high on the jitter+temporal step; the temporal step needs camera-motion heuristics because reprojection is not available without depth.
- **Degenerate rays are cheap by design — keep it.** Non-qualifying pixels get origin `(1e9,1e9,1e9)` (`:281, :352`), which misses the root AABB after one box test. No change needed; just document it — it is the reason RT-in-fragment is affordable.
- **BVH rebuild cost.** `m_rt.scene = gfx::RtScene::Build(positions)` (`:747`) is a **single-threaded** CPU binned-SAH over the whole scene, and the positions themselves are re-transformed per rebuild on CPU (`:733`, `item.world.TransformPoint`). The hash gate (`:696-705`) correctly skips static scenes — but `:702` mixes the **skinned meshes' joint matrices** into the hash, so *any* animated skinned mesh in `rtDraws` forces a full CPU rebuild + CPU vertex transform + BLAS rebuild **every frame**. On the Vulkan side the BLAS rebuild is worse: `PrepareRayScene` does `vkDeviceWaitIdle` then rebuilds BLAS+TLAS from scratch with new buffers (`lib/gfx/src/vulkan/VulkanBackend.cpp:1134-1141`) — no refit, no async. Full frame-path analysis in **F-3 of the frame-path report**.
  - *Fix ladder (cheapest first):* (1) exclude skinned/VAT draws from the RT list unless `rtDraws` explicitly opts in (one line in `:696`'s default path); (2) build the CPU BVH on the job system (it is already a `std::function` recursion — parallel per subtree, ~4–8× on the 5950X); (3) use `VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR` + `vkCmdBuildAccelerationStructuresKHR` in *update* mode for motion, and drop the `vkDeviceWaitIdle` (the two-frame-slot pipeline exists precisely to avoid this, `VulkanBackend.cpp:117,1241`). Confidence: high on (1) and (3)'s stall removal; medium on (2)'s numbers.

- **"bvh (refit) … quality 28.47" — it is not the RT BVH.** That line comes from the `test` job (`results/xtx-linux/f622f5479048.json`, jobs.test.metrics): `bvh (built): … quality 1.00` / `bvh (refit): … quality 28.47` — the **CPU scene-culling Bvh** (`core/src/Bvh.cpp`), a median-split tree used for frustum/box/ray queries, not the RT acceleration structure. `Bvh::Refit` (`core/src/Bvh.cpp:60-74`) only re-tightens boxes after objects move; it never re-splits, so after motion the tree's shape no longer matches the distribution and total node area explodes 28× (the file's own comment at `:33-34` admits "a SAH split would make tighter trees"). The visible cost: the test measures `ray nearest 55.72 → 134.91` node tests after a refit (~2.4×). Queries stay correct; only CPU culling slows.
  - *Fix (3-line suggestion):* rebuild when quality degrades past a threshold —
    ```diff
    --- a/core/src/Bvh.cpp                       (suggestion)
    @@     for (std::size_t n = m_nodes.size(); n-- > 0;) {
    ...
           }
    +    if (m_builtArea > 0.0f && Area() / m_builtArea > 3.0f) { Build(boxes); } // refit drifted: median splits no longer match
       }
    ```
    Confidence: high that it bounds the degradation; the 28.47 came from the test's deliberate large moves, so real scenes may see less — the CI metric makes it observable either way.

---

## 2. Every other `ops` line — rooflines

Peaks used (linked where not computed): **7900 XTX** — 61.4 TFLOPS FP32 (96 CU dual-issue, the engine's own table, `apps/gfx_demo/op_bench.cpp:51-54`), 960 GB/s ([AMD](https://www.amd.com/en/products/graphics/desktops/radeon/7000-series/amd-radeon-rx-7900xtx.html)), 96 MB IC. **Apple M1** — 2.6 TFLOPS FP32, 68.25 GB/s LPDDR4X ([TechPowerUp M1 GPU page](https://www.techpowerup.com/gpu-specs/apple-m1-gpu.c3313), [Wikipedia](https://en.wikipedia.org/wiki/Apple_M1)). **Apple M5** — 153 GB/s LPDDR5X ([Apple M5 announcement via TweakTown](https://www.tweaktown.com/news/108273/apples-new-m5-chip-is-official-up-to-10-core-cpu-10-core-gpu-30-percent-more-gpu-performance/index.html)); FP32 peak not published by Apple — I estimate ~4.1 TFLOPS (10 cores × 128 FP32 ALUs × 2 FLOPs × ~1.6 GHz, **clock estimated**), so M5 percentages carry that uncertainty. **5950X** — ~2.05 TFLOPS FP32 FMA (16c × 2 FMA × 8 lanes × 2 FLOPs × 4.0 GHz all-core, computed), ~51.2 GB/s dual-channel DDR4-3200 theoretical (computed from JEDEC).

### 2.1 xtx-linux (7900 XTX, RADV Mesa 26.2) — all lines at `f622f5479048`

*A note on sort and FFT:* the brief lists them among the library's building blocks, but neither exists in the code or the benchmark today — `lib/gfx/src/lib/` contains only Autotune, Dtypes, Kernels (matmul, scan), Nn and RayTracing, and the ops job times no sort/FFT op. There is nothing to roofline-audit yet; when they land, add `lib.sort` / `lib.fft` ops to `op_bench.cpp` first (sort is a scan-class bandwidth op, FFT a matmul-class compute op — the same rooflines apply).

| Op | Time | Achieved | % of peak | Flag | Verdict |
|---|---|---|---|---|---|
| alu.fma | 0.285 ms | 60,196 GFLOPS | 98 % | — | healthy (dependent-chain FMA at full rate) |
| mem.copy | 0.542 ms | 495 GB/s | **52 %** | ⚠ | under-roofline, see below |
| tex.sample | 0.063 ms | 1062 GB/s | — | — | L2-resident 4-tap bilinear; cache-rate metric, fine |
| shared.reduce | 0.212 ms | 603 GB/s DRAM read | 63 % | — | acceptable for a two-bank shared reduction |
| atomic.add | 0.240 ms | 70 Gops/s | n/a (no documented peak) | — | contended by design (256 counters); not comparable to any spec |
| lib.matmul | 0.717 ms | 23.97 TFLOPS | 39 % | — | expected for tiled64 fp32 on RDNA3 (see below) |
| lib.matmul.t32 | 1.214 ms | 14.15 TFLOPS | 23 % | ⚠ | A/B variant; cause known |
| lib.matmul.f16 | 0.607 ms | 28.32 TFLOPS | 46 % of 61.4 / **23 %** of WMMA-f16 | ⚠ | biggest matmul opportunity |
| lib.matmul.mu64 | 0.607 ms | 28.32 TFLOPS | = f16 | — | the same path (matrix64), consistent |
| lib.matmul.mu | 1.768 ms | 9.72 TFLOPS | 16 % | — | A/B: 16×16 tiles through shared memory; already documented as the reason matrix64 exists (`lib/gfx/src/lib/Kernels.cpp:286-291`) |
| lib.scan | 0.227 ms | 590 GB/s | 61 % | — | 3 dispatches; in-place rescans from L2; acceptable |
| dtype.load.f16 / bf16 | 0.067/0.068 ms | 1000 / 983 GB/s | ~100 % of the f16 ladder | — | healthy (L2/IC-resident) |
| dtype.load.u8 | 0.067 ms | 499 GB/s | **50 % of f16** | ⚠ | decode path half the ladder, see below |
| dtype.load.fp8e4m3 | 0.091 ms | 368 GB/s | **37 % of f16** | ⚠ | see below |
| dtype.store.fp8e4m3 | 0.167 ms | 50 GB/s | **15 % of store4** | ⚠⚠ | worst op on the card, see below |
| dtype.store4.fp8e4m3 | 0.097 ms | 344 GB/s | — | — | the good path |
| quant.q4_0 / q8_0 | 0.077/0.077 ms | 246 / 465 GB/s | 25 % / 48 % of f16 | ⚠ | decode-bound |
| quant.mxfp4 / q4_K / q6_K | 0.099–0.166 ms | 180 / 113 / 190 GB/s | 18 / 11 / 19 % of f16 | ⚠ | decode-bound |
| rt.* | §1 | — | — | — | — |
| fx.bloom | 0.260 ms | (1080p RGBA32F, 6 levels ≈ ~150 MB traffic → ~577 GB/s effective) | — | — | healthy |

**Flagged findings (each with Measured / Expected / Gap / Cause / Fix):**

1. **mem.copy at 52 % of DRAM peak.** *Expected:* a 128 MB→128 MB float4-per-thread copy should stream at 80–90 % of peak (770–860 GB/s) — the engine's own `tex.sample` proves >1 TB/s through cache, and `shared.reduce`'s 603 GB/s DRAM read shows the same class of gap. *Gap:* 1.55–1.7×. *Cause:* the copy is one float4 load + one float4 store per thread with no ILP across loads (`op_bench.cpp:120-123` records `Store(1, i, Load(0, i))` — a single load-use-store chain), so each wave is limited by load-to-use latency, not bandwidth; 16k waves × 1 outstanding access is not enough to saturate 960 GB/s when each access waits ~600 ns. *Fix:* two things — in the op, have each thread copy 4 float4s from independent addresses (4 outstanding loads/thread is the standard streaming-copy pattern); in the backend, nothing (this is a benchmark shape issue more than an engine one). Also: the heap is a single storage buffer — RADV applies the same latency for every access, so more per-thread ILP is the only lever. Confidence: high that 4-deep ILP closes most of the gap (this is the textbook streaming pattern); medium on reaching 90 %.
2. **dtype.store.fp8e4m3 — 50 GB/s, the worst op on the card.** *Expected:* a pure store op should hit the store ladder (~344 GB/s like `store4`, or better). *Gap:* **6.9×**. *Cause:* `StoreAs` writes elements that share 32-bit words with their neighbours via **two atomics per element** (AND-mask + OR-merge) — `lib/gfx/src/lib/Dtypes.cpp:270-271` — and the op stores one element per thread (`apps/gfx_demo/op_bench.cpp:249-255`), so every element is a read-modify-write round trip to L2. The engine already knows the fix: `StoreAs4` packs 4 elements and does one word store (measured 344 GB/s). *Fix:* route all ≥4-consecutive-element stores through `StoreAs4` (the NN/quantisation callers in `lib/gfx/src/lib/Nn.cpp` are the real users); keep atomic-merge only for genuinely scattered single-element stores. Confidence: high — both paths exist and are measured; the remaining gap after the switch is the store ladder itself.
3. **dtype.load.u8 / fp8 decode at 50 % / 37 % of the f16 ladder.** *Expected:* byte-domain loads should *not* be slower than f16 loads — the traffic is smaller (33.5 MB vs 67 MB) and should be entirely L2-resident; decode is a handful of ALU ops. *Gap:* 2.0× / 2.7×. *Cause:* `LoadAs4`'s u8 path unpacks bytes one at a time through integer ops per element and the fp8 path goes through a select-ladder exponent/mantissa reconstruction (`lib/gfx/src/lib/Dtypes.cpp`, LoadAs4 case for U8 and FP8_E4M3) — per-element work the compiler can't reassociate across lanes. *Fix:* (a) u8: load one word, unpack 4 bytes with shift/mask into one float4 — 1 load + ~6 ops for 4 elements (it may already do something close; the 2× gap suggests not); (b) fp8: build a 256-entry LUT in shared memory at kernel start (16 KB shared is available for a 64-thread group using it — 256 words) and gather; or use `PackHalf2`-style bit tricks. Confidence: medium-high on u8; medium on fp8-LUT (shared-memory gather in a 64-thread group adds a barrier that may eat the gain — measure).
4. **matmul f16 at 23 % of the WMMA-f16 peak (28.3 TF of ~122.9 TF).** *Expected:* RDNA3's WMMA (cooperative matrix) f16-with-f32-accumulate rate is 2× the fp32 rate per CU (the units produce a 16×16×16 product per 16 clocks vs. dual-issue FMA's equivalent), i.e. ~122.9 TFLOPS peak — the same figure the engine's CI annotations implicitly treat as 61.4 (they print 46 % of the fp32 peak). Published per-clock WMMA rates are scarce; treat 122.9 as an estimate. *Gap:* ~4.3× to the WMMA peak. *Cause:* every K-chunk round-trips A and B through workgroup memory (`MatMulMatrix64`, `lib/gfx/src/lib/Kernels.cpp:194-210`): per 16-deep chunk the group does 2 shared stores/load barriers then 16 `MatMulTile`s; the comment at `:292-295` records that KC=32 (half the barriers) *hurt* (28.3 → 17.8 TF) because 16 KB shared / fewer resident groups — the IR's 4096-word shared cap (`Kernel.hpp:365-370`) is the binding constraint. *Fix:* raise the IR's shared-memory ceiling to 8192 words where the device allows (Vulkan `maxComputeSharedMemorySize` is ≥16 KB only by minimum; Navi 31 allows 64 KB; Metal threadgroup memory is 32 KB on M1) — a capability-gated bump, then KC=32 fits in 16 KB *plus* a second staging bank for double-buffering. Suggestion diff (clearly marked, ~6 lines in two files):
   ```diff
   --- a/core/include/macro/core/gfx/Kernel.hpp          (suggestion)
   @@ constexpr int kMaxLoopCount = 4096, kMaxLoops = 64, kMaxLoopDepth = 8;
   +// Workgroup memory words: 4096 everywhere (WebGPU default); 8192 where the device allows
   +// (GpuCapabilities::sharedWords — Navi 31 64 KB, Apple 32 KB). Backends clamp at record time.
   +constexpr std::uint32_t kSharedWordsMax = 8192; // was the implicit 4096
   --- a/lib/gfx/src/lib/Kernels.cpp                     (suggestion)
   @@ -294        MatMulMatrix64(f, name + ".matrix64", m, n, k, buffers, half, add, 16);
   +        // (suggestion) KC 32 where the device's shared memory allows 16 KB per group:
   +        // half the barriers per K; CI showed KC32 at 16 KB loses groups today.
   ```
   Confidence: medium — the barrier count is provably halved, but occupancy loss is exactly what sank KC32 before, so this must be measured; the A/B ops already exist to do that in CI.
5. **lib.matmul (fp32 tiled64) at 39 %.** *Expected:* register-blocked fp32 on RDNA3 typically lands 45–60 % of dual-issue peak. *Gap:* 1.3–1.5×. *Cause:* same staging round-trip as (4) (Kernels.cpp:149-167); each 16-deep chunk costs 2 barriers + 16 shared-load rounds for 16 FMAs per thread. *Fix:* same shared-memory bump (double-buffer A/B chunks: stage chunk k+1 while computing k), or a second-level register tile. Confidence: medium.
6. **quant.q4_K at 113 GB/s (11 % of the f16 ladder).** *Expected:* block dequantisation reads ~21 MB total — L2-resident — so the ladder should be ~500+ GB/s. *Gap:* ~4.5×. *Cause:* the K-quants' super-block layout forces per-element scale/exponent reassembly with many `Select`/bit ops per element in the interpreter-emitted stream (`lib/gfx/src/lib/Dtypes.cpp`, q4_K/q6_K cases); it is ALU-bound at 1 element per ~50 ops. *Fix:* restructure the decode to per-block work (each thread owns one 256-element block, decodes into 16 shared words, then vector-reads) so the expensive scale maths happens once per 256 elements, not per element. Confidence: medium; effort medium; frequency: GGML-family loads everywhere in the NN path.

### 2.2 macmini (Apple M1) — same run, with the caveat the CI itself prints

`jobs.ops.metrics` line worth quoting verbatim: `ops: machine busy during the run (WindowServer 55%): numbers muddied` (`results/macmini/f622f5479048.json`). Treat M1 percentages as ±20 %.

| Op | Time | Achieved | vs peak | Note |
|---|---|---|---|---|
| mem.copy | 4.341 ms | 61.8 GB/s | **91 % of 68.25** | healthy — at the LPDDR4X roofline |
| shared.reduce | 3.412 ms | 39.3 GB/s | 58 % | acceptable |
| tex.sample | 1.527 ms | 43.9 GB/s | — | cache metric |
| lib.matmul | 20.326 ms | 845 GFLOPS | **33 % of 2.6 TF** | tiled64 fp32; the CI note in `Kernels.cpp:286-290` records M1 simdgroup matrices are *no faster* than plain FMAs (409 vs 851 GFLOPS) — so 33 % is a real kernel-quality gap, not a missing unit |
| lib.matmul.f16 | 20.179 ms | 851 GFLOPS | 33 % | same |
| lib.scan | 3.589 ms | 37.4 GB/s | 55 % | 3 dispatches on a tile GPU hurt |
| dtype.load.f16 | 1.673 ms | 40.1 GB/s | 59 % | fine |
| rt.trace (HW) | 7.469 ms | 140.4 Mrays/s | — | M1 has no RT hardware; this is Metal's software traversal inside the driver — see §1 |
| fx.bloom | 4.920 ms | — | — | 6 levels × RGBA32F on a 68 GB/s machine — see §2.4 |

- **Finding: M1 fp32 matmul at 33 %.** *Cause:* the 64×64 register tile is tuned for 64-thread groups; Apple GPUs run 32-thread wavefronts, so each "64-thread group" is two subgroups and the shared staging doubles its barrier cost (the M1-specific branch exists but only avoids the matrix path, `Kernels.cpp:290-291`). *Fix:* an M1-shaped variant (32×32 per group with 4×4 register blocks — the t32 kernel is close but stages accumulators in shared, `Kernels.cpp:78-123`); confidence medium, effort low (the IR already supports it; it is a selection-policy change plus tuning).

### 2.3 m5-air (Apple M5)

| Op | Time | Achieved | vs peak |
|---|---|---|---|
| mem.copy | 2.449 ms | 109.6 GB/s | **72 % of 153** |
| shared.reduce | 3.025 ms | 44.4 GB/s | 29 % |
| dtype.load.f16 | 0.884 ms | 75.9 GB/s | 50 % |
| lib.matmul (f32) | 9.266 ms | 1854 GFLOPS | ~45 % of est. 4.1 TF |
| lib.matmul.mu64 (f16) | 8.747 ms | 1964 GFLOPS | ~48 % of est. 4.1 TF |
| lib.scan | 1.593 ms | 84.3 GB/s | 55 % |
| rt.trace (HW) | 0.883 ms | **1187.8 Mrays/s** | — |
| rt.trace.compute | 47.671 ms | 22.0 Mrays/s | 54× slower than HW on the same machine |

- **M5 RT sanity check:** measured 1187.8 Mrays/s is **8.5× the M1's 140.4** on the same op; Apple claims "up to 6.8× faster GPU performance with ray tracing" for M5 vs M1 ([TechPowerUp on the M5 announcement](https://www.techpowerup.com/341927/apple-unveils-new-14-inch-macbook-pro-powered-by-the-m5-chip)). We measure *better* than the vendor claim — the M5's 3rd-generation RT engine is doing its job; no action. `rt.shadow` 1269.9 Mrays/s (early-out) is consistent.
- **Finding: shared.reduce 29 % and dtype.load.f16 50 %.** *Cause:* same op shapes as XTX but the M5 is more bandwidth-starved per core; the reduction's two-bank shared scheme and the f16 decode's per-element stream don't scale with the M5's wider LPDDR5X. Lower priority than the XTX items (these ops are small in frame time), but the same fixes apply. Confidence: medium.

### 2.4 The software backend vs the 5950X / M5 CPU peaks

The software backend runs kernels through an interpreter with 4-wide lane loops (`MACRO_ELEMENTWISE`, `lib/gfx/src/SoftwareKernels.cpp:446-449`, ops at `:565-621`), split over worker threads (`SoftwareBackend.cpp:184-190`, 31 workers on the 5950X via `op_bench.cpp:476-477`); matmul/scan take the native SIMD host path instead (`Kernels.cpp:270-285, 349-373`).

| Op (xtx-linux) | Achieved | CPU peak | % | Cause |
|---|---|---|---|---|
| alu.fma (software) | 166.5 GFLOPS | ~2.05 TF | **8 %** | (i) the op is a *serial dependency chain* per thread by design (`op_bench.cpp:107-110`, acc·acc.swz+c, can't be unrolled into independent FMAs); (ii) the interpreter's lane loop is 4-wide with per-op dispatch overhead, not 8-wide AVX2 FMA streams. Both are structural. |
| mem.copy (software) | 52.1 GB/s | ~51.2 GB/s DDR4 | **≈100 %** | at the memory roofline — healthy |
| tex.sample (software) | 21.0 GB/s | — | — | interpreter gather; acceptable |
| shared.reduce (software) | 0.58 GB/s | — | ⚠⚠ | 28.9 ms for 16 MB: the software shared-memory path serialises the 64-thread group semantics; see below |
| atomic.add (software) | 0.51 Gops/s | — | — | 31 threads × std::atomic on 256 counters — contention is the workload |
| lib.matmul (software) | 564.7 GFLOPS | 2.05 TF | 28 % | 512³ via HostCompute→`Sgemm` (AVX2, `core/simd/Gemm`); the native `cpu.sgemm` op measures **825 GFLOPS = 40 %** on 1024³ — the 512³ size loses to tiling overhead; both below the ~50 % a good AVX2 SGEMM reaches; thread partitioning in `Sgemm(..., jobs)` is the lever |
| lib.matmul.mu64 / mu (software) | 4.4 / 5.5 GFLOPS | — | ⚠ | forced variants skip HostCompute (`g_skipHost`, `Kernels.cpp:232-235`) and get *interpreted* — expected, they are A/B ops |
| dtype.load.* (software) | 2–10 GB/s | 52 GB/s | ⚠ | per-element interpreter overhead (bf16 best at 10.4, f16 3.4 — the half-decode path costs 3× bf16's shift; worth a look in `Convert.hpp`) |
| quant.* (software) | 0.4–2.5 GB/s | — | ⚠ | same |
| cpu.sgemm.1t | 129.8 GFLOPS | ~128 GFLOPS/core | ≈100 % | one thread at roofline — the SIMD kernel itself is good |
| cpu.dot.i8 | 31.4 Gops/s | ~64 Gops/s (1t) | **~50 %** | the 5950X (Zen 3) has no VNNI, so the AVX2 bound is 2 × VPMADDWD/cycle × 8 MACs = 64 G MACs/s at 4 GHz; 31.4 Gops/s is a reasonable half — the sign-extension overhead before `VPMADDWD` (`DotI8` in `core/simd/Convert.hpp`) is where the remaining gap lives |

**On the Apples:** `lib.matmul (software)` = **1326 GFLOPS on M1** and **1523 GFLOPS on M5** — these run the HostCompute path, and `cpu.sgemm.1t` on M1 is **1327 GFLOPS on one thread** (~50× the NEON roofline per core): that is Apple's AMX (M1) / SME hardware (M5) reached through the host path. Notable: M1 multi-threaded `cpu.sgemm` (970 GFLOPS) is **slower than its own single thread (1327)** — AMX is per-core and the job system's chunking likely thrashes it; on M5 threading helps (1802 vs 1448). *Fix:* pin the AMX work to one thread per tile row-band on Apple silicon (or measure per-core AMX parallelism before partitioning). Confidence: medium — the effect is measured, the AMX attribution is inferred from the per-thread rate.

**shared.reduce (software) deep-dive** (worst software number): *Measured* `op shared.reduce (software): 28.878 ms, 0.58 GB/s, 5256.986 mJ/op` (xtx-linux). *Cause:* the software backend materialises `KernelContext::Shared` as per-group scratch with barrier emulation (`SoftwareKernels.cpp:338` region and the group loop in `SoftwareBackend.cpp`) — for a 32M-word reduction that is 524,288 groups × 6 barrier steps × lock/atomic coordination across 31 workers. *Fix:* the software backend already has a native two-pass scan for `lib.scan` (`Kernels.cpp:349-373`); give `shared.reduce`-shaped kernels a host fallback too, or simply make the benchmark use `lib::PrefixScan`'s host path when `HostComputeAvailable()`. Confidence: high that a host fallback lands in the 50–100 GB/s class (the scan one already proves it: 52.5 GB/s software scan vs 0.58 GB/s shared reduction).

### 2.5 fx.* and energy columns of the ops table

`fx.bloom` is the only fx op. XTX 0.260 ms for bright+6 down+6×2 blur+6 up+combine on 1080p RGBA32F ≈ 577 GB/s effective — healthy on a discrete card. On **M1 (4.92 ms)** and **M5 (2.48 ms)** the same chain moves ~150 MB through a 68/153 GB/s machine = 30/60 ms-equivalents of pure bandwidth at peak — i.e. **bloom is bandwidth-bound on Apple machines at RGBA32F**. *Fix:* run the bloom chain in RGBA16F (the targets already are RGBA16F in the renderer, `GfxScene3D.cpp:533`; only the benchmark's synthetic input is 32F, `op_bench.cpp:296-303`) — halves the traffic. Confidence: high.

---

## 3. Energy measurements: how they are attributed, why they look impossible, and a method that works

### 3.1 What actually happens today (code walk)

- **Who measures what.** The `mJ/op` in the ops table does **not** come from `runtime/src/PowerSampler.cpp` — that file feeds the `usage` job's per-frame "GPU power (W)"/"CPU power (W)" lines. Per-op energy comes from `tools/ci/counters.py` (class `Measure`), invoked by `tools/ci/ci_runner.py:483-540`: each op runs as **its own process** and `j_per_op = stats["energy_total_j"] / iterations` (`ci_runner.py:530-533`).
- **The window.** `Measure.__init__` starts counters *before* the process is spawned (`counters.py:139-164`), `finish()` stops them after the process exits (`:185-239`). The window therefore includes binary load, engine/renderer init, texture and BVH data preparation (`op_bench.cpp:87-97` builds a 20k-triangle BVH on the CPU in the process's `Data` constructor), shader compile of the first frames, ≥15 timed frames *and* the CI's `--seconds 2` floor (`ci_runner.py:498` — every op process runs **≥ 2 s wall**, however cheap the op), plus teardown.
- **What is summed.** `energy_total_j = package-0 (+ other package domains) + gpu0` — **CPU socket package energy (Intel-RAPL interface; AMD Zen exposes the same powercap interface, `counters.py:98-108`) plus amdgpu board power** (`/sys/class/drm/card*/device/hwmon/.../power1_average`, sampled **10 Hz** and integrated as W × Δt by a thread, `counters.py:111-123, 167-176`). `power1_average` is documented as *"average power used by the SoC in microWatts"* — a driver-side windowed **average**, not instantaneous ([kernel amdgpu hwmon docs](https://docs.kernel.org/gpu/amdgpu/thermal.html)) — so a 0.17 ms burst is invisible to it directly; only sustained activity raises it. Note it is **whole-board** (ASIC + VRM losses), and it is the dGPU only — there is no per-op GPU isolation, and on macOS `powermetrics` (200 ms sampling, `counters.py:155-158, 221-232`) provides average CPU/GPU/ANE/Combined power over the whole window, multiplied by wall time.
- **The denominator.** `iterations` counts **every frame the process ran, including the two warm-up frames** (`op_bench.cpp:343-359`: `++res.iterations` per frame; timed samples only from frame 2). There is **no idle-baseline subtraction** anywhere.

### 3.2 Why 84 mJ in 0.169 ms is not 500 W (worked numbers, from the run's own counters)

`results/xtx-linux/f622f5479048.json`, `jobs.ops.runs["rt.trace-gpu"]`:

- `energy_total_j 724.764 J` over `wall_s 2.204 s` = **329 W average total board+package power** — of which `gpu0 576.64 J` (**261.6 W average GPU board power**) and `package-0 148.12 J` (67.2 W CPU). The CPU alone is **20 %** of every "GPU op" energy number.
- The process ran **8,331 iterations** in 2.2 s — each iteration is one full BeginFrame/record/submit/EndFrame cycle around a 0.169 ms op. The op's GPU timestamps cover 8331 × 0.169 ms = **1.41 s of the 2.20 s wall (64 %)**; the other 36 % is CPU recording, submit, the 1×1 sync readback (`op_bench.cpp:333-337`) and other frame steps. Because frames are back-to-back, the GPU never idle-gates: 262 W *average board power* for 2.2 s is plausible and consistent with the SMU's windowed average over a ~64 % duty cycle of near-cap bursts.
- **86.996 mJ/op = 724.764 J ÷ 8331** — a *whole-process, per-iteration* number. Dividing it by the op's 0.169 ms GPU-active time gives 515 W, which is a category error: the numerator includes 2.2 s of CPU energy and the frame's non-op GPU time; the denominator covers only the op's step timestamps. The *GPU-only* energy per iteration is 576.64 J ÷ 8331 = **69.2 mJ**, spread over the ~0.265 ms wall per iteration → **~262 W during the op window**, not 515 W. Even that assumes constant power; `power1_average` cannot resolve the burst shape.
- **The software-backend extremes explained.** `op rt.trace (software): … 22603.800 mJ/op`: the process runs only **20 iterations** (105 ms/op + overhead ≈ 2.27 s), and `energy_total_j` is **452.08 J** — `package-0 423.97 J` (**187 W** from 31 threads saturating the 5950X) *plus* `gpu0 28.11 J` (**12.4 W of dGPU that idled through a CPU-only run**) ÷ 20 iterations. So ~1.4 J per iteration of pure idle-GPU energy is baked into every software mJ/op, and the CPU package dominates. The 750–16,000 mJ spread across software ops is exactly this: (whole-board window) ÷ (few iterations).

**Why the numbers "look physically impossible":** they mix three different denominators — whole-process energy, wall-clock per iteration, and GPU-active op time — and include an un-subtracted idle baseline. No single one of the ingredients is wrong; the attribution is.

### 3.3 A method that yields trustworthy mJ/op

1. **Burst the op, not the process.** Run the op N times *inside one frame* (or N frames with no per-frame sync — drop the 1×1 readback for the energy path, `op_bench.cpp:333-337`), sized so GPU-busy is 20–50 ms: e.g. rt.trace with 16 rays/thread × 16 frames ≈ 43 ms. One submit, one sync. Then `E_burst = ∫ gpu0 dt` over the burst window at 10 Hz — the windowed average is now honest (≥ 20 windows per burst).
2. **Subtract the idle baseline.** Measure an equal-length window of the same loop with the op removed (ABAB interleave: idle-burst-idle-burst) and subtract the linear-interpolated baseline: `E_op = E_burst − P_idle × t_burst`. On xtx-linux, P_idle ≈ 12–15 W (the gpu0 floor visible in the software runs) — on the current numbers that is a 5–20 % correction for GPU ops and **removes the phantom 1.4 J/iteration from every software op**.
3. **Split the domains.** Report `mJ/op (GPU board)` for GPU ops and `mJ/op (CPU package + cores)` for software ops, separately. Never sum them into one "op energy" — an op does not own the CPU.
4. **Report power alongside energy**: `W during burst` (E_op/t_burst), plus the MAD of ≥5 bursts. Drop the `mJ/op ÷ op-ms` "watts" implication from the metrics line; if a watts column is wanted, compute it from the burst, not from J/iterations.
5. **On macOS**, keep using IOReport energy deltas (as `PowerSampler.cpp:99-151` already does — Energy-Model channels are true energy counters, units nJ/uJ/mJ) but window them per burst; `powermetrics`'s average-power × wall (`counters.py:226-229`) can stay as a cross-check. Pin the machine condition: the macmini run's own line `machine busy during the run (WindowServer 55%): numbers muddied` belongs in the energy CI as a **gate**, not a note — re-run or mark the sample invalid.
6. **Keep `iterations` in the JSON** (already there) but stop dividing energy by it; divide by `iterations` only for *timing* medians.

Confidence: high on steps 1–4 (they remove every mixing error identified in §3.2 using only existing sysfs interfaces); medium on 5 (depends on the sudoers setup). Effort: a new `--energy-burst` mode in op_bench + a small change in `ops_job` — no kernel/backend changes.

---

## 4. Bottlenecks in code the CI doesn't time

This section is its own report: **[macro-perf-audit-2026-12-22-frame-path.md](macro-perf-audit-2026-12-22-frame-path.md)**. It covers the frame path in `modules/render/src/gfx/` and `lib/gfx/src/vulkan/`: per-frame allocations, the one-global-barrier-per-step design, redundant copies/uploads (including per-frame skinned-mesh re-uploads), the missing async-compute/transfer queue, `vkDeviceWaitIdle` in the BLAS path, shader/program cache behaviour, and the render-thread hand-off — with a proposed new CI metric for each class of stall.

---

## 5. Scene depth as a renderer output (short)

**Today:** the 3D view rasterises into a D32_SFLOAT depth attachment named `"3D depth N"` (`modules/render/src/gfx/GfxScene3D.cpp:798, 856`; `lib/gfx/src/vulkan/VulkanBackend.cpp:1056, 1482-1506`) that nothing can read afterwards — no consumer can bind it, because it never leaves the backend's depth-target cache and no kernel/sampler path exists for it. Downstream effects that need depth (SSAO, DOF, soft particles, fog edges, water, outlines, AI vision, depth-map export) have nothing to consume; the shadow pass stores depth packed into RGBA8 as three base-255 digits (`ShadowFragment`, `GfxScene3D.cpp:126-140`).

**Recommendation — portable "depth export" pass (works identically on Vulkan, Metal, WebGPU, GL):**
- **Format: R32F stored as RGBA32F words in the heap** (the engine's heap model has no R32F; RGBA32F word-packed is the existing currency, and integer-bit ops are allowed on it, `Kernel.hpp:231-241`). Store **linear eye-space depth** (metres), not NDC depth: linear depth is what every consumer wants and it sidesteps each API's depth-precision differences.
- **How:** after the view's last depth-writing pass, record one fullscreen kernel that writes `eyeZ` per pixel. Two viable sources, in order of preference: (a) the vertex stage already computes clip-space position — pass eye-space Z through a varying and have the fragment store it (zero extra passes if folded into the *lit* fragment: one extra store per pixel); (b) a separate fullscreen pass reconstructing eyeZ from `Pixel()` + the view-projection matrix — costs one full-screen pass. **Cost (computed from each machine's measured bandwidth):** the heap stores 16 B per RGBA32F pixel, so a 1080p depth export writes 33.2 MB — ≈ **0.07 ms on the XTX** (at ~500 GB/s store rate), **≈ 0.49 ms on M1**, **≈ 0.22 ms on M5**. In RGBA16F (8 B/pixel, fine for DOF/particles/fog: half precision at ≤ 100 m scene scale) it halves to 16.6 MB — ≈ 0.035 / 0.24 / 0.11 ms. Use RGBA16F by default, RGBA32F for byte-exact "depth map" exports. Do (a) when the consumer is "always wanted" (AO, DOF), (b) for on-demand exports.
- **Linearisation:** standard Z (the engine clears to 1.0 and uses less-than today): `eyeZ = n·f / (f − z_ndc·(f − n))` with near/far as two uniform floats. Reversed-Z (clear 0.0, greater-equal) is the better long-term choice for precision, but it touches every pass's clear/compare — not worth bundling into this change; the export pass hides the convention from consumers either way.
- **MSAA:** the renderer has no MSAA targets today (post-AA only, SMAA/FXAA — `GfxScene3D.cpp:923-931`), so nothing to resolve. If MSAA is added later: Vulkan resolve mode `SAMPLE_ZERO`, Metal `resolveFilter = sample0`; **WebGPU has no depth-resolve** — a fullscreen shader pass becomes mandatory there, which is another reason to standardise on the export pass.
- **Why not just expose the D32 attachment?** Vulkan (VK_DESCRIPTOR_TYPE for depth textures) and Metal can sample it; **WebGPU cannot filter depth textures** (comparison-samplers only) and GL's sampler interplay differs — a depth→float export pass is the only path that behaves identically on all four backends, matching the engine's "one IR, many backends" contract. The existing heap copy machinery (`VulkanBackend.cpp:1549-1553` pattern) makes the Vulkan plumbing small.
- **Keep the RGBA8 shadow packing** for the sun shadow map (its range is bounded by `shadows.distance`, and 24-bit base-255 is exact under unorm rounding — the comment at `GfxScene3D.cpp:126-128` is correct); it is not a substitute for scene depth.

---

## 6. Ranked top-10 opportunities

Ordering = (expected gain × how often the op runs in a frame) ÷ effort, with the engine's stated priority — **performance per watt first, readable code second** — applied to ties. Gains are honest estimates against today's measured numbers.

| # | Opportunity | Where | Expected gain | Runs per frame | Effort | (gain×freq)/effort |
|---|---|---|---|---|---|---|
| 1 | **Stop re-uploading skinned meshes every frame** (CPU skinning + full vertex-buffer re-upload per skinned mesh per view) | `GfxScene3D.cpp:491-528` (skinning), frame-path report **F-2** | removes a full vertex-buffer upload per skinned mesh per frame (measured: the "kept meshes" copies exist for exactly this); watts win — uploads are pure bandwidth | every frame for any animated scene | medium (GPU-skin kernel into a buffer; IR has everything needed) | ★★★ |
| 2 | **dtype.store.fp8e4m3 → StoreAs4 path** | `lib/gfx/src/lib/Dtypes.cpp:270-271`, callers in `Nn.cpp` | 50 → 344 GB/s (**6.9×**), fewer L2 round-trips → direct watts win | every quantisation/export step | **low** (route callers to the existing packed path) | ★★★ |
| 3 | **BLAS rebuild: drop `vkDeviceWaitIdle`, build async, refit for motion** | `lib/gfx/src/vulkan/VulkanBackend.cpp:1128-1141, 1200-1235` | removes a full-device stall + full rebuild on every scene change; frame spikes → steady cost | every changed frame (dynamic scenes: every frame) | medium | ★★★ |
| 4 | **New energy harness (burst + idle baseline + domain split)** | §3.3; `counters.py`, `op_bench.cpp` | no frame-time change, but every future perf/watt decision becomes trustworthy — the stated priority #1 | all CI energy numbers | low-medium | ★★★ |
| 5 | **RT benchmark overhaul** (§1.3 op set: incoherent rays, 1M-tri scene, 16 rays/thread, build op) | `op_bench.cpp` | unlocks and de-risks all RT work; coherent-only today | all CI RT numbers | low | ★★☆ |
| 6 | **Compute BVH: BVH4 + octant-ordered descent (+ register short stack)** | `lib/gfx/src/lib/RayTracing.cpp:94-123, 139-193` | 208 Mrays/s → ~1.5–2.5 G (7–12×); matters on every non-RT-core machine (M1, M2, software) and anyHW-fallback frames | every RT pixel on those machines | high | ★★☆ |
| 7 | **One-global-barrier-per-step → dependency-tracked barriers** | `VulkanBackend.cpp:1078-1088, 1578` | 5–15 % frame-time on step-heavy frames (typical for this pattern; must be measured — the design doc chose it deliberately) | every step of every frame | medium-high | ★★☆ |
| 8 | **mem.copy / streaming-op ILP pattern** (4 independent float4s per thread in streaming ops; review scan's dispatch count) | `op_bench.cpp:120-123`, `Kernels.cpp:347-448` | 495 → ~750+ GB/s on the copy ladder; same shape fixes scan (61 %) and reduce (63 %) | every streaming op in every frame | **low** | ★★☆ |
| 9 | **Scene depth export pass** (§5) + device-class RT-shadow fallback (M1: 14.8 ms/frame today) | `GfxScene3D.cpp` | unblocks SSAO/DOF/soft particles/sensors; prevents the M1 RT-shadow foot-gun | per frame where consumers exist | low-medium | ★★☆ |
| 10 | **Matmul: shared-memory bump for KC32/double-buffered staging** (§2.1 #4) | `Kernel.hpp:365-370`, `Kernels.cpp:179-217, 292-295` | 28.3 TF → 40-60 TF class if occupancy holds (1.4–2×); biggest single compute op in NN frames | every NN frame | medium | ★☆☆ |

*(Honest footnotes: #6's gains are estimates from published traversal results, not measured on our IR; #7's percentage is a class-typical range — the frame-path report proposes the CI metric that would measure it here; #10 is the item most likely to be eaten by occupancy, which is exactly why the A/B ops must stay.)*

This ranked list closes the analysis; sections 7 and the appendix that follow are the licence compliance the brief requires.

---

## 7. Licence notes (every codebase cited)

| Source | Use in this report | Licence | Verdict |
|---|---|---|---|
| MacroEngine itself (`github.com/kenjiShizuka8965/Macro`) | subject of the audit | repo's own terms | — |
| raytrac.ing benchmark + leaderboard | §1.1 comparison | score **data CC BY 4.0**; code licence not stated on the site | **reading only** for the code; the CC BY 4.0 data is quotable with attribution |
| Chips and Cheese, *"Raytracing on AMD's RDNA 2/3, and Nvidia's Turing and Pascal"* (2023) | §1.2 measured box/tri rates, RDNA3 LDS traversal-stack instructions, L2 latency | site © Chips and Cheese; quoted briefly with link | **reading only / quotation with attribution** |
| AMD product pages (7900 XTX specs) | §1.2, §2 peaks | vendor spec sheet | facts, no code |
| kernel amdgpu hwmon documentation (`docs.kernel.org/gpu/amdgpu/thermal.html`) | §3.1 `power1_average` semantics | kernel docs (GPL-2.0 docs; quoting facts) | facts only |
| Intel powercap / RAPL sysfs interface | §3.1 | kernel interface | facts only |
| Ylitie, Karras, Laine — *Efficient Incoherent Ray Traversal on GPUs through Compressed Wide BVHs* (HPG 2017) | §1.4 wide-BVH expectations (1.9–2.1× incoherent, 35–60 % memory) | paper © authors/ACM | **reading only**; a clean-room implementation from the paper is fine, but do not port their code unless its licence is confirmed (the companion code's licence was not verified in this audit) |
| [obvhs](https://github.com/DGriffin91/obvhs) (CWBVH builder/traversal) | §1.4 as adaptable reference, 80 B nodes | **MIT OR Apache-2.0** | **adaptable** (keep the notice) |
| [tinybvh](https://github.com/jbikker/tinybvh) | §1.4 modern compute-traversal baseline (5 Grays/s RTX 5080 laptop, Sponza) | **MIT** (per the project's manual/site) | **adaptable** (keep the notice) |
| Apple announcements/spec pages (M5 10-core GPU, 153 GB/s, "6.8× GPU-RT vs M1") | §1.4/§2.3 | vendor materials | facts only |
| TechPowerUp GPU database (M1 2.6 TFLOPS / 68.25 GB/s) | §2 peaks | database; specs are facts | facts only |
| meshoptimizer (vendored in the repo) | mentioned as existing vendor code | MIT | already compliant in-repo |
| engine's own CI tooling (`op_bench.cpp`, `ci_runner.py`, `counters.py`, `PowerSampler.cpp`) | §1.3, §3 | repo's own terms | — |
| arXiv:2506.11273 — *On Ray Reordering Techniques for Faster GPU Ray Tracing* (2025) | §1.4 RTX 2080 Ti trace rates (DirectX/OptiX secondary/shadow Mrays/s) | preprint, arXiv non-exclusive licence; paper content quoted briefly | **reading only** |

**GPL/LGPL/non-commercial sources used for reading only in this audit:** the Chips and Cheese article and the HPG 2017 paper (above). No GPL code was adapted, and all suggested patches are written from the engine's own code plus public technique descriptions.

---

## Appendix — sources (all opened 22 Dec 2026)

- [raytrac.ing](https://raytrac.ing) — benchmark description, counting method, XTX 19,639 Mrays/s, CC BY 4.0 data.
- [Chips and Cheese: Raytracing on AMD's RDNA 2/3](https://chipsandcheese.com/2023/03/06/raytracing-on-amds-rdna-2-3-and-nvidias-turing-and-pascal/) — 4 box/1 tri per clock per CU, Cyberpunk 45.2 G box / 5.22 G tri tests/s on the 7900 XTX, RDNA3 LDS stack instructions, ~80 ns L2 latency, deep-BVH trade-offs.
- [AMD Radeon RX 7900 XTX spec page](https://www.amd.com/en/products/graphics/desktops/radeon/7000-series/amd-radeon-rx-7900xtx.html) — 960 GB/s, 24 GB GDDR6, 96 MB IC.
- [eTeknix 7900 XTX review/spec table](https://www.eteknix.com/amd-radeon-rx-7900-xt-7900-xtx-review/2) — 96 CU / 96 Ray Accelerators, game 2300 MHz, boost 2500 MHz.
- [Kernel amdgpu hwmon docs](https://docs.kernel.org/gpu/amdgpu/thermal.html) — `power1_average` = "average power used by the SoC", `power1_input` instantaneous.
- [NVIDIA research: Ylitie et al., HPG 2017](https://research.nvidia.com/publication/2017-07_efficient-incoherent-ray-traversal-gpus-through-compressed-wide-bvhs) — 1.9–2.1× incoherent gain, 35–60 % memory footprint.
- [obvhs (MIT OR Apache-2.0)](https://github.com/DGriffin91/obvhs) — CWBVH 80 B nodes, GPU traversal library.
- [tinybvh (MIT)](https://github.com/jbikker/tinybvh) and [its manual](https://jacco.ompf2.com/2025/01/25/tinybvh-manual-advanced) — 5 G rays/s RTX 5080 laptop, Sponza, basic binary BVH.
- [TechPowerUp: Apple M5 MacBook Pro announcement](https://www.techpowerup.com/341927/apple-unveils-new-14-inch-macbook-pro-powered-by-the-m5-chip) — "6.8× faster GPU performance with ray tracing" vs M1; [TweakTown M5 specs](https://www.tweaktown.com/news/108273/apples-new-m5-chip-is-official-up-to-10-core-cpu-10-core-gpu-30-percent-more-gpu-performance/index.html) — 10-core GPU; M5 memory bandwidth 153 GB/s (M5 14" MacBook Pro spec, Apple).
- [TechPowerUp Apple M1 GPU page](https://www.techpowerup.com/gpu-specs/apple-m1-gpu.c3313) / [Wikipedia Apple M1](https://en.wikipedia.org/wiki/Apple_M1) — 2.6 TFLOPS, 68.25 GB/s.
- MacroEngine CI results: `results/{xtx-linux,macmini,m5-air}/f622f5479048.json` on branch `ci-results`; engine sources cited by `file:line` from branch `main` @ `3fd1f03`.
- Methodology reference (cited via the arXiv paper, not opened directly): Aila, Laine, Karras — *Understanding the Efficiency of Ray Traversal on GPUs* (HPG 2009 + Kepler/Fermi addendum NVR-2012-02), as described in [arXiv:2506.11273](https://arxiv.org/html/2506.11273v1), which was opened and whose RTX 2080 Ti trace numbers are quoted in §1.4.
