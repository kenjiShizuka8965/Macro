# Brief for GLM: the neural renderer - encodings, precision, live training, view-dependent effects (26 Dec 2026)

This is research and review only. Do not write engine code. Suggestion diffs are welcome, clearly marked.

## What to deliver

One markdown report, under about 6,000 words:

- **Recommendations** for each question below: the technique, why, expected quality and cost on our machines (7900 XTX on
  Linux and Windows, M5 Air, Mac mini), and the risk.
- **A build order** for the next six steps.
- **Sources with links:** papers, NVIDIA's tiny-cuda-nn and NRC material, talks.
- **Licence notes** for any code you point at. Permissive only (MIT / BSD / Apache / zlib); no GPL.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public), C++20.
- **Networks:** `lib/gfx/include/macro/gfx/lib/NeuralField.hpp` / `src/lib/NeuralField.cpp`.
  - `MlpEvaluate`: all layers fused in one per-pixel kernel, weights read as vec4s from a storage buffer.
  - `MlpTrainer`: CPU, Adam / AdamW, relative L2 loss.
  - `MlpGpuTrainer`, a step of 1 + layers compute dispatches with no readback:
    - kernel A, one thread per sample: forward and backward pass;
    - kernel B per layer, one thread per 4 weights: the gradient summed over the batch, then a fused AdamW update.
  - Matches the CPU trainer to about 1e-8.
- **Neural renderer:** `modules/render/include/macro/render/NeuralRenderer.hpp` / `src/gfx/NeuralRenderer.cpp`.
  - Inputs: frequency-encoded world position (5 octaves) plus the normal.
  - Output: indirect light divided by albedo. Colour = exact direct light (shadow rays) + albedo × network.
  - Trained per scene against our path tracer (feature images: `RayTracingSettings::pathFeatures`).
  - Network: 32 wide × 2 hidden layers.
  - Today's test (`TestNeuralRenderer`): on an unseen camera the error is 0.034, against 0.077 for direct light alone.
- **Existing matrix paths:** `lib/gfx/include/macro/gfx/lib/Nn.hpp`:
  - `DenseMatrix` uses Metal simdgroup matrices;
  - `DenseMatrixHalf` uses Vulkan `VK_KHR_cooperative_matrix` in fp16.
- **Capabilities:** probed in `GpuCapabilities` (`Frame.hpp`): float16, int8Dot, matrixUnits, subgroups. We have no bf16
  capability yet.

## Questions

1. **Input encoding:**
   - The multi-resolution hash grid (Müller 2022) versus frequency versus dense or tri-plane grids for a per-scene
     radiance cache.
   - Table sizes, levels and memory for a Bistro-sized scene.
   - How to train the grid in our model, where hash-table gradients need scattered atomic adds. We have integer atomics,
     not float atomics on every backend. What are the alternatives: fixed-point accumulation, sorting, per-tile partial
     sums?
2. **Precision.** We plan bf16 compute for training where the hardware has it (no loss scaling), fp16 plus loss scaling
   elsewhere, fp32 master weights and moments, and fp16 inference. Then:
   - Is that right?
   - Which of our targets have bf16 matrix paths: RDNA3 WMMA, Apple M2+ (MSL bfloat), Vulkan cooperative-matrix bf16?
   - Is fp8 or int8 inference worth trying for a 64-wide MLP with HDR outputs, and with what quantisation scheme?
3. **Live training (neural radiance caching):**
   - Samples per frame, batch size, steps per frame, learning-rate schedule.
   - Self-training (NRC's 1-bounce training paths with cache-terminated suffixes).
   - How long the cache takes to adapt after a light moves.
   - Its cost per frame at 1080p on a 7900 XTX and an M5.
4. **View-dependent and specular effects:** glass, mirrors, glossy floors.
   - NRC follows specular chains and queries the cache at the first rough vertex. How should we decide where to stop,
     and what goes into the inputs (view direction encodings, roughness)?
   - Which effects need the path tracer to support them first? It has no refraction today.
5. **Caustics through a learned cache:** can a radiance cache represent the caustic of a wine glass on a table, given
   training paths that find it (light tracing or MNEE)? What resolution would it need?
6. **Denoising and upscaling with the same machinery:** a small learned denoiser for the path tracer, guided by our
   feature images. Would one network do both cache and denoise, or should they be separate?
7. **Neural texture compression:** we read Synth-6K (MIT; github.com/IanCadle/synth-6k): NTC-style latent grids plus a
   2×64 MLP, decoded at load to BC7. Is decode-at-load the right first step, rather than per-sample NTC inference? How
   would it share code with the radiance cache's training?

## Measuring

Our tests, which you can cite from the CI output on the `ci-results` branch (`results/<machine>/latest.json`):
- `TestMlpGpuTraining` in `tests/gfx_tests.cpp` (`zig build gfx-test -- --only=TestMlpGpuTraining`).
- `TestNeuralRenderer` in `tests/module_tests.cpp` (`zig build module-test -- --only=path`).
