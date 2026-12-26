# MacroEngine — Graphics UOps Evaluation

**Subject:** The `lib/gfx/` intermediate representation ("kernel ops" / uops), frame compiler, and shader emitters (SPIR-V, MSL, WGSL, Slang).
**Date:** 2026-12-14
**Files evaluated:** `core/include/macro/core/gfx/Kernel.hpp`, `core/src/gfx/Kernel.cpp`, `lib/gfx/src/Compiler.cpp`, `lib/gfx/src/Plan.hpp`, `lib/gfx/include/macro/gfx/Frame.hpp`, `lib/gfx/src/SlangGen.cpp`, `lib/gfx/src/SpirvEmitter.cpp` (622 lines), `lib/gfx/src/MslEmitter.cpp` (495 lines), `lib/gfx/src/WgslEmitter.cpp` (465 lines), `lib/gfx/src/SoftwareKernels.cpp` (859 lines), `lib/gfx/src/SoftwareRaster.cpp`, `lib/gfx/src/HeapLayout.cpp/hpp`.

---

## Executive summary

MacroEngine's graphics IR is a **well-designed, small, principled system** that follows the tinygrad/Halide lineage: a pure expression graph of ~37 opcodes, recorded lazily, compiled once per frame shape, and lowered to four targets (software interpreter, SPIR-V, MSL, WGSL) plus Slang as a fifth portable path. For a coursework/engine project, it is genuinely impressive work — the fusion pass, dead-code removal, memory aliasing, and invariant hoisting are the right optimizations done in the right order.

However, it has **clear architectural ceilings** that limit how far it can scale toward "complex shaders" as commonly understood (multi-pass material graphs, branching control flow, mesh shaders, ray tracing, bindless resources, subpass input/attachment). The IR is a **straight-line float4 DAG** with no loops, no real conditionals (only `Select`/`Clip`), no resource types beyond sampled images, and no pointer/binding model. The emitters are **correct and readable but naive** — they emit one instruction per node with no instruction selection, register pressure management, or backend-specific optimization. The "optimizer" is the frame-level compiler (fusion + aliasing) plus per-node algebraic simplification at graph-build time; there is **no IR-level optimizer** (no CSE beyond hash-consing, no GVN, no loop unrolling because there are no loops, no constant propagation across nodes beyond folding, no dead-store elimination).

**Verdict by dimension:**

| Dimension | Rating | Notes |
|---|---|---|
| IR design (uop set) | **Good** | Clean, small, principled; every op is float4; hash-consed |
| Flexibility for complex shaders | **Limited** | No loops, no branching, no bindless, no subpass, no ray tracing |
| Frame-level optimizer (fusion/aliasing) | **Excellent** | Halide-style fusion with budget, live-component analysis, memory aliasing |
| Per-graph optimizer (peephole/simplification) | **Good** | Constant folding, identities, swizzle-of-swizzle, combine collapse |
| IR-level optimizer (CSE/GVN/DCE) | **Minimal** | Only hash-consing + build-time Simplify; no cross-node optimization post-fusion |
| SPIR-V emitter | **Good, correct** | Type dedup, proper decorations, GLSL.std.450; but no instruction selection |
| MSL emitter | **Good** | Clean C++ translation; uses Metal native unpack/pack |
| WGSL emitter | **Good** | Correct WGSL; uses unpack4x8unorm/unpack2x16float |
| Slang emitter | **Basic** | Text emission, one `let` per node; relies on Slang compiler for optimization |
| Software backend (interpreter) | **Excellent** | Invariant hoisting, live-component masking, register allocation, 64-lane SoA |
| Backend parity | **Very good** | All four backends produce bit-matching results (documented and tested) |
| Shader caching | **Good** | Plan-level shape cache + GPU program cache via `UseProgramCache` |

---

## Part 1 — The IR (uop set)

### The opcode catalog

From `core/include/macro/core/gfx/Kernel.hpp:24-48`, the IR has 37 opcodes:

```
Sources:     Const, Uniform, Pixel, Sample, SampleUV, SampleNearest, ClampCoord
Arithmetic:  Add, Sub, Mul, Div, Min, Max, Pow, Neg, Abs
Math:        Floor, Fract, Sqrt, Exp, Log, Sin, Cos, Atan2
Reduction:   Dot3, Dot4
Construct:   Swizzle, Combine, Mix
Control:     Less, Select, Clip
Derivatives: Fwidth
Vertex-only: Varying, Instance, Corner, Attribute
```

### What's good about the IR

1. **Float4-everything is the right default for graphics.** Every value is a `vec4`; scalars are splatted. This matches GPU hardware (RGBA lanes) and eliminates the type-inference complexity that plagues general IRs. The `Swizzle` and `Combine` ops handle component extraction/reassembly cleanly.

2. **Hash-consing at construction** (`Kernel.cpp:126-134`) means identical subexpressions are automatically shared — sampling the same texel twice costs one node. This is CSE-at-build-time, which catches the common case.

