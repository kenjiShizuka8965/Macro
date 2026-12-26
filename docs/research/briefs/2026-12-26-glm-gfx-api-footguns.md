# Brief for GLM: gfx frame-graph API review - footguns, ordering hazards, lifetime traps (26 Dec 2026)

This is a review only. Do not write engine code. Suggestion diffs are welcome, clearly marked.

## What to deliver

One markdown report, under about 5,000 words:

- **One entry per hazard you find:**
  - how a caller trips on it (a minimal snippet);
  - what goes wrong: silently wrong results, a crash, or slowness;
  - where in the code it comes from (file:line);
  - a fix ranked by effort: a compiler or runtime fix that removes the hazard; an assert or validation that catches it;
    a documentation-only fix.
- **A ranked top ten** by how likely a new user is to hit it multiplied by how bad it is.
- **Run it as a review of the API surface** a game programmer sees, not a line-by-line audit.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public), C++20.
- **Frame graphs:** `lib/gfx/include/macro/gfx/Frame.hpp` (`FrameBuilder`: Kernel, Compute, Storage, History,
  Readback, Raster...). Kernel IR: `core/include/macro/core/gfx/Kernel.hpp`. Compiler (fusion, slot aliasing,
  reordering): `lib/gfx/src/Compiler.cpp`. Barriers: `lib/gfx/src/Barriers.hpp`. Renderer and plan cache:
  `lib/gfx/src/Renderer.cpp`.
- **Developer switches:** `lib/gfx/include/macro/gfx/Switches.hpp`.

## Hazards we have hit ourselves (start here, then look for their relatives)

1. **Same-name storage in one frame:** `f.Storage("x", n)` called twice in one frame makes two nodes, and the second is
   not ordered after compute steps that wrote the first.
   - We read back stale weights this way (`lib/gfx/src/lib/NeuralField.cpp`, `MlpGpuTrainer::Record` now returns its
     handle).
   - Should `Storage` de-duplicate by name within a frame, or should the compiler order all nodes that share a
     persistent name? Look at `FrameBuilder::Storage` in `lib/gfx/src/Frame.cpp` and the dependency tracking in
     `Compiler.cpp`.
2. **Data lifetime:** `Storage(name, words, data, version)` keeps a span, not a copy, until the frame ends. A local
   vector passed in read back as zeros (fixed in `GfxScene3D.cpp` by keeping the vector in `PathState`).
   - Should it copy small uploads, or assert in debug when the data changes before `EndFrame`?
3. **Clipping:** the scene's shown image is tone-mapped and clipped at 1.0 on SDR outputs, so training on it was wrong.
   Is there a clear way to get the scene-referred (HDR) image, and is that obvious from the API?
4. **Spare threads:** when a GPU rounds a dispatch up, threads past the end alias real words. We redirect them to spare
   words (`MlpGpuTrainer`).
   - Does `Compute` guarantee exact thread counts on every backend?
   - Should the runtime mask out the extra threads?
5. **Same-name kernels:** the plan cache keys on kernel names plus frame shape, and the lambda's captured values are
   baked into the generated code. We add suffixes (" t4", " hash") when captured values change the code.
   - Is that enforced anywhere? Can a stale program be reused when only a captured value changed?

## Also look at

- `History` / `StoreHistory` pairing, readbacks of images that alias, the `version` semantics of `Storage`,
  `DisjointWrites` misuse, and uniforms versus captured constants.
- The difference between kernels (image outputs, may be fused away) and compute steps (always run).
- What `zig build gfx-test -- --dump-spirv=DIR` and `--set dev.gfx.debug=1` reveal, and whether a "validate my frame"
  mode would catch the list above.
