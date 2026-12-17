# Brief for GLM: more patch tasks (each its own patch)

Same working rules as `2026-12-17-glm-css-patch.md`: start from the latest main and say which commit; C++20 and
MSVC-safe; no `thread_local`; no new dependencies; permissive sources only (name them in comments); tests in the
existing test files, checking numbers; run `zig build test -Doptimize=fast` and the wasm build; one patch file per
task with a short report (what you did, what you left out, the test output's last lines). Never include personal
data. Do the tasks in this order; each patch must apply on its own.

## Task 1: gfx standard library helpers (`lib/gfx/include/macro/gfx/lib/`, `lib/gfx/src/lib/`)

Your report F (`docs/research/reports/F_kernel_stdlib.md`) lists the formulas and sources. Add, as kernel-graph
builders like the ones in `lib/Math.hpp`:
- `Noise.hpp`: value noise, OpenSimplex2 2D/3D (CC0), Worley F1, fractal sum (octaves, lacunarity, gain).
- `Colour.hpp`: sRGB encode/decode, ACES fitted, AgX, Khronos PBR Neutral, OKLab to/from linear sRGB.
- `Sampling.hpp`: Hammersley, cosine hemisphere, GGX VNDF (Heitz 2018), spherical Fibonacci.
- `Pack.hpp`: octahedral normal encode/decode, RGBM, int8 unpack with the xor-0x80 sign trick.
- `Sdf.hpp`: sphere, box, capsule, torus, smooth min (quadratic).
- `Quat.hpp`: quaternion multiply, rotate, slerp (with the dot < 0 flip), from axis-angle.
Tests in `tests/gfx_tests.cpp`: run each helper in a small `f.Kernel` on the software backend, compare with a
C++ reference on a few hundred inputs, print the worst error. Use `PackHalf2`, `IDiv` and friends where they help.
Keep each helper short and commented with its source.

## Task 2: game utilities in core (`core/include/macro/core/`, `core/src/`)

From report F section 10: a generational handle pool (slotmap-style: index + generation, stale handles rejected),
timers (one-shot and repeating, several firings per long frame, pause), a double-buffered event queue (events live
for two updates, re-entrant-safe flush), and a small state machine with deferred transitions (requested in a handler,
applied next update; enter/exit callbacks). Check what already exists first (`Tween.hpp`, `Random.hpp`, the event bus)
and do not duplicate it. Tests in `tests/core_tests.cpp`, including the pitfalls the report names (generation
wrap-around, zero-duration timer, transition requested during a transition).

## Task 3: review leftovers (`docs/research/reports/` has no copy - the list is below)

Fix each, with a test where one is practical. The file:line references are from commit b60062e; find the current place.
1. `core/include/macro/core/SceneManager.hpp`: `StreamingGrid::Update` calls load/unload callbacks while iterating
   `m_cells`; a callback that adds a cell invalidates the iterator. Collect first, call after.
2. `core/src/Gltf.cpp`: KHR_texture_transform rotation is applied with the wrong sign (compare with the spec).
3. `core/include/macro/core/simd/VecMath.hpp`: `Exp` clamps at 88.37 but switches to +inf only above 88.72; use
   one threshold so the documented accuracy holds.
4. `core/src/FileSystem.cpp`: `OverlayMount::Write` keeps writing into lower layers when the first writable layer
   fails; it should stop at the first writable layer and report the failure.
5. `core/src/Json.cpp`: numbers out of range (`1e999`) parse as 0; make them a parse error.
6. `core/src/anim/Procedural.cpp`: the saccade-landed branch can never run (`InSaccade() && time >= duration`).
7. `modules/physics/src/PhysicsModule.cpp`: dynamic bodies with a Parent component get the parent transform twice;
   write the local pose (inverse parent world x body pose).
8. `apps/web/macro_webgpu.js`: raster and depth targets keyed by size are never evicted; the readback staging buffer
   leaks when `mapAsync` fails; `apps/web/macro_web.js`: the WebGL object table never reuses ids.
9. `core/src/DataChannels.cpp`: `Define` shrinks an existing larger channel; it should only grow.

## Task 4: tests into the default build

- The TAS app tests (`tests/tas/*.tas`) run only in CI's script; add a `zig build tas` step that runs them headless
  (look at how `tools/ci/ci_runner.py` runs them) and document it in the README's testing section.
- The fuzz harnesses (`zig build fuzz`): add a short-run mode (a few seconds per harness, fixed seeds) that
  `zig build test` can call, so a crash in a parser shows up in every test run.

## Task 5: per-frame allocations (performance, no behaviour change)

From the review's performance list, each with before/after numbers from a small benchmark you add:
- `core/src/Gltf.cpp` `UpdateWorld`: reuse its stack and visited buffers instead of allocating per call.
- `core/src/SpringBones.cpp`: the `rot` / `known` vectors rebuilt every step: make them members.
- `core/src/Profiler.cpp` and `core/src/FileSystem.cpp`: temporary `std::string` per lookup: use transparent hashing
  (`DataChannels.hpp` already has the pattern).
- `lib/gfx/src/SoftwareKernels.cpp` `RasteriseMeshes`: a `std::vector<float>` per triangle: write in place.
