# glim (GPU lightmapper) — what to take for our baker

Source: github.com/z3y/glim (MIT, © 2026 z3y), read at the head of `master` on 26 Dec 2026. It is a Unity
lightmapper: a Rust core with Vulkan compute (Slang shaders), about 21k lines. Nothing was copied; these are
design notes for our own path tracer and baker (TODO: "own path tracer + lightmap baker with glim's ideas").

## What it is

- It bakes into the UV2 Unity already made. **It does not unwrap**: `pack.rs` finds islands in the given UVs and
  packs them. So our own unwrapper (charts plus packing, user decision 26 Dec) is still ours to write.
- Rays use hardware ray query where there is one, else a compressed 8-wide BVH (CWBVH, Ylitie et al. 2017; built as
  an SBVH with binned SAH and spatial splits, leaves of at most 3 triangles). We have both halves already: Op::RayQuery
  and our BVH walk in compute.
- Output: non-directional, dominant-direction or L1 SH lightmaps; L2 SH light probes; shadowmask; AO.

## Ideas worth taking (in rough order of value per effort)

1. **Lighting cache between bounces.** Each bounce doesn't trace a full path. A texel traces cosine-weighted rays,
   and at each hit reads the hit texel's light from the previous bounce's lightmap (ping-pong buffers), times
   albedo. Much less noise than path tracing for the same rays. The catch: the whole scene bakes together. Fits our
   heap and compute model directly; it is also the same idea as the radiance sweep's bounce, but on surfaces.
2. **Texel compaction in Morton order.** Only covered texels are traced, in a buffer sorted by Z-order, so
   neighbouring threads shoot coherent rays. Cheap to do in our compute steps.
3. **Owen-scrambled Sobol (Burley 2020) with blue-noise sample indexing per texel.** Leftover noise becomes fine
   grain that a denoiser (or a small blur) removes. Their `sobol_burley.slang` is 261 lines (MIT); our own version is
   small.
4. **Leak detection instead of texel validity.** Before baking, each sample shoots 8 short rays along the surface
   (U, V and the diagonals). A back-face hit means the texel sees inside closed geometry (a wall through a floor):
   move the sample just outside that face. A nearby non-coplanar front face means don't jitter the sample. Always
   finds a surface, unlike dilation.
5. **Conservative meta pass.** Albedo and emission are rendered in lightmap space with a conservatively grown mesh,
   so thin chart edges get texels; sampled with point filtering to reduce leaks. We can rasterise conservatively in
   our own compute raster.
6. **Seam stitching by least squares.** Points sampled along both sides of each seam edge; conjugate gradient moves
   texels so bilinear filtering agrees on both sides. Constraints fade out between 50% and 80% contrast so real
   edges (shadow boundaries) stay sharp. About 560 lines.
7. **Block fill for BC compression.** Empty texels are filled from a 4x4-aligned coverage-weighted pyramid, so BC
   blocks that mix chart and background stay near one colour. This matters for us now that BC7 textures exist:
   lightmaps would go BC6H/BC7.
8. **Shadow terminator fix** (Hanika 2021, as in Cycles): lift shadow-ray origins toward the smooth-normal surface
   near the terminator.
9. **Light tree for emissive triangles** (Conty Estevez & Kulla 2018), with MIS against BSDF sampling. Later, once we
   have many emissive surfaces.
10. **SH deringing** (Lanczos window on bands 1–2, direct light only) for the probes.

## Packing (pack.rs) in one paragraph

Islands come from union-find on shared vertex indices, or the same UV *and* the same 3D position (hard-normal
splits), but never the same UV at different positions. Each chart is rasterised into a bitmap at the current
scale. Charts are placed largest first by searching runs of free bits in 64-bit words. The scale is iterated
(binary search) until everything fits, with padding in texels. "Split charts" mode packs islands separately;
otherwise each mesh is one chart with a scale and offset.

## How this maps onto our plan

- Unwrapper (ours): segment charts by normal deviation and seams, parameterise each (LSCM or simple planar
  projection to start), then pack the way pack.rs does (bitmaps, bit runs, scale search).
- Baker: direct light per texel (we already have shadows and RT), then N bounces through the lighting cache, then
  denoise (a joint bilateral to start; OIDN is a large external dependency), leak fix, seam stitch, block fill,
  BC encode.
- Path tracer: Sobol-Burley sampling and the terminator fix carry over to our real-time path tracer too.
