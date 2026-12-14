# Shader survey: what open-source Vulkan-era renderers use, and what they sacrifice

*Notes, 5 December 2026. Script: `docs/research/shader_survey.py` (re-runnable; corpus fetched with sparse git clones,
not stored in the repo).*

## Corpus

| Repo | Files | Lines | What it is |
|---|---|---|---|
| KhronosGroup/Vulkan-Samples | 588 | 18k | official samples (GLSL, HLSL, Slang) |
| SaschaWillems/Vulkan | 529 | 18k | the classic sample collection |
| godotengine/godot (renderer_rd) | 107 | 21k | full engine, forward clustered + mobile |
| google/filament | 41 | 4k | mobile-first PBR engine |
| bevyengine/bevy (WESL) | 105 | 13k | WebGPU-first engine |
| AMD FidelityFX SDK (FSR 3, SPD, denoisers) | 93 | 17k | vendor effect library, HLSL+GLSL headers |
| turanszkij/WickedEngine | 355 | 33k | feature-rich hobby/indie engine, DX12 + Vulkan |
| EmbarkStudios/kajiya | 180 | 13k | ray-traced GI research renderer |
| zeux/niagara | 15 | 1k | compact GPU-driven renderer (meshlets, culling) |
| nvpro-samples/vk_mini_path_tracer | 12 | 0.4k | tutorial path tracer |
| libretro/slang-shaders (crt) | 341 | 37k | CRT emulation shaders (RetroArch format, GLSL-based) |

## Feature use (% of shader files that use the feature at least once)

| Feature | khronos | willems | godot | filament | bevy | ffx | wicked | kajiya | niagara | crt |
|---|---|---|---|---|---|---|---|---|---|---|
| push constants | 16 | 9 | **64** | 0 | 6 | 0 | 0 | 1 | **86** | **75** |
| shared memory | 1 | 0 | 9 | 0 | 7 | 2 | 9 | 5 | 13 | 0 |
| subgroup / wave ops | 0 | 0 | 2 | 0 | 0 | 5 | 6 | 2 | 0 | 0 |
| fp16 | 2 | 0 | 6 | 12 | 0 | **25** | **25** | 0 | 0 | 2 |
| atomics | 0 | 0 | 7 | 0 | 12 | 7 | 8 | 3 | 20 | 0 |
| image store / UAV | 6 | 6 | 37 | 0 | 12 | 11 | 40 | **50** | 46 | 0 |
| ray queries / RT | 3 | 4 | 0 | 0 | 0 | 0 | 0 | 8 | 6 | 0 |
| specialization consts | 9 | 4 | 6 | 0 | 0 | 0 | 0 | 0 | 40 | 0 |
| mesh / task shaders | 2 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 13 | 0 |

File-level percentages understate features declared once in a shared header (Wicked's bindless tables, for example).
Workgroup sizes: **64 threads** is by far the most common (179 of ~270 declarations), then 256; 8×8 tiles for image
work. Bindless and buffer device address appear rarely in sample code but are central in Wicked and kajiya.

## What they sacrifice, and what we can do instead

### 1. Permutation explosion and the stutter it causes
- Godot's main forward shader branches on **80** distinct preprocessor macros; Bevy's PBR shaders on dozens
  (`BINDLESS` 69 times, `SKINS_USE_UNIFORM_BUFFERS`, bind-group split/combine variants); Filament up to 27 per file.
- Godot's workaround: an **ubershader** that reads its "specialisation" switches from push constants, so a new
  material draws immediately, while a specialised pipeline compiles in the background and replaces it.
- **Ours:** pipelines known at build time (the frame compiler sees every program and every variant it can produce),
  compiled at build/install time and cached; device capabilities are handled by *lowering in the compiler*, not by
  `#if` branches in shader source.

### 2. Hand-maintained variant matrices
- AMD's single-pass downsampler (SPD) builds a 12-level mip chain in **one dispatch** (an atomic counter makes the
  last workgroup finish the small mips): hand-made fusion. But it exists in up to 8 hand-written variants: fp16/fp32 ×
  wave ops/shared memory × GLSL/HLSL. FSR has the same structure.
