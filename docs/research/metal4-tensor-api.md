# Metal 4 tensor API (MetalPerformancePrimitives) - notes for the gfx matrix-tile op

Source: ggml's Metal backend as vendored in mogecpp (third_party/ggml-0.25.3, MIT), read 17 Dec 2026. The user measured
about 2x fp16 matmul throughput on M5 against simdgroup-matrix kernels there.

- Shader side: `#include <metal_tensor>` and `<MetalPerformancePrimitives/MetalPerformancePrimitives.h>`; needs
  `MTLCompileOptions.languageVersion = 4 << 16` (Metal 4.0) - the headers only exist at that version.
- Device check: `[device supportsFamily:5002]` (MTLGPUFamilyMetal4), then compile a dummy kernel using the headers
  (environments without them fail there). ggml enables it by default only for M5 / M6 / A19 / A20: on M2 Ultra it was
  ~5% slower and on M4 no different from simdgroup matrices.
- Use: tensors over threadgroup memory (`tensor<threadgroup T, dextents<int32_t,2>, tensor_inline>(ptr, extents)`) or
  device memory (`tensor(ptr, dextents, strides)`); `mpp::tensor_ops::matmul2d<matmul2d_descriptor(M, N, K,
  transposeLeft, transposeRight, relaxedPrecision, mode::multiply_accumulate), execution_simdgroups<S>> mm;`
  `auto c = mm.get_destination_cooperative_tensor<A, B, float>(); mm.run(a, b, c);` then store c (to threadgroup memory,
  then out). K may be dynamic_extent.
- For us: needs workgroup memory (done: KernelContext::Shared, 7621f33) and a "matrix tile" IR op whose MSL lowering is
  this on Metal4 devices, simdgroup_matrix 8x8 elsewhere on Apple, VK_KHR_cooperative_matrix on Vulkan (RDNA3 WMMA),
  and a shared-memory tiled loop on WebGPU / software.
