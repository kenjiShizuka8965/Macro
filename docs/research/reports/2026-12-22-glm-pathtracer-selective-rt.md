# Baking path tracer + cheaper selective real-time RT — research and design note

*For the Macro engine (kernel-graph IR, hardware ray queries on Vulkan/Metal + stackless compute walker). Research only — no engine code. All timing numbers below are derived arithmetically from the engine's own measurements in the brief (7900 XTX: 6.2 G coherent rays/s hardware, 0.21 G compute; Apple M5: 1.19 G, M1: 0.14 G); assumptions are stated where they are used. "4 MB of lightmap texels" is interpreted as ≈4.2 M texels.*

---

## A. The baking path tracer

### A.1 Core estimator

Unidirectional path tracing with next-event estimation (NEE) and multiple importance sampling (MIS), per texel (or probe), `spp` samples. For a path vertex `x` with throughput `β`, the direct-light term for one NEE sample of light `l` with area pdf `p_a` is:

```
L_nee = β · f_r(x, ω_o, ω_l) · G(x ↔ x_l) · V(x, x_l) · Le(x_l) / (p_a · p_pick(l))
G = |cos θ_x| · |cos θ_l| / ‖x − x_l‖²
```

and the BSDF-sampled contribution when a continuation ray hits a light is MIS-weighted against the light pdf measured at the hit point, with the power heuristic:

```
w = p_a² / (p_a² + p_b²)      (β = 2; p_a = light-sampling pdf, p_b = BSDF pdf)
```

Per-sample pseudo-code (fits Macro IR directly — no recursion, one explicit loop):

```
seed = hash32(texelID, s, jobSalt)          // Philox4x32-10 counter RNG (Random123, BSD-3)
L = 0; beta = 1; prevBsdfPdf = 0; bounce = 0
ray = cosineHemisphere(texelPos, faceNormal, rand2(seed))
loop:                                       // LoopWhile, maxBounces ≤ 16 << 4096 cap
    hit = trace(ray, tMax = INF)            // RtTrace
    if !hit: L += beta * skyEval(ray.d); break
    if emissive(hit.mat):
        w = (prevBsdfPdf > 0) ? mis(prevBsdfPdf, pdfLightAt(hit)) : 1
        L += beta * Le(hit) * w
    if bounce == maxBounces: break
    // NEE: one alias-table light pick + shadow ray (+ separate sun NEE with MIS)
    l   = aliasPick(lightTable, rand(seed));  p_pick = table.pdf(l)
    x_l = sampleLightSurface(l, rand2(seed))
    dir = x_l - hit.p
    f   = evalBSDF(hit.mat, hit.n, -ray.d, normalize(dir))
    if anyHit(hit.p + eps*hit.n, x_l):      // shadow / any-hit ray
        L += beta * f * G(hit, x_l) * Le(l) / (pdfArea(l) * p_pick)
    // BSDF continuation (VNDF-sampled GGX, sheen, clearcoat, transmission)
    (wi, pdfB, f2) = sampleBSDF(hit.mat, hit.n, -ray.d, rand3(seed))
    beta *= f2 * absDot(hit.n, wi) / pdfB;  prevBsdfPdf = pdfB
    if bounce >= 2:                         // Russian roulette
        q = clamp(max3(beta), 0.05, 0.95)
        if rand(seed) > q: break
        beta /= q
    ray = (hit.p + eps * hit.n, wi); bounce++
accumulateInto(texelID, L)                  // fixed-point integer accumulator, §A.8
```

Sky: one env map sampled by BSDF rays (no NEE); the sun is a small cone — sample it as a separate directional NEE light with solid-angle pdf and MIS against BSDF hits, otherwise sun specular/noise stays visible.

### A.2 Materials (glTF PBR)

