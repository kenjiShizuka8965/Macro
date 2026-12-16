# lib/gfx layout

- `include/macro/gfx/*.hpp`, `src/*.cpp`: the gfx core: frames, the compiler, emitters (SPIR-V, MSL, WGSL), backends (vulkan/, metal/, webgpu/, software). Nothing game-specific lives here.
- `include/macro/gfx/lib/`, `src/lib/`: the gfx standard library, made of reusable building blocks:
  - `Math.hpp`: vectors, activations, hashing, colour;
  - `Nn.hpp`: dense and LayerNorm compute layers;
  - `RayTracing.hpp`: the BVH and the trace loop.
  If a helper is defined in two places, move it here.
- `include/macro/gfx/effects/`, `src/effects/`: user-space effects and simulations built on the core and lib: Antialias (SMAA / FXAA), Crt (+ signal path), Fog (froxels), Particles, Xpbd (cloth / hair), Fluid (PBF), Nedo (neural cloth). Renderers (modules/render) compose them; games can call them directly.

Effects depend on lib and core, lib depends on core, and core depends on nothing above it.
