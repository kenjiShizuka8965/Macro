# Research brief for GLM (16 Dec 2026)

You are doing research and review only. Do not write engine code. Deliver one markdown report per section (A–G), each
under about 2,500 words. Each report should contain:
- concrete techniques, with the formulas or pseudo-code needed to implement them;
- costs (memory, ALU and bandwidth, in numbers where sources give them);
- what applies to our setup and what doesn't;
- a list of sources with links;
- a licence note for every source codebase you mention.

Licence rule: we may only take code from permissive licences (MIT, BSD, zlib, Apache-2.0, public domain). GPL, LGPL
(except dynamic loading), non-commercial and patent-encumbered sources are reference-reading only, and must be marked
as such. Never paste their code.

## Context: the engine and its GPU IR

- MacroEngine is a C++20 engine (MSVC-safe). Its GPU path is a small IR of its own, "Kernel graphs".
- Shaders and compute are written once, as a graph of float4 ops in C++. The graph is emitted to SPIR-V (Vulkan),
  MSL (Metal) and WGSL (WebGPU), or run by a software interpreter on the CPU.
- The ops are:
  - arithmetic, Select, Mix and friends;
  - Loop / LoopWhile with one float4 accumulator, at most 4096 iterations;
  - storage buffer Load / Store / Atomic (out-of-range loads return 0, out-of-range stores are dropped);
  - integer ops through bit-casts (IMul / IAdd / IShr / IXor);
  - texture sampling, vertex and fragment stages, and compute dispatches.
- The IR has no shared or workgroup memory and no subgroup ops yet. Every thread is independent.
- The optimiser already does constant folding, CSE / hash-consing and dead-code removal. It does not fold x*0 or
  x/c → x*(1/c), to keep cross-backend bit-exactness.
- Workloads include:
  - a 3D renderer (PBR, shadows, froxel fog, SMAA, VAT crowds);
  - compute effects: GPU particles, XPBD cloth and hair, PBF liquid, a compute BVH ray tracer, CRT signal emulation;
  - a neural network in kernels: NeDO cloth, a 115k-weight graph net. It runs as dense layers with "one thread per
    vertex × 4 outputs, a loop over the inputs", one dispatch per layer, 30 iterations × several steps per frame.
- Our targets:
  - performance per watt first, learnability second;
  - hardware: an AMD 7900 XTX, Apple M1 / M5, integrated GPUs, and WebGPU in browsers.

## A. Kernel-IR optimisation passes (compile time)

