# Brief for GLM: performance audit of MacroEngine's CI results against the hardware (22 Dec 2026)

This is review and analysis only. Do not write engine code. Patches as diffs in the report are welcome, but they must
be small and clearly marked as suggestions.

## What to deliver

One markdown report, with section 4 as its own report if it gets long. Each finding needs:
- **Measured:** the CI line, quoted with machine, commit and file.
- **Expected:** what this hardware should reach on this workload, with the arithmetic (peak FLOP/s, bandwidth, ray
  rate etc. from vendor specs or published benchmarks), and a link for every number you did not compute yourself.
- **Gap:** the ratio between measured and expected.
- **Cause:** the most likely cause, from reading the code. Give file:line and say why.
- **Fix:** what would close the gap, and how sure you are.

End with a ranked list of the top 10 opportunities, ordered by (expected gain × how often the op runs in a frame) ÷
effort.

The engine's priority is performance per watt first, then readable code.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public, branch `main`).
- **Language and IR:** a C++20 game engine. GPU work is written once as "kernel graphs", a small IR built in C++
  (`core/include/macro/core/gfx/Kernel.hpp`), and lowered to:
  - SPIR-V for Vulkan (`lib/gfx/src/vulkan/`, `lib/gfx/src/SpirvEmitter.cpp`);
  - MSL for Metal (`lib/gfx/src/metal/`, `MslEmitter.cpp`);
  - WGSL for WebGPU;
  - a software interpreter on the CPU (`lib/gfx/src/Software*.cpp`).
- **IR features:** float4 values, loops (at most 4096 iterations), storage-buffer load / store / atomics, textures,
  vertex and fragment stages, compute, and workgroup memory (`KernelContext::Shared`; kernels that use it run in
  groups of 64). Check in Kernel.hpp which subgroup ops exist, if any; there may be none.
- **Library of compute building blocks:** `lib/gfx/src/lib/` (matmul, scan, sort, ray tracing, dtypes / quantisation,
  FFT and so on).
- **Renderers:**
  - `modules/render/src/gfx/` is the gfx renderer (GfxScene3D.cpp etc.).
  - `modules/render/src/gl/` is the OpenGL renderer.

## Where the CI results are

The results are on the branch `ci-results` of the same repository:
- `results/<machine>/latest.json` is the newest run.
- `results/<machine>/<commit>.json` holds earlier runs, one per commit.
- Each JSON has `host` (CPU, GPU, RAM, OS, driver, Vulkan extensions) and `jobs.<name>.metrics` (text lines).

The jobs that matter here:
- **`ops`:** one line per GPU op, timed alone on the GPU and on the software backend. For example:
  `op rt.trace (gpu): 0.169 ms, 6217.84 Mrays/s, 84.061 mJ/op`.
  - Produced by `apps/gfx_demo/op_bench.cpp` and run by `tools/ci/ci_runner.py` (look for "op_bench").
  - Each op's workload size and description are in op_bench.cpp.
- **Others:** `stress`, `render-validate`, `test`, `usage`, `coverage` (frame times, scene timings, power), and
  `health` (code size).
- **Energy:** lines show "mJ/op". Power comes from `runtime/src/PowerSampler.cpp` (Linux hwmon / RAPL; macOS
  powermetrics). Check how it is attributed.

The machines:

| Machine | CPU | GPU | Driver / API |
|---|---|---|---|
| xtx-linux | Ryzen 9 5950X (16 cores, AVX2) | Radeon RX 7900 XTX (Navi 31, RDNA3) | RADV Mesa 26.2, Vulkan 1.4 (KHR_ray_query, cooperative_matrix) |
| macmini | Apple M1 (8 cores) | M1 GPU | Metal |
| m5-air | Apple M5 (10 cores, SME2) | M5 GPU | Metal |

## Questions to answer

### 1. Ray tracing (do this one first)

Our numbers on the 7900 XTX: 1024² rays into a 20k-triangle BVH, from one origin through a 1.2-wide frustum.

| Op | Time | Rate | Path |
|---|---|---|---|
| `rt.trace` (closest hit) | 0.169 ms | 6.2 G rays/s | hardware ray query |
| `rt.shadow` (any hit) | 0.141 ms | 7.4 G rays/s | hardware ray query |
| `rt.trace.compute` | 5.0 ms | 0.21 G rays/s | our compute BVH walk |
| `rt.shadow.compute` | 2.5 ms | 0.42 G rays/s | our compute BVH walk |