Metallic-roughness GGX: `D = α² / (π((n·h)²(α²−1)+1)²)` with `α = roughness²` (Walter et al. 2007), Smith height-correlated visibility, Schlick Fresnel with `F0 = mix(0.04, baseColor, metallic)`. Sample the VNDF (visible-normal) form, which reduces fireflies at grazing angles. Sheen (KHR_materials_sheen), clearcoat (KHR_materials_clearcoat — a second GGX lobe with fixed IOR 1.5) and transmission (KHR_materials_transmission, specular BTDF, IOR 1.5, thin-wall or volume) are all closed-form lobes; transmission turns the continuation ray into a refraction ray, which the loop handles with one flag in the hit payload. The formulas to implement are exactly the ones in the glTF spec and its sample viewer, which is why we cite both below. Everything inlines into Macro IR (no function calls needed — the compiler inlines anyway).

### A.3 Sampling many lights

- **Alias tables** (O(n) build, O(1) sample): build once per scene on the CPU: `P[i] = p_i·n`, `alias[i] = j`; sample = `i = floor(u·n)`, return `rand() < P[i] ? i : alias[i]` (classic reference: Keith Schwarz's "Darts, Dice, and Coins"). Store per-light emission gain (e.g. ×(1−transmission)) for correct `p_pick`. Best default for bake v1: a scene has a sun, a sky and ≤ a few hundred emissive materials.
- **Light BVH**: worth it when emissive triangles number in the thousands. Use the adaptive-tree-splitting variant (Conty Estévez & Kulla 2017): traverse a BVH over lights, each node stores an importance cone `S = Le·|cosθ|·G`; at leaves either accept the leaf's pdf or split and recurse on children (loop + explicit stack). **IR fit note:** the traversal stack must live in registers (fixed depth, ~16 entries of `uint2`) or in a storage buffer, because workgroup memory is not allowed inside LoopWhile. Build the light BVH on CPU per frame batch; for bakes it is static, so build once.

### A.4 Wavefront vs megakernel on the Macro IR

| | Megakernel | Wavefront (kernel graph) |
|---|---|---|
| Shape | 1 dispatch; LoopWhile carries: `β` (float4), `L` (float4), RNG (uint4), hit pos/normal (float4), bounce counter — all fit the float4 carry model | 4–6 dispatches: generate → trace+shade → shadow → accumulate; ray queues (≈96 B/ray) in storage buffers, appended with `atomicAdd` |
| Divergence | all lobes/lights inline → register pressure, warp serialization | each queue kernel specialized; good on diverse materials |
| Memory traffic | state in registers | +1 queue write+read per bounce (≈200 B/ray) |
| Dispatch overhead | none | ~0.05–0.2 ms per extra pass at 1080p; irrelevant for bakes |
| Tile GPUs (Apple) | preferred: hardware ray queries inline, state stays in registers, no global round-trips | queue traffic is pure global memory; loses tile locality |

Laine, Karras & Aila (2013) showed megakernels losing several-fold in throughput once shading diversity is high (diverse BSDF lobes, many light types), because every warp executes the worst-case register footprint. Recommendations:

- **Bake (7900 XTX class): wavefront.** Texel jobs are large and materials/lights diverse; queues can additionally be sorted by direction bin (sorting kernels are outside LoopWhile, so workgroup memory is allowed there) to help the walker's cache hit rate.
- **Bake (M1/M5): megakernel.** Inline hardware queries + register-resident state; avoid queue round-trips.
- **Real-time: megakernel** (1–2 bounces max, bounded state), with the compacted-list path of §B.6.

Both formulations are expressible in the IR as-is; the LoopWhile 4096-iteration cap is far above any bounce count. Without subgroup ops, wavefront cannot do intra-warp queue compaction — global atomic append is the only compaction primitive, which is fine (see §B.6: ≈17 µs at 1080p).

### A.5 Lightmap pipeline

1. **Chart UVs — xatlas (MIT).** Deterministic, single-threaded C; run offline per scene; pack charts into 1024² pages with ≥4 texel gutter.
2. **Texel-to-world rasterization.** Conservative rasterization of each chart triangle into lightmap UV space. For every covered texel compute the world position with the *position-only* trick: build a proxy triangle `(u_i, v_i, 0)`, shoot a ray from the texel centre in UV space, intersect it with the real triangle's plane → exact world position even where UVs distort (no linear interpolation error). Write a "UV-GBuffer": world position, face normal, smooth normal, albedo — this is the approach used by GPU bakers such as Bakery (Mr F's write-up) and it also makes later re-bakes cheap (tracers only read the UV-GBuffer).
3. **Seams and dilation.** Bake per chart independently; then dilate: nearest-valid-texel fill (jump-flood) constrained to texels whose face normal matches (± dot 0.5) so lighting does not bleed across geometric seams. Gutter size must cover the mip chain: ~2^mipLevels texels (4–8 texels for 3 mips) — shrink-gutter per mip, or store per-chart mip-relative valid masks.
4. **Directional formats.**
   - *Ambient + dominant direction:* `L(n) ≈ A + B·max(0, dot(n, d))`, `d` oct-encoded. Cheapest (1 B/texel in BC6H), visibly flat for directional indirect.
   - *SH L1 (recommended):* `L(n) ≈ SH0 + SH1 · n` (4 RGB coefficients = 12 floats) captures the cosine-lobe indirect field, works with normal maps (bake in world space, evaluate with the interpolated world normal), and is what Frostbite shipped for FIFA/Battlefront (GDC 2018) together with a lightmap-packing scheme.
