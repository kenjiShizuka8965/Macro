# Brief for GLM: rendering features (gap analysis, then patches in stages)

Same working rules as the earlier briefs:
- Start from the latest main and say which commit you used.
- C++20, MSVC-safe, no `thread_local` in core, no `std::fstream` in code that builds for wasm.
- Log through the engine logger, never `stderr`.
- **Run what you write.** Paste the outputs of:
  - `zig build test -Doptimize=fast`
  - `zig build gfx-test -Doptimize=fast`
  - `zig build -Dtarget=wasm32-wasi -Doptimize=fast --prefix /tmp/webrel`
  - the new feature's test or scene.
  A feature that was never run doesn't count.
- **One feature per patch**, each with its own tests. Stage 1 is a document only; each stage-2 item is a separate
  patch.

## Where the renderer stands (verified 21 Dec)

**The renderer is `lib/gfx`:**
- frames are graphs of nodes;
- a compiler (Compiler.cpp) turns them into plans;
- backends: Vulkan (SpirvEmitter), Metal (MslEmitter), WebGPU (WgslEmitter), software (SoftwareBackend + SoftwareKernels);
- per-node work is written once in the kernel language (`core/include/macro/core/gfx/Kernel.hpp`) and emitted for each backend.

**The 3D front end:** `modules/render/src/gfx/GfxScene3D.cpp`, with the GL path in `modules/render/src/gl/GLScene3D.cpp`.

**Has:**
- PBR with glTF extensions: clearcoat, sheen, transmission, volume, iridescence, anisotropy;
- normal and occlusion maps, IBL, lightmaps, ACES tone mapping;
- shadow maps with PCF, fog (`effects/Fog.cpp`), SMAA and a CRT effect;
- ray-traced reflections and shadows (`lib/RayTracing.cpp`);
- particles, fluids, XPBD cloth, neural cloth;
- instancing, skinning, morph targets, LODs, gaussian splats, foveated rendering.

**Doesn't have** (none of these appear anywhere):
- height maps of any kind: parallax / parallax occlusion mapping, displacement, terrain from a height field;
- bloom, ambient occlusion (SSAO / GTAO), screen-space reflections, temporal AA, depth of field, motion blur;
- contact shadows, cascaded shadow maps (check: PCF exists; are there cascades?), volumetric light / god rays;
- physically based sky / atmosphere (check what "sky" in GfxScene3D is), water / ocean, decals, screen-space subsurface scattering.

## Stage 1: the document (`docs/research/rendering-features.md`)

**For each missing feature:**
- what it is;
- what it costs on GPU and CPU (per-pixel samples, passes, memory);
- how it maps onto gfx's model, i.e. which nodes, which kernels, and what the compiler can fuse;
- the reference implementation to follow, with paper or talk titles and permissive code;
- whether the software backend can afford it (it must at least run; quality may drop);
- how WebGPU and Metal handle it;
- test strategy: numeric checks, no golden images. For example: AO darkens creases but not flat walls; POM shifts texture coordinates by the expected amount at a grazing angle.

**Order the list by value per cost.** Priorities are performance per watt first, then how easy the result is to learn.

**Pay particular attention to height maps:**
- parallax occlusion mapping in the PBR material (glTF has no standard height texture: propose how to carry it, e.g. `extras` or a `MACRO_materials_height` extension, and what Blender exports);
- per-pixel displacement versus compute-shader mesh displacement (gfx has no tessellation stage: say whether it should get one or use compute);
- height-field terrain with geometry clipmaps or CDLOD, with physics collision from the same height data (Box2D / Box3D height fields?).

## Stage 2: patches, in the order stage 1 recommends

The likely first ones are:
- POM heightmaps;
- GTAO;
- bloom;
- TAA (with the jitter that foveation and VR need);
- terrain.

Each patch needs:
- the feature on every backend (or a stated, logged fallback);
- a setting in the engine's settings, with the right restart / live flag;
- a `lab3d --scene gallery` toggle and log line, so a TAS script can switch it and check the log;
- gfx tests with numeric checks;
- one line in `docs/Features.md`.
