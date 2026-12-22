# Frame-path bottleneck audit (section 4 of the performance audit)

**Date:** 22 Dec 2026 · Companion to [`macro-perf-audit-2026-12-22.md`](macro-perf-audit-2026-12-22.md). Scope: the code the CI's `ops` job never times — `modules/render/src/gfx/` (the gfx renderer) and `lib/gfx/src/vulkan/` (command recording, barriers, descriptors, uploads, synchronisation), plus `lib/gfx/src/Frame.cpp` and `HeapLayout.cpp` where the frame is assembled. Evidence is the code plus the `usage` job's per-frame CPU/GPU splits (`results/xtx-linux/f622f5479048.json`), which *do* see part of this path.

**What the usage job already shows** (fox-anim-gfx, 540 frames, commit `f622f5479048`):

```
gfx: 3D scene: record views (draws, shadows, programs): avg 0.053 max 0.075   (CPU)
gfx: layout, pack, record:                             avg 0.050 max 0.092   (CPU)
gfx: submit + present:                                 avg 0.033 max 0.072   (CPU)
gpu: 3D shadow map + 3D lit + 3D smaa (x2):            ≈ 0.10 ms total       (GPU)
system: Render.Submit:                                 avg 0.196 max 3.333   ← 17× spikes
usage cesium-gfx | gfx: wait for a free frame slot:    avg 0.021 max 2.169   ← frame-slot stall
```

At 1080p-class scenes the **CPU path (record views + layout/pack/record + submit ≈ 0.14 ms) is already comparable to the whole GPU frame (~0.10 ms)** — every milliwatt spent on the CPU is frame-path wattage the GPU benchmarks never see. The findings below are ordered by (cost × frequency) ÷ effort, same formula as the main report's top-10.

---

## F-1. One global barrier between every step (every step of every frame)

