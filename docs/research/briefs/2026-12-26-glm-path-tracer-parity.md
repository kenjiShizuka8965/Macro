# Brief for GLM: path tracer and baker feature parity with Blender Cycles (26 Dec 2026)

This is research and review only. Do not write engine code. Suggestion diffs are welcome, clearly marked.

## What to deliver

One markdown report, under about 6,000 words:

- **A parity table against Cycles:** feature | Cycles has it (file / function) | we have it (file / function, or "no") | what it
  takes in our kernel model | size (S / M / L) | verdict (now / later / never, and why).
- **A ranked build order** for the first fifteen items, by visible gain per unit of work. The target is the Amazon
  Lumberyard Bistro *interior with wine* scene (NVIDIA ORCA, CC-BY 4.0): wine glasses, bottles, lamps, many textures,
  1.29 M triangles.
- **A short EEVEE section:** what its raster tricks would add to our real-time renderer (not the path tracer).
- **Sources with links:** Cycles source (paths into `intern/cycles/`), papers, talks.

Licences:
- Cycles is Apache 2.0. Pointing at its code is fine, with the notice we must carry.
- EEVEE (Blender proper) is GPL. Ideas only: no code, no close paraphrase.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public), C++20.
- **Path tracer:** `modules/render/src/gfx/GfxScene3D.cpp`, the "3D path trace" kernel. Search for `PathLightAt`,
  `SobolOwen4`, `TerminatorShift` and `PathAlbedoAt`.
  - BVH: `lib/gfx/include/macro/gfx/lib/RayTracing.hpp`. A binned-SAH 4-wide tree walked in compute, with hardware ray
    queries where present.
- **Lightmap baker:** `lib/gfx/src/lib/Lightmap.cpp`, unwrapper `core/src/render/Unwrap.cpp`, scene bake
  `modules/render/src/gfx/BakeLightmap.cpp`.
- **Kernel model:** kernels are C++ expression graphs (`core/include/macro/core/gfx/Kernel.hpp`), fully unrolled.
  - No recursion, no dynamic loops except `k.Loop(count, ...)`, no function pointers.
  - Storage buffers are read and written as vec4 words.
  - Read `docs/design/GpuInterface.md` before proposing anything that needs a feature we lack.

### What the path tracer does today

- **Surfaces:** diffuse plus a glossy GGX lobe, picked stochastically (`mix(0.04, 1, metallic)`). Base-colour textures
  (up to 8 distinct, bilinear). Emissive triangles.
- **Lights:** all lights sampled, one per bounce (next-event estimation, uniform pick), with the raster's falloff:
  window² / (d² + 1) and smoothstep spot cones.
- **Sampling:** Sobol-Burley 4-D sets with Owen scrambling, Russian roulette from bounce 3, and Hanika's shadow
  terminator fix.
- **Features:** per-pixel feature images (albedo, normal, distance, direct light, world position) for neural training.
- **Missing:** transmission, refraction, volumes, area-light sampling, MIS between BSDF and light sampling, depth of
  field, motion blur, adaptive sampling and a denoiser.

## Questions

1. **Glass and liquids:**
   - A dielectric BSDF with Fresnel, refraction, total internal reflection and rough transmission (Walter 2007).
   - Thin-walled versus solid.
   - Wine inside a glass: nested dielectrics and priorities, as Cycles handles them.
   - Absorption (Beer's law) and dispersion: worth it?
   - What breaks in a fully unrolled kernel, and how does Cycles' integrator state machine
     (`integrator/*.h`) map onto it?
2. **Caustics:** the light a glass focuses onto a table.
   - Cycles' manifold next-event estimation (MNEE, `shade_surface` / `mnee.h`), light tracing, photon mapping.
   - Which is feasible for us, at what cost, and which would a real-time neural cache learn best from?
3. **Lights:**
   - Area, mesh and environment lights with importance sampling.
   - Cycles' light tree (Alejandro Conty / Brecht's 2023 work) versus our uniform pick.
   - MIS: the one-sample or two-sample form for an unrolled kernel.
4. **Principled BSDF parity:** Cycles 4.x layers (sheen, coat, subsurface, thin film, anisotropy, specular tint), and
   which ones matter for Bistro.
   - Our raster already has many of them, as `Material3D` KHR extensions. List what to carry into the path tracer and
     in what order.
5. **Sampling and convergence:**
   - Adaptive sampling (Cycles' per-pixel noise estimate).
   - Blue-noise dithered sampling (Cycles 4.2).
   - Path guiding (Cycles uses Intel's Open PGL): is a GPU-friendly variant realistic for us?
6. **Denoising:**
   - OpenImageDenoise: licence Apache 2.0; CPU and GPU builds.
   - What a small learned denoiser of our own needs, using our feature images as guides.
   - Compare their quality and cost on our machines (7900 XTX, M5 Air, Mac mini).
7. **Volumes:**
   - Homogeneous and heterogeneous media, delta and ratio tracking.
   - What Cycles does, and what a real-time smoke volume (a separate brief) could share.
8. **Scale for Bistro:**
   - 1.3–2.8 M triangles. BVH memory and build time, and our 150k-triangle default cap.
   - Instancing in the BVH (two-level), texture counts (hundreds) versus our 8-slot limit: bindless? an atlas? a
     virtual texture?
   - FBX import: we have a parser in core. Check whether it handles Bistro's FBX, or say what fails.
9. **Baker parity:** Cycles' baking (normal, AO, combined, selected-to-active) against our lightmap baker:
   - What we lack: seam stitching, a directional / SH lightmap, BC6H output, denoising.

## Measuring

- The CI results (`ci-results` branch, `results/<machine>/latest.json`) carry the per-machine test output. Our path
  tracer tests are `TestPathTracer*` and `TestNeuralRenderer` in `tests/module_tests.cpp`, run with
  `zig build module-test -- --only=path`.
- Prefer numbers you can cite; mark estimates as estimates.
