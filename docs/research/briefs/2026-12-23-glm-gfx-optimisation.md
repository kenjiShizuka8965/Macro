# Brief for GLM: performance-per-watt review of the gfx stack (23 Dec 2026)

This is research and review only. Do not write engine code. Suggestion diffs are welcome, clearly marked.

Deliver one markdown report (under about 5,000 words) with:
- findings ranked by expected gain per unit of work;
- for each: the file and function, the evidence (code you read, or a cited measurement), the expected gain in
  numbers, and how we would measure it with our own tools (below);
- sources with links (vendor optimisation guides, papers, driver source);
- a licence note for any code you point us at.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public), C++20.
- **gfx** (`lib/gfx/`) is our own GPU stack:
  - frame graphs (`include/macro/gfx/Frame.hpp`);
  - a kernel language as a node graph (`core/include/macro/core/gfx/Kernel.hpp`, `core/src/gfx/Kernel.cpp`);
  - a compiler (`src/Compiler.cpp`: fusion, slot reuse; `src/RangeAnalysis.cpp`; `src/HeapLayout.cpp`);
  - emitters:
    - SPIR-V for Vulkan (`src/SpirvEmitter.cpp`);
    - MSL for Metal (`src/MslEmitter.cpp`);
    - WGSL for WebGPU (`src/WgslEmitter.cpp`);
    - a CPU interpreter / JIT-free software backend (`src/SoftwareBackend.cpp`, `src/SoftwareKernels.cpp`).
- **Memory model:** all buffers and most images live in one storage-buffer heap (a `uint` array). Steps get
  offsets through a parameter block. Native textures are used only for mipmapped materials.
- **3D front end:** `modules/render/src/gfx/GfxScene3D.cpp`, forward shading. Lit fragment program in
  `LitFragment`.
- **Benchmarks:**
  - `apps/gfx_demo/op_bench.cpp`: memory, ALU, texture, matmul, scan, ray tracing ops;
  - `apps/gfx_demo/gfx_raster_bench`.
- **CI:** CI posts results per machine on the public `ci-results` branch (`results/<machine>/<commit>.json`, job
  `ops`).

## What we already know (please don't repeat it, build on it)

- **7900 XTX (RADV, Linux):**
  - alu.fma reaches 99% of peak.
  - mem.copy, shared.reduce and lib.scan sit at 50-60% of the 960 GB/s peak.
  - fp32 lib.matmul reaches 40% of peak; the fp16 matrix-unit path 47%.
- **Already checked:**
  - The RDNA3 ISA, dumped with RADV's null winsys, already uses `buffer_load_b128` / `buffer_store_b128` for the
    copy.
  - The fp32 matmul does 16 FMAs per `ds_load_b128`, so we believe it is LDS-bound. A 128x64 tile variant is in
    A/B.
- **Just changed:**
  - Buffer compute steps now use 64x1 groups (were 8x8).
  - CI now records the amdgpu memory and shader clock levels during each op.
- **Apple:** M1/M2/M5 Metal results are on the same branch.
- **Ray tracing:** compute ray tracing is a 4-wide BVH with a register stack.

## Questions

1. **Bandwidth.** Why might a streaming copy on RDNA3 under RADV stop at ~55% of peak?
   - Possible causes: memory clock DPM for sub-millisecond dispatches, write allocation, channel or bank
     conflicts from our heap layout, wave32 vs wave64, the number of waves in flight, or `robustBufferAccess`.
   - What do AMD's RDNA3 guides and Mesa / ACO say?
   - What does a copy that reaches 85%+ look like? Give a concrete kernel shape.
2. **One heap of uints vs typed buffers.** Does aliasing everything in one SSBO cost us anywhere?
   - On RADV / ACO, Apple's compiler, and Tint / Dawn for WebGPU.
   - Consider alignment knowledge, bounds checks, descriptor indexing, and robustness.
   - Would per-buffer bindings or buffer device addresses (with alignment hints) help?
3. **Matmul.** Whether the 7900 XTX's LDS bandwidth explains the 40% we see.
   - How to reach 70%+ fp32: register blocking, B-broadcast via DPP / subgroup shuffles, or double buffering.
   - How to reach 70%+ with WMMA fp16 (`VK_KHR_cooperative_matrix`).
   - Same question for Apple simdgroup matrices.
   - Cite known kernels (for example, AMD's rocWMMA, tinygrad's, llama.cpp's Vulkan backend) and what they do.
4. **Emitter-level optimisations we may be missing.** Compare our SPIR-V / MSL / WGSL with what Slang, DXC, Tint
   and LLVM do before handing code to drivers.
   - Topics: loop unrolling policy, keeping values in registers across loops, subgroup ops for reductions / scans,
     avoiding per-component Selects for bounds checks, and the relaxed-precision / fp16 paths.
   - Which of these do drivers already do, so that doing them ourselves gains nothing?
5. **Raster path.** Our forward passes shade in a mesh-pass fragment program.
   - What would save the most energy at our scale (Sponza, a 1M-triangle instanced forest, 400 VAT characters)?
   - Candidates: depth pre-pass vs none, early-Z preservation, overdraw on tile-based GPUs (Apple), 16-bit
     render targets, and fusing post passes.
6. **Software backend.** It interprets kernel graphs on the CPU with SIMD.
   - What are the biggest wins: tracing JIT, better vectorisation, tile scheduling?
7. **Measurement.** For each recommendation, which counter or op proves it?
   - Name Linux tools (`radeontop`, `umr`, RGP-compatible captures under RADV, `perf` for the CPU side) and
     macOS tools.

## Constraints

- Performance per watt first, learnability second.
- No vendor SDKs in the build (dlopen at most).
- Must keep working on WebGPU and the software backend.
- MSVC-safe C++20.