Survey compiler techniques that fit a small float4 SSA IR whose backends then run their own shader compilers:
- integer division and modulo by constants via magic numbers (Granlund–Montgomery, Lemire's "faster remainder", libdivide — zlib);
- when float division by a constant may become a reciprocal multiply, and the rules to keep results identical
  across backends;
- value-range and known-bits analysis to prove divisors non-zero and indices in range (bounds-check removal);
- strength reduction, loop-invariant code motion out of Loop, rematerialisation versus register pressure;
- algebraic simplification tables (what tinygrad's pattern matcher and LLVM InstCombine do — summarise them, don't
  copy them);
- fusing consecutive elementwise dispatches.

Tell us which of these the downstream compilers (spirv-opt / driver, Metal, Tint / Dawn) already do, so we skip
duplicate work. Rank them by expected gain for our workloads.

## B. Runtime kernel search ("BEAM") and autotuning

How tinygrad's BEAM search works (MIT): its search space (upcast, unroll, local sizes, grouping), how candidates are
timed, how results are cached per device, and the cost and benefit numbers they report.
- Compare it with other autotuners: TVM / Ansor (Apache-2.0), Triton's autotune (MIT), and Kernel Tuner.
- Design for us: which knobs exist in our IR (unroll factor of Loop, outputs per thread, work per thread, dispatch
  shape, and, later, workgroup-shared tiling).
- Design questions:
  - Should the search run at build time, at first launch, or in the background?
  - What is the cache key (device, driver, kernel hash)?
  - How do we time it safely in a game without hitching?
  - What is the expected gain on our dense-layer and BVH-traversal kernels?

## C. ggml's Vulkan backend: what to learn (MIT)

Study ggml-vulkan (llama.cpp):
- its matrix-multiply variants: tiling, shared memory, cooperative matrix / subgroup paths, fp16 and int8;
- how it picks a variant per device;
- its pipeline and descriptor management, command batching and synchronisation;
- how it fuses ops.

Say what we could adopt for the NeDO dense layers (fp16 weights? one fused kernel per network evaluation? subgroup
reductions for LayerNorm and mean pooling?). Say which IR features we would need to add first: shared memory,
barriers, subgroups, fp16 storage.

## D. Real-time hair, cloth, skin and liquid simulation tricks

Search Blender (GPL: reference only), Unreal (Chaos cloth, Groom; licence: reference only), Unity, Frostbite, EA SEED,
NVIDIA (Flex, NvCloth BSD-3, HairWorks), AMD TressFX (MIT), the SIGGRAPH / HPG / I3D papers from 2015–2026, and GDC
talks. For each of hair, cloth on animated characters (garments on skinned bodies, body collision), skin deformation
and liquids, cover:
- real-time-appropriate methods;
- LOD and caching tricks (e.g. simulating guide strands and interpolating the rest, simulating in local space with
  inertia scaling, pre-skinning collision capsules, distance-field body colliders);
- self-collision on a budget;
- GPU data layouts;
- typical budgets for characters in shipped games (ms per character).

Include what makes anime-style characters look right: spring bones versus full cloth, collision shells.

## E. Subsurface scattering for skin (real time)

Compare the following for quality and cost per pixel, and say what each needs from the renderer (depth, a separate
diffuse buffer, thickness maps):
- pre-integrated skin (Penner);
- screen-space separable SSS (Jimenez, MIT reference code);
- Burley normalised diffusion in screen space;
- texture-space diffusion;
- the cheap "wrap lighting + transmittance" approximations;
- what UE and Unity HDRP ship.

Our renderer:
- forward PBR with one colour target per pass;
- depth is not readable yet.

**Priority: anime / toon skin first** (characters like a VRoid-style doll). Cover:
- ramp shading;
- SDF face shadows;
- rim light and soft "wrap" scattering colour at the terminator;
- outline methods (inverted hull versus post edge);
- how Genshin, Blue Protocol and Guilty Gear-style renderers fake subsurface warmth.

Then give one realistic path for later.

## F. A standard library of kernel functions

What should a "gfx std lib" of reusable IR functions contain? Cover:
- noise (value, Perlin, simplex, Worley, blue-noise sequences: name the licences);
- hashing (PCG, xxhash-style);
- colour (sRGB, ACES / AgX / Khronos PBR Neutral tone mapping, OKLab);
- sampling (Hammersley, cosine and GGX importance sampling, spherical Fibonacci);
- packing (octahedral normals, RGBM / RGBE, half floats);
- SDF primitives and operations (Inigo Quilez's articles: note their licence);
- quaternion and matrix helpers;
- interpolation (smoothstep, Catmull-Rom, bicubic B-spline sampling);
- easing.

Give the exact formulas and their numeric pitfalls (precision on mobile GPUs and WebGPU).

Also cover:
- small ML helpers for kernels: which activations and norms are worth having, int8 / fp16 weight packing, and
  fused MLP patterns. We already have Linear and LayerNorm.
- A game-side utility library that is not gameplay: save / load serialisers (versioned, binary + JSON, schema
  evolution), timers and cooldowns, tweening, event queues, finite state machines, object pools, random utilities
  (seeded, deterministic across platforms). Point to permissive reference implementations and the pitfalls each one
  hits.

## G. Review: engine module organisation

Look at how other engines and libraries organise their built-in effects and components into a standard library:
- Godot (MIT);
- Bevy (MIT / Apache: plugins and crates);
- The Forge (Apache-2.0);
- Filament (Apache-2.0).

We just reorganised lib/gfx into three parts:
- the core: IR, compiler, emitters and backends;
- `lib/`: a standard library (Math helpers, Nn layers, RayTracing);
- `effects/`: Antialias, Crt, Fog, Particles, Xpbd, Fluid, Nedo.

Renderers in modules/render compose these parts (see lib/gfx/README.md). Review that split and propose:
- what should still move (e.g. should simulations be separate from visual effects?);
- whether a "common shaders / post effects" folder of ready-made kernels (bloom, DOF, colour grading, outlines,
  toon ramps, SSAO) belongs in effects/;
- a directory and namespace layout (e.g. lib/gfx/std/… with macro::gfx::std or similar);
- naming rules;
- what is core versus optional;
- how a user discovers and toggles components.

Keep it MSVC- and WebGPU-friendly.
