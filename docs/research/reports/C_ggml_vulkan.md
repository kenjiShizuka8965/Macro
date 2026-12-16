# C. ggml's Vulkan backend: what to learn (MIT)

*Report for MacroEngine research, 16 Dec 2026. All ggml facts from llama.cpp `master` (MIT [S14]), files fetched 2026-12-16; line numbers can drift. Copies under `research/_src/C_ggml_vulkan/`. Own arithmetic ESTIMATE (script `scripts/c_dossier_estimates.py`).*

## 1. Matrix-multiply variants

Four shader families for `mul_mm`, selected per device [S1]:

1. **Scalar "dot2" path** — `mul_mm.comp`: one block per output tile, A/B staged in shared memory, register tiles with a hand-written dot product; a `_dot2` variant uses `VK_KHR_shader_integer_dot_product` / `SPV_VALVE_mixed_float_dot_product` when the device reports `dot2_f16` [S5][S7].
2. **Cooperative matrix 1** (`VK_KHR_cooperative_matrix`): same source compiled with `COOPMAT`, using `coopMatLoad/ coopMatMulAdd / coopMatStore`; pipelines get the suffix `_cm1` [S5].
3. **Cooperative matrix 2** (`VK_NV_cooperative_matrix2`): separate `mul_mm_cm2.comp`, SPIR-V 1.6 [S12].
4. **Integer MMQ** — `mul_mmq.comp` / `mul_mmq_cm1.comp`: activations quantised to Q8_1 first by a `quantize_q8_1` kernel [S1].

Instantiated per type pair (A: F32/F16/BF16/F8_E4M3/quantised; B: F16/F32; accumulator F32 or F16 `_f16acc`), plus MoE row routing and a Stream-K variant [S1][S12]. Tile shape = 11 specialisation constants (`BLOCK_SIZE, BM, BN, BK, WM, WN, WMITER, TM, TN, TK, WARP`); host builds small/medium/large tiles × unaligned/`aligned`/`aligned_k_tail` pipelines per key [S1]. **Shared-memory layout** (MIT, ≤12 lines) [S5]:

```glsl
#define SHMEM_STRIDE (BK / 2 + SHMEM_STRIDE_PAD)
shared FLOAT_TYPEV2 buf_a[BM * SHMEM_STRIDE];
shared FLOAT_TYPEV2 buf_b[BN * SHMEM_STRIDE];
shared ACC_TYPE coopmat_stage[TM * TN * NUM_WARPS];   // coopmat only
```

The main loop stages one BK slice, `barrier()`, multiplies register tiles, `barrier()`, advances along K; the epilogue clamps fp16 accumulators to 65,504 and writes with bounds checks [S5]. For tiny N (`n == 1`, up to 8 columns) a `mul_mat_vec.comp` path dequantises block-wise with 4-8 values per thread and row, reducing via shared-memory tree, `subgroupAdd` + shared, or subgroup-only [S8][S9]. Bias/scale/weight-scale of following elementwise ops fold into the epilogue through `fusion_flags` [S9].

## 2. How a variant is chosen

Matmul vs vector path on `n`; tile size by `m`/`n` thresholds (small ≤32, medium ≤64, else large) *after* each tile is disabled when its shared memory exceeds `maxComputeSharedMemorySize`; split-K for narrow-tall problems (k ≥ 2048, ≤8 splits, aiming 8 workgroups per compute unit); Stream-K on coopmat2 devices or forced (k % 256 == 0) [S1]. Device detection queries extensions one by one with env-var overrides (`GGML_VK_DISABLE_COOPMAT`, `…_DISABLE_F16`, `…_DISABLE_FUSION`, `…_FORCE_STREAM_K`, …); stores subgroup size/arithmetic/shuffle support, `uma`, `shader_core_count`, fp16 storage+compute [S1]. Quirks: Apple → medium tile only; MoltenVK loses subgroup shuffle on AMD; Adreno proprietary loses subgroup arithmetic [S1]. **Lesson: variant selection is a per-device feature table, not a benchmark.**

## 3. Pipelines, descriptors, submission