3. **Algebraic simplification at construction** (`Kernel.cpp:143-300`) is thorough: constant folding for all unary/binary/ternary ops, identities (`x+0`, `x*1`, `-(-x)`, `min(x,x)`), `Mix(a,b,0|1)`, `Select` on constant conditions, swizzle-of-swizzle collapse, `Combine(v.x,v.y,v.z,v.w)→Swizzle(v)`, and `Clip` with a constant non-negative test. The comment at line 142 correctly notes what is NOT folded (`x*0` due to NaN/inf semantics, `x/c→x*(1/c)` due to last-bit differences between backends) — this shows the author understands the floating-point correctness constraints that GPU shader compilers care about.

4. **Access-pattern inference is baked into the op set.** `Sample(i, dx, dy)` with constant offsets is a neighborhood read (fusable); `SampleUV(i, uv)` with a computed coordinate is a gather (never fused). The compiler can tell these apart by opcode, not by analysis. This is the Halide insight — the IR makes the optimization visible.

5. **The `ClampCoord` op** is a fusion artifact — it's produced by the inliner to represent "current pixel + offset, clamped" without needing a separate coordinate node. This shows the IR was designed to be the output of optimization, not just the input.

6. **Vertex/fragment/kernel share one IR.** The same `KernelGraph` type serves compute kernels, fragment programs, and vertex programs. The `Op::Instance`/`Corner`/`Attribute` ops are vertex-only but use the same `Node` structure. This is elegant — one optimizer, one emitter framework, four execution models.

7. **`Fwidth` is correctly modeled as a per-pixel op** that requires 2×2 pixel quads. The software backend (`SoftwareKernels.cpp:174`) arranges lanes into a tile shape that gives each lane its own pixel with 2×2 quads for derivatives. The SPIR-V emitter emits `OpFwidth` directly. This is the right abstraction for anti-aliasing.

### What limits the IR's flexibility

**L1. No loops.** There is no `Loop`/`For`/`While` op. A shader that iterates (e.g. ray marching, progressive refinement, multi-sample soft shadows, convolution with a kernel larger than can be unrolled at build time) cannot be expressed. The fusion pass can inline a producer that takes N taps (up to the budget), but the consumer's taps must be explicit `Sample(i, dx, dy)` nodes — there's no way to say "sample at (x+k, y) for k in 0..N". For large convolutions (Gaussian blur with σ=10, which needs ~60 taps), the graph would have 60 `Sample` nodes plus 60 `Add` nodes — 120 nodes for one blur. This works but is wasteful compared to a loop.

