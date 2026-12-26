# MacroEngine renderer: design (draft 2)

*5 December 2026. Replaces the API-first approach of draft 1; the low-level part of draft 1 survives as layer 3
(`GpuInterface.md`). Research: `docs/research/RenderingFoundations.md`.*

## Principles (in priority order)

1. **Learnable in an afternoon.** One document plus reading the engine's own code should be enough to be productive.
   Measured: a newcomer writes a working post-processing effect within ~3 hours.
2. **Performance per watt.** The default path is the efficient path; the engine does the optimisation, globally,
   once, instead of every game rediscovering it.
3. **A tiny core, everything else built from it in readable code.** Sprites, text, bloom, CRT emulation, shadows and
   ray tracing are written with the same public primitives a game uses. No hidden layer.
4. **No state machines.** Every operation is a value with explicit inputs and outputs. Nothing depends on what was
   called before (unlike OpenGL's global state or Vulkan's command-buffer state).
5. **Transparent.** `--set dev.gfx.debug=1` (gfx::Switches::debug) prints the compiled frame (passes, fused kernels, memory reuse, timings);
   `=2` also prints generated shader code; an overlay draws the graph live. The compiler explains its decisions
   ("not fused: kernel B reads A with a 9-pixel neighbourhood, larger than the tile halo").
6. **Same results on every backend.** Metal, Vulkan, WebGPU and the software renderer produce the same images (within
   float tolerance); the software renderer is the reference for tests.

## Three layers

```
Layer 1  Frame description     what the game (or the high-level renderer) writes: images, buffers, ops; lazy
Layer 2  Frame compiler        orders, fuses, allocates, removes dead work, tunes, captures and replays
Layer 3  Backend runtime       allocate · copy · compile · raster · dispatch · fence   (GpuInterface.md)
         Metal · Vulkan · WebGPU · Software        (OpenGL / WebGL: compatibility, see below)
```

This is the structure of tinygrad (lazy tensors → scheduler → thin runtimes) applied to rendering, with Halide's
separation of *what* to compute from *how* to schedule it.

## Layer 1: the frame description

Everything is lazy: calls record nodes in a graph; nothing reaches the GPU until the frame is compiled.

### Resources (values, not objects with state)

| Type | What it is |
|---|---|
| `Image` | 2D/3D/array image: size, format, mips. May be *transient* (lives only inside the frame; the compiler decides its memory) or *persistent* (survives frames: textures, history buffers). |
| `Buffer` | Bytes. Transient or persistent. Typed views (`Buffer<Instance>`) for readability. |
| `Program` | A Slang function compiled at build time: a kernel, or a vertex/fragment pair. |

### The core operations (the "render UOps")

| Op | Meaning |
|---|---|
| `Upload(data) → Buffer/Image` | CPU data into the frame (per-frame ring memory, no copies the user can see) |
| `ReadbackLater(image, done)` | GPU → CPU without a stall: `done(ImageData&&)` from a later EndFrame (built 5 Dec) |
| `Raster(name, target, vertices, varyings, textures, program, blend, base)` | triangles with a fragment program written in the kernel ops (`Varying`, `SampleUV/SampleNearest/Texel`, `Fwidth`, `Atan2`); `base` = draw onto an image (layering, in place when nobody else reads it). Built 5 Dec on software, Vulkan (emitted SPIR-V vertex + fragment) and WebGPU (emitted WGSL). |
| `Texture(name, desc, data, version) → Image` | persistent image: sent to the GPU only when `version` changes, read in place (built 5 Dec; `FrameStats::texturesUploaded`) |
| `Kernel(program, inputs, outputs, access)` | Compute. `access` declares how outputs read inputs: **pointwise**, **neighbourhood(r)**, **reduction**, or **gather** (arbitrary). The compiler fuses on this information. |
| `Raster(program, targets, geometry, state)` | Draw triangles into images. `state` is plain data: blend, depth test/write, cull. Geometry is a buffer range or an indirect argument buffer written by a kernel. |
| `Copy / Resolve / Mip` | Data movement; often fused away. |
| `Readback(image or buffer) → Future` | GPU results back to the CPU (screenshots, profiling, picking) without stalling. |
| `Present(image)` | The frame's output. Anything not contributing to `Present`, a `Readback` or a persistent resource is dead work and is removed. |