- Wicked Engine keeps every ray-traced effect twice: compute BVH traversal and a hardware ray-query version.
- **Ours:** write the algorithm once (C++ ops or Slang); the compiler generates the variants from the capability
  table (wave vs shared memory, fp16 vs fp32, hardware vs compute ray traversal) and autotuning picks between them.

### 3. Precision is device-dependent, so it should not be hard-coded
- FidelityFX and Wicked use fp16 in about a quarter of their files; Filament uses `mediump` everywhere (mobile).
- But **Pascal consumer GPUs (our GTX 1060 baseline) run fp16 arithmetic at a tiny fraction of fp32 speed**, so fp16
  maths is a large loss there, while it is a gain on phones, the Steam Deck and newer desktop GPUs. fp16 *storage*
  (halving memory traffic) helps everywhere.
- **Ours:** precision is a schedule decision: fp16 storage by default where quality allows; fp16 arithmetic only where
  the capability table says it is fast (or autotuning measures it to be).

### 4. Full-screen pass chains (bandwidth = power)
- High-end CRT presets (crt-royale, crt-guest-advanced) run **12 full-screen fragment passes**, some presets up to
  26: linearise → scanlines/interlace → bloom approximation → separable blurs → mask resampling → mask apply →
  bright-pass → bloom blurs → curvature/convergence. RetroArch's format has no compute; several presets use 8-bit sRGB
  intermediates to save bandwidth, at a cost in precision (banding in glow tails).
- **Ours:** pointwise and small-neighbourhood steps fuse into tiles; separable blurs and mip chains become SPD-style
  single dispatches. Estimated 12 passes → 4–5, with fp16 intermediates. This is the first real test of the compiler.

### 5. GPU-driven rendering on older hardware
- niagara: two-phase occlusion culling (a `LATE` specialisation constant), LOD chosen on the GPU from each mesh's
  error metric, a frustum test checking two planes at once by symmetry, meshlets with task/mesh shaders. Sun shadows
  are ray-traced with hardware ray queries on a **checkerboard** (half the pixels), then filled and blurred.
- Meshlet culling needs mesh shaders (not on our baseline); the same culling works with compute + indirect draws.
- **Ours:** compute culling + indirect draws as the baseline path, mesh shaders as a capability-selected variant;
  checkerboard/half-resolution tracing + fill + blur as a reusable schedule for any expensive per-pixel effect.

### 6. Ray tracing without RT hardware
- Wicked builds a BVH on the GPU **every frame** with Karras's 2012 parallel linear-BVH method (Morton codes, then
  a parallel tree build), with a 32-entry traversal stack in workgroup shared memory. Fast to build, lower tree
  quality than SAH; the whole scene appears to be rebuilt each frame.
- kajiya and niagara simply require hardware ray tracing.
- **Ours:** two levels: per-mesh BLAS built once with SAH (high quality, offline or at load), a small TLAS rebuilt
  each frame (linear-BVH style is fine at that size), refit for deforming meshes; the same traversal code compiled for
  compute and for hardware ray queries.

### 7. Capability limits leaking into shader code
- Bevy: storage buffers missing on WebGL2 → per-object data in fixed-size uniform arrays
  (`PER_OBJECT_BUFFER_BATCH_SIZE`); bind-group splitting to fit WebGPU limits; separate bindless/non-bindless paths.
- **Ours:** the heap-offset model (one storage buffer) and tiered texture tables are decided by the backend and the
  compiler; game shaders see `GpuPtr<T>` and texture indices on every tier.

### 8. Things they do well that we should copy
- Push constants as the per-draw root (Godot, niagara, RetroArch): exactly our 4-byte root offset.
- Specialisation constants for *phases and quality levels* (niagara `LATE`, `QUALITY`): ours become compile-time
  variants chosen by the compiler.
- 64-thread workgroups and 8×8 tiles as defaults; autotuning can move off them per device.
- RetroArch's preset format (a list of passes with scale rules and history/feedback buffers) is a nice, learnable
  description of a post-processing chain: close to our layer-1 frame description already.

## Open items
- Measure, not estimate, the CRT fusion win once the software and Metal backends exist (watts on the M5, ms on a
  1060-class GPU).
- Read FSR 3's temporal upscaler in depth before writing our upscaler (motion vectors, disocclusion, lock masks).
- Identify the Valve shadow paper the user remembers.
