# Rendering features gfx doesn't have yet — gap analysis and staged plan

Verified 21 Dec against main 93cdb35: the renderer is `lib/gfx` (frame graphs → Compiler.cpp → plans →
Vulkan/Metal/WebGPU/software emitters, per-node kernels in `core/include/macro/core/gfx/Kernel.hpp`), with the
3D front end in `modules/render/src/gfx/GfxScene3D.cpp` and the GL reference path in `GLScene3D.cpp`. Present:
PBR + the glTF extension set (clearcoat, sheen, transmission, volume, iridescence, anisotropy), normal/occlusion
maps, IBL, ACES, PCF shadow maps, fog froxels (`effects/Fog.cpp`), SMAA/FXAA/CRT, ray-traced reflections and
shadows (`lib/RayTracing.cpp`), particles, fluids, XPBD/neural cloth, instancing, skinning, morph targets,
LODs, gaussian splats, foveated rendering. "Sky" today is hemispheric ambient + reflection miss colour
(`LightUniforms::sky/ground`, GfxScene3D.cpp:334,364), not a dome.

Ordered by **value per cost** — performance per watt first, then how easy the result is to learn from the
outside. Each entry: what / cost / mapping onto gfx / reference / software backend / WebGPU+Metal / test.

## 1. Bloom (best value per watt)

- **What:** bright pixels bleed light: threshold → downsample chain → separable blur → upsample-add.
- **Cost:** ~2·log₂(res) full-screen-ish passes at quarter res and below; ≈0.2–0.5 ms at 1080p on an iGPU; no
  extra textures beyond the chain (aliased slots — Compiler.cpp already reuses freed slots).
- **gfx mapping:** a free function `Image Bloom(FrameBuilder&, Image colour, BloomSettings)` in
  `effects/` (the SMAA pattern: record Kernels, return the last Image) wired after AA in GfxScene3D's post
  chain. Every step is a `f.Kernel` — threshold/downsample taps are constant-offset (the compiler *fuses* the
  bright pass into the first downsample), blur is a `k.Loop` (loops disqualify fusion — correct, they need the
  taps). All tunables as `k.Uniform` so the plan never recompiles.
- **Reference:** Catlike Coding "Ambient Occlusion"/bloom tutorials; Jimenez 2014 "Next Generation Post
  Processing in Call of Duty: AW" (dual-filter downsample); permissive code: three.js `UnrealBloomPass` (MIT),
  bgfx `example-11-bloom`.
- **Software backend:** yes — it already runs SMAA/CRT kernels; a 6-level chain at 640×360 is sub-millisecond.
- **WebGPU/Metal:** plain kernels; nothing exotic. WebGPU: fine.
- **Test (numeric, no golden images):** a bright pixel in the centre → (a) pixels beyond radius r stay below
  ε; (b) total energy never increases (bloom only moves light); (c) a below-threshold image passes through
  byte-identical; (d) the centre pixel's base colour is unchanged (bloom adds, never replaces).

## 2. GTAO (ambient occlusion that learns well)

- **What:** screen-space AO from the depth buffer (horizon-based), ~1.5× cheaper than HBAO-quality SSAO.
- **Cost:** one half-res depth pass + one denoise/blur pass; per-pixel: N slice samples × M steps (8×4 typical).
- **gfx mapping:** needs a depth-`Sample`-able history of the frame's depth (GfxScene3D already keeps
  `3D depth <target>` raster); one Kernel for AO, one for the blur. Fog's `BuildFroxels` shows the Compute-node
  pattern if the depth should be downsampled first.
- **Reference:** Jimenez et al. 2016 "Practical Real-Time Strategies for Acyclic Ambient Occlusion" (the
  `nvidia-donsky`/Intel samples are MIT; ShaderToy ports exist), McGuire 2012 "AlchemyAO".
- **Software:** runs (slow-ish at full res; half-res keeps it usable).
- **WebGPU:** fine; **Metal:** fine.
- **Test:** a corner between two boxes darkens (AO factor < 1 inside the crease), a flat wall facing the
  camera stays ≈ 1, a pixel's AO is monotone in the crease angle; compare GTAO against a ray-traced AO
  ground truth on a box corner within a stated tolerance (RtTrace already exists for the truth side).

## 3. POM / height maps in the PBR material (see §9 for terrain)

- **What:** parallax occlusion mapping — a per-material height texture shifts texture coordinates so surfaces
  read as displaced; per-pixel displacement or vertex displacement are the bigger siblings.