- **Where:** `lib/gfx/src/vulkan/VulkanBackend.cpp:1578` — after each step, `Barrier()` (`:1078-1088`) emits `vkCmdPipelineBarrier2` with `srcStageMask = dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT` and full `MEMORY_READ|WRITE` access masks. The design comment (`:11-12`) states it is deliberate: "one global barrier between steps … a single barrier type, no per-resource state tracking".
- **Cost:** each barrier drains every queue of the GPU (on Navi 31, all 96 CUs + the ROPs) and flushes caches; a frame with ~25 steps pays ~24 full-device pipeline drains. It also costs CPU record time (~1 µs each, inside the 0.050 ms "layout, pack, record"). The step timestamps the backend already writes (`:1401-1403, 1575`) make the GPU-side effect measurable today, yet no CI metric reads the *gaps* between them.
- **Likely gain:** 5–15 % of GPU frame time on step-heavy frames is the typical range for replacing ALL_COMMANDS barriers with stage-scoped ones (must be measured here — the estimate is class-typical, not measured).
- **Fix:** two-stage, low risk: (1) keep the mechanism, narrow the masks per step kind — compute→compute needs `COMPUTE_SHADER` + `MEMORY_READ|WRITE`, copy steps need `TRANSFER` only, raster→copy needs `COLOR_ATTACHMENT_OUTPUT→TRANSFER` (the code already does this correctly for image layouts, `:1454-1467, 1541-1548` — the pattern exists in-file); (2) later, derive per-resource dependencies from the plan graph (the IR already knows every step's inputs/outputs — that *is* the per-resource tracking the comment avoids). Confidence: high on (1); medium on the gain.
- **New CI metric:** **`gpu: step-gap ms/frame`** — the backend already records two timestamps per step; compute Σ(startᵢ − endᵢ₋₁) in `FrameStats` and print it. A number ≫ 0 means barriers/serialization are draining the GPU; track it per scene like any other step.

## F-2. Skinned meshes: CPU skinning + full vertex-buffer re-upload, every frame

- **Where:** `modules/render/src/gfx/GfxScene3D.cpp:491-528` — `Vertices()` linear-blend skins on the CPU into `m_frameVertices` (a fresh `std::vector<float>` copy of the *entire* vertex buffer, `:520`), the version is bumped to `m_frame` so the backend re-uploads every byte every frame (`:599`, "kept meshes" heap copies at `VulkanBackend.cpp:1396` plus fresh upload bytes). `UpdateVertices` does the same for non-skinned updates (`:478-487`).
- **Per-frame allocator churn (same class):** `Record()` builds fresh vectors every frame even when nothing changed — `records` (one 80-float draw record per draw, reserved ×2, `GfxScene3D.cpp:573-577`), `litUniforms` + `rtUniforms`/`fogUniforms` (`:687-777`), per-pass `draws`/`textures`/`passBuffers` vectors inside the pass loop (`:799-864`), and `passRt` buffers pushed per pass (`:830-831`). Each is small, but together they run the allocator hundreds of times per frame inside "layout, pack, record" — measurable as the 0.050 ms avg CPU line with no GPU work attached. A frame-arena (reset per frame, bump allocator) or moving the records into the per-view cached state would remove most of it without touching semantics.
- **Cost:** for an animated scene with S skinned vertices: CPU = 16 floats × S writes + matrix maths; GPU/upload = 64 B × S per frame through the upload buffer and heap copies. It is pure bandwidth and watts — the highest-priority item for performance-per-watt in this path.
- **Fix:** GPU skinning is one compute kernel in the existing IR (matmul-shaped: palette × weights, storage in/out) into a persistent storage buffer; the mesh pass then reads the buffer like VAT crowds already do (`GfxScene3D.cpp:62-76` proves the pattern works — VAT vertex fetch is storage-buffer based). CPU skinning stays as the software-backend path. Confidence: high; effort medium (buffer plumbing + a versioning rule).
- **New CI metric:** **`gfx: uploads MB/frame`** — `LayoutHeapFrame` already knows the total staged bytes (`layout.uploads` + `staged`); print it. A skinned scene moving to GPU skinning shows as an immediate drop; a regression shows as a jump. (Today only `texturesUploaded` is exported, `VulkanBackend.cpp:1260`.)

## F-3. BLAS rebuild path: `vkDeviceWaitIdle` + full rebuild, no refit (every scene change)

- **Where:** `lib/gfx/src/vulkan/VulkanBackend.cpp:1128-1141` — on any version change: `m_api.vkDeviceWaitIdle(m_device)` (`:1135`), destroy, allocate a new vertex buffer, `memcpy` the CPU-side vertex list, then rebuild BLAS+TLAS from scratch (`:1200-1235`, `PREFER_FAST_TRACE`, full `Barrier()` between the two builds). The renderer feeds this a **fully transformed vertex list built on the CPU per rebuild** (`GfxScene3D.cpp:711-745`), and any skinned mesh in `rtDraws` mixes joint matrices into the hash (`:702`) — so animated scenes rebuild *every frame*.
- **Cost:** `vkDeviceWaitIdle` is the worst possible mid-frame sync: it discards the two-frames-in-flight pipeline (`VulkanBackend.cpp:117, 1241`) the design is built around. Plus a full BLAS rebuild (fast-trace mode is the slowest build) plus fresh allocations.
- **Fix ladder:** (1) delete the `vkDeviceWaitIdle` — build into a *new* BLAS and swap the handle (the handle words are already indirection, `:1130-1133`), freeing the old one via the frame-slot retirement list that already exists (`slot.retired`, `:104, 1375`); (2) build with `ALLOW_UPDATE` and submit *update* mode for motion (same-size BLAS, RADV supports refits); (3) move the CPU-side transform+`RtScene::Build` to the job system (it is one recursive `std::function`, trivially parallel per subtree). Confidence: high on (1); high on (3); medium on (2)'s win (refit quality degrades — pair with a rebuild-every-N-frames rule, exactly the `m_frame - cache.frame < 256` pattern the shadow cache already uses, `GfxScene3D.cpp:644`).
- **New CI metric:** **`gfx: accel: builds N, bytes B, device-waits N`** — count `PrepareRayScene` version-change events and `vkDeviceWaitIdle` calls per frame in `FrameStats`. The CI should *fail* (not just warn) when device-waits > 0 in a steady-state frame.

## F-4. Raster results are always copied back into the heap (and copied in again)

- **Where:** `lib/gfx/src/vulkan/VulkanBackend.cpp:1454-1464` (heap→image copy when a pass starts from a base image) and `:1547-1553` (image→heap copy after every raster step that is not a chain member or direct present).
- **Cost:** every 3D pass moves a full target through the copy engines — at 1920×1080 RGBA16F that is 8.3 MB per pass, and the post chain (bloom/SMAA) adds more. The code already has the right mitigation for *chained* passes (one rendering instance for layered draws, `:1469-1471, 1538`; direct-to-swapchain present, `:1540-1545`) — but each *separate* pass boundary still pays both copies.
- **Fix:** none urgent — the heap model is the engine's contract and the copies are already minimal. If a metric shows this growing, the escape hatch is widening the chain detection (e.g. lit→SMAA→bloom as one chain) so the intermediate stays an image. Confidence: medium.
- **New CI metric:** **`gfx: raster copy MB/frame`** — sum the `CopyImageToBuffer`/`CopyBufferToImage` byte counts already known at record time. Catches overdraw of the copy path when render-graph changes land.

## F-5. History commits double-copy every history image

- **Where:** `lib/gfx/src/vulkan/VulkanBackend.cpp:1580-1583` — a `HistoryStore` first copies the result to a pending offset, then after the frame copies it again into the history slot (a correctness scheme for readers-in-flight; `:1422-1432`).
- **Cost:** 2× bytes per history image per frame. The froxel grid and shadow-map histories are small; a future scene-depth history (main report §5) would be 8.3 MB × 2 per frame at 1080p.
- **Fix:** keep for now; when scene depth lands, give histories with no same-frame readers a single-copy path (the `pendingOffset == ~0u` branch at `:1427-1429` already exists for exactly that case). Confidence: high that the branch works; low urgency.
- **New CI metric:** same as F-4 (`raster/history copy MB/frame` combined is enough).

## F-6. No async compute or transfer queue — everything serialises on one queue

- **Where:** design comment `lib/gfx/src/vulkan/VulkanBackend.cpp:15-16` ("one queue runs the submissions in order"); single `m_queue` submit (`:1603`).
- **Cost:** shadow-map raster, BLAS builds, froxel fog, and post kernels all run strictly after the previous step (worse with F-1's global barriers). On RDNA3 the async-compute queue could overlap the fog/bloom/downsample kernels with the next view's raster; on Apple GPUs there is a single queue family anyway, so the win is desktop-only.
- **Fix:** medium effort, real design change (a second queue + per-queue heaps break the "one heap, one barrier" model — the heap is shared and the barriers assume one queue). Recommendation: **do F-1 first** (barrier narrowing gives most of the overlap benefit without a second queue), then measure. Confidence: medium.
- **New CI metric:** **`gpu: parallelisable steps N/frame`** — count plan steps whose inputs are ready before the last raster starts (computable from the plan graph without a second queue). If N is consistently > 0 with GPU idle gaps (F-1's metric), the async queue has a payoff; if N ≈ 0 it doesn't.

## F-7. First-frame compile / heap-growth stalls inside the frame loop

- **Where:** heap growth forces `FinishAll()` (whole-device wait) mid-frame and rewrites the descriptor set (`VulkanBackend.cpp:1275-1299`); new native textures do the same (`:1315-1325`); new program shapes compile pipelines on first use (pipeline cache on disk exists, `:1656-1690`). Evidence: `system: Render.Submit: avg 0.196 max 3.333` (fox-anim-gfx usage) and `stress assets: peak frame 4.37 ms while loading`.
- **Cause:** not per-frame waste — these are warm-up costs. They matter because CI frame medians hide them while players see them.
- **Fix:** pre-warm at load (the engine already has `ranHeavy` in results; a "warm the heap for scene N" step would do), and cap heap growth granularity (the 1.5× growth at `:1285` already bounds re-growth frequency). Confidence: high, low urgency.
- **New CI metric:** **`frame: p99.9 ms and stalls>4 ms count`** — the usage job prints p50/p99 (`frame_ms` in `counters.py:298`); add p99.9 and a stall histogram so a 3 ms first-frame spike cannot hide behind a 0.2 ms median.

## F-8. Program-cache shape churn (readable-code risk, cheap metric)

- **Where:** lit programs are keyed by shape and cached per renderer, bounded at 512 with a full clear when hit (`GfxScene3D.cpp:835-849`) — a scene with > 512 distinct material shapes would thrash rebuilds *every frame* (graph build ~0.1 ms CPU per pass, per the code's own comment at `:833-834`). The backend caches pipelines per graph hash (Vulkan) / function (Metal).
- **Fix:** replace the clear-all at the bound with LRU eviction of one entry. Confidence: high (one-line-ish); today no CI scene reaches the bound.
- **New CI metric:** **`gfx: programs built this frame`** — the counter exists in the backend (`m_programsCompiled`, `VulkanBackend.cpp:1072`); export per frame. Any nonzero value in steady state is a bug (cache miss every frame), which is exactly what a CI threshold can assert on.

## F-9. Render-thread hand-off and readback waits

- **Where:** frame slots are 2 (`kFramesInFlight`, `VulkanBackend.cpp:117`); any `Readback` forces `Finish(slot)` (`:1628`) — the op_bench 1×1 sync readback is deliberately in every benchmark frame; the UI/readback path in apps can hit the same wait. Evidence: `gfx: wait for a free frame slot: avg 0.021 max 2.169` (cesium-gfx usage) and the `[wait] acquire swapchain image (VSync)` line — both already measured.
- **Fix:** nothing to change in the engine; the gap is CI visibility.
- **New CI metric:** **p99 of `wait for a free frame slot` and `acquire` per scene, fail if > 25 % of frame time** — the lines exist in `usage` today (`counters.py` `run_record` keeps `frame_ms`); a threshold turns existing output into a gate.

## F-10. The software renderer's frame path is un-itemised

- **Where:** `usage cesium-software | gfx: gfx: renderer, not itemised: avg 32.685` — the software renderer (the correctness fallback *and* the CPU watts path) reports one undifferentiated blob, unlike the gfx renderer.
- **Fix:** itemise (rasterise vs kernel vs present) the way the GPU renderer does; the step infrastructure exists (`FrameStats::steps`). Confidence: high; effort low.
- **New CI metric:** the itemisation itself; plus **`software: MB/s effective`** per step so the CPU path gets the same roofline treatment as the GPU ops.

---

## What is already good (no action)

- Chained rendering instances keep layered draws on-tile (`:1469-1471`) — the single most important decision for Apple-class GPUs.
- The hash-cached shadow map with 256-frame refresh (`GfxScene3D.cpp:610-666`) — "static scenes: no shadow pass at all; it was ~1/3 of Sponza's GPU frame on an M1" per the code's own comment.
- One descriptor set + 4-byte push constants (`:611-616, 1437-1439`) — no per-draw descriptor churn anywhere.
- On-disk pipeline cache with device/driver validation (`:1656-1690`).
- Upload-buffer shrink rule for one-off big uploads (`:1300-1312`).
- Two frames in flight with slot retirement lists (`:117, 104`) — the machinery the F-3 fix should reuse.

## Proposed CI metrics (summary)

| Metric | Computes from | Catches | Proposed gate |
|---|---|---|---|
| `gpu: step-gap ms/frame` | existing per-step timestamps | F-1 barrier drains | warn > 5 % of GPU frame; fail > 15 % |
| `gfx: uploads MB/frame` | `LayoutHeapFrame` staged bytes | F-2 skinning re-uploads | track; fail on +50 % vs previous run |
| `gfx: accel: builds, bytes, device-waits` | `PrepareRayScene` counters | F-3 BLAS stalls | **fail on device-waits > 0 in steady state** |
| `gfx: raster+history copy MB/frame` | record-time copy bytes | F-4/F-5 copy overdraw | track |
| `gpu: parallelisable steps` | plan graph | F-6 async-compute payoff | track (informs, not gates) |
| `frame: p99.9 + stalls>4 ms` | usage frame times | F-7 warm-up spikes | warn p99.9 > 2× p99 |
| `gfx: programs built this frame` | `m_programsCompiled` | F-8 cache thrash | **fail on > 0 in steady state** |
| `p99 slot-wait / acquire share` | existing usage lines | F-9 hand-off | fail > 25 % of frame |
| software itemisation + MB/s | FrameStats steps | F-10 CPU path visibility | track |

All of these are derivable from data the engine already produces or can cheaply count at record time — none needs new GPU queries beyond the timestamps that exist.