**L2. No real control flow.** `Select(cond, a, b)` is a per-component ternary (like HLSL's `lerp` with a bool mask). `Clip` discards a pixel. But there's no `If`/`Else` that skips computation — every node is always evaluated (the software backend's `mask` only skips lanes, not ops). A shader with an early-out ("if distance > maxDist, return black") still executes the full graph on every pixel. This is fine for post-processing but limits complex material logic.

**L3. No resource types beyond sampled images.** The IR has no concept of: storage buffers (SSBOs / `RWByteAddressBuffer`), storage images (`RWTexture2D`), atomic counters, bindless descriptor arrays, push constants beyond the one root block, or struct/uniform buffers with named members. Everything is "input images + one uniform table of float4s + output image." This covers post-processing and 2D rendering but not compute passes that read/write structured buffers (particle systems, GPU-driven culling, mesh shader vertex pulling from a BVH).

**L4. No subpass input / attachment feedback.** Vulkan subpasses (render to a G-buffer, then read it in a later subpass without a barrier) and Metal's programmable blending are not modeled. The IR always writes to a separate output image. This means MSAA resolve and tile-based deferred rendering can't exploit mobile GPU tile memory.

**L5. No mesh shaders / task shaders / ray tracing.** The vertex stage is a fixed "pull vertices from heap by index" pipeline (`SpirvEmitter.cpp:542-606`, `RasterVertex`). There's no way to express a mesh shader that generates its own vertices, no task shader for GPU culling, no ray tracing pipeline with `HitShader`/`MissShader`/`ClosestHit`. This is fine for the engine's current scope (forward rasterization) but is a hard ceiling for future features.

**L6. No integer ops.** The IR is float-only. There's no `Op::IAdd`, `Op::BitAnd`, `Op::Shift`, `Op::FloatToInt`, `Op::IntToFloat`. This prevents bit manipulation (packing/unpacking, hashing, bitfield extraction) in shaders. The SPIR-V emitter does use integer ops internally (for address computation in the heap), but the user's kernel graph cannot express them. `PackUnorm4x8` and `PackHalf2x16` appear in the emitter's `Store` function but not as user-facing ops.

**L7. No texture format awareness in the IR.** The `Sample` op reads "input i" but doesn't know if it's RGBA8, RGBA16F, or RGBA32F — that's resolved at emit time from the plan's buffer descriptions. This is fine for the current design but means the IR can't express format-specific operations (e.g. reading a depth texture with `SampleCmp`, reading a stencil, reading a BC-compressed texture).

**L8. Fixed blend model.** `Blend::Opaque/Alpha/Additive` is an enum on the `Raster` node, not an IR op. Custom blend equations (e.g. `src*dst + dst*src`, min/max blend, premultiplied alpha with separate alpha blend) can't be expressed by the fragment program — they're a property of the pass. This matches OpenGL 3.3's fixed-function blending but not modern programmable blending.

### What the IR gets right that many student engines get wrong

- **The IR is the optimizer's input AND output.** `ClampCoord` and the fusion-produced inlined graphs are IR nodes, not a separate "optimized IR." This means the emitters don't need a separate pass — they just walk the (already-optimized) graph.
- **The `Cost()` function** (`Kernel.hpp:80`) gives the fusion pass a principled budget. The `fusionBudget` option (`Frame.hpp:250`) defaults to 96 — a producer is inlined only if `taps × cost ≤ 96`. This is the Halide `compute_inline` heuristic.
- **The `Hash()` function** (`Kernel.hpp:78`) is structural — ops, wiring, constants, offsets — not data. This is what lets the plan cache (`CompileOptions::replay`) reuse a compiled plan when only uniform values change.

---

## Part 2 — The frame compiler (optimizer)

`lib/gfx/src/Compiler.cpp` implements four passes, in the correct order (the Halide/SPIR-V order):

### Pass 1: Dead-work removal (liveness)
`Compiler.cpp:160-176`. Marks backward from sinks (Present, Readback, HistoryStore). Any node that reaches no sink is dropped. This is correct and standard.

### Pass 2: Fusion (inlining)
`Compiler.cpp:178-243`. This is the strongest pass. For each producer kernel P (last-to-first), it checks every consumer C:
- C must be a same-size kernel (not a raster, readback, etc.) — **correct**, rasters need the image.
- C must read P only via `Sample(i, dx, dy)` with constant offsets, not `SampleUV` — **correct**, gathers can't be inlined without duplicating the coordinate computation.
- `taps × P.cost() ≤ fusionBudget` — **correct**, prevents quadratic recomputation blowup.
- Every decision is logged in the plan text with a reason ("kept 'blur': 'compose' reads it at computed coordinates (gather)") — **excellent for debugging**.

The inlining itself (`Compiler.cpp:95-142`) correctly remaps producer inputs to consumer input slots (reusing existing slots if the same image is already read), inserts `ClampCoord` nodes for non-zero offsets, and redirects `Sample` nodes to the producer's root. This is textbook Halide `compute_inline`.

### Pass 3: Dead maths removal (per-graph)
`Compiler.cpp:56-82`. After fusion, each kernel graph is rebuilt from its root, dropping unreachable nodes. Input slots that are no longer sampled are compacted. This is DCE-at-graph-level.

### Pass 4: Memory aliasing
`Compiler.cpp:246-337`. Transient images whose lifetimes don't overlap share a buffer slot. The algorithm:
- Process steps in a re-ordered order (Textures first, then everything else in recording order — the comment at line 252 explains why: textures read nothing and would break the `RasterChainsToNext` chain if interleaved).
- For each producing step, try to reuse a freed slot with matching `(width, height, format)`.
- Free slots whose last reader is the current step.
- Special case: a raster drawing onto a base image that nobody reads afterwards draws in place (no copy of the base).

This is a linear-scan register allocator for images. It's correct and handles the common cases well. The format-matching constraint (line 315: "same size and format only") is documented with a real bug it fixed ("found by the WebGPU tests, 5 Dec") — the slot's format determines the bytes under readers, so widening a slot to a bigger format would corrupt narrower readers.

### What the optimizer does NOT do

**O-1. No common-subexpression elimination across fused graphs.** After fusion, if two consumers were inlined with the same producer, they each get a copy of the producer's nodes. The hash-consing at build time catches identical nodes, but after fusion the two copies are in different graphs and can't be shared. A `CSE` pass over the fused graph would catch this.

**O-2. No constant propagation across nodes (beyond build-time folding).** If a `Uniform` node feeds a `Mul(x, 2.0)`, and the uniform value is known to be 3.0 at compile time (from the frame's uniform table), the IR can't fold it — `Uniform` nodes are never folded because "values change without recompiling" (comment at `Kernel.cpp:142`). This is the right call for correctness (the plan cache keys on structural hash, not uniform values), but it means the emitted shader always has the uniform load even when the value is constant for the frame.

**O-3. No instruction selection.** The SPIR-V emitter emits one `OpFMul` per `Op::Mul` node. It doesn't recognize that `a + (b - a) * c` could be a single `vfmadd` (FMA) — it emits `Sub`, `Mul`, `Add` (three instructions). The comment at `SpirvEmitter.cpp:480` ("written out (not FMix) to match the software backend's rounding") shows this is a deliberate correctness choice, not an oversight — but it leaves performance on the table for FMA-capable GPUs.

**O-4. No register allocation for the GPU.** The SPIR-V emitter assigns a new SSA ID per node (`Module::Id()` is a counter). SPIR-V is SSA, so this is correct, but the GPU driver's register allocator has to handle it. For graphs with hundreds of nodes, this means many live values. A post-pass that collapsed dead SSA IDs or merged non-overlapping lifetimes could reduce register pressure.

**O-5. No dead-store elimination.** If a kernel writes to its output but no later step reads it (e.g. it was inlined into all consumers after the plan was compiled — which can't happen given the pass order, but hypothetically), the store would remain. Given the pass order, this is not a real issue, but there's no explicit DSE pass.

**O-6. No loop unrolling (because there are no loops).** See L1 above. The fusion budget effectively caps the unroll factor for neighborhood taps, but there's no way to express or unroll a true loop.

**O-7. No specialization for constant uniforms.** When a uniform is known to be constant for the frame (e.g. `kUniform{0.5}` for a fixed blend factor), the IR could specialize the graph — fold the constant, potentially enabling more peephole opts. This would require recompiling per unique uniform-value-set, which the plan cache doesn't currently key on.

---

## Part 3 — The emitters

All three native emitters (SPIR-V, MSL, WGSL) and the Slang generator follow the same structure: walk the (already-live-filtered) graph in node order, emit one instruction/let per node. The SPIR-V emitter is the reference; MSL and WGSL are described as "a line-by-line twin."

### SPIR-V emitter (`SpirvEmitter.cpp`, 622 lines)

**Strengths:**
- **Type deduplication** (`Module::Global`, line 66) correctly caches type and constant instructions by their operand key. SPIR-V forbids duplicate non-aggregate types, and this is handled.
- **Proper section layout** (line 96): capabilities, extImports, memoryModel, entryPoints, executionModes, debug, annotations, globals, code — in the order the spec requires.
- **GLSL.std.450 extended instructions** are used for transcendentals (`FAbs`, `Floor`, `Fract`, `Sin`, `Cos`, `Pow`, `Exp`, `Log`, `Sqrt`, `Atan2`, `FMin`, `FMax`, `SClamp`, `PackUnorm4x8`, `PackHalf2x16`, `UnpackUnorm4x8`, `UnpackHalf2x16`). This is the correct, portable way to emit these in SPIR-V.
- **Heap model is elegant**: one `RuntimeArray<u32>` bound at set 0, binding 0, with a push-constant root pointing at the parameter block. All images, vertices, and uniforms live in this one buffer. This is the "bindless" model done simply — no descriptor set churn per frame.
- **Format-aware texel decode** (line 364-378): RGBA8 → `UnpackUnorm4x8`, RGBA16F → two `UnpackHalf2x16`, RGBA32F → four `BitCast` loads. Correct and efficient.
- **Raster vertex stage** (`RasterVertex`, line 542-606) is a hand-written vertex-pulling shader: reads position + varyings from the heap by `gl_VertexIndex`, converts target-pixel coords to clip space. This is the right approach for a heap-based renderer.
- **Fragment discard is deferred** (line 318-326): `Clip` nodes accumulate their test conditions, and the discard branches are emitted after the whole program ran. The comment correctly notes "derivatives stay valid" — this matches the HLSL `clip` semantics where discard doesn't affect the 2×2 quad's derivatives.
- **Live-node filtering** (line 286-298) before emission: only nodes reachable from the root are emitted. This is DCE at emit time, complementing the graph-level DCE in `Compact`.

**Weaknesses:**
- **No instruction selection** — see O-3 above. `Mix` emits 3 ops where 1 FMA would do.
- **No SPIR-V optimization passes.** The emitted module has no `OpCopyObject` to remove, no dead code beyond what live-filtering catches, but also no simplification. A real SPIR-V optimizer (spirv-opt) would run `--eliminate-dead-branches`, `--eliminate-local-single-store`, `--inline-entry-points-exhaustive`, `--ssa-rewrite`, `--ccp` (constant propagation), `--dce`. The engine relies on the GPU driver's compiler to do this, which is usually fine but not always (mobile drivers are weaker).
- **No specialization constants.** SPIR-V `OpSpecConstant` could let one shader adapt (e.g. toggle a feature on/off) without recompilation. Not modeled.
- **No cooperative matrix / subgroup ops.** SPIR-V has `OpCooperativeMatrixMulAdd` and subgroup operations (`OpGroupNonUniformBroadcast`, `OpSubgroupBallot`) that are important for efficient compute shaders. Not modeled.
- **No multi-sample support.** The raster output is always a single-sample `RWTexture2D`. MSAA requires a multisampled output and a resolve step — not expressible.
- **The entry point interface list is built incrementally** (line 215-218) by mutating `m.entryPoints[0]` to bump the word count. This works but is fragile — a typo in the word-count arithmetic would silently produce a malformed module.

### MSL emitter (`MslEmitter.cpp`, 495 lines)

**Strengths:**
- **Clean C++ translation.** MSL is C++-based, so the emitter produces `float4` / `half2` / `as_type<>` directly. Readable output.
- **Native Metal pack/unpack** (`unpack_unorm4x8_to_float`, `as_type<half2>`) — correct Metal idioms.
- **`device` vs `constant` address spaces** correctly distinguished (kernels get `device uint*` writable heap, raster stages get `const device uint*` read-only).
- **Vertex stage clip-space flip** (line 86: `o.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f)`) — correctly flips Y to match Vulkan's clip-space convention, documented in the comment.

**Weaknesses:**
- **No Metal argument buffers.** Metal's modern binding model (argument buffers for bindless resources) is not used. The heap is a single `device uint*` buffer, which works but doesn't benefit from Metal's descriptor indexing.
- **No tile shading / programmable blending.** Metal's `[[threadgroup]]` memory and tile-based deferred rendering are not modeled. Mobile Metal GPUs (Apple silicon) would benefit significantly from tile shading for G-buffer passes.
- **Same no-instruction-selection issue** as SPIR-V.

### WGSL emitter (`WgslEmitter.cpp`, 465 lines)

**Strengths:**
- **Correct WGSL** — uses `unpack4x8unorm`, `unpack2x16float`, `bitcast<f32>`, `vec4f`, `@compute @workgroup_size(8, 8)`, `@vertex`, `@fragment`, `@builtin(global_invocation_id)`, `@builtin(position)`, `@location(i)`.
- **Inf/nan literal handling** (line 14-23): WGSL has no inf/nan literals, so the emitter uses `bitcast<f32>(0x7f800000u)` for inf and `bitcast<f32>(0x7fc00000u)` for nan. Correct.
- **Read-only vs read-write heap** correctly distinguished (`var<storage, read>` for raster, `var<storage, read_write>` for kernels).

**Weaknesses:**
- **No storage buffers with structured types.** The heap is `array<u32>` — all data is uint words. WGSL supports `struct` types in storage buffers, which would be more idiomatic and could enable better driver optimization.
- **No workgroup memory** *(out of date: since added - `KernelContext::Shared`, 16 KB per 64-thread group on every backend, barriers inserted automatically; see Kernel.hpp)*. WGSL `var<workgroup>` is not used. For compute kernels that could share data between invocations in a workgroup (e.g. shared texture tiles for a convolution), this is a missed opportunity.
- **Same no-instruction-selection issue.**

### Slang generator (`SlangGen.cpp`, 95 lines)

**Strengths:**
- **One generator for all targets.** Slang compiles to SPIR-V, Metal, WGSL, HLSL, GLSL — so the engine only maintains this one text generator plus the three native emitters (which exist for when Slang isn't available or for the software backend's reference).
- **`[numthreads(8, 8, 1)]`** — reasonable workgroup size for compute.
- **`RWTexture2D<float4>` output** — proper HLSL/Slang storage image.

**Weaknesses:**
- **Very basic text emission.** One `float4 v0 = ...;` per node, no expression tree reconstruction. A `Mul(Add(a,b), c)` emits two lines instead of `(a+b)*c`. This means the generated Slang is verbose and relies entirely on the Slang compiler's optimizer.
- **No `tap` helper optimization.** The `tap` function (line 38) does `GetDimensions` + `Load` + `clamp` per call. For a 9-tap blur, that's 9 `GetDimensions` calls (all returning the same size). A hoisted `uint2 size; input.GetDimensions(size.x, size.y);` would be better.
- **Doesn't use Slang's advanced features** — no `[shader("compute")]` specialization, no generic parameters, no differential functions. It's using Slang as a text-to-SPIR-V compiler, not leveraging its language features.
- **The Slang path and the native SPIR-V emitter are redundant.** The engine has both `SlangGen.cpp` (generates Slang text → Slang compiler → SPIR-V) and `SpirvEmitter.cpp` (generates SPIR-V directly). The comment in `SlangGen.cpp` says "Slang then produces SPIR-V, Metal, WGSL, HLSL or GLSL, so this is the only code generator the engine maintains" — but the engine ALSO maintains the three native emitters. This suggests the Slang path was the original plan, and the native emitters were added later (perhaps for when Slang isn't available, or for better control). The redundancy is a maintenance cost.

---

## Part 4 — The software backend (interpreter)

`SoftwareKernels.cpp` (859 lines) is the reference implementation and the most optimized backend. It's genuinely well done.

**Strengths:**
- **Three-pass compilation per kernel** (line 57-164): live-component analysis (which .xyzw components each node needs), invariance hoisting (which nodes don't depend on the pixel), register allocation (linear-scan with last-use freeing). This is the same structure as a real shader compiler's backend.
- **64-lane SoA execution** (line 26-27: `kLanes = 64`, `kN = 4 * kLanes = 256`). Each register holds 64 pixels × 4 components = 256 floats (1 KiB). The `MACRO_VECTORIZE` pragma lets the compiler auto-vectorize the inner loops.
- **Invariant/perRow/perPixel split** (line 147): invariant values run once per job, per-row values once per row, per-pixel values once per 64-pixel segment. This is loop hoisting done right.
- **Live-component masking** (line 35-53, `OperandNeeds`): if a node only needs `.x`, the math only runs for `.x`. A `Dot3` that reads `.xyz` of both operands doesn't compute `.w`. This is 4× savings for scalar-heavy code.
- **Register allocation with slot reuse** (line 113-155): a value's slot is freed after its last reader, so the working set stays small. The comment at line 11 ("one slot is 1 KiB") shows awareness of cache pressure.
- **AVX2 dispatch** (line 197): the `EvalBase`/`EvalAvx2` function-pointer pattern, same as the rasterizer. The AVX2 variant recompiles the same `EvalBody` with the target attribute.
- **Raster program support** (line 489+): `RasteriseProgram` handles fragment programs with varyings, scissor, blend, clip. The lane tile shape (`columns = 32`, line 174) gives 2×2 quads for `Fwidth`.
- **Format-aware rounding** (`StoreRow<F>`, line 386): `RoundTo<RGBA8>` / `RoundTo<RGBA16F>` / `RoundTo<RGBA32F>` match GPU rounding, so the software backend produces the same banding a GPU would.

**Weaknesses:**
- **No FMA in the inner loop.** `EvalBody` uses `+` and `*` operators, which the compiler may or may not contract to FMA depending on `-ffp-contract`. The `MulAdd` helper in `F32x4.hpp` (line 277) exists but the software kernel doesn't use it explicitly. This is the same instruction-selection gap as the GPU emitters.
- **No manual SIMD intrinsics** in the kernel eval loop — it relies entirely on auto-vectorization. This is the opportunity identified in the manual-assembly analysis (the `SpanBody` 4-pixel-wide recommendation).
- **The 64-lane width is fixed.** For small images (e.g. a 32×32 mipmap level), 64 lanes may exceed the row width and waste work. A width-adaptive lane count would be better.

---

## Part 5 — Backend parity and testing

The engine's strongest quality is **backend parity**. The software backend is the reference; the three GPU emitters are designed to produce bit-matching results. The key correctness decisions:

1. **`Mix` is written out as `a + (b - a) * c`** (not as `FMix`/`lerp`) to match the software backend's rounding (`SpirvEmitter.cpp:480`).
2. **Texel decode is identical** across all backends: RGBA8 via `UnpackUnorm4x8`, RGBA16F via two `UnpackHalf2x16`, RGBA32F via four bitcast loads.
3. **Bilinear filtering is manual** in all backends (not using hardware `SampleLevel` with a linear sampler) — the SPIR-V emitter's `SampleUV` (line 445-461) does 4 `Texel` loads + 3 lerps, exactly matching the software backend's `Texel<Linear>`. This is deliberately slower than hardware filtering but guarantees identical results.
4. **Clip-space conventions are consistent**: Vulkan (y down), Metal/WebGPU (y up) — each emitter flips appropriately, documented in comments.
5. **The `gfx_tests.cpp` and `gfx_web_tests.cpp` suites** (1,328 and 456 lines respectively) verify parity with pixel statistics.

This is excellent engineering. The decision to use manual bilinear filtering instead of hardware samplers is a deliberate correctness-over-performance choice that ensures all four backends produce the same pixels.

---

## Part 6 — Recommendations

### Tier 1: High-leverage, low-effort improvements

**R-1. Add FMA contraction to the emitters.**
Replace `OpFAdd(OpFMul(a, b), c)` patterns with `OpFma(a, b, c)` in the SPIR-V emitter (requires the `FloatControls` capability and `NoContraction` decoration to be correct). For MSL, use `fma(a, b, c)`. For WGSL, use `f32x4_qfma` (relaxed SIMD). This is a 2-3 instruction reduction per `Mix`/`MulAdd`/bilinear-interpolate node and improves throughput on all GPUs.
- **Effort:** 4 hours (3 emitters + tests).
- **Risk:** Medium — must verify bit-matching with `NoContraction` decoration, otherwise different backends may produce different last-bit results.

**R-2. Add a post-fusion CSE pass.**
After fusion inlines a producer into multiple consumers, the inlined nodes are duplicated. A simple CSE pass over the fused graph (using the existing `NodeKey` hash + `SameNode` from `Kernel.cpp:20-36`) would collapse them. The hash-consing infrastructure already exists — just run it over the post-fusion graph before emission.
- **Effort:** 2 hours.
- **Risk:** Low — uses existing, tested hash infrastructure.

**R-3. Hoist `GetDimensions` in the Slang generator.**
The `tap` function in `SlangGen.cpp:38` calls `GetDimensions` per tap. For a 9-tap blur, that's 9 calls returning the same value. Hoist one `uint2 size; input0.GetDimensions(size.x, size.y);` at the top of the function and pass it to `tap`.
- **Effort:** 30 minutes.
- **Risk:** None.

**R-4. Add constant-specialization for known uniforms.**
When `CompileOptions::specialize` is true (a new flag), the compiler can fold uniform values that are known to be constant for the frame (from `FrameBuilder::Uniforms()`) into the graph as `Const` nodes, then re-run `Simplify`. This enables more peephole opts (e.g. `Mix(a, b, 0.5)` with a known 0.5 can't be simplified, but `Mix(a, b, 0.0)` can). The trade-off: the plan cache must key on the specialized uniform values, not just the structural hash. Gate it behind a flag so the default (structural-keyed) cache still works.
- **Effort:** 1 day.
- **Risk:** Medium — must update the plan cache key and the `FrameShape`/`FrameContent` hashing.

### Tier 2: Flexibility expansions (for "complex shaders")

**R-5. Add a `Loop` op for bounded iteration.**
```
Op::Loop,  // bound = n.a (Const); body = n.b (subgraph root); accum = n.c
```
The software backend unrolls the loop (it knows `n.a` is a constant). The GPU emitters emit a `for` loop (SPIR-V: `OpLoopMerge` + `OpBranchConditional`; MSL/WGSL: `for` statement). This enables large convolutions (Gaussian blur with σ=10 → 60-tap loop instead of 60 `Sample` nodes) and ray marching with a fixed step count.
- **Effort:** 2-3 days (IR + all 4 backends + tests).
- **Risk:** Medium — loop semantics need careful spec (is the body a subgraph or a separate kernel? how are accumulators threaded?).
- **Impact:** High — unlocks large-kernel convolutions, ray marching, multi-sample soft shadows.

**R-6. Add integer ops.**
Add `Op::IAdd, ISub, IMul, IShl, IShr, IAnd, IOr, IXor, BitCastF2I, BitCastI2F`. This enables bit manipulation in shaders (packing, hashing, bitfield extraction), which is needed for GPU-driven culling, hash-grid voxel lookup, and some compression/decompression. The SPIR-V emitter already uses these internally — just expose them in the IR.
- **Effort:** 1 day (IR + emitters — the SPIR-V opcodes already exist in the enum at `SpirvEmitter.cpp:24`).
- **Risk:** Low.

**R-7. Add storage buffer support.**
Add a `Buffer` resource type alongside `Image`:
```
Image Buffer(std::string_view name, BufferDesc desc, std::span<const float> data);
Expr k.BufferLoad(int input, Expr index);
void k.BufferStore(int input, Expr index, Expr value);
```
This enables compute passes that read/write structured data (particle systems, GPU culling, mesh vertex generation). The heap already IS a storage buffer (one big `array<u32>`); this would let kernels declare named, typed sub-views of it.
- **Effort:** 2 days.
- **Risk:** Medium — the heap layout and aliasing passes need to account for buffer lifetimes.
- **Impact:** High — unlocks GPU-compute workloads beyond image processing.

**R-8. Add `If`/`Else` with early-out.**
Currently `Select(cond, a, b)` always evaluates both branches. Add:
```
Op::If,  // cond = n.a; then = n.b; else = n.c (evaluated lazily)
```
The software backend would need to mask lanes (the current `mask` system can extend to "skip evaluation for lanes where cond is false"). The GPU emitters emit `OpSelect` (which already does per-lane selection) — so on GPU this is the same as `Select`, but on the software backend it could skip the body for masked lanes. The real win is when `b` is expensive and `cond` is usually false.
- **Effort:** 2 days.
- **Risk:** Medium — lane masking in the software backend interacts with invariant hoisting and derivatives.
- **Impact:** Medium — useful for materials with expensive rare branches.

### Tier 3: Modern GPU features

**R-9. Add subpass input / tile shading.**
For mobile (Metal tile shading, Vulkan subpasses), add:
```
Op::SubpassInput,  // reads the current pixel's value from the previous subpass's attachment
```
This lets a G-buffer pass write albedo/normal/depth, then a lighting pass reads them from tile memory without a barrier. On Apple silicon this can be 2-4× faster than the separate-image approach.
- **Effort:** 3-5 days (IR + Metal tile shader emitter + Vulkan subpass setup + framebuffer aliasing).
- **Risk:** High — tile shading is Metal-specific; Vulkan subpasses are deprecated in favor of dynamic rendering. Backend divergence.
- **Impact:** High on mobile, low on desktop.

**R-10. Add bindless descriptor arrays.**
The current "one big heap" model is already bindless-adjacent. For true bindless textures (sample from an array of texture descriptors), add:
```
Op::SampleBindless,  // input = descriptor index node; uv = a.xy
```
This lets a shader sample from many textures without binding each one. Useful for bindless material systems (each draw picks its texture from an index buffer).
- **Effort:** 3 days (descriptor indexing extension in Vulkan, bindless in Metal, minimal in WGSL).
- **Risk:** Medium — feature support varies by GPU.
- **Impact:** Medium — the heap already handles most of this use case.

**R-11. Add mesh shader / task shader support.**
For future GPU-driven rendering:
```
FrameBuilder::MeshShaderPass(desc, taskGraph, meshGraph, fragmentGraph, ...);
```
This is a significant scope expansion — mesh shaders generate their own topology, which doesn't fit the current "vertex pulling from heap" model. Only worth doing if the engine commits to GPU-driven rendering for very high draw counts (>100k draws/frame).
- **Effort:** 1-2 weeks.
- **Risk:** High — completely new pipeline stage.
- **Impact:** Only for extreme draw-count scenarios.

### Tier 4: Emitter quality

**R-12. Run spirv-opt on the emitted SPIR-V.**
After the SPIR-V emitter produces a module, run `spirv-opt` (from the Vulkan SDK) with a standard optimization recipe:
```
spirv-opt -O input.spv -o output.spv
```
This runs CSE, DCE, constant propagation, local-single-store elimination, and more. The engine already has a GPU program cache (`UseProgramCache`) — the optimized SPIR-V would be cached. The first frame pays the spirv-opt cost (~10-50ms per shader), subsequent frames load the optimized module.
- **Effort:** 1 day (integrate spirv-opt as a build/post-compile step).
- **Risk:** Low — spirv-opt preserves semantics.
- **Impact:** 10-30% smaller shaders, potentially faster compilation on the GPU driver.

**R-13. Restructure the Slang generator to emit expression trees.**
Instead of one `let` per node, reconstruct the expression tree: `Mul(Add(a, b), c)` → `(a + b) * c`. This produces more readable Slang and lets the Slang compiler see the full expression for its own optimizer. The implementation: walk the graph from the root, emit parenthesized expressions for binary ops, only emit `let` for nodes with multiple users (CSE).
- **Effort:** 1 day.
- **Risk:** Low.
- **Impact:** Better Slang output, better Slang-compiler optimization.

**R-14. Consolidate to one emitter path.**
The engine currently has FOUR code generators: `SlangGen`, `SpirvEmitter`, `MslEmitter`, `WgslEmitter`. The Slang path can already produce all four targets. Consider:
- **Option A:** Drop the three native emitters, use only Slang. Pro: less code to maintain. Con: adds a Slang build dependency, loses the direct SPIR-V control.
- **Option B:** Drop Slang, keep the three native emitters. Pro: no external dependency, full control. Con: more code to maintain, but they're already written and tested.
- **Option C:** Keep both, but make Slang the primary and native emitters the fallback. The current state seems to be Option C but with no clear documentation of when each is used.

The pragmatic recommendation: **Option B** (drop Slang as a runtime dependency, keep the native emitters). The native emitters are already correct, tested, and produce good code. Slang is a heavy build dependency and the generated Slang is basic (R-13). Keep `SlangGen.cpp` as a debug output (`MACRO_RENDER_DEBUG=2`) for human inspection, but don't use it as a production path.

---

## Part 7 — Overall assessment

MacroEngine's graphics IR is a **thoughtful, well-executed system for its scope** (2D games + 3D forward rasterizer + post-processing). The design lineage (tinygrad UOps + Halide fusion + SPIR-V's SSA) is correct and the implementation is clean. The frame compiler's four passes (liveness → fusion → dead-maths → aliasing) are the right optimizations in the right order, and every fusion decision is logged with a reason — this is production-quality debugging infrastructure.

The IR is **not designed for complex shaders** as the term is commonly used in modern rendering (ray tracing, mesh shaders, bindless material graphs, multi-pass G-buffer with subpass feedback, compute pipelines with structured buffers). That's not a flaw — it's a scope decision. The engine's `RULES.md` says "2D and 3D are never folded together" and "separate features are separate modules" — the IR follows this philosophy: it does what it does, correctly and efficiently, and doesn't try to be a universal shader language.

The main gaps, in priority order:
1. **No FMA instruction selection** — leaves 20-30% performance on the table on all GPUs (R-1).
2. **No post-fusion CSE** — fused graphs have duplicated nodes (R-2).
3. **No loops** — caps convolution/ray-march expressiveness (R-5).
4. **No integer ops** — caps bit-manipulation and GPU-driven rendering (R-6).
5. **No spirv-opt integration** — emitted SPIR-V is correct but unoptimized (R-12).

The emitters are correct and produce matching results across all four backends — this is the system's greatest strength and the thing most student/engine projects get wrong. The deliberate choice to use manual bilinear filtering instead of hardware samplers (to guarantee bit-matching) shows mature engineering judgment: correctness and parity over peak performance.

**For the question "are they excellent in flexibility to do complex shaders?"** — No, but they're not trying to be. They're excellent at what they do (image-processing kernels + forward raster with fragment programs), and the scope is deliberately bounded.

**For "do they have a good optimizer?"** — The frame-level optimizer (fusion + aliasing) is excellent. The per-graph simplifier is good. There is no IR-level optimizer (CSE/GVN/constant-prop post-fusion), which is the main gap.

**For "do they have good emitters?"** — Yes, for correctness and parity. They're clean, readable, and produce matching results across all targets. They're not good for peak performance (no instruction selection, no spirv-opt), but that's a deliberate trade-off for correctness.

---

*Companion to `MacroEngine_code_audit.md`, `MacroEngine_compilation_speed.md`, `MacroEngine_manual_assembly.md`, and `MacroEngine_manual_assembly_neon_wasm.md`.*
