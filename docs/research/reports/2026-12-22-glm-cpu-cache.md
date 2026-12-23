# MacroEngine — CPU cache misses and hot loops: CI counters and code review

Review and analysis only; no engine code changed. Two suggestion diffs are included and clearly marked. All `Measured` lines are from `results/xtx-linux/55e2fa0bd686.json` (commit **55e2fa0** "notes: timestamp", run started 2026-12-22 23:34 UTC) unless another file is named; code references are to `main` @ 55e2fa0. Historical figures aggregate all 30 xtx-linux result files (1,548 counter-bearing records). All arithmetic was computed in Python from those JSONs.

---

## 1. What the 30 % "cache miss" means (Q1)

**What the CI computes.** `tools/ci/counters.py:23-24` requests the generic events `cache-references` / `cache-misses`; `counters.py:212-213` prints their ratio. On Intel they map to LLC reference/miss. On AMD Zen 3 they do not: the kernel's `arch/x86/events/amd/core.c` selects `amd_zen2_perfmon_event_map` for family 19h (Zen 3), where

- `cache-references` → **0xff60** = event 0x60, umask 0xff — *all* requests to the L2: data reads (RdBlkL/X/C/CS), instruction-fetch reads (0x10), L2-prefetcher commands (0x20), L2 HW prefetch (0x40) and "group2" (0x80: stores, sized reads, CLFLUSH, …);
- `cache-misses` → **0x0964** = event 0x64, umask 0x09 — *L2 misses caused by L1 instruction-cache misses (0x01) plus L1 data-cache misses (0x08)*. Prefetch-induced L2 misses are excluded from the numerator while prefetch, store and icache requests are included in the denominator.

So the CI number is a mixed-umask ratio — *L2 misses caused by L1 I+D misses ÷ all L2 requests* — neither an L2 nor an LLC miss rate. AMD's own Zen 3 metric set (kernel tree, `…/amdzen3/recommended.json`) defines the clean pairs: `l2_cache_accesses_from_dc_misses` (0x60/0xe8) with `l2_cache_misses_from_dc_misses` (0x64/0x08), plus `l2_cache_misses_from_ic_miss` (0x64/0x01).

