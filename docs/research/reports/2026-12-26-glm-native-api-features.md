# Which native API features is Macro's gfx stack leaving on the table?

*Research and review only — no engine code was written or changed. 26 Dec 2026. Suggested changes are
marked and are sketches, not diffs applied anywhere.*

**Verification basis.** I cloned `kenjiShizuka8965/Macro` (public, Zlib licence, C++20, Zig build) at HEAD
`0c00cc0` ("gfx memory checker … CI keeps all Vulkan extensions; GLM native-API brief", 26 Dec 2026) and read
`lib/gfx/src/{vulkan,metal,webgpu}/`, the emitters, `Frame.hpp`, `MemoryCheck.cpp`, `op_bench.cpp` and the design
doc `docs/design/GpuInterface.md`. I pulled the `ci-results` branch (`results/{xtx-linux,xtx-win,macmini,m5-air}/latest.json`)
and the `vulkan_extensions_all` probe data. "CI" numbers below are from that branch; anything derived by me is marked
*est.* or *derived*. External claims carry sources at the end.

## Corrections to the brief's claims (checked against code at 0c00cc0)

1. **Subgroup arithmetic is now real, per backend, unevenly.** `SpirvEmitter` emits `OpGroupNonUniform{F,I}Add`
   (reduce and inclusive-scan) and `MslEmitter` emits `simd_sum` / `simd_prefix_inclusive_sum`
   (`MslEmitter.cpp:538`). `WgslEmitter` has the op **stubbed to identity** — "WebGPU reports subgroupSize 0:
   never emitted for real" (`WgslEmitter.cpp:388`). The CI A/B `shared.reduce.sg` vs `shared.reduce` measures the
   win on all three native machines (numbers in Q6).
2. **Mesh shaders are a capability flag only.** `VulkanBackend.cpp:179` and `MetalBackend.cpp:127` set
   `Caps::meshShaders`; I found no mesh emit path in any emitter. So "some VK_EXT_mesh_shader" = extension
   detection, nothing further.
3. **Video queues are likewise caps-only in `lib/gfx`.** `VulkanBackend.cpp:181` probes
   `VK_KHR_video_decode/encode_queue` into `Caps`; no decode pipeline lives in the gfx module (if the media layer
   is elsewhere in `modules/`, this correction does not apply — my sparse checkout did not cover it).
4. **WebGPU timestamps: "no timestamps" is stale.** The JS half now reports GPU pass timings back
   (`WebGpuBackend.cpp:258`, "[gfx] WebGPU GPU timestamps: on"), with 64-name frame history. Still no native
   `timestamp-query` feature use in the C++ side.
5. **AMD's Windows driver does expose `VK_EXT_fragment_shader_interlock` on your 7900 XTX.** The `xtx-win` probe
   lists it among 236 device extensions. The brief's "may not" caution is outdated for RDNA3 — though *exposed*
   does not mean *fast*; measure (Q4). RADV has had it since Mesa 23.2 via POPS [4][18].
6. **`docs/design/GpuInterface.md` lags the code.** Its "as built" section says "dynamic rendering +
   synchronization2 only, no extensions required" (5 Dec draft); HEAD also enables cooperative matrices, ray
   query, HDR colour spaces. Worth a doc refresh so the next reviewer starts from truth.
7. **RDNA3 fp16 matmul is not at hardware rate.** CI: `lib.matmul.f16` 28.3 TFLOPS vs 23.4 TFLOPS fp32 on xtx =
   1.21× — the 2× packed-fp16 rate is lost to scalar half staging, exactly Report F finding 2. On M5 the measured
   fp16/fp32 ratio is 1.90× (5.52 vs 2.90 TFLOPS).

---

## Vulkan features

Used today (verified in code): dynamic rendering, synchronization2, pipeline cache + disk cache with driver-header
check, push constants (4-byte root offset), indirect draws with count buffer, cooperative matrix (fp16 WMMA),
ray query + acceleration structures (BDA for those only), swapchain colour spaces + `VK_EXT_hdr_metadata`,
subgroup add/scan (new), Metal-analog EDR n/a. Baseline floor is Vulkan 1.3 (GTX 1060 driver level).

