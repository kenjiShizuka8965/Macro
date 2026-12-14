# Rendering foundations: research notes

*First chapter of the MacroEngine optimisation guide. Draft, 5 December 2026. Every technique lists where it comes
from; entries marked **(verify)** were written from memory and need their source checked before we rely on them.*

## 1. Targets this research assumes

| Decision | Value |
|---|---|
| Performance baseline | GTX 1060 class (≈ Steam Deck, ≈ current high-end phone GPUs) |
| Feature baseline | What a GTX 1060 exposes with NVIDIA's final 580-branch driver: Vulkan 1.3 level, no hardware ray tracing, no mesh shaders |
| Second test card | GTX 16-series (Turing): similar speed, still fully supported by NVIDIA |
| Backends | Vulkan first, then Metal; WebGPU on the Web; OpenGL / WebGL2 legacy (high-level renderer only) |
| Shaders | Slang, one source for every backend |

**Why the feature baseline is frozen.** NVIDIA's 580 driver branch was the last to support Maxwell, Pascal and
Volta GPUs (GTX 9xx/10xx, Titan V); after it they receive quarterly security updates only, until 2028. Turing GTX 16
cards are not affected. A 1060's feature set will therefore never grow: we design for what it has today.
Sources: NVIDIA's announcement as reported by Notebookcheck, Tom's Hardware and TechPowerUp (2025).

## 2. The "No Graphics API" model, and what we keep

Sebastian Aaltonen's essay *No Graphics API* (sebastianaaltonen.com, December 2025) argues that modern GPUs no longer
need most of what Vulkan/D3D12 expose. The ideas we adopt:

1. **Memory is memory.** Buffers are ranges of a few large allocations, addressed by GPU pointers (or offsets), not
   individually bound objects. The CPU writes data straight into mapped memory; shaders interpret it.
2. **The API does not know your data layout.** Shaders read structs from memory; C++ and Slang share the struct
   definitions. No vertex-input layouts, no descriptor-set layouts per material.
3. **Textures are indices** into one big descriptor table (bindless). Samplers likewise.
4. **One root pointer per draw/dispatch.** Everything a draw needs is reached from one small "root" struct in memory.
5. **Simple synchronisation.** A global barrier with stage/access masks; images stay in the `GENERAL` layout. No
   per-resource state tracking in the API.
6. **Few pipeline state objects (PSOs).** Fixed state is small and dynamic where hardware allows; PSOs are known at
   build time and cached, which removes shader-compilation stutter.

**His reference implementation (github.com/sebbbi/NoGraphicsAPI) cannot be our baseline.** It requires Vulkan 1.4,
`VK_EXT_descriptor_heap`, `VK_KHR_shader_untyped_pointers`, `VK_KHR_device_address_commands`, mesh shaders and
Win32 presentation, and deliberately does not support MoltenVK. A GTX 1060 has none of those extensions.

**Our version of the model** uses only features that our baseline has (Vulkan 1.3 core + widely available
extensions): descriptor indexing (bindless), buffer device address or heap offsets, dynamic rendering (no render-pass
objects), `synchronization2`, timeline semaphores, push constants for the root. DXVK has the same requirements
(Vulkan 1.3 + descriptor indexing + ≥256 bytes of push constants), and it runs on GTX 10-series cards, which is a
good sign for driver quality on this path. Where newer extensions exist (descriptor heaps, graphics pipeline libraries,
unified image layouts) the backend uses them internally; the interface does not change.

## 3. Slang spike results (5 Dec 2026, Slang v2026.23.1)

Shader sources: `docs/research/slang_spike/`. One shader in our style (root data + instance array + bindless
textures) was compiled with `slangc` to every target:

| Addressing style | SPIR-V (Vulkan) | MSL (Metal) | WGSL (WebGPU) | HLSL (D3D12) | GLSL 450 |
|---|---|---|---|---|---|
| Real GPU pointers (`T*` via push constant) | ✔ | ✘ invalid output (unsized array parameter) | ✘ invalid output (`ptr<, T>`) | — | — |
| **Heap offset** (`ByteAddressBuffer heap` + `GpuPtr<T>{offset}` generic) | ✔ | ✔ (buffers) | ✔ `array<u32>` + bitcasts, valid core WebGPU | ✔ | ✔ |
| Bindless textures as a plain unsized array | ✔ | ✘ | `binding_array` (not in core WebGPU) | ✔ | ✔ (`GL_EXT_nonuniform_qualifier`) |
| Bindless textures in a `ParameterBlock` | ✔ | ✔ Metal argument buffer (`constant*` at `buffer(n)`) | — | — | — |

**Conclusions.**
- Buffers: use the **heap-offset model** everywhere. A "pointer" is a 32-bit offset into one storage buffer (or a
  small number of them); a Slang generic `GpuPtr<T>` hides the arithmetic. One source, every backend, including core
  WebGPU. On Vulkan we can later switch the generic to real device addresses without touching shader code.
- Textures: a bindless table in a `ParameterBlock` covers Vulkan, D3D12 and Metal (argument buffers, tier 2).
  WebGPU needs a **tier**: texture arrays per format/size class, or atlases. Mobile Vulkan devices with small
  descriptor-indexing limits use the same fallback.
- Not validated on real Metal or WebGPU devices yet: the Metal output must be compiled with Apple's toolchain and the
  WGSL run in a browser when those backends are written.
- Toolchain: `slangc` is shipped as prebuilt binaries per host platform (≈80 MB). Shaders are compiled at **build
  time** by a `zig build` step (lazy dependency on the release archive); shipped games contain compiled shaders only.
  The runtime `libslang` is used in development builds for material hot-reload.