- Shaders are embedded as GLSL + a "recipe" (name, file, SPIR-V version, macro list) built by `vulkan-shaders-gen`; run-time compile with Shaderc at "performance" level (except coopmat1/bf16/rope/dot2), SPIRV-Tools validation in debug, modules cached in a static map keyed by recipe text — one compile per recipe per process [S12][S11].
- **Pipelines lazily**: a request marks `compile_pending`, one thread compiles and signals a condition variable; other callers wait [S1]. `createComputePipeline` is called with `VK_NULL_HANDLE` — **no Vulkan pipeline cache is used** [S1 line 848].
- One device-wide descriptor set layout (13 storage-buffer bindings, one lookup-table binding bound into every set), sets from pools of 256 growing by 50%; dispatch takes the next free set from a per-context ring and **skips `updateDescriptorSets` when bindings are unchanged** [S3]. Push constants ≤128 B (matmul) / 256 B [S4].
- Batching: nodes are recorded and submitted when `submitted_nodes ≥ 100`, FLOPs ≥ 200 GFLOP (scaled for weak AMD GPUs), the last node, or <20% remain (then an `almost_ready` fence is signalled so the host can sleep, then poll) [S1]. One `vkQueueSubmit` per batch [S1].

## 4. How ops are fused

No IR-level fusion pass. Fusion = a hand-written pattern match on the compute graph + an epilogue switch in the *producer's* shader [S1]: multi-add (≤ `MAX_FUSED_ADDS` consecutive ADDs), `MUL_MAT+ADD(+ADD)`, `RMS_NORM+MUL(+ADD(+MUL))`, `RMS_NORM+MUL+ROPE`, `UNARY+MUL`, SSM conv… On a match the first op's dispatch writes into the final tensor, the intermediate is never written, and the loop skips the fused nodes [S1]. `rms_norm.comp` implements it with compile-time defines: `do_multiply`, `RMS_NORM_ADD_FUSION` with `do_post_multiply`, and a rope fusion handing the normalised row through shared memory (`shared FLOAT_TYPE rope_data_a[2*BLOCK_SIZE]`) instead of global memory [S10]. Fusion is disabled when source/destination tensors overlap, and `add_rms_fusion` needs subgroup arithmetic (disabled on Intel) [S1].

## 5. What NeDO could adopt

**fp16 weights** (no IR change beyond a storage-dtype flag): ggml stages tiles as fp16 and loads 8-element vectors when the device has fp16 [S5]; NeDO's weights are already padded to multiples of 4. ESTIMATE: the five named dense matrices (three 96×96 + two 96×384 = 101,376 weights) move 405 KB → 203 KB per pass; with ~115k weights total, fp32 → fp16 halves every weight read. Per thread today: 24 float4 input loads (384 B) + 96×4 float4 weight loads (1,536 B) = 1,920 B for 4 outputs; with fp16 weights the same layout needs 1,152 B (−40%).

