# Brief for GLM: examine GPUI, and design a named kernel library for gfx (research first, then a patch)

Same working rules as the earlier briefs (latest main, C++20 MSVC-safe, wasm-safe, run everything you hand back and
paste the outputs).

## Part A: examine GPUI (Zed's GPU UI framework, Rust, Apache-2.0)

Read its source (github.com/zed-industries/zed, `crates/gpui`). Write `docs/research/gpui.md`.

**Questions to answer:**
- **The frame:** how it goes from element tree to layout (Taffy) to scene primitives (quads, shadows, paths, underlines, sprites) to GPU batches.
- **Draw calls:** what keeps them low (primitive batching, atlas sharing, instancing).
- **Text:** shaping and glyph rasterisation, the glyph atlas, subpixel positioning.
- **Redraw:** how it decides what to redraw (whole frame vs damage), and its frame pacing / power behaviour when idle.
- **Backends:** what each does (Metal on macOS, Blade/Vulkan on Linux, DirectX on Windows), and what they share.
- **Lessons for our UI module and 2D renderer**, which have different structures:
  - `modules/ui`: an HTML / CSS subset with our own layout;
  - `modules/render/src/BatchRenderer2D.cpp`;
  - gfx.

  Be concrete: "they do X, we do Y, changing to X would save Z because ...".

**Measure,** don't guess: for one comparable screen (`tests/ui/coverage/interaction.html` in `ui_demo`), count our
draw calls, vertices and frame time with `--profile` / `--bench`. Then say what GPUI would do for the same content.

## Part B: a named kernel library in gfx (the "tinygrad idea")

**Goal:**
- Common heavy operations get a name and a contract: matmul, convolution, reduction, prefix scan, radix sort, histogram, BVH build, BVH traversal / ray queries, FFT, image resample, mip generation.
- Each backend may provide an optimised implementation chosen by what the device supports:
  - subgroup operations, cooperative matrices / tensor cores, hardware ray queries;
  - Metal SIMD-group matrices, WebGPU subgroups, AVX2 / AVX-512 / NEON in software.
- A portable fallback written in the kernel language always exists.
- Callers never pick: they ask for `gfx::lib::MatMul(...)` and get the best one the device can run, with the choice logged and cached.

**What exists, to build on (read these first):**
- `lib/gfx/src/lib/Nn.cpp`: neural-net layers;
- `lib/gfx/src/lib/RayTracing.cpp`: BVH and ray tracing;
- `lib/gfx/src/lib/Autotune.cpp`;
- the cooperative-matrix path in `VulkanBackend.cpp` (`SetCooperativeMatrixF16`, `MACRO_GFX_MATRIX_UNITS`);
- `core/src/Cpu.cpp`: SIMD levels;
- how tinygrad structures its kernel / backend split (read `tinygrad/codegen` and the device files) and what it learned about search (BEAM).

**Deliverables:**
1. **`docs/research/gfx-kernel-library.md`:**
   - the API: names, shapes, dtypes, in-place rules;
   - feature detection per backend: what each device query returns today and what's missing;
   - the selection and autotune policy, building on Autotune.cpp;
   - how results are cached per device / driver;
   - the test plan: every implementation is checked against the portable one within a stated tolerance, on every backend the machine has.
2. **A patch for the first two names:**
   - `MatMul` (f32 and f16, a cooperative-matrix variant on Vulkan where supported, SIMD in software);
   - `PrefixScan` (a subgroup variant where supported).

   Include tests that compare against the portable version, a micro-benchmark in `zig build gfx-test` output, and the selection logged once per device.
