# Brief for GLM: which native API features is gfx leaving on the table? (25 Dec 2026)

This is research and review only. Do not write engine code. Suggestion diffs are welcome, clearly marked.

## What to deliver

One markdown report, under about 5,000 words:

- One table per backend (Vulkan, Metal, WebGPU, CPU): feature | used today? | what it would buy us (in numbers
  where possible) | cost to adopt in our model | verdict (adopt now / later / never, and why).
- Then a ranked list of the top ten across all backends, by expected gain per unit of work. Our priorities:
  performance per watt first, learnability second.
- Sources with links: specs, vendor guides, driver source, talks.
- A licence note for any code you point us at.

## The project

**Where things are:**
- Repository: https://github.com/kenjiShizuka8965/Macro (public), C++20.
- GPU stack: `lib/gfx/`.
- Frame graphs: `include/macro/gfx/Frame.hpp`.
- Kernel IR: `core/include/macro/core/gfx/Kernel.hpp`.
- Compiler: `src/Compiler.cpp`.
- Backends:
  - Vulkan: `src/vulkan/VulkanBackend.cpp` + `SpirvEmitter.cpp`.
  - Metal: `src/metal/MetalBackend.cpp` + `MslEmitter.cpp`, plain C++ through the Objective-C runtime.
  - WebGPU: `src/webgpu/WebGpuBackend.cpp` + `WgslEmitter.cpp` + `apps/web/macro_webgpu.js`.
  - CPU: `src/SoftwareKernels.cpp` / `SoftwareRaster.cpp`.

**The model, deliberately portable** (`docs/design/GpuInterface.md`):
- One storage-buffer heap of uints holds images, buffers and per-frame parameter blocks. A 4-byte root offset goes
  in as a push constant (Vulkan), `setBytes` (Metal), or a dynamic uniform offset (WebGPU).
- Native textures exist only for mipmapped / filtered materials.
- Steps run in order with one global barrier between them; on Metal, one encoder per step.
- Kernels are emitted from a fused node graph and cached per shape (Vulkan pipeline cache; programs cached on disk).
- Raster: dynamic rendering into a colour image, then a copy into the heap.
- Two frames in flight. One upload buffer and one copy bring each frame's data in; one readback buffer takes results
  out. That's the "send everything at once" the explicit APIs reward, already done.

**Native features already in use** (please verify, and correct us if wrong):
- **Vulkan 1.3:** dynamic rendering, synchronization2, the pipeline cache, push constants, indirect draws
  (GPU-counted mesh passes), subgroup arithmetic (scans / reductions), `VK_KHR_cooperative_matrix` (fp16 matmul),
  `VK_KHR_ray_query` + acceleration structures (with buffer device address for those only),
  `VK_KHR_video_decode/encode_queue`, HDR (`VK_EXT_hdr_metadata`, swapchain colour spaces), and some
  `VK_EXT_mesh_shader` (check how far).
- **Metal:** simdgroup matrices, `useResources` residency for ray tracing and native textures, indirect draws, EDR.
- **WebGPU:** what core WebGPU allows, and no timestamps.
- **CPU:** a register-program interpreter over SIMD lanes. There is no JIT for kernels. The engine does have its own
  x64 / arm64 JIT for WebAssembly mods (`lib/wasm/src/WasmJitX64.cpp` and its arm64 sibling), which could be reused
  as an assembler.

**What we know is not used, or is under review:**
- Timeline semaphores, async compute and dedicated transfer queues, `VK_EXT_graphics_pipeline_library` /
  shader objects, descriptor buffers, `VK_EXT_memory_budget`, sparse resources, variable-rate shading,
  `VK_EXT_fragment_shader_interlock`, `VK_EXT_shader_tile_image`, `VK_KHR_dynamic_rendering_local_read`.
- Metal: imageblocks / tile shaders, raster order groups, `MTLHeap` placement and aliasing, binary archives
  (pipeline caching), argument buffers tier 2, function constants, Metal 4 tensors (see
  `docs/research/metal4-tensor-api.md`).
- WebGPU: optional features (subgroups, f16, timestamp queries, `dual-source-blending`), and Chromium experimental
  pixel-local storage / framebuffer fetch.
- Hardware texture compression (BC / ASTC / ETC2): deferred by design, because images sit in the heap.
- A new memory checker (`src/MemoryCheck.cpp`, 25 Dec) proves which accesses are private to a thread. The same
  read/write sets could let the backends skip the global barrier between independent steps.

## Questions

1. **The heap model versus native resources.** Where does keeping images in a uint heap cost us measurably?
   Consider texture caches and units, compression (bandwidth and power), framebuffer compression (DCC on AMD,
   lossless on Apple), and tile memory on Apple / mobile. Which of these can we get back without giving up one
   heap? For example: native images only for render targets and sampled materials; heap for everything else.
2. **Barriers and queues.** How much does one global barrier per step cost on RDNA3, Apple and Dawn, for a frame of
   about 60 steps? What would dependency-based barriers (we know every step's read and write sets) and async
   compute for independent chains, such as shadows next to AO or culling next to the depth pre-pass, gain?
   Name the drivers and GPUs where async compute actually overlaps.
3. **Pipelines.** We build pipelines lazily per kernel shape, with a pipeline cache. What do
   `VK_EXT_graphics_pipeline_library`, shader objects, and Metal binary archives / function constants buy for
   first-frame hitches and compile energy? Is precompiling at load time from a recorded shape list worth it?
4. **Order-independent transparency, per backend.** We plan a per-pixel list with atomics as the portable path,
   `VK_EXT_fragment_shader_interlock` where present (RADV has it via POPS, AMD's Windows driver may not), and Metal
   imageblocks with raster order groups.
   - Is this the right split?
   - What do `VK_EXT_shader_tile_image` / `local_read` give on desktop versus mobile?
   - Which K (layers per pixel) and memory budget make sense?
5. **CPU backend.** Report F (`docs/research/reports/2026-12-23-F-gfx-performance-per-watt.md`, finding 10) ranked
   tiling through L2 and swizzled textures above a JIT. With that in mind:
   - Would a small template JIT reusing our wasm JIT's assembler beat the interpreter enough to matter? Report F
     estimates 1.3-2x on ALU-bound kernels.
   - What are the AVX-512 / SVE angles?
6. **WebGPU.** Which optional features are safe to use behind feature detection now: subgroups, f16, timestamps?
   What do they gain in Chrome, Safari and Firefox?
7. **Anything else** a reviewer would expect a native-first engine to use that we haven't listed.

## Measuring

Use our tools, so we can repeat the numbers:
- `apps/gfx_demo/op_bench.cpp` and `gfx_raster_bench`.
- The CI `ops` / `perf` jobs. Per machine results are on the `ci-results` branch: 7900 XTX on Linux and Windows,
  M5 Air, Mac mini.
- The CI host probe, which now records every Vulkan device extension (`vulkan_extensions_all`).