- **Cost:** POM: 8–32 dependent texture taps per pixel *only where the height map exists* (a program-key bit
  like `LitProgramKey`'s others); compute mesh displacement: one Compute pass over the vertex buffer per
  skinned/movable mesh + normals re-estimated in a second pass.
- **gfx mapping:** a sixth texture slot on `Material3D` (`RenderTypes3D.hpp:59` lists five), a
  `LitProgramKey` bit, and the offset applied in `LitFragment` before the tangent-frame normal read
  (GfxScene3D.cpp:225-231 is the exact insertion point). No tessellation stage exists in gfx — **use compute
  displacement, not a tess stage**: the kernel language has storage-buffer vertex loops, the software backend
  can run it, and WebGPU has no tessellation at all (compute is the only portable choice; Metal/AMDX tess
  would be a per-backend special case forever).
- **Carrying the height texture through glTF:** glTF has no standard height map. Proposal: `extras` first
  (`{"macroHeight": "index"}`), and a proper `MACRO_materials_height` extension draft (`heightScale`,
  `heightOffset`, `occlusionMix`) for correctness; **Blender exports** parallax displacement maps only through
  its own nodes — in practice exporters put the height map in an unused texture slot or extras, so the
  extension must define which TEXCOORD/scale conventions apply (meters, +up) and document that
  Blender's "Displacement" baking is the source workflow.
- **Reference:** K Canceliaris POM tutorials; "Practical Parallax Occlusion Mapping" (Welsh, GDC'06);
  three.js `MeshStandardMaterial` displacement implementations (MIT).
- **Software:** POM runs (dependent taps are just samples); compute displacement runs.
- **WebGPU/Metal:** fine.
- **Test:** at a grazing angle the shifted UV must differ from the base UV by `heightScale * tan(θ)` within
  tolerance (sample a linear-ramp height texture, check the returned texel); at θ=0 the UV is unchanged;
  silhouettes unchanged (POM is shading-only).

## 4. Screen-space reflections

- **What:** mirror reflections from the depth+colour buffers with hierarchical marching.
- **Cost:** hi-Z mip chain (log res passes) + per-pixel march (16–64 taps); the big cost is banding →
  temporal denoise (see TAA below) or blur.
- **gfx mapping:** RT reflections already exist (RtTrace in the lit fragment) — SSR is the cheap fallback for
  rough surfaces; one Kernel + the mip chain via `f.Texture` versions.
- **Reference:** McGuire/Mara 2017 "Efficient GPU Screen-Space Ray Tracing" (+ the Shadertoy/D3D sample);
  three.js `SSRPass` (MIT).
- **Software:** marginal — the march is memory-bound; half-res or rough-only fallback recommended.
- **Test:** a mirrored floor with a cube: the reflected cube's colour at known screen positions matches the
  direct colour within tolerance; rays leaving the screen → fallback colour exactly.

## 5. TAA (with the jitter foveation and VR need)

- **What:** accumulate jittered sub-pixel samples over frames; needs motion vectors + a disocclusion test.
- **Cost:** motion-vector pass (per-object previous transform — the engine keeps `WorldTransform::previous`
  already!) + history management + one resolve pass.
- **gfx mapping:** jitter via the projection matrix per frame (seeded, TAS-deterministic); history = existing
  `History/StoreHistory` nodes; motion vectors = one Kernel over previous/current world transforms.
- **Reference:** Salvi 2016 "Towards Practical & Robust TAA"; permissive: AMD FidelityFX TAA (MIT).
- **Software:** runs, but the win is mostly for GPUs; keep SMAA as the software default.
- **Test:** a rotated checker under jitter converges to supersampled edges (edge contrast grows monotonically
  over 8 frames, then stabilises); a moving object leaves no ghosting beyond K frames (history reset on the
  motion-vector clip test).

## 6. Volumetric light / god rays

- **What:** fog froxels already exist — add light scattering: per-froxel lighting from shadow-mapped lights,
  marched in the lit pass (Fog's `ApplyFroxels` is the exact insertion point).
- **Reference:** "Physically Based Real-Time Volumetric Rendering" (Hillaire 2014/15); Frostbite SIGGRAPH
  course notes; permissive: three.js examples, bgfx.
- **Software:** froxels are coarse (Fog proves the cost is fine).
- **Test:** a light behind fog: brightness at the camera ray decays with the stated extinction; a shadowed
  froxel gets no light (compare against a CPU march on a tiny volume).

## 7. Cascaded shadow maps (PCF exists; cascades don't — verified)

- **What:** one shadow map per distance shell; fixes the PCF resolution cliff for outdoor scenes.
- **Cost:** N shadow passes (N=4 typical) + per-pixel cascade selection/blending.
- **gfx mapping:** the shadow-map pass at GfxScene3D.cpp:609-666 becomes a loop with per-cascade cameras; the
  fragment's shadow fetch selects a cascade. history reuse per cascade.
- **Reference:** "Cascaded Shadow Maps" (MSDN/Direct3D sample, MIT-ish); Lloyd 2007 thesis for theory.
- **Software:** fine at small cascades.
- **Test:** a point at distance d lands in the cascade whose split range contains d; shadow edge sharpness
  (variance of depth residuals) decreases with cascade index ≤ bound.

## 8. Contact shadows, DoF, motion blur — one paragraph each

Contact shadows: a short ray march from the shaded pixel toward the light in screen space (10–20 steps) —
cheap, one Kernel, test: a sphere resting on a plane darkens only under the contact. DoF: CoC from a
depth-derived circle of confusion + separable hexagonal blur (reference: Catlike Coding DoF; test: focus
plane sharp, background blur radius matches CoC formula). Motion blur: per-pixel velocity from the motion
vector pass TAA already introduces (share it), N taps along velocity (test: a moving sprite smears exactly
across its per-frame displacement × shutter).

## 9. Height-field terrain (the third height-map sibling — highest value, highest cost)

- **What:** a height-field quadtree/clipmap with normals from the same height data, physics collision from it.
- **Cost:** geometry clipmaps: log(res) rings, each ring a small raster draw; CDLOD: quadtree selection per
  frame. The heavy part is the height data pipeline (generation, streaming, collision broadphase).
- **gfx mapping:** raster via `RasterMeshes` per ring (MeshPass already takes per-draw keys); sampling for
  collision: `IPhysicsWorld3D` gains a height-field shape (Box3D has no height-field today — the engine change
  is a backend feature, and Box2D's chain shape (`AddChain`) is the 2D analogue to reuse for a top-down map).
  Compute displacement (§3) moves the clipmap vertices.
- **Reference:** Losasso & Hoppe 2004 "Geometry Clipmaps"; G儒al CDLOD (MIT reference implementation exists);
  Unity/Unreal terrain docs for the collision convention.
- **Software:** clipmaps of small rings run; full-scale terrain is a GPU-first feature.
- **Test:** the mesh at a known (x,z) has y = height(x,z) exactly (same function the collision uses); normal
  at a slope matches the analytic gradient within tolerance; clipmap ring boundaries show no cracks (the
  seam vertices of adjacent rings are equal — a numeric loop, not an image).

## 10. What should NOT be built next (explicitly)

- **A tessellation stage:** gfx is compute-first by design; WebGPU lacks tessellation; compute displacement
  (§3) covers the use cases at lower complexity. Revisit only if hardware tessellation beats compute on the
  machines the engine targets.
- **Screen-space subsurface scattering:** the transmission/volume glTF extensions already cover the common
  cases; SSS profiles are a large per-pipeline change for a narrow win. Revisit after §1–5 exist.

## Stage-2 order (one patch each, in this order)

1. **Bloom** (§1) — smallest patch, immediate visual value, exercises the effect-node pattern for everything
   after it.
2. **GTAO** (§2) — biggest single image-quality gain per watt; depth plumbing is reused by SSR and contact
   shadows later.
3. **POM height maps** (§3) — the material/glTF plumbing (height slot + extension) unblocks terrain.
4. **TAA** (§5) — needed before SSR can look right; shares the motion-vector pass.
5. **Terrain** (§9) — the large one; lands after the height-map pipeline exists.

Each patch: the feature on every backend (or a stated, logged fallback), a setting with the right restart/live
flag, a `lab3d --scene gallery` toggle + log line a TAS script can switch and check, gfx tests with numeric
checks, one line in `docs/Features.md`.


## Update 23 Dec 2026 — re-audit after bloom, depth export, fog, RT, decals

Since 21 Dec: bloom, scene-depth export, froxel fog, 4-wide BVH compute RT with hybrid shadows, and projected
decals (gfx forward, 16 per view) are in. Grepped again for the rest; still **missing**, compared with Godot 4
Forward+ and Bevy 0.16 (both ship SSAO, TAA, SSR, DoF, motion blur, auto exposure, colour grading, cascaded and
omni/spot shadows, atmosphere, decals, GPU-driven culling):

| Gap | Why it matters here | Cost |
|---|---|---|
| Point / spot light shadows | only the sun casts; interiors (audio room) have none | cube / single maps per light, atlas |
| Cascaded shadow maps | one map: blurry near or short range far | 2-4 renders of the casters |
| More than 8 lights (clustered / tiled) | 8-light cap per view; froxel grid from fog could carry light lists | one compute pass |
| GTAO / SSAO | the depth export exists now; RT AO bake is planned for static scenes | 1-2 half-res kernels |
| TAA (+ jitter) | SMAA has no temporal stability; needed for VR / foveation and to denoise RT | motion vectors + history |
| Motion vectors | prerequisite for TAA, motion blur, reprojection | a second render target |
| Auto exposure + tonemap choice + LUT grading | fixed exposure; AgX / PBR-neutral exist in lib only | luminance reduce + 3D LUT |
| Sky / atmosphere | hemisphere ambient only | a sky-view LUT (Hillaire 2020) |
| SSR | RT reflections exist; SSR is the cheap tier | 1 ray-march kernel |
| DoF, motion blur | cinematic / cut-scenes | 1-2 kernels each |
| GPU-driven culling (frustum + Hi-Z occlusion) | 1M-triangle forest is all drawn | compute + indirect draws |
| POM / terrain | in the 21 Dec plan (sections 3, 9) | see above |
| Instanced / VAT draws in the BVH | RT shadows lose the crowd today | BVH refit per frame |

Suggested order (per watt first): motion vectors -> TAA -> GTAO -> CSM -> spot/point shadows -> clustered
lights -> auto exposure / LUT -> atmosphere -> GPU culling; SSR, DoF and motion blur after TAA.
