# Software rasterisers — what raylib's rlsw does (5 Dec 2026)

Source read: `rlsw.h` v1.6 (raylib `src/external`, MIT, Le Juez Victor / Bigfoot71, reviewed by raysan5), 6,019
lines. An OpenGL 1.1-style renderer so raylib runs without a GPU. Single-threaded.

## Techniques (verified in the code)

1. **State variants by self-inclusion.** The file `#include __FILE__` 16 times for triangles (COLOR_INTERP ×
   TEXTURE_2D × DEPTH_TEST × BLEND) and 16 for quads; each pass compiles one rasteriser with the enabled states as
   compile-time `#if`s, and a function table picks it per draw. Inner loops contain no state branches.
   C++ equivalent: a function template on a flags parameter + a table of instantiations.
2. **Scanline spans, not bounding-box tests.** Vertices sorted by y; left/right edges stepped with per-edge
   gradients (`SW_GRAD`/`SW_VADD`); upper and lower halves. Per-triangle constants computed once
   (`dZdx`, `dCdx`, `dTdx`, `dTdy`, `dWdx`) from the plane equation; per pixel it only adds.
3. **Sub-pixel correction.** Starting values are advanced by `1 - fract(y0)` and `1 - fract(x)` so attributes are
   sampled at the pixel position. Coverage uses integer truncation of edge x (not a strict top-left rule).
4. **Perspective correction per 16-pixel block.** Two reciprocals per block, affine inside (`SW_AFFINE_BLOCK 16`);
   skipped entirely when neither colour nor UV interpolation is enabled.
5. **Flat colour** computed once per triangle when colour interpolation is off.
6. **Sampler chosen per triangle** from UV derivatives: `L² = max(|dU|², |dV|²)`; `L² > 1` → minification filter,
   else magnification (nearest or bilinear) — one function pointer, no per-pixel test.
7. **Axis-aligned quad fast path** (`sw_quad_is_axis_aligned`): sprites/text skip triangle setup; corners classified
   by `x±y`, gradients along x and y, clipped start offsets, affine only.
8. **Blend factors as a table** of macro-generated functions (11 factors); blend skipped by a NOOP flag.
9. **Small framebuffers** (RGB 332/565/888, depth 8/16/24/32) — bandwidth, not ALU, is the limit on CPU.
10. Clear = fill once then memcpy rows; optional SIMD intrinsics (off by default).

## What we take, and what we already do differently

- Ours runs bands in **parallel** on the job system (rlsw is single-threaded) — keep that.
- Take: spans with per-triangle gradients (2, 3), variant instantiation (1) via templates, flat colour (5),
  per-triangle sampler choice incl. **bilinear** (6), axis-aligned quad fast path (7), blend variants (8).
- Use a proper **top-left fill rule** with pixel centres at +0.5 (D3D/Vulkan rule) so shared edges are drawn once —
  matters for additive/alpha blending (double-hit seams), and for matching the GPU backends pixel-for-pixel.
- Our pipeline is 2D-only for now (no depth, no w) — perspective blocks (4) come with the 3D library.
- Our kernel interpreter is a different beast (no rlsw equivalent); improvements there come from compiler ideas:
  hoisting uniform/constant nodes out of the pixel loop, row-invariant nodes, live-component analysis,
  peephole folding, cheaper transcendental functions.