5. **Storage/compression.** Raw f16 SH-L1 = 24 B/texel (25 MB per 1024² page). Ship packed: 12 coefficients → 12 BC4 blocks = **6 B/texel** with per-page min/max rescale (SH coefficients go negative), or BC6H for ambient+dominant at 1 B/texel. Decode cost is a few ALU ops per texel — nothing. For 4.2 M texels: ~25 MB unpacked, ~6 MB BC4.

### A.6 Probes: SH L2 vs DDGI-style octahedral

- **SH L2** (9 RGB coefficients = 27×f16 = 54 B/probe): trivial runtime cost, smooth, bakes with the same tracer; no occlusion information → light leaks through thin walls and prefiltered blur.
- **DDGI** (Majercik et al. 2019, JCGT): per-probe octahedral irradiance map (8×8) + depth/visibility map (16×16) ≈ 768 B/probe; a 16³ grid ≈ 3.2 MB. Pros: occlusion-aware, refreshable in real time later (matches the engine's long-term RT roadmap), bilinear-tetrahedral blending. Cons: more runtime ALU and a more complex bake/update loop.
- **Leak prevention:** (a) validity rays at placement — cast 32–64 cosine rays per candidate probe, reject or down-weight probes with low visible-surface fraction (Unity's Adaptive Probe Volumes apply the same idea of automatic validity and adaptive density); (b) DDGI-style *fallback* — when the receiver is occluded from its nearest probe (depth test), fall back to the best neighbour with valid visibility; (c) mask-decomposition style automatic leak elimination if volume splitting is wanted (Zhejiang Univ. paper). For bake-only v1: **SH L2 + uniform/adaptive grid + validity + fallback**; move to octahedral probes when real-time refresh is actually needed.
- **Placement:** adaptive grid (dense near scene detail, sparse in ceilings), tetrahedral interpolation for scattered probes (Cupisz, GDC 2012); place probes outside geometry (≥0.2 m from surfaces) to reduce near-surface leaks.

### A.7 Denoising the bakes

- **Intel Open Image Denoise (Apache-2.0), optional CPU step.** Bake to HDR buffers plus albedo and world-normal AOVs, then `oidnDenoise` with the two guide buffers (OIDN's quality improves markedly with AOVs). Deterministic and order-independent (single-threaded inside a job, fixed loop order). Integrate as a post-job on the collector machine; keep the noisy buffer so re-denoising with new settings needs no re-trace.
- **GPU-only fallback** for interactive preview: edge-avoiding à-trous with variance guidance — SVGF-lite without temporal history (see §B.3); 4 levels × 5 taps at half resolution ≈ 0.35 ms at 1080p on a 960 GB/s GPU — far cheaper than tracing more samples. AMD FidelityFX Denoiser (MIT) is a portable reference implementation family for the same filters.
- **Sample counts (rules of thumb, not measurements):** with OIDN + albedo/normal AOVs, 128–256 spp reaches "clean" for typical interior indirect; previews at 16–64 spp. Without a denoiser, expect 2048–8192 spp for the same perceptual cleanliness (interior GI). Verify on one page before committing fleet settings.

### A.8 Determinism across machines

1. **Seeds:** every path's stream is `Philox4x32-10(counter = hash(texelID, sampleIdx), key = jobSalt)` — counter-based, so no cross-texel state and no dependence on thread scheduling (Random123, BSD-3).
2. **Order-independent accumulation:** fp32 `atomicAdd` is order-dependent and will differ bit-wise run to run. Two choices: (a) each job writes its own full buffer and the collector merges in fixed texel order — deterministic but N× memory; (b) **fixed-point integer accumulation**: quantize each sample's radiance to 16.48 fixed point and `atomicAdd` `uint64` — order-independent, bit-exact, one extra multiply per sample. Choose (b). Kahan summation does not survive atomics and is unnecessary here.
3. **Job splitting:** a job = {set of lightmap pages / chart IDs, or probe batch; spp; jobSalt; engine+driver fingerprint}. Jobs touch disjoint texels and never read each other's outputs, so any machine on the LAN produces identical texels; merge order is irrelevant because accumulation is integer.
4. **Verification:** (i) a canary job (e.g. 256 texels, 64 spp) runs on every bake machine and its output must SHA-256-match a stored gold hash; (ii) one full page is duplicated across two machines per fleet per week and hashed; (iii) kernel math is locked: no libm, polynomial sin/cos, fixed contraction order, compiler flags pinned — and pin the GPU driver version per bake fleet, since traversal order inside the driver changes results across versions (same binary+driver ⇒ identical output; cross-GPU-model runs are not promised bit-identical). Transport fits the engine's existing p2p networking + blob transfer: jobs are pure function `scene+jobSpec → texel blob`, so any peer can pull a job, bake, and push the blob; the collector only merges integer accumulators.

### A.9 What it costs

Model: `T ≈ texels · spp · raysPerPath / effectiveRate × shadeOverhead`. The 1 M-triangle scene only enters through BVH depth: ~20–24 levels per traversal adds roughly 10–25% per ray versus a small scene, plus the one-off BVH build (~seconds, CPU) — it does not multiply the ray count. Effective rates assume incoherent secondary rays are 3× slower than the measured coherent rate on hardware and 2× on the walker; shading overhead 1.3–2.5× covers BSDF eval, light sampling and queue traffic.

| Scene: 4.2 M texels, 1024 spp | rays/path | total rays | 7900 XTX HW | compute walker |
|---|---|---|---|---|
| 2 bounces + NEE (sun+sky, 1 light/bounce) | ≈4 | 1.7 × 10¹⁰ | **~0.2–0.5 min** | **~3–9 min** |
| 4 bounces + NEE | ≈7 | 3.0 × 10¹⁰ | **~0.3–0.8 min** | **~5–15 min** |
| 3 NEE shadow rays per bounce instead of 1 | +2× shadow cost | — | scale shadow term | scale shadow term |

Sanity checks: one 1024² page (1.05 M texels, 1024 spp, 2 bounces) is ~0.05–0.1 min on hardware — a full 4-page lightmap re-bake per iteration is practical; the walker makes the same page ~1–2 min, so overnight LAN fleet jobs are the design point there, exactly what the deterministic job split (§A.8) enables. OIDN post-pass adds seconds per page on a desktop CPU. If "4 MB of texels" was meant as 4×10⁶ rather than 4×2²⁰ texels, all numbers shrink ~4%.

---

## B. Cheaper selective real-time RT

### B.1 Choosing where to trace

- **Checkerboard / interleaved masks (1/2, 1/4, 1/16).** Checkerboard 1/2 is the classic: render one diagonal sub-grid per frame and reconstruct (Intel's CBR whitepaper describes the full pipeline and includes image-quality comparisons against native rendering). For RT reflections the same idea is usually done as half-res RT + bilateral upsample rather than true rotated-grid checkerboard, because ray results carry normals/depth, not just colour. 1/4 and 1/16 = 2×2/4×4 masked quads: cheaper, but bilateral reconstruction must span wider neighbourhoods; below ~1/8 spatial-only reconstruction visibly softens gloss lobes.
- **Blue-noise masks.** Select pixels with `blueNoise(pixel, frameIdx) < keepProbability` instead of structured patterns: error spreads spatially and, animated over frames, temporally (spatiotemporal blue noise — Heitz et al. 2021, arXiv:2112.09629). **Licence note:** NVIDIA's ready-made STBN masks are under the NVIDIA RTX SDK licence family (not permissive — see licence table); the generator is also non-commercially licensed, so generate our own void-and-cluster masks (64×64×8 frames is enough) rather than shipping theirs.
- **Variable-rate selection by "benefit".** Compute a per-pixel benefit score and spend rays where it is high:

```
b = w_r·(1−roughness)·glossRtOn        // low roughness → reflections matter
  + w_n·screenNormalVariance(3×3)       // silhouettes/creases break bilateral filters
  + w_d·1/(1+distanceToCamera/4)        // near surfaces resolve more detail
  + w_f·foveaMask                       // already foveated today
  + w_t·temporalInstability             // |Δluminance| vs previous frame (no MVs yet);
                                        // later: reprojection error + hit-distance change
keep = blueNoise(pixel, frame) < b · globalBudget        (stochastic, blue-noise shaped)
```

  Per-tile budgets (16×16) with the compacted list of §B.6 give exactly N rays/frame; this is the "variable rate ray tracing" idea studied for VR (SIGGRAPH Asia 2020) and shipping in production per the SIGGRAPH 2026 Advances course — both report budget-vs-quality trade-offs rather than fixed-pattern losses.
- **Stochastic per-pixel ray budgets.** The same thresholding implements budgets: pick `budget·pixels` winners per frame by benefit, rotate the blue-noise offset per frame; combined with temporal accumulation (§B.2) every pixel eventually gets rays.

### B.2 Reconstruction without motion vectors (first milestone)

- **Prerequisite (cheap): export scene depth + normals.** The raster pass already produces depth; without a depth texture, bilateral upsampling has no geometry guide and temporal accumulation cannot detect disocclusion. The RT pass should also write hit-`t` and normal per traced pixel (miss → `t = ∞`).
- **Spatial joint-bilateral upsample:** for untraced pixel `p`, over its traced neighbours `q`: `w = exp(−‖p−q‖²/σ_d² − ‖n_p−n_q‖²/σ_n² − (rough_p−rough_q)²/σ_r²) · tSimilarity(p,q)`. 2×2 for f=1/2, 4×4×2 rings for f≤1/4.
- **Temporal accumulation for static cameras:** identity reprojection, so plain EMA: `C ← lerp(C_prev, C_cur, α)` with `α ≈ 0.15–0.25` and a second EMA on squared values for variance. Dynamic objects ghost; hide with neighbourhood variance clipping `C ← clamp(C_prev, μ−kσ, μ+kσ)` (3×3, YCoCg) plus confidence from hit-t/normal change. In static scenes this converges progressively — effectively free quality over frames.
- **SVGF-lite / ReBLUR-lite before MVs:** spatial-only variants are usable — demodulate albedo, à-trous with variance-scaled kernel widths (SVGF-lite, HPG 2017 paper; a 2025 JCGT paper documents optimized variants), or a relaxed pyramid blur without variance (ReBLUR-style, cheaper, ~half the buffers). At half resolution: ≈0.35 ms à-trous on 960 GB/s.

### B.3 Reconstruction with motion vectors (second milestone)

Add the depth+motion-vector prepass, then: reproject history with motion vectors; disocclusion detection via depth/normal difference; variance clipping with MV-aware neighbourhood extents; then full SVGF-lite (moments μ₁,μ₂ history → variance σ²; à-trous weights scaled by σ² of the guide) or ReBLUR-lite (blur pyramid with curvature-driven relaxation, no variance buffer). ReBLUR ships inside NVIDIA's NRD library — **licence: NVIDIA RTX SDK licence, reading only** — so implement from the published descriptions (paper/talk + NRD's public docs) rather than adapting its code.

### B.4 Quality, artefacts, and how games hide them

- **Metrics:** checkerboard-CBR literature compares against native rendering with image-quality metrics (Intel whitepaper); VRRT papers report quality-vs-ray-budget curves (SIGGRAPH Asia 2020; SIGGRAPH 2026 course). Directionally: at f≥1/2 with joint-bilateral + temporal accumulation, glossy errors land within a few dB of full-rate; at f=1/16 expect visible lobe softening unless the roughness cutoff discards most pixels anyway (which is Macro's current design).
- **Artefacts and fixes:** crawl/shimmer on mid-roughness surfaces → animated blue-noise selection + roughness-adaptive budget + TAA/EMA; ghosting on dynamic objects pre-MVs → variance clipping + low temporal α where |Δluminance| is high; fireflies → clamp ray radiance to `k·median`; edge sparkle → keep normal+depth weights, don't filter chroma only.
- **How games hide the rest:** half-res reflections + roughness-aware blur (stochastic SSR), staggering expensive effects across frames (1 ray/pixel every N frames with temporal reuse), foveated/directional bias (already in Macro), and per-tile ray budgets with denoisers (the VRRT production approach).

### B.5 What it saves at 1080p

One glossy bounce, 2.07 M pixels; effective incoherent rates as in §A.9 (HW ≈ 2.1 G rays/s, walker ≈ 0.105 G):

| traced fraction f | 7900 XTX HW | compute walker | with à-trous reconstruction |
|---|---|---|---|
| 1.0 | 1.00 ms | 19.8 ms | — |
| 0.5 | 0.50 ms | 9.9 ms | +0.35 ms |
| 0.25 | 0.25 ms | 4.9 ms | +0.35–0.5 ms |
| 0.0625 | 0.06 ms | 1.2 ms | +0.5 ms |

Readings: on the walker, **full-screen compute RT at 1080p is not viable** (≈20 ms); selective f=1/16 + reconstruction ≈ 1.7 ms is the only workable shape there (30 fps budget). On hardware, f=1/2 or 1/4 saves 0.5–0.75 ms of the 1.0 ms — worth it inside a 16.6 ms frame when combined with the existing roughness cutoff and foveation. On Apple (M5 hardware 1.19 G ≈ 5.2 ms incoherent full-screen), f=1/2 ≈ 2.6 ms + reconstruction — megakernel + inline queries + fovea-first selection is the sensible Apple story. These are throughput estimates, not benchmarks; measure one scene before setting budgets.

### B.6 Compacted pixel list vs degenerate ray in Macro IR

Today non-selected pixels execute the RT code and fire a degenerate ray that exits after one box test. Two costs: (1) the ray queries themselves, (2) every pixel running the heavy RT shader (occupancy/register pressure even when idle).

Upper bound on cost (1): a degenerate ray can never cost more than a full coherent ray, so the waste at 1080p is at most `(1−f)·2.07 M / rate`: ≤ 0.17 ms (f=1/2) to ≤ 0.31 ms (f=1/16) on the 7900 XTX — acceptable; but ≤ 4.9–9.3 ms on the walker — fatal. (2) is avoided entirely by compaction.

Proposed replacement — two extra kernels, no subgroup ops needed:

```
// pass 1 (full-screen): benefit + selection + atomic append
b    = computeBenefit(gbuffer, fovea, prevLum)
keep = blueNoiseMask(pixel, frameIdx) < b * tileBudget
if keep: idx = atomicAdd(count, 1); list[idx] = pack(pixel, seedJitter)

// pass 2 (dispatch ceil(count/64) groups): trace only selected pixels
for i = workItemID; i < count; i += 64:
    p = list[i]; (color, t, n) = traceGlossy(p); rayTexels[p] = ...
```

Cost of compaction: 2.07 M `atomicAdd`s ≈ 17 µs plus one extra dispatch (~20–50 µs) — cheaper than the bounded degenerate-ray waste once `f ≤ 1/4`, and **always on the walker**. It also (a) is literally the bake tracer's wavefront append-queue primitive, so the code is shared with §A.4, and (b) gives exact per-frame ray accounting for stochastic budgets (§B.1). Verdict: keep the degenerate-ray trick only as a stopgap on hardware at f ≥ 1/2; ship the compacted list, and make the selection mask itself a cheap full-screen pass that doubles as the debug visualizer.

---

## C. Order of work (shared code between bake and real-time paths)

1. **Trace + accumulate core** on both backends: 1-ray AO bake (simplest complete product; also useful in-engine) — this delivers the RNG library (Philox), the fixed-point accumulators, job splitting and the SHA-256 determinism canary (§A.8).
2. **Denoise/accumulate layer:** OIDN as a CPU post-step + GPU à-trous/variance filter — the same filter serves bake previews and later real-time reconstruction (§B.2/B.3).
3. **NEE + MIS + alias-table many-light sampling** — reused verbatim by real-time direct lighting later.
4. **BSDF library** (GGX MR, sheen, clearcoat, transmission) — one eval/sample pair shared by bake and real-time shading.
5. **Lightmap pipeline:** xatlas → position-only UV-GBuffer → page baking → dilation → BC4/BC6H packing → runtime SH-L1 decode (§A.5).
6. **Probes:** SH L2 grid bake with validity rays + fallback (§A.6).
7. **Wavefront queues + compaction kernels** (§A.4/§B.6) — the bridge: the bake tracer needs them for divergence; the real-time compacted-list path reuses them unchanged.
8. **Real-time selective RT:** benefit map + blue-noise masks + static-camera temporal accumulation + bilateral upsample; then depth/MV prepass; then SVGF-lite (§B.2→B.3).

Rationale: each step is independently testable (AO images, denoised previews, bit-exact hashes), and steps 2–4 and 7 are the exact components the real-time path consumes later, so nothing is bake-only throwaway work.

### What fits the engine — and what does not

- **Fits well:** wavefront queues on storage buffers; megakernel via LoopWhile float4 carries; alias tables; integer accumulation; compaction via atomics; à-trous/SVGF-lite; CPU-side xatlas/OIDN.
- **Needs workarounds:** light-BVH traversal stacks (no workgroup memory inside LoopWhile → register stacks or storage buffers); single-pass prefix-sum compaction and cluster/micro-grid ray batching (no subgroup ops → two-pass atomic append); bit-identical results across *different* GPU models (promise same-model + pinned driver only).
- **Does not fit today:** full-screen walker RT at 1080p (≈20 ms — selective only); DDGI-style runtime probe refresh (needs real-time RT volume updates — a later milestone); shipping NVIDIA STBN textures or NRD code as-is (licence, see table).

---

## Sources

1. Laine, Karras, Aila — *Megakernels Considered Harmful: Wavefront Path Tracing on GPUs*, HPG 2013. https://users.aalto.fi/~laines9/publications/laine2013hpg_paper.pdf
2. Conty Estévez, Kulla — *Importance Sampling of Many Lights with Adaptive Tree Splitting*, TOG/EGSR 2017. https://dl.acm.org/doi/pdf/10.1145/3084363.3085028
3. Keith Schwarz — *Darts, Dice, and Coins: Sampling from a Discrete Distribution* (alias method). https://www.keithschwarz.com/interesting/code/?dir=alias-method
4. NVIDIA — *Dynamic Many-Light Sampling for Real-Time Ray Tracing*, 2019. https://research.nvidia.com/sites/default/files/pubs/2019-07_Dynamic-Many-Light-Sampling/MPC19.pdf
5. Khronos — glTF 2.0 specification and KHR material extensions. https://github.com/KhronosGroup/glTF — sample implementation: https://github.com/KhronosGroup/glTF-Sample-Viewer
6. xatlas — mesh parameterization/UV unwrapping. https://github.com/jpcy/xatlas
7. Mr F — *Baking artifact-free lightmaps on the GPU* (position-only UV-GBuffer baking). https://ndotl.wordpress.com/2018/08/29/baking-artifact-free-lightmaps
8. Seyb et al. — *The Design and Evolution of the UberBake Light Baking System*, SIGGRAPH 2020 Talks. https://dl.acm.org/doi/abs/10.1145/3386569.3392394
9. Frostbite (EA) — *Precomputed Global Illumination in Frostbite*, GDC 2018 (path-traced baking, SH lightmaps, packing). https://www.gdcvault.com/play/1025214/Precomputed-Global-Illumination-in
10. Majercik et al. — *Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields* (DDGI), JCGT 2019. https://jcgt.org/published/0008/02/01/
11. Cupisz — *Light Probe Interpolation Using Tetrahedral Tessellations*, GDC 2012. https://www.gdcvault.com/play/1015312/Light-Probe-Interpolation-Using-Tetrahedral
12. *Fast Probe-Leaking Elimination Using Mask Decomposition*. http://www.cad.zju.edu.cn/home/jin/papers/ProbeLeakingElimination.pdf
13. Intel Open Image Denoise (docs/repo). https://github.com/RenderKit/oidn — https://www.openimagedenoise.org
14. Random123 counter-based RNGs (Philox). https://github.com/DEShawResearch/random123
15. pbrt-v4 reference path tracer (Apache-2.0). https://github.com/mmp/pbrt-v4
16. Intel — *Checkerboard Rendering for Real-Time Upscaling*, 2018 (PSNR/SSIM methodology). https://www.intel.com/content/dam/develop/external/us/en/documents/checkerboard-rendering-for-real-time-upscaling-on-intel-integrated-graphics.pdf
17. Wronski — *Checkerboard rendering, rotated anti-aliasing and grid frequencies* (2018). https://bartwronski.com/2018/05/14/checkerboard-rendering-rotated-anti-aliasing-and-grid-frequencies
18. Heitz et al. — *Scalar Spatiotemporal Blue Noise Masks*, 2021 (arXiv:2112.09629). https://arxiv.org/abs/2112.09629 — NVIDIA masks repo: https://github.com/NVIDIA-RTX/STBN
19. *Variable Rate Ray Tracing for Virtual Reality*, SIGGRAPH Asia 2020. https://dl.acm.org/doi/10.1145/3415264.3425451 — production VRRT: SIGGRAPH 2026 Advances course, https://advances.realtimerendering.com/s2026/index.html
20. Schied et al. — *Spatiotemporal Variance-Guided Filtering* (SVGF), HPG 2017. https://cg.ivd.kit.edu/publications/2017/svgf/svgf_preprint.pdf — optimized variants: JCGT 2025, https://jcgt.org/published/0015/01/02
21. NVIDIA NRD (ReBLUR/RELAX reference denoiser). https://github.com/NVIDIA-RTX/NRD
22. NVIDIA RTXGI (DDGI SDK). https://github.com/NVIDIA-RTX/RTXGI
23. AMD FidelityFX Denoiser. https://gpuopen.com/fidelityfx-denoiser
24. Zeng et al. — *Temporally Reliable Motion Vectors for Real-time Ray Tracing*, EG 2021 (in program listing). https://conferences.eg.org/eg2021/program/full-papers

## Licence notes (per codebase)

| Codebase | Licence | Per brief's rule |
|---|---|---|
| xatlas | MIT | May adapt |
| Intel Open Image Denoise | Apache-2.0 | May adapt (CPU integration) |
| pbrt-v4 | Apache-2.0 | May adapt (estimator/BSDF reference) |
| Random123 (Philox) | BSD-3 | May adapt |
| glTF-Sample-Viewer | Apache-2.0 | May adapt (material formulas) |
| Khronos glTF spec + KHR extensions | Apache-2.0 / CC-BY-4.0 | May adapt (spec text cited); formulas re-implemented |
| AMD FidelityFX Denoiser / SDK | MIT | May adapt (filter reference) |
| NVIDIA NRD (ReBLUR, RELAX) | NVIDIA RTX SDK licence (proprietary, source-available) | **Reading only** — implement from papers/docs |
| NVIDIA RTXGI (DDGI) | NVIDIA RTX SDK licence (proprietary) | **Reading only** |
| NVIDIA RTXDI | NVIDIA RTX SDK licence family (proprietary) | **Reading only** |
| NVIDIA STBN (blue-noise masks + generator) | NVIDIA RTX SDK licence + non-commercial generator terms (GitHub reports "Other/NOASSERTION") | **Reading only** — generate own masks |

Papers, talks and course notes above are reading references (no code adapted). Nothing here requires GPL/LGPL/non-commercial code to be copied; every "may adapt" item is MIT/BSD/Apache-2.0/public-domain style.