**Why ~30 %.** Zen 3: 512 KiB L2 per core, 32 MiB L3 per CCD (two CCDs on the 5950X). Every frame-sized working set (1.8–3.7 MB frame buffers at the CI's 640×360, texture atlases, the DOM, heap arenas) exceeds L2 but sits in L3, so *every pass* is an L2 miss landing in L3 — the ratio saturates in the 20–50 % band for nearly all jobs even though little reaches DRAM. Evidence in the same JSON: for `browsers`, cache_references = 105.44 M against 1.736 G instructions (6.1 L2 requests / 100 instructions) while L1-dcache-loads = 566.4 M — the denominator is not data-load traffic, and numerator/denominator umasks do not match. Across 1,548 xtx records: mean **26.96 %**, median **28.12 %** (min 1.83, max 55.84) — "about 30 %", and a weak signal: `fuzz` at 31.19 % and `test` at 14.47 % are both L3-resident.

**The generic LLC events do not work on Zen 3.** `LLC-load-misses` appears in **0 of 1,548** xtx records: the AMD core PMU implements no generic level-3 cache events; L3 lives on the separate `L3PMC` uncore PMU, reachable as `l3_cache_accesses` / `l3_misses`.

**Only xtx-linux has counters.** On macmini and m5-air (`results/macmini|/m5-air/55e2fa0bd686.json`) all counter fields are zero (macOS HW counters need kperf as root — `counters.py::why_no_counters`; M5 has no perf events). The 30 % is xtx-only; the other machines contribute wall/CPU seconds and energy.

**Proposed counter set for counters.py** (Zen 3 perf names; the same names exist for zen1…zen5 in the kernel's JSON sets):

```diff
--- a/tools/ci/counters.py   (suggestion)
-EVENTS = ["task-clock", "cycles", "instructions", "branches", "branch-misses", "cache-references", "cache-misses",
-          "L1-dcache-loads", "L1-dcache-load-misses", "LLC-load-misses", "context-switches", "cpu-migrations", "page-faults"]
+EVENTS = ["task-clock", "cycles", "instructions", "branches", "branch-misses",
+          "all_data_cache_accesses", "L1-dcache-load-misses",           # L1: accesses, misses
+          "l2_cache_accesses_from_dc_misses", "l2_cache_misses_from_dc_misses",  # true data-L2 miss rate
+          "l2_cache_misses_from_ic_miss",                               # icache-driven, reported separately
+          "l1_data_cache_fills_from_memory",                            # DRAM fills: the perf/watt number
+          "l1_dtlb_misses", "l2_dtlb_misses", "l2_itlb_misses",
+          "l3_cache_accesses", "l3_misses",                             # L3PMC uncore; fine under perf_event_paranoid=2
+          "context-switches", "cpu-migrations", "page-faults"]
```

Print instead of `cache miss %`: `ipc`; `l1d_miss% = L1-dcache-load-misses / all_data_cache_accesses`; `l2_miss% (dc)`; `L2-miss / kilo-instruction`; `L3 miss %`; `DRAM fills / kilo-instruction`; `dTLB miss %`. Keep the old pair one release as `l2_mixed%`, then drop. The `KernelCounters` fallback (`counters.py:44-47`) cannot open uncore L3 events per-thread with `inherit` — drop the L3 pair there or open the L3 PMU per CPU via `/sys/bus/event_source/devices/amd_l3/type`.

---

## 2. Per-job table, newest complete run (Q2)

Newest run on all three machines: **55e2fa0**. macmini and m5-air: `ok: true`, no counters. xtx-linux: all 19 job groups ran (`ok: false` only because the unrelated `render-validate` image comparison failed; every counted job exited 0). Every counter-bearing run on xtx-linux (columns: G instr, IPC, branch-miss %, cache-miss %, L1d-miss %):

| run (xtx-linux @ 55e2fa0) | G instr | IPC | brM % | cM % | L1d % |
|---|---|---|---|---|---|
| browsers | 1.736 | 1.10 | 4.92 | 18.07 | 4.99 |
| fuzz | 597.178 | 1.52 | 4.17 | 31.19 | 1.33 |
| test | 701.161 | 2.55 | 1.48 | 14.47 | 3.07 |
| web | 82.616 | 1.03 | 5.27 | 35.94 | 3.48 |
| stress/assets-4 | 0.653 | 1.20 | 4.85 | 30.59 | 5.80 |
| stress/entities-0 | 1.744 | 3.74 | 0.13 | 9.02 | 1.66 |
| stress/physics2d-2 | 0.786 | 2.98 | 1.29 | 8.99 | 12.90 |
| stress/physics3d-3 | 0.166 | 2.21 | 2.57 | 17.19 | 10.98 |
| stress/sprites-5 | 0.814 | 1.56 | 3.38 | 23.50 | 4.50 |
| stress/voices-1 | 0.147 | 1.72 | 1.84 | 21.34 | 2.81 |
| tas/example_stars | 0.756 | 0.90 | 6.39 | 42.27 | 6.45 |
| tas/gallery_lab3d scene1 gfx | 15.106 | 1.32 | 4.24 | 36.16 | 5.01 |
| tas/gallery_lab3d scene1 gl | 11.139 | 1.08 | 5.11 | 44.11 | 5.01 |
| tas/gallery_lab3d scene2 gfx | 19.656 | 1.59 | 3.58 | 23.92 | 7.23 |
| tas/gallery_lab3d scene3 gfx | 22.930 | 2.15 | 0.87 | 22.32 | 3.43 |
| tas/gallery_ui ui_demo | 10.731 | 1.11 | 4.61 | 48.56 | 5.08 |
| tas/gallery_ui …interaction.html | 7.602 | 0.80 | 7.33 | 49.58 | 7.18 |
| tas/gallery_ui …layout.html | 7.072 | 0.75 | 7.90 | 49.87 | 7.37 |
| tas/gallery_ui …text.html | 10.707 | 1.11 | 5.03 | 47.67 | 4.97 |
| tas/gallery_ui …visual.html | 16.847 | 1.71 | 2.41 | 32.90 | 3.19 |
| tas/gallery_vr gfx | 29.523 | 2.26 | 1.36 | 17.03 | 5.76 |
| tas/gallery_vr gl | 48.078 | 1.82 | 1.46 | 10.94 | 2.71 |
| tas/input_lab | 0.594 | 1.04 | 5.07 | 33.61 | 5.79 |
| tas/lab3d_bloom (scene2 gfx) | 16.949 | 1.56 | 3.54 | 24.06 | 7.67 |
| tas/model_viewer gfx | 14.683 | 1.36 | 4.52 | 31.10 | 6.34 |
| tas/model_viewer gl | 8.503 | 0.88 | 6.83 | 43.43 | 7.16 |
| tas/model_viewer_folder (software) | 55.099 | 2.00 | 1.17 | 3.71 | 4.61 |
| tas/pbr_extensions | 12.809 | 1.19 | 5.21 | 37.48 | 4.95 |
| tas/ui_clipboard | 1.383 | 1.47 | 3.56 | 34.85 | 3.22 |
| tas/ui_demo | 1.695 | 1.76 | 2.50 | 30.77 | 3.13 |
| tas/ui_focus | 1.440 | 1.39 | 4.14 | 34.41 | 3.63 |
| tas/ui_mouse | 1.411 | 1.53 | 3.32 | 36.04 | 3.38 |
| tas/ui_nav_focus | 1.489 | 1.59 | 3.03 | 28.32 | 3.49 |
| tas/ui_settings | 1.545 | 1.57 | 3.35 | 31.32 | 3.42 |
| tas/ui_text | 1.440 | 1.52 | 3.20 | 37.40 | 3.57 |
| tas/ui_text_dblclick | 1.442 | 1.50 | 3.52 | 36.68 | 3.82 |
| tas/ui_text_escape_tab | 1.386 | 1.49 | 3.43 | 34.92 | 3.53 |
| tas/ui_text_home_end | 1.428 | 1.53 | 3.40 | 33.55 | 3.37 |
| tas/ui_text_maxlength | 1.478 | 1.56 | 3.24 | 26.32 | 3.31 |
| tas/ui_text_select | 1.462 | 1.52 | 3.53 | 33.98 | 3.38 |
| tas/ui_text_textarea | 1.510 | 1.60 | 3.16 | 29.90 | 3.54 |
| tas/ui_text_undo | 1.466 | 1.58 | 3.22 | 33.92 | 3.43 |
| tas/ui_text_words | 1.368 | 1.47 | 3.56 | 34.55 | 3.34 |
| tas/voice_chat | 1.567 | 1.60 | 3.26 | 29.07 | 3.45 |
| usage/audio-lab | 1.440 | 1.65 | 3.21 | 25.80 | 2.44 |
| usage/cesium-gfx | 2.577 | 1.46 | 4.35 | 21.93 | 4.93 |
| usage/cesium-software | 238.904 | 1.88 | 1.28 | 3.28 | 5.13 |
| usage/fox-anim-gfx | 2.363 | 1.43 | 4.49 | 23.62 | 4.62 |
| usage/fox-anim-gl | 2.202 | 1.57 | 3.45 | 28.96 | 4.68 |
| usage/helmet-gfx | 3.368 | 1.34 | 5.34 | 20.44 | 4.66 |
| usage/helmet-gl | 3.303 | 1.41 | 4.70 | 21.63 | 5.00 |
| usage/morph-gfx | 1.713 | 1.39 | 4.44 | 23.46 | 3.77 |
| usage/sponza-gfx | 9.807 | 1.70 | 4.57 | 12.47 | 3.78 |
| usage/sponza-gfx-small | 9.602 | 1.68 | 4.46 | 12.80 | 3.95 |
| usage/sponza-gl | 9.423 | 1.66 | 4.53 | 15.48 | 3.76 |
| usage/sponza-gl-small | 9.551 | 1.68 | 4.33 | 14.93 | 3.97 |
| usage/ui-gfx | 1.431 | 1.75 | 2.92 | 18.64 | 2.86 |
| usage/ui-gl | 1.488 | 1.56 | 3.41 | 27.01 | 3.12 |
| usage/ui-media-gfx | 2.454 | 1.76 | 3.81 | 13.84 | 3.37 |
| usage/ui-media-gl | 2.706 | 1.66 | 3.88 | 22.57 | 3.56 |
| usage/ui-scene-gfx | 2.542 | 1.75 | 3.73 | 14.44 | 3.35 |
| usage/utf8-name-gl | 1.596 | 1.64 | 3.04 | 20.75 | 4.00 |
| usage/vr-avatar-gfx | 6.601 | 1.82 | 3.80 | 13.28 | 4.77 |

Build/compile/coverage/cross/health/net/netsim/ops/p2p/render-validate/validate report no counter line; macmini/m5-air rows are all zeros (§1).

**Classification.** *Memory-bound* (cM ≥ ~30 %, IPC < ~1.3): every UI job (coverage pages 47.7–49.9 % at IPC 0.75–1.11; `tas/ui_*` 26–37 %), `example_stars` (42.3 %, IPC 0.90), the GL presenters (`lab3d scene1 gl` 44.1 %, `model_viewer gl` 43.4 %), `pbr_extensions` (37.5 %), `web` (35.9 %), `assets-4` (30.6 %). *Mixed* (high ratio, IPC ≥ 1.5): `fuzz` (31.2 % over 597 G instr), `voices-1`, `sprites-5`, `fox-anim-gl`, `audio-lab`. *Compute-bound* (IPC ≥ ~1.8, low cM): the interpreter jobs — `cesium-software` (IPC 1.88, **3.28 %**, 1.1 L2-misses/kilo-instruction), `model_viewer_folder software` (IPC 2.00, **3.71 %**) — plus `test` (2.55), `entities-0` (3.74), `physics2d` (2.98), `physics3d` (2.21), `lab3d scene3` (2.15), `gallery_vr`, `sponza` (~1.7). The UI is the memory-bound hot spot; the interpreter the compute one (0.29 T of the run's 2.03 T counted instructions, 14 %).

---

## 3. Code review findings (Q3)

Each finding: **Measured**, **Location**, **Why it misses**, **Fix**, **Confidence**.

### 3.1 UI: `Node`/`Style` is a multi-kilobyte array-of-structs

- **Measured:** `tas/gallery_ui (layout.html)`: "7.072 G instr, IPC 0.75, branch miss 7.90 %, cache miss 49.87 %, L1d miss 7.37 %" — 68.2 L2-misses/kilo-instruction over 21,090 frames; all five coverage jobs 47.7–49.9 %.
- **Location:** `Ui.hpp:194-326` — `Style`: two 20-float matrices, shadow/gradient/grid vectors, seven strings, counter vectors, a `shared_ptr<map>`, ~60 bools/floats (~1 KB+). `Ui.hpp:349-416` — `Node` embeds `Style` (:387) plus ~15 strings, `children`, `lines`, `fragments`, three `shared_ptr`s. `Ui.hpp:644` — `std::vector<Node> m_nodes`.
- **Why it misses:** every traversal (cascade, `LayoutNode` recursion, `Draw`) strides multi-KB nodes and separately heap-allocated `children` vectors — two dependent loads per child before any work. A node visit touches dozens of 64-B lines while using a few floats; the layout DOM's hot loop streams megabytes per restyle through L2.
- **Fix:** hot/cold split without breaking the API: keep `Node` for authoring; maintain a compact parallel SoA filled at the end of `ComputeStyles` (display, order, grow/shrink, sizes, margins/gaps, box — one 64-B line per node) for the flex layout and draw pass; move text/attributes/media/anim to a cold side table long-term.
- **Confidence:** high on diagnosis; medium on exact gain until IBS attributes misses to lines (§5).

### 3.2 UI: full-tree restyle and re-layout with `Style` copies every frame

- **Measured:** `tas/gallery_ui (ui_demo)`: "10.731 G instr, IPC 1.11, cache miss 48.56 %" over 17,609 frames — 0.33–0.61 M instructions per frame for a page static between scripted steps.
- **Location:** `Document.cpp:4485` — `const Style st = n.style;` in `LayoutNode`: a full ~1 KB copy per node per layout; `:2957/:3054` — a fresh `Style` per node per restyle; `:4736-4742` — `Layout()` calls `LayoutNode(0, …)` every frame (styles short-circuit on unchanged inputs at :2896-2902; layout does not); `:4489` — `WrapText` rebuilds `n.lines` per node per frame.
- **Why it misses:** static pages still pay per frame: every node's Style copied (read old + write new ≈ 2 KB per node for unchanged data), text re-wrapped into fresh strings, scattered by §3.1's stride.
- **Fix:** (1) `LayoutNode` never mutates `st` (verified) — take `const Style& st = n.style;`; (2) a layout dirty check mirroring the style one; (3) cache wrapped lines keyed by (text bytes, width bucket, font size). Expected: static-frame UI cost collapses to the draw pass.
- **Confidence:** high; (1)/(2) mechanical, (3) standard.

### 3.3 Frame recording copies all vertex/instance data into every `FrameNode`

- **Measured:** `tas/gallery_lab3d (scene1 gfx)`: "15.106 G instr, IPC 1.32, cache miss 36.16 %" over 11,378 frames ≈ 31 k L2-misses/frame ≈ 2 MB of L2-miss traffic per frame at 640×360; `usage/ui-gfx` 18.6 %.
- **Location:** `lib/gfx/src/Frame.cpp:164, :214/:238` — `n.vertexData.assign(...)` copies every quad's floats into a fresh per-frame vector; `:270-281` — per-`MeshDraw` `reserve/insert/resize`; `:31-43` — `Upload` copies the pixel span into `n.pixels`.
- **Why it misses:** every frame, each quad's and record's floats are copied into a newly allocated vector inside a fat AoS node — MB-scale memcpy plus allocator round-trips; `FrameContent` (`:405-425`) then re-walks every copied float to hash content.
- **Fix:** `MeshDraw` already spans caller-owned vertices (`Frame.hpp:116-121`, "keep it valid until EndFrame") — hold spans in `vertexData`/`pixels` too, copying only when the caller cannot guarantee lifetime (a flag on the record call).
- **Confidence:** high on the path; medium on gain (needs per-page data volumes).

### 3.4 Software backend: history store/load copies whole images per frame

- **Measured:** `tas/gallery_lab3d (scene1 gl)`: "11.139 G instr, IPC 1.08, cache miss 44.11 %" — 38.4 L2-misses/kilo-instruction; gfx renderer 36.16 % on the same scene.
- **Location:** `SoftwareBackend.cpp:128` — `stores.emplace_back(s.history, (*m_slots[s.inputs[0]]))` copies the whole `Buffer` (`vector<float> px`, `Software.hpp:18-21`); `:121` — `b = it->second;` copies it back on load; `:260` — `std::map<std::string, Buffer> m_history`.
- **Why it misses:** every feedback-chain frame does two full-framebuffer copies ≈ 57.6 k L2-miss-scale accesses each at 640×360 RGBA16F (RGBA32F doubles it). The buffer exceeds the 512 KiB L2, so these recur every frame even while L3-resident — exactly what the (mis-named) cache-miss % counts.
- **Fix:** the in-place path already exists (`SoftwareBackend.cpp:113-117`: `m_slots[s.output] = &stored;`) — make it the software backend's default; store = swap/move the `px` vectors. Same pass: replace the `std::map<std::string,…>` tables (`:260-272`) with id-keyed slots; drop the useless `m_present.assign(W*H*4, 0)` at `:230` (every pixel is written afterwards; desktop-4K only).
- **Confidence:** high. Direct J/frame relevance.

### 3.5 Interpreter: `Runner::laneOff` is one mutable word shared by all workers

- **Measured:** no CI job isolates it; it sits on the loop-bearing compute path (`usage/cesium-software`, 238.9 G instr ≈ 4 G instr/frame — the CI's biggest instruction consumer).
- **Location:** `SoftwareKernels.cpp:309` — `mutable std::uint64_t laneOff = 0;`, a `Runner` member; `RunKernel` (`:698-702`) creates **one** `Runner` shared by every `ParallelFor` worker; `RunPixels` writes it (`:371`, `:412-428`) while `Memory()` reads it per lane (`:319`).
- **Why it hurts:** the backend runs 31 workers (`CreateJobSystem`, hw−1); concurrent `RunPixels` calls write `laneOff` concurrently — a data race (a worker's reset mid-loop can make another re-run or skip `BufStore`/`BufAtomic` lanes) plus cache-line ping-pong. Raster programs are unaffected (`p.loops` false skips the writes).
- **Fix** (suggestion, marked): make `laneOff` a local of `RunPixels` and pass it to `Memory()` — it is reset per call anyway (`:371`):

```diff
--- a/lib/gfx/src/SoftwareKernels.cpp   (suggestion)
@@ struct Runner
-    mutable std::uint64_t laneOff = 0; ///< lanes whose LoopWhile has ended
@@ RunPixels
-        laneOff = 0;
+        std::uint64_t laneOff = 0;    // per call: no sharing between workers
@@ LoopEnd writes / Memory() reads
         laneOff |= done[open[o]];     // local now; pass laneOff down to Memory()
```

- **Confidence:** high; perf effect small, correctness effect real.

### 3.6 Job system: one global mutex queue and a notify-all herd per `ParallelFor`

- **Measured:** aggregate — kernels, raster bands and present fan out through `ParallelFor` every frame; the cost is wake latency and power more than any single job's IPC.
- **Location:** `JobSystem.cpp:58-62` — lock `m_mutex`, push N helper items, `m_wake.notify_all()`; `:140-146` — every helper wakes, locks, pops; `:67-73` — lock + `erase_if` scan + spin on `remaining`/`users`; `:111-118` — the `Range` atomics share one 64-B line hammered by all workers per chunk.
- **Why it hurts:** dozens of `ParallelFor`s per frame each wake every helper (most find nothing, re-sleep) and serialise on one mutex; chunk claims bounce the `Range` line across 32 cores (false sharing by layout).
- **Fix:** per-worker deques + per-worker condition variables (wake exactly `helpers`, `notify_one` per item); `alignas(64)`/pad the `Range` atomics. The web variant (`:296-318`) shares the shape.
- **Confidence:** high on mechanism; medium on frame-time gain — power improves regardless.

### 3.7 ECS: `Each` re-resolves pools through `unordered_map` inside the per-entity loop

- **Measured:** `stress/entities-0`: "1.744 G instr, IPC 3.74, cache miss 9.02 %" — the ECS is compute-bound and healthy; this removes avoidable pointer chasing, not the 30 %.
- **Location:** `Ecs.hpp:136-142`:

```cpp
if (!(pools[0]->Has(idx) && (Pool<Rest>().Has(idx) && ...))) { continue; }
fn(e, *static_cast<First*>(pools[0]->Get(idx)), *static_cast<Rest*>(Pool<Rest>().Get(idx))...);
```

`Pool<Rest>()` (`:153-157`) calls `FindPool` (`Ecs.cpp:109-117`) — a find on the `unordered_map` of pools (`Ecs.hpp:170`) — **per entity, per extra component**, although `pools[]` (built at `:133-135`) already holds them; `ComponentPool::Get` (`Ecs.cpp:33-35`) also probes `m_sparse` twice.
- **Why it misses:** a hash bucket + node chase per component per entity in the innermost loop of every system.
- **Fix** (suggestion, marked): build a pack-indexed `std::array<ComponentPool*, sizeof…(Rest)+1>` next to `pools[]` and index it in the `Has` guard and `Get` calls (replacing `Pool<Rest>().Has/Get(idx)` with `pools[K]->Has/Get(idx)`); fuse `Has`+`Get` into one sparse probe.
- **Confidence:** high.

### 3.8 Mesh path: per-frame and per-triangle heap churn in `RasteriseMeshes`

- **Measured:** `tas/model_viewer_folder (software)`: "55.099 G instr, IPC 2.00, cache miss 3.71 %"; `usage/cesium-software` 238.9 G — allocation-heavy despite compute-bound behaviour.
- **Location:** `SoftwareKernels.cpp:985` — `vector<float> screen` grown by `push_back` per float per projected vertex (`:1096-1100`); `:1103` — `vector<float> fan` **inside the per-triangle loop**; `:1011` — `ends`/`scr` per draw; `:999` — `outs.resize` per draw; `:1133`/`:848` — `vector<vector<uint32_t>> bins(bands)` per frame; `ClipPolygon` (`:943-961`) push_backs per clipped vertex.
- **Why it misses:** a fresh heap block per frame/triangle — allocator lock + zeroing + cold first touch; `screen`'s growth reallocates and memcpys everything so far.
- **Fix:** hoist `fan`, `ends`, `scr`, `screen`, `bins` into per-backend scratch members (the backend already keeps per-worker `m_scratch`, `SoftwareBackend.cpp:274`); two-pass `screen` (count, then fill); flat bins vector + per-band offsets.
- **Confidence:** high.

### 3.9 Audio: per-frame `unordered_map` and three `Each` passes

- **Measured:** `stress/voices-1`: "0.147 G instr, IPC 1.72, cache miss 21.34 %"; `usage/audio-lab` 25.80 %.
- **Location:** `AudioModule.cpp:260` — `std::unordered_map<std::uint32_t, bool> seen;` built and destroyed every frame; `:261/:266/:305` — three `world.Each<AudioEmitter>` passes per frame (the middle one calls `world.Get<…>` per field: another `FindPool` hash find each); `AudioVoiceMixer.hpp:15/:20` — hash-map write/lookup per voice per frame.
- **Why it misses:** a fresh bucket array + node per emitter per frame; three sparse-set sweeps where one suffices.
- **Fix:** one `Each` pass collecting voices into a reusable flat vector with handled ids marked in a bitmap; open-addressed mixer map keyed by the dense voice index. Small absolute gain (few voices) but removes per-frame allocation — pure perf/watt.
- **Confidence:** high.

### 3.10 Secondary pointer-chasing: BVH leaf gathers and frame-path string maps

- **Measured:** spread across render jobs; not isolable from CI counters alone.
- **Location:** `Bvh.hpp:64-67` — the leaf loop reads `m_boxes[m_items[i]]` (two dependent loads per item); `Bvh.cpp:48-51` — the `nth_element` comparator gathers through the same array. `SoftwareBackend.cpp:260/266/272` — `std::map<std::string,…>` for histories/textures/storage; `HeapLayout.cpp:265-320` — per-step-per-frame `state.textures[s.history]` lookups; `GfxScene3D.cpp:618` — per-frame map of VAT draw lists; `:835-838` — a per-pass `LitProgramKey` string built and tree-found every frame.
- **Why it misses:** red-black tree walks with string compares over long-cold nodes; BVH leaf boxes scattered by the item indirection.
- **Fix:** intern names once at plan build (vector slots in `HeapState`); key `m_litPrograms` by a packed u64; at `Build`/`Refit` permute a leaf-ordered box array so `Walk` reads sequentially.
- **Confidence:** high on facts; low-to-medium on gain.

**Also checked (Q3 checklist items not worth a finding).** *`std::function` in inner loops:* `KernelFn`/`VertexFn` (`Frame.hpp:70/:78`) execute once per recorded node at record time, not per element; no per-element `std::function` found in the reviewed paths. *Virtual calls per element:* none — `Each` takes lambdas (inlined), the raster span loop dispatches one function pointer per *primitive* by design (`SoftwareRaster.cpp:29`, `:263`; documented at `:5-6`), and the interpreter's indirect dispatch is per instruction, not per lane (§4). *`shared_ptr` graphs:* `KernelGraph` holds its nodes copy-on-write behind a `shared_ptr` (`Kernel.hpp:143-159`) — graph copies per frame are cheap refcount bumps, but `CowNodes::mut()` checks `use_count()` per `Add`, and many copies of one material graph make that counter line hot; a caller-pinned non-owning view for prebuilt graphs would remove the atomics.

---

## 4. The software backend interpreter (Q4)

**It is already register-blocked SoA.** `SoftwareKernels.cpp:31-32`: `kLanes = 64`, `kN = 4 * kLanes` — one register slot is 256 floats = 1 KiB, SoA. `CompileKernel` runs live-component analysis, invariant/row hoisting, FMA fusion (`:88-175`) and linear-scan register allocation with slot reuse (`:177-266`); the file is `slots × 1 KiB` per worker, allocated once in `m_scratch` (`SoftwareBackend.cpp:274`; `SoftwareKernels.cpp:703-704`). The brief's "register-blocked tile (64 lanes per op, SoA)" is the existing design; the question is what still costs.

**Value arrays in cache across a kernel.** Element-wise ops touch dst + up to three operands ≈ 2–4 KiB of sequential 1 KiB streams (`EvalBody`, `:439-449`); with ~8–30 live slots the file is 8–30 KiB — inside Zen 3's 32 KiB L1d (the intent at `:5-11`). What falls out of L1: graphs with many live slots (each extra slot 1 KiB; loop-state registers are never freed, `:217-219`), and the *inputs* — texture gathers (`:495-523`) and the scalar `Memory()` path (`:310-359`) with a bounds-checked `std::atomic_ref` access per lane per component. The CI confirms the split: interpreter jobs sit at 3.28–3.71 % cache-miss and 1.1–1.7 L2-misses/kilo-instruction (register file behaves) while carrying the highest instruction counts (IPC 1.88–2.00).

**Per-op dispatch.** Each instruction goes `RunPixels` → `Eval` (an ISA-picking member-function pointer, `:302-306`) → the ~40-case switch in `EvalBody` (`:450`); for short ops the body is 16 AVX2 vectors per strip, so dispatch is amortised over 256 floats — measurable, secondary. (The note at `:292-293` records the earlier bug where a non-inlined template compiled the elementwise loops 4-wide scalar — fixed with `MACRO_FORCE_INLINE`.)

**Would a bigger tile or superinstructions help?**
- *Multi-segment batching (recommended):* process 2–4 row segments per dispatch by laying the register file as `slots × (S × kN)` contiguous. Dispatch count drops S×; per-op streams grow to S×1 KiB (S=2 keeps ~16 live slots in L1d; S=4 trades L1 for L2, still cheap). Contained change: a stride constant in `EvalBody`/`MACRO_ELEMENTWISE` plus a loop in `RunKernel`. Expected 5–12 % on dispatch-bound (short-chain) kernels.
- *Superinstructions (recommended, JIT-free):* extend compile-time fusion beyond the existing Mul→Add Fma (`:157-175`) to arithmetic chains (`a·x+b·y+c`), Compare+Select, Floor+Fract, and `Swizzle`/`Combine` copy elision. Each fused pair removes one 1 KiB dst round-trip and one dispatch per 64 lanes. Expected 5–15 % on UI-style chains of cheap ops.
- *Not worth it:* widening `kLanes` (row kernels already fill segments; raster tiles are shaped per triangle width at `:884`) or moving to AoS — that reintroduces §3.1's problem.
- *The real miss source in compute steps is `Memory()`* (`:310-359`): per-lane scalar gathers with `inRange` checks — vectorising the dense in-range `BufLoad` case matters more than any register-file change for storage-heavy kernels.

**Expected gains, honestly:** the interpreter is compute-bound, not miss-bound — these changes move instructions and energy (~10–20 % on the interpreter jobs' 0.29 T of the run's 2.03 T), with little effect on the cache-miss ratio. The cache-miss-heavy jobs are fixed by §3.1–3.4, not by the interpreter.

---

## 5. Tools: attributing misses to lines, and CI gating (Q5)

**xtx-linux (Zen 3, Linux perf, kernel 7.0.0).** Counters per job = the §1 set. Line-level:

```bash
# counters (fast, unsampled):
perf stat -x ';' -e task-clock,cycles,instructions,branches,branch-misses,\
all_data_cache_accesses,L1-dcache-load-misses,l2_cache_accesses_from_dc_misses,\
l2_cache_misses_from_dc_misses,l2_cache_misses_from_ic_miss,l1_data_cache_fills_from_memory,\
l1_dtlb_misses,l2_dtlb_misses,l2_itlb_misses,l3_cache_accesses,l3_misses -- zig-out/bin/ui_demo …

# line weights on AMD = IBS (op samples carry data addresses):
perf record -e ibs_op//u -c 100003 -- zig-out/bin/ui_demo --page tests/ui/coverage/layout.html --frames 4000
perf report --sort=dso,symbol --stdio
perf annotate --stdio2 -l --symbol=Document::LayoutNode

# which arrays/lines miss (address-level), perf mem is IBS-backed on AMD:
perf mem record -- zig-out/bin/lab3d --scene 1 --renderer gfx --frames 4000
perf mem report --sort=mem_daddr_dso --stdio

# false sharing (laneOff / Range cursor class): look for HITM lines
perf c2c record -- zig-out/bin/lab3d --scene 2 --renderer gfx --frames 4000 && perf c2c report --stdio

# branches with the Zen 3 LBR:
perf record -b -e cycles:u -- zig-out/bin/ui_demo … && perf report --branch-history --stdio
```

IBS is sampleable unprivileged here (the CI runs with `perf_event_paranoid=2`); L3 uncore counting works non-root; if a runner's policy refuses it, drop the L3 pair rather than gating on it.

**macmini (M1) / m5-air (M5).** No user-space HW counters without kperf root — hence the zeros. Instruments from the CLI:

```bash
xctrace list templates
sudo xctrace record --template 'Counters' --time-limit 10s --output ui.trace \
     --launch -- zig-out/bin/ui_demo --page tests/ui/coverage/layout.html --frames 60   # macOS binary
xctrace export --input ui.trace --toc          # machine-readable summary for CI logs
sudo powermetrics -i 200 --samplers cpu_power,gpu_power -n 50   # energy (counters.py already uses this)
```

Treat Apple numbers as offline energy/Time Profiler data, not counter gates.

**poop (github.com/andrewrk/poop, MIT).** The right CI A/B tool — no root, per-event deltas with noise estimates:

```bash
poop 'zig-out/bin/ui_demo --page tests/ui/coverage/layout.html --frames 20000 --no-vsync --size 640x360 --portable' \
     'zig-out/bin/ui_demo_new --page tests/ui/coverage/layout.html --frames 20000 --no-vsync --size 640x360 --portable'
```

Compare *instructions*, *branch misses*, *wall* and *IPC*; ignore any generic "cache miss %" it shows (§1's caveat).

**Safe to gate on** (median of 3 runs, fail only after two consecutive commits): (1) wall time per job ±3 %; (2) **instructions per frame** ±2 % (best early warning for the UI and interpreter); (3) **L2-dc-miss per kilo-instruction** ±10 % (the §1 replacement metric); (4) branch-miss % ±15 %; (5) **J per frame** (already recorded as `j_per_frame`) ±10 % — the perf/watt metric, present on all three machines (RAPL on xtx, powermetrics on mac). Never gate on the generic cache-miss ratio; no counter gates on m5-air (no counters) — wall + J/frame only.

---

## 6. Licence notes for every codebase cited

- **MacroEngine** (`github.com/kenjiShizuka8965/Macro`): zlib (`LICENSE`, `THIRD_PARTY.md`). All quoted code is the engine's own; the two diffs are suggestions against it.
- **Linux kernel perf** (`arch/x86/events/amd/core.c`, `tools/perf/pmu-events/arch/x86/amdzen3/*.json`): GPL-2.0 — **reading only**, to establish the generic-event mappings and umask meanings; no kernel code adapted (the encodings cited — 0xff60, 0x0964, 0x60/0xe8, 0x64/0x08, 0x64/0x01, 0x44/0x48, 0x45/0xff, 0x45/0xf0, 0x85/0x07, 0x29/0x07 — are hardware constants from AMD's documented PMU).
- **AMD PPR / AMD recommended Zen metrics**: vendor documentation, reading only; the `recommended.json` names are AMD's published metric definitions mirrored in the kernel tree.
- **poop** (`github.com/andrewrk/poop`): MIT — permissive; use the released binary unmodified (keep its notice if vendored). **raylib / rlsw** (ideas credited in `SoftwareRaster.cpp:1-4`): zlib — permissive, already credited in-file.
- **Vendored permissive libraries touched by this review** (per `THIRD_PARTY.md`): miniaudio (public domain / MIT-0), monocypher (ISC / public-domain fallback), Box2D, Box3D, ENet, meshoptimizer, SMAA (MIT), stb/qoi (public domain / MIT), zstd (BSD-3-Clause), Basis Universal, Draco, OpenXR, Vulkan headers (Apache-2.0), RGFW, minigamepad (zlib).
- **Copyleft**: no GPL/LGPL/MPL code is used or proposed for adaptation anywhere above; the kernel perf sources were read for facts only, per the brief's rule.

---

## 7. Ranked top 10 — ordered by (gain × frequency) ÷ effort

Effort: S (<1 day), M (days), L (week+). Perf-per-watt first, readable code second.

| # | Item | Gain | Frequency | Effort |
|---|---|---|---|---|
| 1 | UI per-frame recomputation: drop the `Style` copy in `LayoutNode`, layout dirty-check, cached wrapped lines (§3.2) | large — static UI frames collapse to the draw pass | every UI frame, all machines | S–M |
| 2 | counters.py event set (§1) | diagnostic unlock: makes every later fix measurable | every xtx CI job | S |
| 3 | History store/load swap instead of full-image copies (§3.4) | ~58–115 k L2 misses + 2 full-frame copies removed per gfx frame; direct J/frame win | every history-chain frame | S–M |
| 4 | Frame recording holds spans instead of copying vertex data (§3.3) | per-frame vertex copies + allocator churn gone in ui-gfx/lab3d | every recorded frame with programs | M |
| 5 | `Node` hot/cold SoA split (§3.1) | the structural fix for the 47–50 % jobs | every UI frame | L |
| 6 | Interpreter superinstructions + 2–4-segment batching (§4) | ~10–20 % instructions on the interpreter path (0.29 T of 2.03 T) | the CI's biggest instruction consumer | M |
| 7 | `laneOff` per-call local (§3.5) | correctness (data race) + one hot line de-contended | compute kernels with loops | S |
| 8 | ECS `Each` uses the built `pools[]`; single sparse probe (§3.7) | few % on entity systems; per-entity hash find gone | every system iteration | S |
| 9 | Job system: per-worker queues, exact wakes, padded `Range` atomics (§3.6) | wake-herd latency and idle power down on 31 workers | every `ParallelFor`, every frame | M |
| 10 | Mesh-path scratch reuse + audio single-pass/flat voice set (§3.8, §3.9) | allocator churn gone from the interpreter and audio paths | interpreter + audio frames | S–M |

Also worth doing when convenient: BVH leaf-ordered boxes, frame-path string-map interning, present zero-fill removal (§3.10, §3.4 end).