- **The web benchmark:** raytrac.ing reports 19.6 G rays/s for this GPU. That number comes from a WebGL2 path
  tracer, so it cannot use RT cores. Find out its scene and what it counts as a ray, then explain how it compares
  with ours. We think it is tiny analytic geometry, so it is not comparable, but please verify.
- **Expected rates:** what should RDNA3 hardware ray queries reach for (a) coherent primary rays, (b) incoherent
  rays such as diffuse bounces or AO, on a 20k-triangle and a 1M-triangle scene? Use published figures
  (AMD / GPUOpen, papers, benchmarks).
- **Is our benchmark meaningful?**
  - 1M rays finish in 0.17 ms. Is that launch-, fill- or traversal-bound?
  - Should the op use more rays, incoherent directions and a bigger scene?
  - Propose a better set of RT benchmark ops.
- **The compute walker** (`lib/gfx/src/lib/RayTracing.cpp`, `lib/gfx/include/macro/gfx/lib/RayTracing.hpp`): a binary
  BVH, binned SAH, leaves of up to 4 triangles, flattened depth-first with "miss" links and walked stacklessly in a
  LoopWhile. Closest hit cannot visit children nearest-first. Hardware is 30× faster. What would a state-of-the-art
  compute traversal reach, and what changes get there? Consider:
  - wide BVH (BVH4 / BVH8, compressed nodes);
  - a short stack in workgroup memory;
  - ordered traversal;
  - restart trails;
  - treelet / CWBVH layouts;
  - watertight vs fast triangle tests.

  Fit the changes to our IR's limits.
- **How the renderer uses RT today** (`modules/render/src/gfx/GfxScene3D.cpp`, look for `RtTrace` and `RtUse`): RT
  shadows replace the sun shadow map, and RT reflections run on glossy surfaces inside the fovea. Raster stays the
  primary renderer. Review it: cost per frame, ray budget, denoising (or the lack of it), BVH rebuild / refit costs
  ("bvh (refit) … quality 28.47" in the logs looks bad). Is this a sound hybrid design, and what are the cheapest
  next steps?

### 2. Every other `ops` line

For each op on the 7900 XTX and on the M1 / M5:
- compute achieved GB/s or FLOP/s against the hardware peak;
- flag anything under about 30% of the roofline that should be bandwidth- or compute-bound.

Look closely at:
- matmul (including the cooperative-matrix variant), scan, sort, FFT;
- dtype / quant dequantisation;
- bloom and the other `fx.*` ops;
- the software backend's numbers against the 5950X's and M5's peaks: AVX2 / NEON / SME use, threading.

### 3. Energy measurements

Some figures look physically impossible. For example, 84 mJ in 0.169 ms works out to about 500 W on a 355 W card,
and the same op on the software backend shows anything from 750 to 16,000 mJ.
- Read PowerSampler.cpp and the op_bench timing loop.
- Explain how energy is attributed (sampling window, idle baseline, whole-board vs GPU-only).
- Propose a method that gives trustworthy mJ/op.

### 4. Bottlenecks in code the CI doesn't time

Read the frame path: `modules/render/src/gfx/` and `lib/gfx/src/vulkan/` (command recording, barriers, descriptor
updates, uploads, synchronisation). Name likely CPU or GPU stalls:
- per-frame allocations;
- full pipeline barriers;
- redundant uploads;
- missing async compute;
- shader recompiles or program-cache misses;
- render-thread hand-off.

Say which ones a new CI metric should catch, and propose that metric.

### 5. Depth as a renderer output (short)

The 3D view has a depth buffer, but nothing downstream can read it: there is no scene depth texture for SSAO, depth
of field, soft particles, fog, water edges, outlines, AI / vision sensors or "depth map" exports. The shadow pass
stores depth packed into RGBA8.
- Recommend how to expose scene depth (format, linearisation, MSAA resolve, reversed-Z) across Vulkan, Metal, WebGPU
  and GL.
- Give the cost on our machines.

## Licence rule

Only permissive code (MIT, BSD, zlib, Apache-2.0, public domain) may be adapted. GPL / LGPL / non-commercial sources
are for reading only, and must be marked as such. Give a licence note for every codebase you cite.