**One fused kernel per network evaluation — partially.** ggml does *not* fuse across matmuls; it fuses epilogues and removes intermediate stores. The analogous low-risk steps for NeDO: fuse bias + activation + residual add into each dense epilogue (already done in spirit — NeDO's encode step fuses 9→96 + bias + SiLU in-loop; `Dense` fuses activation; 17 dispatches per net eval: 7 custom + 7 Dense + 3 LayerNorm [LOCAL]); keep the 96-wide row in **shared memory** between consecutive layers inside one workgroup — that goes beyond ggml and is an estimate, not a verified technique.

**Subgroup reductions for LayerNorm/mean pooling:** follow `rms_norm.comp`: each thread sums its strip → `subgroupAdd` → lane 0 writes `sumsh[gl_SubgroupID]` → `barrier()` → every thread sums the partials [S10]. Without subgroups, use the shared-memory tree of `mul_mat_vec_base.glsl` (log2(BLOCK_SIZE) barriers) [S9]. Note ggml re-reads the row from global in the second pass; keeping the 96 values in shared memory is the improvement we can make.

**Tiling with shared memory** (ESTIMATE, cache effects ignored): a workgroup staging R rows × 96 inputs and 96 × C weights and looping over three output tiles reads per output element: R16×C16 → 16 B (9,216 B shared, 30× less traffic than today); R32×C32 → 10 B (18,432 B); R64×C32 → 7 B (30,720 B, 69× less). Real gains smaller — caches already absorb repeated weight reads.

## 6. IR features needed first (priority)

1. **Workgroup shared memory + barriers** — prerequisite for tiling and tree reductions; sufficient without subgroups [S9]. WebGPU default limit 16,384 B (class "maximum"), `maxComputeInvocationsPerWorkgroup` 256 (compatibility 128) [S20]; a 32×32 fp16 tile exceeds the default → request a higher limit or use 16×16 tiles (9,216 B).
2. **fp16 storage buffers** — independent, −40% per-thread traffic (ESTIMATE above); WebGPU exposes fp16 buffers via the optional `shader-f16` feature; Chrome ships `subgroups` since 134 [S19][S21].
3. **Subgroup arithmetic** — optimisation for reductions; not in Firefox ≤165 or Safari ≤27.4 (caniuse, Nov 2026 data) [S21]; must stay optional.

Platform limits verified: Metal threadgroup memory 32 KB (Apple4-11), 16 KB (Apple3), 16,352 B (Apple2); 1024 threads/threadgroup (Apple4+); 16 B alignment [S18]. The 7900 XTX's RADV `maxComputeSharedMemorySize` was NOT verified (vulkan.gpuinfo.org is behind a Cloudflare wall) — the backend itself requires ≥48 KB for one flash-attention path [S1].

## 7. Costs

Shared memory: scalar tiles 4.3-17.4 KB fp16 (BM×BN 32²-128²); coopmat1 12.3-22.5 KB (16×16×16 assumed); `rms_norm` 1 KB at 512 threads; `mul_mat_vec` 128-1,024 B [S5][S9][S10]. Subgroup builtins across 209 shaders: `subgroupShuffleXor`/`subgroupAdd` ×24 each, `subgroupBarrier` ×21, … [S22]. Dispatch: 1 descriptor set per dispatch (recycled); 1 `vkQueueSubmit` per ≤100-node batch [S1]. **No measured Vulkan tokens/s appear anywhere in the llama.cpp docs opened** (README has zero "Vulkan" occurrences; build.md is instructions only) [S15][S16].

## 8. Sources

- [S1] `ggml-vulkan.cpp` (19,795 lines) — https://raw.githubusercontent.com/ggml-org/llama.cpp/master/ggml/src/ggml-vulkan/ggml-vulkan.cpp — **MIT**. [S2] `ggml-vulkan-types.h` — MIT. [S3] `ggml-vulkan-common.h` — MIT. [S4] `ggml-vulkan-push-constants.h` — MIT.
- [S5] `vulkan-shaders/mul_mm.comp` — https://raw.githubusercontent.com/ggml-org/llama.cpp/master/ggml/src/ggml-vulkan/vulkan-shaders/mul_mm.comp — MIT (quoted ≤12 lines). [S6] `mul_mm_funcs.glsl`, [S7] `dot_product_funcs.glsl`, [S8] `mul_mat_vec.comp`, [S9] `mul_mat_vec_base.glsl`, [S10] `rms_norm.comp` — all MIT.
- [S11] `ggml-vulkan-shaderc.cpp/.h`, [S12] `vulkan-shaders-gen.cpp`, [S13] `CMakeLists.txt` — MIT. [S14] llama.cpp LICENSE — MIT ("Copyright (c) 2023-2026 The ggml authors"; vendored Shaderc Apache-2.0, vendored json.hpp MIT). [S15] docs/build.md, [S16] README.md — MIT.
- [S18] Apple Metal Feature Set Tables (Oct 2026) — https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf — Apple, reference only. [S19] Chrome "New in WebGPU 134" — https://developer.chrome.com/blog/new-in-webgpu-134 — reference only. [S20] W3C WebGPU spec — https://www.w3.org/TR/webgpu/ — W3C, reference only. [S21] caniuse WebGPU subgroups — https://caniuse.com/wf-webgpu-subgroups — reference only. [S22] vulkan-shaders/ listing (209 files) — MIT.

No copyleft source used; quotations ≤12 lines from MIT files with paths and lines.

## NOT OPENED / unverified

vulkan.gpuinfo.org RX 7900 XTX report (Cloudflare; RADV shared-memory limit unknown); Vulkan spec minimums and MoltenVK limits; `VK_KHR_cooperative_matrix` spec text and 7900 XTX coopmat shapes (device-query region seen by grep only — coopmat1 shared-memory numbers rest on an assumed 16×16×16); `ggml_vk_buffer_read/write` and `ggml_vk_graph_optimize` bodies (located, not read); git history/issues on Vulkan performance; no tokens/s figure exists in opened sources.
