# Brief for GLM: an offline path tracer for baking, and cheaper selective real-time RT (22 Dec 2026)

This is research and design only. Do not write engine code; pseudo-code and formulas are welcome.

Deliver one markdown report (under about 5,000 words) with:
- the techniques, with formulas or pseudo-code;
- costs in numbers;
- what fits our engine and what does not;
- sources with links;
- a licence note for every codebase.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public). A C++20 engine.
- **GPU IR:** GPU work is written as "kernel graphs", a small IR in C++ (`core/include/macro/core/gfx/Kernel.hpp`),
  lowered to SPIR-V (Vulkan), MSL (Metal), WGSL (WebGPU) and a CPU interpreter.
- **IR limits:**
  - float4 values;
  - Loop / LoopWhile up to 4096 iterations, with multiple float4 loop carries;
  - storage buffers;
  - workgroup memory of 4096 words in groups of 64 (not allowed inside LoopWhile);
  - no subgroup ops;
  - no recursion and no function calls (everything inlines).
- **Ray tracing today:** `lib/gfx/include/macro/gfx/lib/RayTracing.hpp`, `lib/gfx/src/lib/RayTracing.cpp`.
  - `RtTrace(k, nodes, triangles, origin, dir, tMax, anyHit)` returns (t, triangle, u, v).
  - It uses hardware ray queries on Vulkan where available, and otherwise a compute walk: a binary BVH, stackless
    with miss links, about 30× slower than the hardware.
- **Measured:** 7900 XTX hardware 6.2 G coherent rays/s; compute 0.21 G; Apple M5 hardware 1.19 G; M1 0.14 G.
- **How the renderer uses RT** (`modules/render/src/gfx/GfxScene3D.cpp`, look for `RtUse`): RT sun shadows instead of
  the shadow map, and one glossy reflection ray per pixel inside a foveated region below a roughness cut-off. There
  is no denoiser, no temporal accumulation, and no scene depth texture or motion vectors yet.
- **Policy:**
  - RT in live games is only an enhancement over raster.
  - Full path tracing is for asset baking: lightmaps, light probes, AO, reflection captures.
  - Baking should be deterministic so jobs can be split across machines on a trusted LAN (the engine has p2p
    networking and blob transfer).

## Questions

### A. The baking path tracer

- **Core:** unidirectional path tracing with next-event estimation and MIS; Russian roulette; light sampling for many
  lights (light BVH or alias tables); glTF PBR materials (metallic-roughness GGX, plus sheen, clearcoat and
  transmission later).
- **Restructuring for our IR:**
  - wavefront (one kernel per bounce stage, ray queues in storage buffers) vs megakernel;
  - which suits a no-recursion, LoopWhile-only IR, on discrete GPUs and on Apple tile GPUs.
- **Lightmaps:**
  - chart UV unwrapping (xatlas is MIT);
  - texel-to-world rasterisation;
  - seam handling, dilation;
  - directional formats: SH L1, ambient + dominant direction;
  - storage and compression.
- **Probes:** SH L2 vs octahedral irradiance plus visibility (DDGI-style); placement; leak prevention.
- **Denoising for bakes:** Intel Open Image Denoise is Apache-2.0. How to integrate it as an optional CPU step, and
  what a GPU-only fallback could be. Sample counts needed to reach "clean" with and without it.
- **Determinism:**
  - seeds per texel / probe;
  - order-independent accumulation (integer or Kahan);
  - splitting jobs by chart or probe batch so any machine produces bit-identical results;
  - how to verify that.
- **Expected cost:** how long a 1M-triangle scene with 4 MB of lightmap texels at 1024 spp takes on a 7900 XTX with
  hardware ray queries, and on our compute walker.

### B. Cheaper selective real-time RT

The user's idea: trace only part of the pixels where RT helps, in a dither or checkerboard pattern, and reconstruct
the rest.

- **Evaluate:**
  - checkerboard / interleaved sampling (1/2, 1/4, 1/16 pixels per frame);
  - blue-noise masks;
  - variable-rate selection by "benefit": roughness, normal variance, distance, fovea, temporal stability;
  - stochastic per-pixel ray budgets.
- **Reconstruction without motion vectors first** (we do not have them yet), then with them:
  - spatial joint-bilateral upsampling guided by normals/roughness;
  - temporal accumulation for static cameras;
  - SVGF-lite, ReBLUR-lite.
- **Quantify:**
  - quality (any published error metrics);
  - savings at 1080p on the numbers above;
  - visible artefacts (crawl, ghosting) and how games hide them.
- **Pixel selection inside a fragment program in our IR:** today non-selected pixels trace a degenerate ray that
  exits after one box test. Say whether a separate compute pass over a compacted pixel list beats that.

### C. Order of work

Propose an order of work that shares code between the bake tracer and the real-time path. For example: AO →
accumulation/denoise → lightmaps → probes.

## Licence rule

Only permissive code (MIT, BSD, zlib, Apache-2.0, public domain) may be adapted. GPL / LGPL / non-commercial sources
are for reading only, and must be marked as such. Give a licence note for every codebase you cite.
