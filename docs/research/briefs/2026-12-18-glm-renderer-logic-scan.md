# Brief for GLM: a logic-error scan of the renderers (report + one patch)

Same working rules as before. Start from the latest main and say which commit you used. C++20, MSVC-safe. Don't
hand the patch back until `zig build test -Doptimize=fast` and the wasm build pass; put their exit codes and last lines
in the report. Report first, then fixes. A finding without a fix is fine if you explain it.

## Why

Two bugs found this week show the pattern to hunt for. Both were invisible on Linux with lavapipe and broke the
7900 XTX on Windows:

1. **A resource freed while the current command buffer still used it.**
   `VulkanBackend::RecordExport` kept one staging image. When the next export in the same frame had a different size,
   it called `FinishAll()` (which waits only for earlier, submitted frames), destroyed the image, and made a new one.
   But the copy into the old image was already recorded in this frame's unsubmitted command buffer. Result: device
   lost. Fixed by keeping one staging image per size.
2. **Two transfer writes to overlapping heap ranges with no barrier between them.**
   When the heap grows, the old persistent region is copied into the new heap, and the same frame's uploads (meshes,
   textures) are copied into that same range right after. With no barrier, the GPU may run them in either order, so
   stale data could overwrite fresh uploads (missing meshes, garbled font atlas). Fixed with a barrier after the
   resize copy.

A third bug was in a test, but the API makes it easy to repeat: `FrameBuilder::Storage` keeps a span (not a copy)
until EndFrame. A stack array passed from a lambda dangled, and Windows overwrote it.

## Where to look

- `lib/gfx/src/vulkan/VulkanBackend.cpp`, `metal/MetalBackend.cpp`, `webgpu/WebGpuBackend.cpp` (+ `apps/web/macro_webgpu.js`), `Renderer.cpp`, `HeapLayout.cpp`, `Frame.cpp`, `SoftwareKernels.cpp`
- `modules/render/src/gfx/GfxRenderDevice.cpp`, `GfxScene3D.cpp`, `modules/render/src/Renderer3D.cpp`, `BatchRenderer2D.cpp`, the GL device (`modules/render/src/gl/`)
- `modules/vr/src/openxr/OpenXrVr.cpp` (the swapchain export path and the new gaze sampler thread)
- `lib/gfx/src/sim/*` and `lib/gfx/src/effects/*`: Storage / Upload calls whose data might not outlive EndFrame

## What to check (each item: file:line, what goes wrong, how to trigger it, fix)

1. **Lifetimes against the GPU.** Anything destroyed, freed, rewritten or reused (images, buffers, descriptor sets,
   staging memory, mapped upload rings) while the current command buffer or a frame in flight may still use it. This
   includes resize paths, window resize, texture release, and per-frame rings with fewer slots than frames in flight.
2. **Ordering.** Transfer / compute / raster writes and reads of the same memory with no barrier between them in
   one command buffer, and across queues if any. Image layout transitions that assume a previous layout that might
   not hold (first use, after resize, after export).
3. **CPU lifetimes.** Spans and pointers kept past the data's life: `FrameBuilder::Storage` / `Upload` data, mesh
   vertex data while meshes are created or destroyed, vectors that may reallocate while a span into them is kept,
   strings passed as `string_view` to things that keep them.
4. **Threads.** The render thread (`--render-thread` / the VR render path) and the main thread touching the same
   backend or scene state: texture release, mesh creation from asset loading, view targets created or destroyed mid-
   frame, the OpenXR gaze sampler against session teardown.
5. **Arithmetic.** 32-bit overflow in byte offsets or sizes (heaps can approach 4 GB: `maxStorageBufferRange` is
   4095 MB on the XTX), division by zero (empty viewports, zero-size targets), uninitialised members read on first use.
6. **Error paths.** A failed allocation or creation leaving state half-updated, so the next frame uses a dangling or
   null handle.

## Deliverable

- `docs/research/reports/H_renderer_logic_scan.md`: findings, ordered by severity, each with file:line and a trigger.
- One patch with the fixes you are sure of, plus a regression test for each where possible (the gfx tests can make a
  frame do two exports of different sizes, grow the heap mid-session, release a texture between frames, and so on).
