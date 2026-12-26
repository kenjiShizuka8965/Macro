# Voxel radiance sweeping: notes and a plan for Macro (25 Dec 2026)

The source is a FragCoord shader, "Voxel Radiance Sweeping" (fragcoord.xyz/s/vqi61wms), plus the author's thread.
The shader is marked all rights reserved, so these notes cover the idea only. No code from it is copied here.
Anything we build gets written from scratch.

## What it does

- **Direct light, soft shadows, a GGX floor lobe and two diffuse bounces, recomputed every frame.** There is no
  temporal accumulation, no denoiser, no shadow or reflection rays, and no analytic per-light loop.
- **Lights are first splatted into a coarse voxel grid** (64 x 4 x 64; bilinear weights in XZ), along with how much
  of each voxel the obstacles fill. Light injection costs about 0.03 ms for 10,000 lights.
- **Direct light comes from sweeping that grid.** The sweep runs along 8 planar XZ directions, then moves light one
  voxel downwards. The sweep happens in shared memory, and obstacle coverage attenuates the light as it travels,
  which is what makes the shadows soft. The results go into floor and wall maps.
- **The bounces repeat the sweep.** Lit surfaces become sources and are swept in 24 3D directions. Walls keep
  separate +X/-X/+Z/-Z faces.
- **Cost (author's figures, RTX 4090):** about 0.6-0.7 ms for every lighting pass together. The cost barely moves
  between 16 and 10,000 lights, because it scales with the grid rather than the light count. Lighting memory is
  2.25 MiB.
- **Limits** come mainly from the coarse grid and FragCoord's restrictions (no storage buffers, 16 KiB of shared
  memory):
  - Shadows close to a light are soft and inaccurate.
  - Contact detail is weak.
  - The author says native Vulkan with storage buffers, a finer grid near the camera and subgroup operations
    gives much sharper results.

## How it maps onto Macro

**Fit with gfx.** gfx already has storage buffers, image kernels and bounded loops (LoopWhile), so the grid can be
one or two storage buffers.

**The sweep itself, in shared memory (correction, 25 Dec 23:00).** An earlier version of these notes said gfx had
no shared memory. That was wrong. gfx has workgroup memory on every backend: 16 KB shared by a 64-thread group
(`KernelContext::Shared`), with barriers inserted automatically. So the sweep can run the way the original does: a
group of 64 threads owns a row of 64 voxels and carries light along it step by step, reading each voxel once. The
gather form (each voxel marches back N voxels: about 8.4M reads per pass on 64x4x64 with 8 directions) remains as
a simple first version and a test reference. Two limits apply: a group is 64 threads along x of one row, and
shared memory can't be used inside `LoopWhile`, so the sweep uses fixed `Loop`s.

**The pieces we already have:**
- the clustered light list, for direct analytic lights near the camera
- GridNavigation-style dense grids
- the froxel fog: the same "inject, then integrate" shape
- the environment and probe machinery, as the far fallback

**Why it fits our priorities:**
- **Performance per watt:** a fixed cost whatever the number of lights, and no temporal history, so no ghosting
  and no TAA dependence.
- **Learnability:** one grid and three kernels.

## A plan

Each step is testable on its own.

1. **Grid and injection.** `RadianceGrid` holds a box and a cell size. Lights and emissive draws are splatted into
   it, and the occupancy comes from the shadow casters' bounds (boxes first). Test: the energy splatted matches the
   energy in.
2. **Direct sweep (gather form).** 8 horizontal directions plus a downward step, with transmittance through
   occupancy. Test: a light behind a wall leaves the far side dark, and soft edges grow with distance.
3. **Shading.** The lit pass samples the grid trilinearly for diffuse, taking direction from the sweep components.
   This replaces the clustered loop beyond N lights, or adds to it. Test: the picture matches the clustered lights
   within tolerance for 16 lights.
4. **Bounces.** Lit surface voxels re-emit (albedo from the draws' base colour), with a 24-direction gather and two
   bounces. Test: a red wall tints the floor beside it.
5. **Scale.** Cascaded grids, finer near the camera (as the author suggests), and a stress scene with 10k lights:
   the timing should stay flat as lights are added.
6. **Related item from the earlier note (PLAN 30).** Layer dynamic sweep shadows over baked lightmaps (the VRChat
   "swept shadows" note), and inject the fog froxels from the same grid ("RCFog").

**Open question:** whether this replaces 2D radiance cascades as the next GI step (2D is still planned for the 2D
renderer), and how far it goes before lightmaps (PLAN 28, second half).
