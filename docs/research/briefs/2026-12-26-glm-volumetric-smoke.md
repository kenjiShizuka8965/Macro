# Brief for GLM: CS2-style volumetric smoke (and what it shares with fog and clouds) (26 Dec 2026)

This is research and review only. Do not write engine code. Suggestion diffs are welcome, clearly marked.

## What to deliver

One markdown report, under about 4,000 words:

- **How Counter-Strike 2's smoke grenades work**, as far as public sources show: Valve's talks and posts, the
  developer-console variables, credible reverse-engineering write-ups.
  - Mark clearly what is confirmed and what is inferred.
- **A design for our engine,** step by step, with data sizes and per-frame costs.
- **Sources with links.**

## What we think we know (confirm or correct)

- The grenade floods a voxel grid outward from where it lands, up to a volume budget.
- World geometry blocks the fill, so smoke pours through doors and windows and fills rooms from the point of release.
- The filled voxels are rendered as a ray-marched volume with animated noise, lit by the scene.
- Bullets carve temporary tunnels and HE grenades blow holes, and the volume refills afterwards.
- Gameplay (line of sight, AI) reads the same field.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public), C++20.
- **GPU stack:** compute kernels as C++ expression graphs (`core/include/macro/core/gfx/Kernel.hpp`,
  `lib/gfx/include/macro/gfx/Frame.hpp`). Storage buffers, atomics, `k.Loop`. Ray tracing against a BVH:
  `lib/gfx/include/macro/gfx/lib/RayTracing.hpp`.
- **Already volumetric, or close:**
  - fog: `lib/gfx/src/effects/Fog.cpp`;
  - atmosphere with aerial perspective: `modules/render/src/gfx/Atmosphere.cpp`;
  - a radiance sweep for 3D light propagation: `lib/gfx/src/lib/RadianceSweep.cpp`;
  - fluid simulation (SPH-style, `lib/gfx/src/sim/Fluid.cpp`) and particles (`lib/gfx/src/sim/Particles.cpp`).
- **Physics and gameplay:** 3D physics in `modules/physics3d` (Box3D); projectiles in `core/include/macro/core/Projectiles.hpp`.
- **Renderer:** `modules/render/src/gfx/GfxScene3D.cpp`, a forward renderer with clustered lights and shadow maps.

## Questions

1. **The fill:**
   - Breadth-first flood on the GPU or CPU, and the voxel size.
   - How to voxelise the level (offline, or on the fly around the grenade from the BVH or physics).
   - How the budget and spread rate shape the look.
   - Determinism for multiplayer: should the fill run on the server or in lockstep? What does CS2 replicate?
2. **Rendering:**
   - Ray-march step counts, noise (3D or curl), and edge softening at the voxel boundary.
   - Lighting: shadow-map lookups, the radiance sweep, or a few light samples.
   - Temporal reprojection, and half or quarter resolution plus upsampling.
   - Cost at 1080p on a 7900 XTX and an M5 Air.
   - Interaction with transparency and our order-independent transparency (OIT) path.
3. **Interaction:**
   - Carving by bullets (a capsule along the ray clears density, then refills), blast holes, wind, and smoke drifting
     through a door as it opens.
   - How CS2 keeps it readable for gameplay (no smoke peeking).
4. **Sharing:** what a general "volume field" component (smoke, fog banks, fire smoke, dust, gas, clouds) would look like,
   so the grenade is one user of it.
5. **First version:** the smallest thing that looks right, for a demo scene in `apps/lab3d`, and what to leave for later.