That is the whole core. Higher-level features compose these:
- the 2D batcher (today's `BatchRenderer2D`) = `Upload` instances + one `Raster` per material run;
- bloom = a `Mip` chain + neighbourhood `Kernel`s; CRT emulation = pointwise and neighbourhood `Kernel`s + a history
  `Image`; tone mapping = a pointwise `Kernel`;
- GPU-driven 3D = a culling `Kernel` writing indirect arguments + an indirect `Raster`;
- ray tracing = `Kernel`s reading a BVH `Buffer`.

### What a game writes

```cpp
void DrawFrame(FrameBuilder& f, const Scene& s) {
    Image scene = f.Image(f.Size() / 2, Format::RGBA16F);           // transient, half resolution
    f.Raster(Programs::Sprites, {scene}, f.Upload(s.instances), Blend::Alpha);
    Image glow  = Bloom(f, scene);                                   // library function, readable source
    Image crt   = f.Kernel(Programs::Crt, {glow, s.crtHistory}, Access::Neighbourhood(2));
    f.Present(f.Kernel(Programs::Tonemap, {crt}, Access::Pointwise));
}
```

## Writing kernels: our own ops in C++, Slang for the rest

Kernels come in two kinds:

| Kind | Written in | What the compiler can do |
|---|---|---|
| Pointwise, neighbourhood and reduction work: post-processing, CRT emulation, crowd/agent steps over data images, colour grading | **MacroEngine ops in C++**: an expression graph built with operator overloading (`Expr`, `Image::Sample`, `Mix`, `Cos`, `Luma`...), like tinygrad's UOps | see inside every kernel: fuse across kernels, remove dead maths, reorder, choose precision, autotune; the software backend runs the graph directly |
| Loop- and stack-heavy code: BVH traversal, physics solvers, custom algorithms | **Slang** | schedule and tune launch parameters, but treat the body as a black box |

The C++ op graph is lowered to Slang source, and Slang produces every backend's shader format, so we maintain one code
generator, not four. Ops kernels can be defined at build time (a `zig build` step evaluates them and emits Slang) or,
in development builds, at run time through `libslang` for hot reload.

```cpp
Expr Scanlines(Image src, Px p) {                             // a CRT scanline step
    auto c    = src.Sample(p);
    auto line = 0.5f + 0.5f * Cos(p.y * kTau / LinePitch);    // 1 on the beam, 0 between lines
    auto beam = Mix(line, 1.0f, Luma(c) * 0.6f);               // bright pixels bloom past the gap
    return c * beam;
}
```

Compute is a first-class citizen, not an add-on: GPU crowds (tens of thousands of agents stored in data images, one
kernel step per frame, drawn straight from the same image), particles, culling, software ray tracing and the
simulation modules (cloth, hair, fluids) are all `Kernel` work.

## Escape hatches: three levels of control

1. **Frame ops** (normal use).
2. **Schedule hints** on any op, Halide-style: force or forbid fusion, tile and workgroup sizes, precision, keep an
   image in tile memory, pin a variant. The algorithm does not change; only how it runs.
3. **Raw ops**: a pass written directly against layer 3 (memory, barriers, dispatches, draws). The compiler treats it
   as a black box with declared inputs and outputs, and schedules everything else around it.

## Device capabilities

At start-up each backend fills a capability table for the actual device and driver, cached with the autotuning
results. Entries include: half precision, subgroup (wave) operations, hardware ray tracing, indirect-count draws,
bindless limits, on-chip tile memory and its size, 64-bit atomics, supported compressed formats, timestamp precision.
The compiler lowers each op to the best available form (for example a subgroup reduction where waves exist, a
shared-memory reduction where they do not), and game code can read the same table to choose its own paths.

## Layer 2: the frame compiler

Runs on the CPU when the frame's *shape* changes; otherwise the previous plan is replayed (see capture/replay).

| Step | What it does | Why (performance per watt) |
|---|---|---|
| Dead-work removal | drop nodes that reach no output | free |
| Ordering + barriers | topological order; the minimum global barriers between dependent ops | no over-synchronisation |
| **Fusion** | merge chains of pointwise kernels into one; merge neighbourhood kernels into tiles with a halo; merge consecutive raster passes with the same targets | each full-screen pass is a full read+write of memory, which is most of the power cost on phones |
| **Tile-memory planning** (mobile) | keep intermediate images on-chip (`Load/Store` = discard) where the backend allows | bandwidth = power |
| Memory aliasing | transient images whose lifetimes do not overlap share memory | smaller footprint, better caches |
| **Unchanged-region skipping** | images whose inputs did not change since last frame are not recomputed; for 2D, only dirty rectangles are redrawn | menus, visual novels, terminal games draw almost nothing per frame |
| Variant selection + **autotuning** | per device: workgroup sizes, tile sizes, precision, which shader variant; measured once (BEAM-style search), cached on disk per GPU + driver | the best schedule differs per GPU; measured beats guessed |
| **Capture / replay** | a compiled frame is cached by shape; next frame only patches data offsets | CPU cost per frame near zero |

Limits, honestly: raster passes cannot be fused like maths (fixed-function hardware with state), so fusion mostly
applies to compute and post-processing; the compiler itself must stay cheap, which is why capture/replay is a core
feature, not an extra.

## Layer 3: the backend runtime

See `GpuInterface.md`: memory heaps with offsets, bindless texture indices, pipelines compiled from Slang at build time,
raster/dispatch with a 4-byte root offset, global barriers, timeline fences, timestamps. Each backend is expected to be
a few thousand lines; vendor quirks and extension handling live only there.

| Backend | Role |
|---|---|
| Metal | primary on macOS / iOS (your M5) |
| Vulkan | Windows, Linux, Android, Steam Deck |
| WebGPU | the Web (and a convenient fallback anywhere a WebGPU library exists) |
| Software | reference images for tests, headless baking, machines with no usable GPU; runs Slang's C++ output with our own rasteriser on the job system |
| OpenGL / WebGL2 | **compatibility only.** Implements layers 1–2 for the subset it can: no compute → no `Kernel` ops on macOS GL 4.1 / WebGL2, so frames that need them are a build-time error unless the game provides a raster-only fallback. |

## Learnability plan

- One page lists every type and op of layer 1 (the table above is most of it).
- The high-level renderer and every effect ship as readable source using only layer 1, so "how is bloom done?" is
  answered by opening `Bloom.cpp`, not a paper.
- Every compiler decision is printable (`MACRO_RENDER_DEBUG`) and visible in the overlay.
- A tutorial: "write a CRT effect from scratch" in under an hour.

## Prior art

- tinygrad: lazy ops, a tiny UOp set, scheduler with fusion and BEAM search, thin runtimes, `TinyJit` capture/replay.
- Halide (Ragan-Kelley et al., PLDI 2013): image pipelines with algorithm and schedule separated.
- Frostbite FrameGraph (O'Donnell, GDC 2017): frame graphs, transient resource aliasing.
- Aaltonen, *No Graphics API* (2025): the backend-runtime model (layer 3).

## Next steps

1. Agree on layer 1 (types, ops, `access` patterns), the C++ kernel ops and the escape hatches: this document.
2. Prototype layers 1–2 and the C++ kernel ops on the **software backend** first: no driver in the way, easy to
   test fusion and replay, produces reference images.
3. Metal backend (your machine), then Vulkan, then WebGPU.
4. Move today's 2D renderer onto it, then build bloom + CRT as the first fused pipeline and measure watts.

## Backends (status 5 Dec 2026)

Software (reference), Vulkan (first GPU backend) and WebGPU (the Web; see GpuInterface.md "As built"). `Renderer(jobs, options,
Backend::Vulkan)` or Backend::Default with gfx::Switches::defaultBackend = "vulkan"; an unavailable backend falls back to software with the reason in
`BackendError()`. Vulkan also presents straight into a window (`AttachWindow`, two frames in flight); the software
backend stays offscreen for now. Runtime kernels become GPU code through our own emitters (SPIR-V now; MSL/WGSL text for Metal and
WebGPU next), not a bundled shader compiler.

### The 2D renderer on gfx (5 Dec)

`IRenderer2D` stays the game's simple API; `BatchRenderer2D` still records, sorts and merges draws into a
`RenderFrame`. `modules/render/src/gfx/GfxRenderDevice.cpp` draws that frame with gfx ops: one `Raster` program per
draw command, layered in place into one RGBA16F image (linear light), presented sRGB-encoded. Built-in shapes
(sprites, circles, rings, capsules with anti-aliased edges) are a program; materials are C++ op graphs
(`macro/render/Material.hpp`) recorded once at creation - the OpenGL device turns the same graph into GLSL
(`gl/GlslMaterial.cpp`), so Turbo Racers' track has one definition for every device. Select with
`--renderer gfx` (Vulkan; default stays `gl` for now). GPU backends keep the render target between consecutive
layered draws (`RasterChainsToNext`), so a 2D frame costs no heap copies between draw commands.

### Software backend

Reference backend on the CPU (`modules/gfx/src/Software*.cpp`). Kernels: register program with live-component
analysis, invariant hoisting and register reuse, vectorisable fast maths (FastMath.hpp, <= 2.2e-7 error). Raster:
rlsw-style spans with the top-left rule, per-triangle variants (template instantiations), rectangle fast path, band
binning, per-triangle min/mag filter (`Sampler`). Per-step timings in `FrameStats::steps`. Effects built only from
layer 1: `gfx/Crt.hpp` (CRT tube + Blur Busters/Lottes beam simulator). Images leave through the VFS
(`SaveImage(files, Uri("screenshots://..."))`), never OS paths.
