# lib/gfx layout

- `include/macro/gfx/*.hpp`, `src/*.cpp`: the gfx core: frames, the compiler, emitters (SPIR-V, MSL, WGSL), backends (vulkan/, metal/, webgpu/, software). Nothing game-specific lives here.
- `include/macro/gfx/lib/`, `src/lib/`: the gfx standard library, made of reusable building blocks:
  - `Math.hpp`: vectors, activations, hashing, colour;
  - `Nn.hpp`: dense and LayerNorm compute layers;
  - `RayTracing.hpp`: the BVH and the trace loop.
  If a helper is defined in two places, move it here.
- `include/macro/gfx/effects/`, `src/effects/`: visual passes with no world state of their own: Antialias (SMAA / FXAA), Crt (+ signal path), Fog (froxels). You call them inside a frame.
- `include/macro/gfx/sim/`, `src/sim/`: simulations that own state and step with a timestep: Particles, Xpbd (cloth / hair), Fluid (PBF), Nedo (neural cloth). You keep their state struct and step them each frame.
- Renderers (modules/render) compose both; games can call them directly. Dependencies: effects, sim -> lib -> core.

Effects depend on lib and core, lib depends on core, and core depends on nothing above it.