| Feature | Used today? | What it would buy us | Cost to adopt | Verdict |
|---|---|---|---|---|
| Dependency-based barriers from `MemoryCheck` read/write sets | No — one global `VkMemoryBarrier2` per step (`VulkanBackend.cpp:1094`) | 60 steps × 1–3 µs drain each ≈ 60–180 µs/frame = 0.4–1.1% *floor* (derived); the real win is un-serialising independent chains and enabling async compute | Low: the compiler already has both sets; `MemoryCheck` proves thread-private words | **Adopt now** — highest gain per unit of work in the whole stack |
| Timeline semaphores | No — fences per slot + binary semaphores for swapchain | CPU never blocks on readback/streaming; `Submit` already *returns* a timeline value that today is only a counter | Low | **Adopt now** |
| Async compute / dedicated compute queue | No — one queue runs everything in order | Overlap shadow/AO and culling/depth chains; RDNA guide names Z-prepass, shadows, post as overlap candidates [15] | Medium: queue + fence plumbing, split step lists; measure first with RGP gap analysis | **Later** (after #1; expected low single-digit % on xtx) |
| `VK_EXT_graphics_pipeline_library` | Not used; **exposed by both xtx drivers** (probe) | Compiles stages before link; RADV link time improved ~500× [3]; targets the 663–705 ms first-frame matmul compiles measured on xtx-win (CI) | Medium: two-step pipeline creation | **Adopt now** (graphics side; compute benefits via #below) |
| `VK_KHR_pipeline_binary` | Not used; exposed (xtx-win probe) | Serialises driver machine code — a portable upgrade of the existing `VkPipelineCache` disk format | Low-medium | **Later** (driver-side cache may cover; revisit if hitches persist) |
| Shader objects (`VK_EXT_shader_objects`) | Not used; exposure not confirmed in the probe extract I checked | Skips PSO objects entirely | Medium | **Later/never** — GPL + pipeline cache covers the same need; don't carry two mechanisms |
| Descriptor buffers (`VK_EXT_descriptor_buffer`) | Not used; exposed | Near-zero for us: we bind **one** descriptor; RADV already lowers it to an SGPR descriptor CSE'd once (Report F, question 2; support notes [6][7]) | Medium | **Never** — our model makes it moot |
| `VK_EXT_memory_budget` + `VK_EXT_memory_priority` + pageable device memory | Not used; all three exposed (probe) | `BeginFrame` currently waits when the heap grows; budget query + priority avoids eviction stalls and OOM kills | Trivial (one query, one Caps field) | **Adopt now** |
| Sparse resources | No, by design | Page-resident mega-textures | High (allocator, page tables, per backend) | **Never for now** — explicit mip streaming per the design doc's open question 3 |
| Variable rate shading (`VK_KHR_fragment_shading_rate`) | Not used; exposed (xtx probe) | Fill-bound post/particle passes at 1/2–1/4 rate; NVIDIA/AMD cite ~1.2–1.4× in such passes | Low-medium (raster flag per step) | **Later**, opt-in per effect |
| `VK_EXT_fragment_shader_interlock` | Not used; **exposed on both xtx drivers** | OIT without a per-pixel linked list; RADV implements via POPS since Mesa 23.2 [4] | Low-medium (fragment path only) | **Adopt now** as OIT opt-in (Q4) |
| `VK_KHR_dynamic_rendering_local_read` | Not used; core 1.4, exposed | Read attachments while rendering — single-pass post/OIT resolve without round trips [1][11] | Low-medium | **Adopt now** |
| `VK_EXT_shader_tile_image` | Not used; **not exposed** on xtx-win | Tile-memory reads guaranteed on Arm/Qualcomm mobile [12][13][14]; desktop N/A | Low on mobile tier | **Later** (mobile tier only) |
| `VK_EXT_host_image_copy` | Not used; core 1.4, exposed | Upload mip-mapped textures without staging blits; CPU-side format conversion | Low | **Later** (upload path is already one copy per frame) |
| `VK_EXT_image_compression_control` | Not used; RADV yes [10], not in xtx-win probe list | Verify/request DCC on raster targets; VKD3D-Proton uses it per-image [10] | Low | **Later** (RADV-only experiment, pairs with Q1) |
| Mesh shaders (`VK_EXT_mesh_shader`) | Caps flag only; RADV real on GFX10.3+, queries native on RDNA3 [19][20]; NVK shipped in Mesa 26.2 | GPU-driven culling+geometry in one stage; would cut vertex fetch for forest/VAT | High (new emitter + raster path) | **Later** — indirect draws already give GPU-counted passes |
| Buffer device address beyond RT | Restricted to ray query structures (correct) | Nothing on RADV — same descriptor path, no alignment operand (Report F, question 2) | — | Keep as-is |

## Metal features

Used today (verified): argument-buffer residency via `useResources` for ray tracing and native textures
(`MetalBackend.cpp:342-364`), simdgroup matrices (Apple7+), Metal 4 tensor-op probe with `MetalPerformancePrimitives`
(`MetalBackend.cpp:905`), indirect draws, EDR, `setBytes` root offset. Pipeline cache: none — MSL text is compiled by
the driver at run time, uncached.

| Feature | Used today? | What it would buy us | Cost to adopt | Verdict |
|---|---|---|---|---|
| Binary archives (`MTLBinaryArchive`) + Metal 3 build-time GPU binaries | No | CI-measured first-frame compiles: macmini `lib.scan` 250 ms, `mu64` 542 ms; m5-air 153/312 ms (CI). Archives move them to install/load [23][24] | Low-medium (serialise descriptors per pipeline; extend `UseProgramCache`) | **Adopt now** — largest measured hitch in the stack |
| Imageblocks / tile shaders (tile memory 32 KB per tile on Apple GPUs) [21][22] | No | OIT, deferred light grids, particle lists in tile memory; avoids the 16.6 MB copy-out per raster chain break (0.24 ms on M1, 0.13 ms on M5 — derived from CI) | Medium (Metal-only raster path) | **Adopt now** for OIT (Q4) |
| Raster order groups | No | Ordered per-pixel access without global atomics; pairs with imageblocks — Apple's own OIT sample uses exactly this [21][22] | Low (fragment flag) | **Adopt now** (with the row above) |
| Function constants (`MTLFunctionConstantValues`) | No | Same MSL source specialised per shape without text re-emission; no compile-time win, a plumbing simplification | Low | **Later** — per-shape pipeline cache already keys variants |
| `MTLHeap` placement/aliasing | No | Cheaper allocation of transient native textures; aliasing for the chain images of Q1 | Low-medium | **Later** |
| Argument buffers tier 2 | Used (residency + bindless design baseline) | Already giving what it can; nothing new without bindless-count growth | — | Keep |
| Metal 4 tensors (`mpp::tensor_ops`) | Used (probe + `lib.matmul.tensor32` A/B in CI) | Your notes measured ~2× fp16 matmul on M5 vs simdgroup matrices (`metal4-tensor-api.md`); CI fp16/fp32 = 1.90× (M5) | Done; extend to the tile-matmul op per your notes | Keep, extend |
| MetalFX (spatial/temporal) | No | Render 50–75% resolution, upscale; M5 Pro/Max temporal path uses Neural Accelerators [25] | Low (present path) | **Later** — product call; strong perf/W for games |

## WebGPU features

Used today (verified): core only — one heap buffer, dynamic uniform offsets for the root (256-byte entries),
raster into native texture then pack-compute into the heap, JS command stream via `macro_webgpu.js`. The JS half
now reports some GPU pass timings (correction 4). No optional features are requested yet.

| Feature | Used today? | What it would buy us | Cost to adopt | Verdict |
|---|---|---|---|---|
| `subgroups` | Stubbed to identity (`WgslEmitter.cpp:388`) | Shipped Chrome 134 [27]; native A/B shows the same op class at **1.12× (xtx) / 1.50× (M1) / 2.24× (M5)** (CI `shared.reduce.sg`) — web should recover most of that on Apple | Low-medium: emit real WGSL subgroups + request feature | **Adopt now** behind feature detection |
| `shader-f16` | Not requested | Shipped Chrome 120, Safari 26 [26][28]; measured fp16/fp32 matmul 1.90× on M5 (CI); halves traffic on mobile | Low (emitter half ops, feature-gated) | **Adopt now** behind detection |
| `timestamp-query` | Not requested (JS-side timings partially exist) | Shipped Chrome 121 [26]; Safari has it; real GPU steps in `FrameStats` on web | Low | **Adopt now** behind detection |
| `dual-source-blending` | No | Shipped Chrome 130 [26][29]; single-pass text/UI blending | Low | **Later** — rare need, weakest cross-browser story |
| Chromium PLS / framebuffer fetch | No | Dawn ships it as an experimental feature (docs + flag) [30]; tile-memory blending on mobile web = OIT without the heap round trip | Medium | **Never for shipping / later for demos** — flag-only |
| Bindless (Chrome 155–156 preview) | No | Would retire texture-array classes on the Web tier [31] | Medium | **Later** — early experimentation only |
| Multi-draw indirect | Impossible in core | GPU-counted mesh passes do not exist on WebGPU; CPU-side fallback stays | — | Note, not adoptable |

## CPU backend

Today: register-program interpreter over 64 SIMD lanes (`SoftwareKernels.cpp`, `kLanes = 64`), three compiled paths
(baseline/AVX2/AVX-512 via `ChosenSimd()`), no JIT for kernels; the engine already owns an x64/arm64 JIT for wasm
(`lib/wasm/src/WasmJitX64.cpp`) that could serve as an assembler.

| Feature | Used today? | What it would buy us | Cost to adopt | Verdict |
|---|---|---|---|---|
| Inter-stage tiling through L2 + swizzled texture layout | No — nodes run whole-image, intermediates stream through DRAM; CI: `tex.sample` 20 GB/s, `mem.copy` 48–50 GB/s, `alu.fma` 170 GFLOPS on xtx-linux | Report F finding 10 ranked this above a JIT; Halide-style tiling is worth up to ~5× vs unfused pipelines [36] | Medium | **Adopt now** |
| Template JIT reusing the wasm JIT's assembler | No | Report F estimates 1.3–2× on ALU-bound kernels; my cross-check: interpreter matmul = 0.69× of hand sgemm on xtx-linux (564 vs 823 GFLOPS, CI), 0.87× on M5 — a 1.3–2× JIT lands at 734–1129 GFLOPS, i.e. closes or beats the gap | High (codegen per op) | **Later** — after tiling; do not lead with it |
| AVX-512 | Used (`EvalAvx512`) | Zen 5's full 512-bit datapath is why the xtx-linux box sustains it; Phoronix measured ~41% gains on 9950X [33]; keep the three-way dispatch (Zen 4 double-pumps) | Keep as-is | Keep |
| SVE / SVE2 | Not applicable | Apple cores do **not** implement regular-mode SVE (128-bit NEON only; streaming-mode subset lives in the M4 matrix coprocessor) [34][35]; your fleet has no SVE host | — | **Never** (revisit for Neoverse/Grace targets) |
| Runtime ISA dispatch + int8 paths | Used (`ChosenSimd`, `cpu.dot.i8` op) | Already the right shape for heterogeneous hosts | — | Keep |

---

## Answers to the brief's questions

**Q1 — the heap model vs native resources.** The measurable costs are compression, tile memory and sample
bandwidth. (a) *Compression:* on AMD, "flagging a texture to be writable as a UAV … disallows compression
entirely" [8] — every heap image is storage, so it gets no DCC/FBC (integer/float views disable it too [9]), and the same holds on Apple, where
shader-written textures are excluded from lossless compression (Report F, source 11). Your native raster targets are the
exception and do get compression. There is no public % number for DCC savings; the honest framing is that the
*copy path you already pay for* (each chain break = 16.6 MB at 1080p RGBA16F = 0.24 ms on M1, 0.13 ms on M5,
0.017 ms on xtx — derived from CI bandwidth) is the proxy for what tile/compression would remove. (b) *Tile
memory:* heap-resident intermediates force a DRAM round trip per chain break; Apple tile memory (32 KB/tile)
would keep a chain's tiles on-chip. (c) *Sample bandwidth:* a 4K sampled RGBA32F texture read is 133 MB vs 8.3 MB
for BC7/ASTC4x4 — 16× (derived); your `Format` enum already lists BC7/ASTC4x4, so "sampled materials as native
compressed textures, heap for everything else" is the already-designed split — it needs implementing, not
redesigning. Get back, without giving up the one heap: native images for (1) render targets — done, (2) sampled
mipmapped/filtered materials, (3) the *whole* lit→post chain until present/readback (Report F finding 4), and
(4) OIT via interlock/local-read/imageblocks instead of heap lists. Verify with RGP (DCC decompress events) and
`VK_EXT_image_compression_control` on RADV [10].

**Q2 — barriers and queues.** At 60 fps, 60 steps gives a 278 µs budget per step. A full barrier's *floor* cost
is small — CPU record is sub-µs, GPU drain+refill ≈ 1–3 µs on desktop parts (NVIDIA: a UAV-barrier WFI "forces
all warps on the same queue to be fully drained" [16]) — so 60 barriers ≈ 60–180 µs ≈ 0.4–1.1% of frame
(derived, before re-fill latency) — barrier-by-barrier reasoning per Arntzen [38]. The real costs are (i) lost overlap and (ii) on Apple, pass boundaries forcing
tile flushes (the 0.13–0.24 ms class per break above). On RADNA3: the RDNA guide explicitly recommends
overlapping Z-prepass, shadows and post via async compute [15]; on NVIDIA: one sync queue + one async queue is
the supported shape, compute-over-compute is efficient on Ampere+, more than two queues can serialize, and queue
priorities don't affect warp scheduling [16]. Concrete overlap candidates in your frame: culling next to the
depth pre-pass (already GPU-counted), shadows next to AO. Expect low single-digit % on xtx — measure gap/idle in
RGP before committing. Apple: no meaningful async-compute overlap story — the win there is *merging* steps into
fewer encoders/passes, not queues. Dawn/WebGPU: multi-queue is not exposed; nothing to adopt.

**Q3 — pipelines.** Your CI shows the first-frame promise ("no stutter from first-use compilation",
`GpuInterface.md`) is broken on two of four machines: xtx-win `lib.matmul`-family pipelines cost **663–705 ms**
to first use, macmini **250–542 ms**, m5-air **153–312 ms**, xtx-linux <0.2 ms (RADV compiles fast). So yes —
precompile at load time from a recorded shape list is worth it, and the pieces exist: `VK_EXT_graphics_pipeline_library`
compiles stages early and fast-links (Khronos blog [2]; RADV link times improved ~500× [3]; it is exposed on both
your xtx drivers); `VK_KHR_pipeline_binary` (exposed on xtx-win) serialises finished machine code portably;
on Metal, `MTLBinaryArchive` plus Metal 3 build-time binaries is Apple's answer to exactly this [23][24].
Shader objects duplicate what GPL+cache already give you — skip. Function constants are a plumbing nicety, not a
performance item. Expected outcome: first-frame compile budget moves to load (one-time, parallelisable across
the job system), hitch magnitude goes to ~0 where archives/binaries are pre-warmed.

**Q4 — order-independent transparency.** The proposed split is right, with two corrections. (i) *Vulkan:* keep
the portable per-pixel-list path, but `VK_EXT_fragment_shader_interlock` is already exposed by both 7900 XTX
drivers (probe) — RADV via POPS [4], with promising RDNA2 results [5] — so interlock can be the desktop path, not
an exotic one. (ii) *Metal:* imageblocks + raster order groups are the right Apple path [21][22]; tile memory
bounds K: 32 KB/tile ÷ 12 B/layer/px ≈ 10 layers at a 16×16 tile (derived), so K=8 fits on-chip. (iii) *K and
memory:* 12 B/layer (8 B RGBA16F colour + 4 B depth) + 4 B/px counters gives **108 MB at 1080p K=4** (6.5
full-screen copies), **207 MB at K=8**, **829 MB at 4K K=8** (derived) — so K=4 at 1080p (or half-res K=8) is the
sane default, K chosen from a measured layer histogram you should add to `gfx_raster_bench`. (iv) *Tile-image
extensions:* `VK_EXT_shader_tile_image` is mobile-only in practice (Arm/Qualcomm; guaranteed tile mapping
[12][13][14], and Qualcomm added `VK_QCOM_tile_memory_heap` [14]); on desktop, `VK_KHR_dynamic_rendering_local_read`
(core 1.4, exposed) gives you attachment reads in the resolve pass — the single-pass WBOIT/MBOIT resolve becomes
one pass instead of a round trip. WebGPU: per-pixel lists in the heap remain the only core-safe path; Chromium
PLS is flag-only [30].

**Q5 — CPU backend.** Agree with Report F's ranking, and the CI numbers still support it at HEAD
(`tex.sample` 20 GB/s gather-bound; interpreter matmul 0.69–1.34× of hand sgemm across machines). A small template
JIT reusing `WasmJitX64`'s assembler would land in the 1.3–2× band Report F estimated (the same band Ertl's interpreter/JIT measurements support [37]) for ALU-bound kernels —
worth ~734–1129 GFLOPS on the xtx-linux box, closing the gap to sgemm — but only after inter-stage tiling and
swizzled textures, which raise the interpreter's memory-bound ops first (1.5–3× per Report F). The AVX-512 angle:
you already dispatch to it; the win is Zen 5 hosts (full 512-bit datapath, ~41% on Phoronix's sweep [33]) and
keeping Zen 4 on the double-pumped path honestly rather than assuming full rate. The SVE angle on your fleet is
empty: Apple cores don't implement regular SVE — 128-bit NEON only, with SVE only as the streaming-mode subset of
the M4 matrix coprocessor [34][35]. If you ever target Graviton/Grace, revisit; otherwise drop it.

**Q6 — WebGPU.** Safe to use behind feature detection now (your `Caps` already models all three): `subgroups`
(Chrome 134 [27]; Firefox via wgpu; Safari — detect at runtime, no public confirmation I could cite), `shader-f16`
(Chrome 120, Safari 26 per WWDC25 [26][28]), `timestamp-query` (Chrome 121 [26]; Safari has it per third-party
reports; Firefox — detect; per-browser ship matrix [32]). Gains to expect, anchored in your own native A/Bs on the same op shapes: subgroup
arithmetic 1.12×/1.50×/2.24× (xtx/M1/M5, CI `shared.reduce.sg`), fp16 1.90× matmul on M5 — the web figures should
land lower (JS overhead, WebGPU-level barriers) but the direction is unambiguous. `dual-source-blending` shipped
Chrome 130 [26][29] — low priority. Chromium PLS/framebuffer-fetch is a Dawn experimental feature behind a flag
[30]: fine for a demo, never for shipping. Bindless arrived as an early-experiment preview in Chrome 155–156 [31]
— watch, don't adopt.

**Q7 — anything else a reviewer would expect.** (a) *Timeline semaphores* are the most conspicuous omission in
the brief's "not used" list — trivial, do them (see table). (b) *Memory budget/priority/pageable* — same.
(c) *`VK_KHR_fragment_shading_rate`* — exposed on xtx, listed above. (d) *MetalFX* — listed above; it is the
biggest perf/W lever on Apple you're not touching. (e) *Mesh shaders* — listed above; keep the caps flag until
the emitter story is planned. (f) *Host image copy* — listed above. (g) One architectural note: the design doc's
"explicit cost" promise (nothing compiles or synchronises behind the caller's back) is currently violated by
Metal's run-time MSL compilation and by Windows-AMD first-use compiles — items 2–3 of the top-ten exist to restore
that promise.

---

## Top ten, ranked by expected gain per unit of work (perf/W first)

| # | Item | Backend(s) | Expected gain | Work | Why this rank |
|---|---|---|---|---|---|
| 1 | Dependency-based barriers from `MemoryCheck` read/write sets | all (Vulkan first) | Removes the 0.4–1.1% barrier floor and un-serialises independent chains; prerequisite for #8 | Small — compiler already has the sets; one clearly-marked sketch: `ICommandList::Barrier(beforeStages, afterStages)` gains an overload taking `(span<WordRange> reads, span<WordRange> writes)`, lowered to `VkMemoryBarrier2` only when sets intersect | Highest ratio; correctness proof already exists in `MemoryCheck.cpp` |
| 2 | Pipeline precompile at load: `MTLBinaryArchive` + Metal 3 build-time binaries | Metal | Kills measured 150–542 ms first-frame hitches (CI) | Low-medium | Second-largest measured cost in the stack; user-visible |
| 3 | Same for Windows AMD: `VK_EXT_graphics_pipeline_library` + `VK_KHR_pipeline_binary` + load-time warmup | Vulkan | Kills measured 663–705 ms hitches (CI); both exposed by the driver | Medium | Same rationale; GPL is already exposed, so adoption risk is low |
| 4 | `VK_EXT_memory_budget` + `VK_EXT_memory_priority` + pageable memory | Vulkan | Removes `BeginFrame` heap-grow waits; eviction-proof the 2-frame pipeline | Trivial | Almost free |
| 5 | Keep whole raster chains in native images until present/readback (extend Report F finding 4) | Metal (most), Vulkan | ~2–3 chain breaks/frame ≈ 0.4–0.7 ms on M1-class (derived from CI copy bandwidth); also re-enables lossless compression | Medium | Direct perf/W win on the machines where watts matter most |
| 6 | OIT via imageblocks + raster order groups | Metal | New capability; tile-memory bounded K≈8; no global atomics | Medium | Apple path is well-trodden (Apple's own sample [22]) |
| 7 | OIT via `VK_EXT_fragment_shader_interlock` (opt-in) + `local_read` resolve | Vulkan | Probe-confirmed exposed on both xtx drivers; RADV POPS since Mesa 23.2 [4] | Low-medium | Desktop half of the same feature |
| 8 | WebGPU `subgroups` + `shader-f16` + `timestamp-query` behind detection | WebGPU | Native A/Bs predict 1.1–2.2× on reduce-class ops (CI) and real GPU timings | Low-medium (emitter stubs exist) | Biggest web gap for the least code |
| 9 | Async compute queue for shadow/AO and culling/depth chains | Vulkan (xtx) | Low single-digit % (RDNA guide's recommended pairs [15]); measure RGP gaps first | Medium (after #1) | Only worth it once barriers stop lying about dependencies |
| 10 | BC7/ASTC for sampled materials (the designed-but-unimplemented half of Q1) | all | 8–16× less sampled-texture DRAM traffic (derived); watts on mobile | Medium | Deferred by design today; the format enum already anticipates it |

## Measurement plan (all runnable with your tools)

- **Barriers (#1):** `op_bench --op shared.reduce,fx.bloom` before/after; add a 60-step synthetic frame to
  `op_bench` that runs N independent chains so the barrier floor becomes measurable per backend; RGP
  (`MESA_VK_TRACE=rgp`) shows the drain gaps on xtx.
- **Pipelines (#2–3):** CI already records `first_frame_compile_ms` per op (the field exists in every JSON row I
  pulled) — the A/B is free: same ops before/after binary archives / GPL. Track `xtx-win` as the canary.
- **Native chains (#5):** `gfx_raster_bench` scenario "sponza+depth" (Report F's suggestion) with and without the
  heap round trip; `powermetrics` on the two Macs.
- **OIT (#6–7):** add a layer histogram op to `gfx_raster_bench` (avg/max layers per pixel → pick K), and an
  `fx.oit` / `fx.oit.interlock` A/B op to `op_bench`; CI runs it on all four machines.
- **WebGPU (#8):** extend the existing cross-backend test (`TestBackendsAgree`) to assert subgroup/f16 paths
  agree with the CPU result; timestamp-query feeds `FrameStats::steps` on web at last.
- **Compression (#10, Q1):** `VK_EXT_image_compression_control` on RADV + RGP DCC events confirm compression is
  actually live on the native chain images.

## Sources

Specs and driver material:
1. Khronos Vulkan Guide, "Vulkan 1.4 features breakdown" (what moved to core: local read, host image copy, push descriptor, 256 B push constants; GPL stayed an extension) — https://github.com/KhronosGroup/Vulkan-Guide/blob/main/chapters/versions.adoc
2. Khronos blog, "Reducing Draw Time Hitching with VK_EXT_graphics_pipeline_library" — https://www.khronos.org/blog/reducing-draw-time-hitching-with-vk-ext-graphics-pipeline-library
3. Phoronix, "RADV Graphics Pipeline Library Support Becoming Good" (shader-linking time ~500× improvement) — https://www.phoronix.com/news/RADV-GPL-Getting-Good
4. Phoronix, "RADV Lands Fragment Shader Interlock Support" (POPS, Mesa 23.2, 2023) — https://www.phoronix.com/news/RADV-Adds-Frag-Shader-Interlock
5. Chr. Mile, "Fragment Shader Interlock Performance on the Steam Deck" (RDNA2 POPS results, method + caveats) — https://chrismile.net/blog/2023/mlab-sync-steamdeck
6. Khronos blog, "VK_EXT_descriptor_buffer" — https://www.khronos.org/blog/vk-ext-descriptor-buffer
7. Phoronix, "RADV Wires Up VK_EXT_descriptor_buffer" (VKD3D-Proton user) — https://www.phoronix.com/news/RADV-VK_EXT_descriptor_buffer
8. AMD GPUOpen, "Getting the Most Out of Delta Color Compression" (storage/UAV access disables compression; shader-readable targets compress worse) — https://gpuopen.com/learn/dcc-overview
9. Vulkanised 2019, "Lessons learned from optimizing an AAA Vulkan title" (integer/float views disable DCC) — https://www.khronos.org/assets/uploads/developers/library/2019-vulkanised/06-Optimising-aaa-vulkan-title-on-desktop-May19.pdf
10. Phoronix, "RADV Hooks Up Image Compression Control" (VKD3D-Proton per-image DCC control) — https://www.phoronix.com/news/RADV-Image-Compression-Control
11. Khronos sample, "Dynamic Rendering local read" — https://docs.vulkan.org/samples/latest/samples/extensions/dynamic_rendering_local_read/README.html
12. Arm blog, "Vulkan subpasses: the good, the bad, and the ugly" (`VK_EXT_shader_tile_image` maps to tile memory on Arm; local read core in 1.4) — https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-subpasses-the-good-the-bad-and-the-ugly
13. Khronos feature proposal, "VK_EXT_shader_tile_image" — https://docs.vulkan.org/features/latest/features/proposals/VK_EXT_shader_tile_image.html
14. Qualcomm blog, "Improving memory bandwidth with the Tile Memory Heap" (`VK_QCOM_tile_memory_heap`, May 2026) — https://www.qualcomm.com/developer/blog/2026/05/high-performance-memory-extension-optimize-memory
15. AMD GPUOpen, "RDNA Performance Guide" (async compute pairs: Z-prepass, shadows, post; 256 B writes; wave32) — https://gpuopen.com/learn/rdna-performance-guide
16. NVIDIA, "Advanced API Performance: Async Compute and Overlap" (one sync + one async queue; WFI drain; >2 queues can serialize; priorities don't reach warps) — https://developer.nvidia.com/blog/advanced-api-performance-async-compute-and-overlap
17. Khronos sample, "Using async compute to saturate GPU" — https://docs.vulkan.org/samples/latest/samples/performance/async_compute/README.html
18. Mesa RADV documentation — https://docs.mesa3d.org/drivers/radv.html
19. Phoronix, "The State Of RADV's Vulkan Mesh Shading Support" (GFX10.3+; RDNA3 native queries) — https://www.phoronix.com/news/RADV-Vulkan-Mesh-Shaders ; and "Mesh/Task Shader Queries Land For RADV With RDNA2" — https://www.phoronix.com/news/RADV-Mesh-Task-Shader-Queries
20. NVIDIA, "Advanced API Performance: Mesh Shaders" — https://developer.nvidia.com/blog/advanced-api-performance-mesh-shaders
21. Apple tech talks 603/604/605 (imageblocks; tile shading — 32 KB imageblock/tile on A11+; raster order groups) — https://developer.apple.com/videos/play/tech-talks/603 , /604 , /605 ; and the Metal Feature Set Tables — https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf
22. Apple sample, "Implementing order-independent transparency with image blocks" — https://developer.apple.com/documentation/metal/implementing-order-independent-transparency-with-image-blocks
23. Apple, "Build GPU binaries with Metal" (WWDC20, session 10615; binary archives) — https://developer.apple.com/videos/play/wwdc2020/10615
24. Apple, "Target and optimize GPU binaries with Metal 3" (WWDC22, session 10102; build-time binaries vs in-app stutters) — https://developer.apple.com/videos/play/wwdc2022/10102
25. Apple, "MetalFX" docs and "What's New in Metal" (temporal upscaler on Neural Accelerators, M5 Pro/Max) — https://developer.apple.com/documentation/metalfx , https://developer.apple.com/metal/whats-new

Web:
26. Chrome "What's New in WebGPU" series: Chrome 120 (f16), 121 (timestamp-query), 130 (dual-source-blending), 134 (subgroups shipped), 151–152 (subgroup-size control), 155–156 (bindless preview) — https://developer.chrome.com/blog/new-in-webgpu-120 , -121 , -130 , -134 , -151-152 , -155-156
27. Chrome 134 post specifically (subgroups: "now available"; f16+subgroups combination) — https://developer.chrome.com/blog/new-in-webgpu-134
28. Apple, "Unlock GPU computing with WebGPU" (WWDC25, session 236; shader-f16 in Safari 26) — https://developer.apple.com/videos/play/wwdc2025/236
29. MDN, `GPUSupportedFeatures` (dual-source-blending semantics) — https://developer.mozilla.org/en-US/docs/Web/API/GPUSupportedFeatures
30. Dawn docs, "Pixel Local Storage (PLS)" feature (experimental, behind a flag) — https://dawn.googlesource.com/dawn/+/refs/heads/main/docs/dawn/features/pixel_local_storage.md
31. Chrome 155–156 WebGPU post (bindless early experimentation) — https://developer.chrome.com/blog/new-in-webgpu-155-156
32. gpuweb wiki, "Implementation Status" (per-browser/OS ship matrix: Chrome 113/121, Firefox 141/145/147, Safari 26) — https://github.com/gpuweb/gpuweb/wiki/Implementation-Status

CPU:
33. Phoronix, "Quantifying The AVX-512 Performance Impact With AMD Zen 5" (full 512-bit datapath vs Zen 4 double-pumped; ~41% on the sweep) — https://www.phoronix.com/review/amd-zen5-avx-512-9950x
34. Chatterjee et al., "Evaluating the Apple Silicon M-Series SoCs for HPC" (M1–M4 SIMD width and SVE status) — https://arxiv.org/html/2502.05317v1
35. M. Pharr/others via MacRumors–LLVM discussion of M4 ISA (SVE absent in regular mode; streaming subset in the matrix coprocessor) — https://forums.macrumors.com/threads/m4-and-the-armv9-problem.2441229
36. Halide PLDI'13 (tiling+fusion vs unfused pipelines, up to ~5×) — https://people.csail.mit.edu/jrk/halide-pldi13.pdf
37. Ertl, "The Speed of Interpreters" (realistic JIT vs interpreter expectations) — https://www.complang.tuwien.ac.at/papers/ertl24-interpreter-speed.pdf
38. Hans-Kristian Arntzen, "Render graphs and Vulkan — a deep dive" (barrier reasoning background) — https://themaister.net/blog/2017/08/15/render-graphs-and-vulkan-a-deep-dive

Internal (your own):
39. `docs/research/reports/2026-12-23-F-gfx-performance-per-watt.md` (Report F) — findings 2, 4, 6, 10 carry over; this report extends rather than repeats them.
40. `ci-results` branch, `results/{xtx-linux,xtx-win,macmini,m5-air}/latest.json` at HEAD `0c00cc0` — all "CI" numbers above; per-op throughput, joules, and `first_frame_compile_ms` fields, plus the `vulkan_extensions_all` probe for xtx-win.

## Licence note for referenced code

Nothing in this report needs embedding; everything is point-at-only. If you later copy code: **Mesa/RADV/ACO**
(incl. the POPS implementation behind interlock) — MIT [18]; **Khronos Vulkan-Samples** — Apache-2.0 [2][11][17];
**Dawn/Tint** (PLS docs and robustness transforms) — BSD-3-Clause [30]; **wgpu/Naga** — MIT OR Apache-2.0 [32's
implementation, if consulted]; **Halide** — MIT [36]; **LLVM ORC / Xbyak / AsmJit** (if the CPU JIT ever happens:
Report F's shortlist stands) — Apache-2.0 WITH LLVM-exception / BSD-3 / zlib respectively. **Apple material**:
sample code (e.g. the OIT sample [22]) is under Apple's sample-code licence — reference and reimplement from the
docs, do not redistribute the source; WWDC/tech-talk content is for reference only. **MetalFX** is a system
framework — call it, nothing to bundle. The Vulkan specification text is CC-BY-4.0 (quotable with attribution);
vendor blogs cited are referenced, not copied. All of the above are compatible with the project's Zlib licence
for reference use; the only redistribution restriction you'd actually hit is Apple sample source.