## 4. GPU-driven rendering (no mesh shaders)

On our baseline, the CPU should not issue one draw per object. Instead:
- **Compute culling into indirect draws.** A compute pass tests every instance (frustum, then occlusion) and writes
  the survivors' draw arguments; one `DrawIndexedIndirectCount` per material bucket draws them all.
  Sources: Haar & Aaltonen, *GPU-Driven Rendering Pipelines*, SIGGRAPH 2015 Advances (Assassin's Creed Unity);
  Wihlidal, *Optimizing the Graphics Pipeline with Compute*, GDC 2016 (Frostbite) **(verify titles/years)**.
- **Hierarchical-Z occlusion.** Last frame's depth is reduced into a mip pyramid; objects whose bounds are behind the
  pyramid are skipped. Two-phase version (draw last frame's visible set, build Hi-Z, test the rest) avoids
  one-frame popping.
- **Clusters instead of mesh shaders.** Meshes are split into clusters of ~64–128 triangles (meshoptimizer can build
  them); clusters are culled in compute and drawn with indirect draws. Same idea as mesh shaders, works on Pascal.
- **Visibility buffer** (optional later): write triangle + instance IDs, shade in a full-screen pass; reduces overdraw
  cost for dense geometry. Source: Burns & Hunt, *The Visibility Buffer*, JCGT 2013 **(verify)**.

## 5. Ray tracing without RT hardware

- **BVH (bounding volume hierarchy)**: boxes in a tree; a ray only tests triangles in boxes it hits.
  - Build per mesh once with the surface-area heuristic (SAH): the *bottom-level* structure (BLAS).
  - A small *top-level* structure (TLAS) over instances is rebuilt each frame; moving an object only changes the TLAS.
  - Deforming meshes (skinning, cloth) are **refitted**: boxes are recomputed bottom-up, the tree shape is kept;
    rebuild occasionally when quality degrades.
  - Good practical references: Jacco Bikker, *How to build a BVH* blog series (2022); Sebastian Lague's ray-tracing
    videos (the visual intuition); Wald et al. on SAH builders **(verify specific papers)**.
- **Use rays selectively** on the baseline: shadows from a few lights, reflections on chosen surfaces, ambient
  occlusion, at half or quarter resolution, then **denoise** (spatio-temporal filtering such as SVGF, Schied et al.
  2017) and **upscale** (temporal upscaling, e.g. AMD FidelityFX Super Resolution, which is open source).
- **Precomputation is the big win** (the Source approach): lightmaps, light probes and reflection captures baked by
  an offline path tracer that shares the BVH code. The distributed LAN baker splits work by lightmap chart / probe batch.

## 6. Anti-aliasing options to provide

| Technique | Cost | Use |
|---|---|---|
| SMAA 1x (Jimenez et al. 2012) | low, post-process | default edges on the baseline |
| TAA / temporal upscaling (Karis, *High Quality Temporal Supersampling*, SIGGRAPH 2014) | low–medium; needs motion vectors | default with SMAA (SMAA T2x), also the upscaler's base |
| FXAA (Lottes 2009) | lowest | very low-end tier |
| MSAA | memory and bandwidth heavy with deferred shading | forward-rendered scenes, VR, 2D |
| SSAA | very high | screenshots / photo mode only |

## 7. Source-style precomputation and shading (to read before the 3D renderer)

- Mitchell, McTaggart & Green, *Shading in Valve's Source Engine*, SIGGRAPH 2006 course: radiosity normal mapping
  (lightmaps in a 3-vector basis so normal maps still respond to baked light) and the **ambient cube** (6 colours per
  probe) for dynamic objects. Cheap, and still looks good.
- Green, *Improved Alpha-Tested Magnification for Vector Textures and Special Effects*, SIGGRAPH 2007: signed-distance
  -field text and decals (crisp at any scale; also our future font path).
- Vlachos, *Advanced VR Rendering* (GDC 2015) and *Advanced VR Rendering Performance* (GDC 2016): adaptive quality
  (resolution scaled to hold frame rate), fixed foveated rendering, the techniques behind Valve's VR titles **(verify)**.
- Precomputed visibility (Source's VIS: which cells can see which) and portals for indoor levels.
- *Open question from the user:* a Valve paper on drawing shadows; to identify.

## 8. Other techniques queued for research (one section each, later)

- Crowds: baked vertex-animation textures + instancing; animation LOD.
- Volumetrics: froxel fog (Wronski, *Volumetric Fog*, SIGGRAPH 2014; Hillaire, *Physically Based and Unified
  Volumetric Rendering in Frostbite*, SIGGRAPH 2015) **(verify)**.
- Asset compression: Basis Universal (BC7 / ASTC transcoding), meshoptimizer (vertex cache, overdraw, quantisation),
  Opus audio.
- PSO caching and build-time pipeline discovery (the stutter problem).
- Frame pacing, dynamic resolution, power-aware frame limiting.
- Mobile tile-based GPUs: fewer full-screen passes, on-chip resolve, careful load/store ops.

## Sources consulted for this draft

- Aaltonen, *No Graphics API* — sebastianaaltonen.com (Dec 2025); reference implementation and its Vulkan
  requirements — github.com/sebbbi/NoGraphicsAPI (`docs/vulkan-support.md`).
- DXVK driver requirements — github.com/doitsujin/dxvk/wiki/Driver-support.
- NVIDIA driver end-of-support for Maxwell/Pascal/Volta — Notebookcheck, Tom's Hardware, TechPowerUp (2025).
- Slang v2026.23.1 release, compiled locally (spike above).
- Box3D (for the physics plan) — github.com/erincatto/box3d; 80.lv and GameDev.net coverage (alpha, used by s&box).
