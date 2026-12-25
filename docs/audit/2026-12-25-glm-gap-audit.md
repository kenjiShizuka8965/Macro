# MacroEngine gap audit: what a small-to-mid 2D/3D game needs that the engine does not have yet

Date: 25 December 2026. Scope: read-only review of `github.com/kenjiShizuka8965/Macro`, branch `main`, commit
`7494d418db1c8e6c2856314cc3bfaf74227e9b7d8d4dce222c45cb9002661bad` ("PLAN v2: 2D GI with radiance cascades").
All file references are to that commit; line numbers are 1-based. No code was changed.

Brief: `docs/briefs/2026-12-25-glm-gap-audit.md`.

## 0. How to read this document

**Sizes** are estimates for one engine developer who knows the codebase, including tests and a doc page:

- **S**: under two weeks.
- **M**: two to six weeks.
- **L**: more than six weeks, or a research risk as well as engineering.

**Evidence rules.** Every statement about MacroEngine cites a file and a line. Where a search found nothing, the
text says `not found (searched: ...)`; the search was a keyword sweep over 573 first-party source files (vendored
code, docs and tests excluded) followed by reading the files around each hit. External techniques cite only pages
that were opened on 25 December 2026; section 13 lists the ones that could not be opened. Cost figures that come
from arithmetic rather than measurement are marked **estimate**. Figures quoted from authors' own talks and papers
are marked **authors' figure** and are not independent measurements.

**What "blocks a game" means here.** The target is a small-to-mid 2D or 3D game shipped on PC, web and Mac, with
mobile and VR later. A gap blocks when a team cannot ship, or cannot build content at a sane pace, without it. Visual
polish that a team can work around ranks below a missing system that it cannot.

**Corrections to the brief's "known missing" list.** Seven items on it exist in some form and are therefore smaller gaps than the brief assumes:

| Brief lists as missing | What the code has |
| --- | --- |
| Temporal upscaling | Not present as upscaling, but TAA is: `View3D::AntiAlias::Taa` (`core/include/macro/core/render/RenderTypes3D.hpp:220-226`), jitter and history in `modules/render/src/gfx/GfxScene3D.cpp:1153-1164`. Only the upscale step is missing. |
| Cascaded / virtual shadow maps | Cascades exist: 2 to 4 on gfx (`RenderTypes3D.hpp:122-133`, `modules/render/src/gfx/GfxScene3D.cpp:1342`). The default is 1 cascade. |
| Occlusion culling (Hi-Z / GPU) | Exists for instanced draws of 512 or more instances (`modules/render/src/gfx/GfxScene3D.hpp:73`, `GfxScene3D.cpp:2037-2061`), but its depth pre-pass is switched off pending a bug (`GfxScene3D.hpp:71-72`). |
| Level streaming and a packager | `StreamingGrid` exists (`core/include/macro/core/SceneManager.hpp:80-141`) and `tools/package.py` builds tar.gz, AppImage, a Windows zip, an ad hoc signed `.app` and a web zip. Installers, notarisation and streamed pack files do not exist. |
| LOD generation | Vertex clustering with two automatic levels (`core/src/render/Mesh3D.cpp:121-147`, `modules/models/src/ModelsModule.cpp:296-308`). It skips skinned and instanced meshes and is not a meshoptimizer simplification. |
| Skin-weight painting / automatic weights | Still missing, but the animation side is there: IK (`core/include/macro/core/anim/BodyIk.hpp`), retargeting (`core/include/macro/core/anim/Retarget.hpp`). |
| Physics for ragdolls and vehicles | The libraries have joints (`vendor/box3d/src/revolute_joint.c`, `wheel_joint.c`; `vendor/box2d/include/box2d/box2d.h:1395`), but neither `IPhysicsWorld` (2D, `modules/physics/include/macro/physics/IPhysicsWorld.hpp:81`) nor `IPhysicsWorld3D` exposes them. The gap is the engine API, not the solver. |

---

## 1. Summary: the top 15 gaps, in the order to build them

Ordered by how much each blocks a shipped game, then by dependency. Sizes in brackets.

1. **Versioned save games** [S-M]. Nothing serialises game state: `scene::Save` writes scenes, not saves
   (`core/include/macro/core/SceneFile.hpp:1-22`), and `save://` is only a folder (`core/include/macro/core/FileSystem.hpp:9`).
   Every game needs saves, slots, autosave, migration of old saves and a cloud copy.
2. **Crash reports and minidumps** [S]. Not found (searched: minidump, crash report, backtrace, signal handler,
   breakpad, crashpad). Without field crash reports a team cannot debug what players hit.
3. **Physics joints in the 2D and 3D interfaces** [M]. `IPhysicsWorld3D` has no joint or constraint API
   (`modules/physics3d/include/macro/physics3d/IPhysicsWorld3D.hpp:82-129`) and the 2D backend creates none
   (`modules/physics/src/box2d/Box2DPhysicsWorld.cpp`, zero joint-creation calls). Hinges, ropes, doors, wheels,
   ragdolls and vehicles all depend on this.
4. **A perspective 3D view in the editor, plus an image widget in Imui** [M each]. The scene view is top-down X/Z
   (`apps/editor/main.cpp:7`), the assets panel lists scenes and prefabs only (`apps/editor/main.cpp:10`), and Imui has
   no image widget (`core/include/macro/core/ui/Imui.hpp:99-160`). This is the largest day-to-day blocker for a 3D team.
5. **Navmesh, pathfinding and local avoidance** [L]. Not found (searched: navmesh, pathfinding, A*, funnel, RVO, ORCA,
   crowd). Characters cannot navigate around geometry.
6. **Behaviour trees or utility AI with perception** [M]. A generic state machine exists (`core/include/macro/core/StateMachine.hpp`),
   anim graphs have state machines (`core/include/macro/core/anim/AnimGraph.hpp:6-8`); behaviour trees, blackboards,
   utility AI and sight / hearing perception are not found.
7. **2D lighting and shadows** [M]. `IRenderer2D` has no light type and no shadow API
   (`core/include/macro/core/render/IRenderer2D.hpp:43-118`). A 2D game today can only use unlit sprites.
8. **Tilemaps at runtime and in the editor** [M]. Not found (searched: tilemap, tileset, tile). The plan lists a
   tilemap editor but there is no runtime format for it to write.
9. **Light probes, reflection probes and a lightmap baker** [L]. `ILightmapBaker` is an interface with no
   implementation (`core/include/macro/core/render/ILightmapBaker.hpp:43-52`); ambient light is two colours plus a
   sky-derived spherical-harmonic term (`RenderTypes3D.hpp:217`, `core/include/macro/core/render/Environment.hpp:44-45`).
   Interiors receive outdoor sky light and nothing bounces.
10. **TAA upscaling with dynamic resolution, and compressed textures** [S-M and M]. No render-scale setting exists
    (searched: render scale, dynamic resolution, upscale); colour textures are uploaded uncompressed
    (`PixelFormat { RGBA8, R8, RGBA16F, NV12 }`, `core/include/macro/core/render/RenderTypes.hpp:23`). For an engine
    whose first rule is performance per watt these are the two cheapest wins.
11. **Ragdolls and vehicles** [M each]. Depend on item 3.
12. **Camera rigs** [S-M]. Not found (searched: spring arm, camera shake, trauma, look-ahead, camera rig). The engine
    has an accessibility setting that reduces shake (`runtime/src/Engine.cpp:370`) but no rig to apply it to.
13. **Content packs and DLC entitlements** [M]. `IMount` and the mod layering exist
    (`modules/mods/include/macro/mods/ModManager.hpp:72`); `IOnlineService` has no entitlement query
    (`core/include/macro/core/online/IOnlineService.hpp:52-105`) and there is no pack-file mount.
14. **Pack files, streamed level chunks, installers and signing** [M]. `StreamingGrid` needs pack files and
    asynchronous upload to be usable on large worlds; `tools/package.py:2-17` says distribution needs a Developer ID
    and notarisation on macOS.
15. **Audio propagation below reference quality** [M-L]. See section 6. The cheap part is real: frequency bands per
    material, air absorption by humidity and temperature, and wiring the existing but unused early reflections.

After these, in rough order: denoiser and full materials for the path tracer, sprite-sheet cutter and atlas packer,
material editor, animation timeline, skin weights, cutscene sequencer, parallax occlusion mapping, foliage and grass
instancing, water, terrain, volumetric clouds and weather, mobile platforms, the three missing replication features
(section 4.10), and opt-in telemetry.

### What PLAN v2 misses or ranks wrong

PLAN v2 (`docs/notes/PLAN.md:2-114`) already lists most of these. Where it differs from this audit:

1. **Crash reporting is item 7.3, after clouds, weather, terrain, water and the audio research programme**
   (`docs/notes/PLAN.md:87`). It is a few weeks of work and should be near the top.
2. **Save games sit in section 5, after rendering, world and audio** (`docs/notes/PLAN.md:67`). They should precede
   all of them: a team cannot playtest a game it cannot save.
3. **Physics joints are not an item.** Vehicles (`:64`) and ragdolls (`:65`) both need them and neither interface has
   them. The dependency should be its own line, first.
4. **The editor's perspective view is a carried afterthought** (`:80`, "real meshes in the 3D view"). For a 3D game it
   comes before the material creator, skin weights, particle editor and localisation editor listed above it.
5. **Occlusion culling is written as a feature to build** (`:23`). It is built; the work is fixing the far-horizon bug
   that keeps its depth pre-pass off (`modules/render/src/gfx/GfxScene3D.hpp:71-72`).
6. **Compressed textures are buried in "carried K items"** (`:36`, "native BC7 / ASTC uploads"). Colour textures use
   four to eight times the memory and bandwidth they need: a 2048² texture is 22.4 MB with mipmaps as RGBA8 and 5.6 MB
   as BC7 (estimate, `scripts/estimates.py`). This belongs with upscaling in the first rendering batch.
7. **Tilemaps appear only as an editor tool** (`:78`). The runtime type, renderer and scene format need to be planned
   with it.
8. **The audio plan starts with eight octave bands** (`:48`). Steam Audio ships three: below 800 Hz, 800 Hz to 8 kHz,
   and above (`valvesoftware.github.io/steam-audio/doc/unity/material.html`). Three bands match the tooling that
   sound designers already know and cut the material table by more than half; the struct can grow later.
9. **The audio plan skips four cheap fixes that should come first**: `EarlyReflections` has no runtime caller, the
   occlusion filter is a fixed gain cut rather than the material's transmission, air absorption ignores humidity and
   temperature, and split-screen players 2 and up hear player 1's room (section 4.8).
10. **Not in the plan at all**: opt-in telemetry (not found; searched: telemetry, analytics), a heightfield collision
    shape for the planned terrain system (`IPhysicsWorld3D.hpp:30` has Sphere, Box, Capsule, Hull, Mesh only, although
    `vendor/box3d/src/height_field.c` is vendored), user-defined audio buses (`IAudioDevice.hpp:27` fixes four), and
    the three open replication features named in `modules/net/include/macro/net/Replication.hpp:2-3`.
11. **Ranked too high for a first game**: volumetric clouds and weather, water, terrain and the GPU audio path are
    each large. They are the engine's signature features and worth doing, but they do not block a small team's first
    title.

---

## 2. What the three engines ship, against the same list

Each cell names the built-in feature; links go to documentation pages that were opened for this audit.

| Area | Godot 4 | Unity 6 | Unreal 5 |
| --- | --- | --- | --- |
| Navigation | `NavigationAgent2D` / `3D` with pathfinding and agent avoidance ([docs](https://docs.godotengine.org/en/stable/tutorials/navigation/navigation_using_navigationagents.html)) | AI Navigation package: navmesh at edit time and runtime, obstacles, links ([manual](https://docs.unity3d.com/6000.1/Documentation/Manual/com.unity.ai.navigation.html)) | Environment Query System ([docs](https://dev.epicgames.com/documentation/unreal-engine/environment-query-system-quick-start-in-unreal-engine)) |
| 2D levels and lights | `TileMapLayer` ([docs](https://docs.godotengine.org/en/stable/classes/class_tilemaplayer.html)); `PointLight2D` and `LightOccluder2D` ([docs](https://docs.godotengine.org/en/stable/classes/class_pointlight2d.html)) | 2D lights with sprite normal maps and mask maps ([manual](https://docs.unity3d.com/6000.4/Documentation/Manual/urp/LightTypes.html)) | Paper2D tile sets and tile maps ([docs](https://dev.epicgames.com/documentation/unreal-engine/paper-2d-tile-sets-and-tile-maps-in-unreal-engine)) |
| Indirect lighting | LightmapGI, VoxelGI, SDFGI, SSIL, probes ([docs](https://docs.godotengine.org/en/stable/tutorials/3d/global_illumination/introduction_to_global_illumination.html)) | HDRP Adaptive Probe Volumes, baked ([manual](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/probevolumes-use.html)) | Lumen, dynamic ([docs](https://dev.epicgames.com/documentation/unreal-engine/lumen-technical-details-in-unreal-engine)) |
| Ragdolls and joints | `PhysicalBoneSimulator3D`, joints Cone, Hinge, Pin, Slider, 6DOF ([docs](https://docs.godotengine.org/en/stable/tutorials/physics/ragdoll_system.html)) | Physically-based joints and Animation Rigging IK ([manual](https://docs.unity3d.com/Packages/com.unity.animation.rigging@6.6/manual/constraints/TwoBoneIKConstraint.html)) | Chaos physics (no page opened here) |
| Vehicles | `VehicleBody3D` ([docs](https://docs.godotengine.org/en/stable/classes/class_vehiclebody3d.html)) | Wheel collider (no page opened here) | Chaos Vehicle (no page opened here) |
| World streaming | Manual or baked per scene (no page opened here) | Addressables with a remote catalog ([manual](https://docs.unity3d.com/Packages/com.unity.addressables@1.20/manual/RemoteContentDistribution.html)) | World Partition with Data Layers ([docs](https://dev.epicgames.com/documentation/unreal-engine/world-partition-in-unreal-engine)) |
| Shadows | Light and shadow settings per light (no page opened here) | Per-pipeline (no page opened here) | Virtual Shadow Maps ([docs](https://dev.epicgames.com/documentation/unreal-engine/virtual-shadow-maps-in-unreal-engine)) and contact shadows ([docs](https://dev.epicgames.com/documentation/unreal-engine/contact-shadows-in-unreal-engine)) |
| DLC and patches | Not built in (no page opened here) | Addressables remote content (above) | `.pak` chunks and ChunkDownloader ([docs](https://dev.epicgames.com/documentation/unreal-engine/patching-content-delivery-and-dlc-in-unreal-engine)) |
| Mobile export | Android ([docs](https://docs.godotengine.org/en/stable/tutorials/export/exporting_for_android.html)) and iOS ([docs](https://docs.godotengine.org/en/stable/tutorials/export/exporting_for_ios.html)) | Android and iOS with on-screen touch controls ([manual](https://docs.unity3d.com/Packages/com.unity.inputsystem@6.7/manual/introduction-on-screen-controls.html)) | Frame pacing on mobile devices ([docs](https://dev.epicgames.com/documentation/unreal-engine/frame-pacing-for-mobile-devices-in-unreal-engine)) |
| Animation tooling | `AnimationTree` state machines and travel ([docs](https://docs.godotengine.org/en/stable/tutorials/animation/animation_tree.html)) | Cinemachine with Timeline ([manual](https://docs.unity3d.com/Packages/com.unity.cinemachine@2.8/manual/CinemachineTimeline.html)) | Animation Budget Allocator ([docs](https://dev.epicgames.com/documentation/unreal-engine/animation-budget-allocator-in-unreal-engine)) |

The pattern: all three ship navigation, a 2D tile and light stack, some indirect lighting, ragdolls, streaming and
mobile export as standard. MacroEngine has none of these rows complete today. It does have features none of them treat
as central: a physically based sky with multiple scattering, ray-traced acoustics with a convolution reverb, a wasm
mod runtime with signed mods, a cross-platform software renderer, and tools for performance per watt.

---

## 3. Gap table

Sizes: S under two weeks, M two to six weeks, L more than six weeks. "Not found" lines name the keywords searched.

| Area | Gap | Why it matters | What exists (file refs) | Size | Depends on |
| --- | --- | --- | --- | --- | --- |
| Shipping | Crash reports and minidumps | Players hit crashes the team cannot reproduce; without a stack and a log each one is a support ticket. | Not found (searched: minidump, crash report, backtrace, signal handler, breakpad, crashpad). Logging exists (`core/include/macro/core/Log.hpp`). | S | Nothing |
| Gameplay | Versioned save games | No game ships without saves: slots, autosave, settings separate from progress, old saves still loading after an update. | `save://` folder (`core/include/macro/core/FileSystem.hpp:9`, mirrored to IndexedDB on web, `apps/web/web_main.cpp:94`); scene format v1 with prefab overrides (`core/include/macro/core/SceneFile.hpp:1-22`); dialogue variables have Save / Restore (`core/include/macro/core/Dialogue.hpp:63`); cloud saves API (`core/include/macro/core/online/IOnlineService.hpp:74-77`). | S-M | ECS reflection (exists) |
| Physics | Joints and constraints, 2D and 3D | Hinges, ropes, springs, wheels, doors, elevators, mechanical puzzles. The solvers have them; the engine API does not. | `IPhysicsWorld3D` without joints (`modules/physics3d/include/macro/physics3d/IPhysicsWorld3D.hpp:82-129`); Box3D joints vendored but unused (`build.zig:1015-1021`); 2D backend creates no joints (`modules/physics/src/box2d/Box2DPhysicsWorld.cpp:244` only draws them). | M | Scene serialisation of joint components |
| Physics | Ragdolls | Death, falls, hit reactions and physical comedy all need them. | Not found (searched: ragdoll). Depends on joints. | M | Joints; skeleton (`core/include/macro/core/anim/`) |
| Physics | Vehicles | Driving sections and vehicle combat. | Not found (searched: vehicle, raycast wheel, suspension, gear). Box3D has `vendor/box3d/src/wheel_joint.c`. | M | Joints |
| Physics | Heightfield collision shape | The planned terrain system needs ground collision cheaper than a triangle mesh. | `ShapeKind3D { Sphere, Box, Capsule, Hull, Mesh }` (`IPhysicsWorld3D.hpp:30`); `vendor/box3d/src/height_field.c` is vendored. | S | Terrain system |
| Physics | Render interpolation | At a fixed physics rate below the frame rate, bodies judder without it. | `FrameTime::interpolation` is computed (`runtime/src/Engine.cpp:599`); `docs/notes/TODO.md:129` lists interpolation as open. | S | Nothing |
| AI | Navmesh generation and pathfinding | Characters must walk around walls, up stairs and through doors. | Not found (searched: navmesh, pathfinding, A*, funnel, corridor). | L | Nothing |
| AI | Local avoidance and crowds | Agents must not walk through each other or the player. | Not found (searched: RVO, ORCA, crowd, flow field, boids). A vertex-animated crowd demo exists (`apps/lab3d/main.cpp:5`); it is rendering only. | M | Navmesh |
| AI | Behaviour trees, blackboard, utility AI | Designers need a readable way to write behaviour beyond a state machine. | Generic state machine (`core/include/macro/core/StateMachine.hpp`); anim-graph state machines (`core/include/macro/core/anim/AnimGraph.hpp:6-8`). Not found (searched: behaviour tree, blackboard, utility AI, GOAP, HTN). | M | Nothing |
| AI | Perception: sight and hearing | AI must notice the player; hearing should reuse the acoustics. | Not found (searched: perception, sight cone, field of view, hearing). | S-M | AI behaviour; acoustics |
| Editor | Perspective 3D scene view | Level building in 3D needs to see lit meshes from the game camera. | Top-down X/Z view (`apps/editor/main.cpp:7`); carried item (`docs/notes/TODO.md:132`). | M | Nothing |
| Editor | Image widget in Imui | Thumbnails, sprite pickers, material previews and curve editors all need to draw a texture. | No image or texture widget in `core/include/macro/core/ui/Imui.hpp:99-160`. | S | Nothing |
| Editor | Asset browser with thumbnails | Finding a mesh, texture or sound by name is slow. | Assets panel lists scenes and prefabs only (`apps/editor/main.cpp`). | M | Image widget |
| Tools | Sprite-sheet cutter and texture atlas packer | Every 2D game starts with sprites; cutting frames and packing atlases by hand costs days. | Font shelf packer only (`modules/render/src/Font.cpp:154`). Not found (searched: sprite sheet, atlas pack, texture packer, maxrects). | S-M | Nothing |
| Tools | Material editor or viewer | Artists need to see all PBR slots together under the sky. | `apps/model_viewer/main.cpp` (665 lines) shows a model; not found (searched: material editor, material viewer). | M | Editor view |
| Tools | Tilemap editor | Painting levels is far faster than placing sprites one by one. | Not found (searched: tilemap, tileset). | M | Tilemap runtime |
| Tools | Animation timeline and graph editor | Tuning clips, blends and transitions needs a time view. | Not found (searched: timeline, animation editor). `AnimGraph.hpp` defines graphs in code. | M | Editor |
| Tools | Skin-weight painting and automatic weights | Characters from DCC tools often need weight fixes. | Not found (searched: skin weight, automatic weights, weight paint). | M | Editor view |
| Tools | Particle editor | Tuning emitters with a live preview. | GPU particles exist (`core/include/macro/core/render/RenderTypes3D.hpp:349-350`, `modules/render/src/gfx/GfxScene3D.hpp:77`). No editor. | M | Editor view |
| Tools | Localisation editor | Translators need to see strings in context. | Fluent-style localisation (`core/include/macro/core/Localisation.hpp`). No editor. | S | Nothing |
| Tools | Audio mixer UI | Mixing buses while the game runs. | Four fixed buses (`modules/audio/include/macro/audio/IAudioDevice.hpp:27`). | S-M | User-defined buses |
| Rendering 2D | Lights and shadows | Without lights a 2D scene is flat; shadows give depth and gameplay cues. | No light or shadow API in `core/include/macro/core/render/IRenderer2D.hpp:43-118`. | M | Nothing |
| Rendering 2D | Sprite normal maps | Surfaces that react to light direction. | Normal maps exist for 3D (`RenderTypes3D.hpp:20`); not for sprites (`IRenderer2D.hpp:32-41`). | S | 2D lights |
| Rendering 2D | Tilemap runtime | Streaming tile data, autotiling and efficient batching. | Not found (searched: tilemap, tileset). | M | Nothing |
| Rendering 2D | Global illumination with radiance cascades | Coloured bounce light and soft shadows with no noise. | Not found (searched: radiance cascade). Plan item (`docs/notes/PLAN.md:26-29`). | M-L | 2D lights, SDF of the scene |
| Rendering 3D | Light and reflection probes | Interiors and objects need local indirect light and reflections. | Sky SH irradiance (`core/include/macro/core/render/Environment.hpp:44-45`); IBL from sky or HDR files (`RenderTypes3D.hpp:326-333`). Not found (searched: reflection probe, irradiance volume, light probe). | M | Nothing |
| Rendering 3D | Lightmap baking | Static indirect light at a quality probes cannot reach. | `ILightmapBaker` interface only (`core/include/macro/core/render/ILightmapBaker.hpp:43-52`); UV2 generation depends on xatlas, which is not vendored (`:28`). | L | Path tracer materials; compressed textures |
| Rendering 3D | Temporal upscaling and dynamic resolution | Rendering at 50 to 77 % and reconstructing is the cheapest frame-rate gain on integrated GPUs. | TAA (`GfxScene3D.cpp:1153-1164`). Not found (searched: render scale, dynamic resolution, upscale); the capability comment at `lib/gfx/include/macro/gfx/Frame.hpp:386` only names denoising and upscaling as future uses of matrix units. | S-M | Nothing |
| Rendering 3D | Compressed GPU textures | A quarter to an eighth of the memory and bandwidth; much smaller web downloads. | `PixelFormat { RGBA8, R8, RGBA16F, NV12 }` (`core/include/macro/core/render/RenderTypes.hpp:23`); KTX2 decoded to RGBA8 (`modules/media/src/Ktx2.cpp:1-3`). | M | Nothing |
| Rendering 3D | Real-time denoiser | Ray-traced shadows, reflections and the path tracer are noisy without one. | SSAO with 8 samples (`RenderTypes3D.hpp:334-337`); path tracer accumulates over frames (`GfxScene3D.cpp:2393-2440`). Not found (searched: denoiser, SVGF, NRD, à-trous). | M | Nothing |
| Rendering 3D | Parallax occlusion mapping | Surface relief on floors, bricks and wood without extra triangles. | `Material3D` has no height input (`RenderTypes3D.hpp:60-77`). Not found (searched: parallax, relief mapping, height map). | S-M | Nothing |
| Rendering 3D | Occlusion for all opaque draws | Culling what the player cannot see saves most of the geometry cost indoors. | Hi-Z for instanced draws of 512+ (`GfxScene3D.hpp:73`), pre-pass off (`GfxScene3D.hpp:71-72`, `GfxScene3D.cpp:1171-1173`). | S | Fix far-horizon bug |
| Rendering 3D | Mesh simplification for LODs | Clustering loses silhouette and UVs; far LODs want impostors. | `SimplifyMesh` vertex clustering (`core/src/render/Mesh3D.cpp:121-147`); meshoptimizer decoder vendored, simplification "later" (`build.zig:331`). | S-M | Nothing |
| Rendering 3D | Shadow quality: stable blended cascades, contact shadows | Wobbling cascade edges and missing contact shadows are the most visible shadow faults. | `cascades = 1` default, 2 to 4 supported (`RenderTypes3D.hpp:122-133`); size clamped 256 to 2048 (`GfxScene3D.cpp:1342`). | S-M | Nothing |
| Rendering 3D | Virtual shadow maps | Centimetre-resolution sun shadows on large scenes. | Not found (searched: virtual shadow). | L | Nothing |
| Rendering 3D | Virtual textures | Very large texture sets without manual streaming. | Not found (searched: virtual texture, sparse virtual, megatexture). | L | Compressed textures |
| World | Terrain: heightfield tiles and splat materials | Ground for any outdoor 3D game. | Not found (searched: terrain, heightfield, splat map). | M-L | Heightfield shape; streaming |
| World | Foliage and grass instancing | Vegetation with wind and LOD at scale. | Not found (searched: foliage, grass, tree instance, wind sway). Instanced drawing exists (`apps/lab3d/main.cpp:5` "an instanced forest", `modules/render/src/gfx/GfxScene3D.hpp:143`). | M | Environment field |
| World | Water | Oceans, rivers, refraction, foam, buoyancy. | Only the GPU liquid simulation (`core/include/macro/core/render/Render3D.hpp:112-114`, `core/include/macro/core/render/FluidSettings.hpp:10`). Not found (searched: Gerstner, ocean, wave spectrum, shoreline, buoyancy). | M-L | Nothing |
| World | Volumetric clouds | Sky and lighting change with cloud cover; the largest visual step for outdoor scenes. | Not found (searched: volumetric cloud, weather map, Perlin-Worley). Froxel fog exists (`lib/gfx/include/macro/gfx/effects/Fog.hpp:27-33`). | L | Nothing |
| World | Weather: rain, snow, wet surfaces, lightning | Weather fronts change how a scene looks and sounds. | Not found (searched: weather, rain, snow, wetness, puddle, lightning). | L | Clouds; environment field |
| World | Shared environment field | One wind, temperature, pressure and humidity field for ballistics, foliage, cloth, fog and sound. | Wind, temperature, pressure and humidity exist for ballistics only (`core/include/macro/core/Projectiles.hpp:25-31`, callback `:86-87`). | M | Nothing |
| Audio | Frequency bands per material | Walls that block highs but pass lows; materials that sound different. | One band: `AcousticMaterial { absorption, transmission }` (`core/include/macro/core/audio/Acoustics.hpp:21-24`). | S-M | Nothing |
| Audio | Early reflections at runtime | The first 50 ms of reflections carries the sense of a room. | Implemented (`core/src/audio/Acoustics.cpp:120-151`) but only called from tests (`tests/core_tests.cpp:2879`). | S | Nothing |
| Audio | Air absorption by humidity and temperature | Outdoor distance sound depends on weather, not only distance. | Distance-only low-pass (`core/include/macro/core/audio/Dsp.hpp:191-192`). | S | Environment field |
| Audio | Diffraction around edges | Sound bending around corners and through doorways. | Not found (searched: diffraction, UTD, BTM). | M-L | Materials with bands |
| Audio | Path-traced impulse responses | Reverberation that matches the room's true shape. | 64-ray Eyring estimate mapped to a Freeverb model (`Acoustics.cpp:94-118`); convolver exists (`core/include/macro/core/audio/Hrtf.hpp:18-21`). | L | Materials with bands |
| Audio | Structure-borne transmission | Sound arriving through steel or concrete before it arrives through air. | Transmission paired within 1 m (`Acoustics.cpp:64-84`), no delay, one speed (`Acoustics.hpp:66`). | S-M | Materials with bands |
| Audio | Shockwaves: bullet crack, blast, thunder | Supersonic cracks and explosion pressure are the signature sounds of combat. | Not found (searched: shockwave, Mach cone, N-wave, Friedlander, overpressure). Projectile flights exist (`Projectiles.hpp:82-118`). | M | Projectiles; environment field |
| Camera | Camera rigs | A follow camera with collision, framing and controlled shake. | Not found (searched: spring arm, camera shake, trauma, camera rig). `CameraComponent` (`core/include/macro/core/render/RenderComponents.hpp:29-32`). | S-M | Nothing |
| Camera | Cutscene sequencer | Scripted camera, animation and audio on tracks. | Not found (searched: cutscene, sequencer, timeline). | M | Camera rigs |
| Content | Pack files | One signed file per pack instead of loose folders. | `IMount`, `DirectoryMount`, `MemoryMount`, `OverlayMount` (`core/include/macro/core/FileSystem.hpp:82-187`); no archive mount. | S-M | Nothing |
| Content | DLC and content packs with entitlements | Selling expansions without a new build. | Mod layering (`modules/mods/include/macro/mods/ModManager.hpp:72`); no DLC query in `IOnlineService` (`core/include/macro/core/online/IOnlineService.hpp:52-105`); `grep -i dlc modules/steam` finds nothing. | M | Pack files; `IOnlineService` |
| Content | Installers and signing | Players expect an installer; macOS blocks unsigned apps. | `tools/package.py:2-17` (archives and an ad hoc `.app`). | S-M | Certificates |
| Content | Level streaming end to end | Large worlds load in chunks without hitches. | `StreamingGrid` (`core/include/macro/core/SceneManager.hpp:80-141`); carried item (`docs/notes/TODO.md:133`). | M | Pack files; async upload |
| Platform | Android | The largest platform for a web and PC game to grow onto. | Graphics selection anticipates only iOS for Metal (`build.zig:184`, `:207`). Not found (searched: Android, NativeActivity, AAudio, JNI). | L | Nothing |
| Platform | iOS | Required for iPhone and iPad. | Same graphics anticipation (`build.zig:184`); no UIKit window, touch or lifecycle. | L | Nothing |
| Platform | App lifecycle events | Pause, save and mute when the app goes to the background. | No suspend or resume event (`core/include/macro/core/PlatformEvents.hpp:43-70` lists touch, motion, focus and graphics events). | S | Nothing |
| Platform | Touch on native windows | Touch-screen laptops and kiosks. | Touch from the web window only (`modules/input/src/InputModule.cpp:66`); `modules/platform/src/rgfw/RgfwWindow.cpp` has no touch handling. | M | Nothing |
| Platform | Controller glyphs | Show the button the player actually pressed. | Rebinding API (`core/include/macro/core/input/IInput.hpp:65-84`); pad state has a name only (`core/include/macro/core/input/InputTypes.hpp:18-33`). Not found (searched: glyph, button icon). | S | Nothing |
| Network | Replication events, delta encoding, prediction smoothing | Fast-action multiplayer needs all three. | State and inputs only; `modules/net/include/macro/net/Replication.hpp:2-3` names the three as still to come. | L | Nothing |
| Operations | Telemetry (opt in) | Knowing where players stop playing or struggle. | Not found (searched: telemetry, analytics). Data channels exist for the game to fill (`core/include/macro/core/DataChannels.hpp:3`). | S | Nothing |

---

## 4. Weak spots: what exists but is below "usable in a shipped game" (question 2)

"Usable in a shipped game" here means two things: a player on a minimum-spec machine does not notice the result as
wrong, and an artist can author for it without a workaround. Each item gives what exists, why it falls short, and
what "good enough" would be. Sizes as in section 0.

### 4.1 The path tracer is a reference image, not a lighting tool [M-L]

What exists. `pathTrace` traces "diffuse bounces on base colours, the sun through shadow rays, the sky for rays that
escape" and accumulates while camera, sun and BVH are unchanged; the header calls it a reference render, "slow by
design; compare with it" (`core/include/macro/core/render/RenderTypes3D.hpp:164-167`). The tracer shades the
directional light only (`modules/render/src/gfx/GfxScene3D.cpp:2397-2402`), clamps bounces to 1..8 (`:2419`), and
puts at most 150,000 triangles in the BVH (`RenderTypes3D.hpp:170`), rebuilt at most every 10 frames (`:171`).

Why it falls short. It ignores everything the raster path shades: normal maps, metallic and roughness, emissive
materials, textures, point and spot lights, and the glTF extension set (`RenderTypes3D.hpp:56-58`, `:72-76`). A
lamp is invisible to it, so light from emissive geometry cannot be baked. A bake made with it would not match what
the player sees.

Good enough. One lighting function shared by the raster shader and the tracer, so the reference image and the game
agree; next-event estimation toward point, spot and emissive sources; firefly clamping plus the denoiser from
section 10.3 so that 1 to 4 samples per pixel are stable; and an output that separates incoming light from surface
albedo, which is what a lightmap or probe bake needs. Emissive triangles beyond a few thousand want reservoir
sampling (section 11, ReSTIR). Size: M for shared materials and next-event estimation, L with the denoiser.

### 4.2 The AO bake darkens direct light and has a known false-negative [S]

What exists. `BakeVertexAo` multiplies each vertex colour by the baked AO (`modules/render/src/gfx/BakeAo.cpp:36-43`),
and the vertex colour multiplies the material (`RenderTypes3D.hpp:23`). It is per vertex, static scenery only
(`modules/render/include/macro/render/BakeAo.hpp:1-5`).

Why it falls short. AO is meant to reduce indirect light only. Applied to the vertex colour it darkens direct
sunlight too, so a sunlit corner is darker than the same corner unoccluded. The engine's own list records a second
fault, "vertex on an occluder face reads open" (`docs/notes/TODO.md:106`). Per-vertex resolution also smears AO
across large triangles.

Good enough. Store AO in its own vertex attribute (or in a texture once lightmaps exist), apply it to the ambient
and indirect terms only, fix the occluder-face case, and add a debug view that shows AO alone. Size: S.

### 4.3 Lightmaps are an interface [L]

What exists. `ILightmapBaker` and `LightmapSettings` are declared (`core/include/macro/core/render/ILightmapBaker.hpp:17-52`).
The only other reference in the tree is a test (`tests/core_tests.cpp:61`). Unwrapping needs xatlas, which the header
names but the build does not vendor (`ILightmapBaker.hpp:28`).

Why it falls short. Static geometry has no baked indirect light. Indoor scenes rely on the ambient colours.

Good enough. UV2 charts generated at import with seam dilation; a bake from the path tracer once 4.1 is done;
directional information per texel (three or four spherical-harmonic coefficients) so normal-mapped surfaces respond
to the baked light; an edge-aware denoise that respects UV seams; progressive baking in the editor; and streaming
with the owning level chunk. Size: L.

### 4.4 Dynamic objects have almost no indirect light [M-L]

What exists. Ambient light is two colours, `ambientSky` and `ambientGround` (`RenderTypes3D.hpp:217`), plus the sky
projected to nine spherical-harmonic coefficients (`core/include/macro/core/render/Environment.hpp:44-45`).
Screen-space ambient occlusion is off by default, half resolution, 8 samples within 0.5 m (`RenderTypes3D.hpp:334-337`).

Why it falls short. An object indoors receives the outdoor sky. A character standing in a red room picks up no red
bounce. Only direct light responds to local geometry.

Good enough. A baked grid of irradiance probes with spherical-harmonic or Gaussian coefficients, blended by position;
box-projected reflection probes per room; per-probe visibility so interiors are not lit by the sky; and for dynamic
lights, either screen-space indirect light or dynamic probes (section 11, DDGI). Static probes plus lightmaps are
what most shipped games of the previous two console generations used, and they are enough for a small game. Size: M
for static probes, L for dynamic ones.

### 4.5 Occlusion culling is switched off, and covers only instanced draws [S-M]

What exists. A depth pyramid and instance culling are implemented (`GfxScene3D.cpp:2037-2061`), but the depth
pre-pass they depend on is "off until a far-horizon bug is fixed" (`modules/render/src/gfx/GfxScene3D.hpp:71-72`):
`occlusionPrePass` is true only when `forcePrePassForTests` is set (`GfxScene3D.cpp:1171-1173`). Even when on, it
applies from 512 instances per draw (`GfxScene3D.hpp:73`).

Why it falls short. In a normal game no occlusion culling runs. Indoors, every room behind the walls is drawn.

Good enough. Fix the horizon bug; let every opaque draw write depth in a pre-pass (or reuse last frame's depth) and
test instance and mesh bounds against the pyramid on the GPU; keep a CPU fallback for the GL and software renderers;
show culled draw counts in the profiler panel. Size: S for the fix, M to cover all opaque draws.

### 4.6 Shadows default to one map over 40 metres [S-M]

What exists. `cascades` defaults to 1; gfx supports 2 to 4 maps at half the resolution each
(`RenderTypes3D.hpp:128-131`). The default covers 40 m (`:124`), the map size is clamped to 256..2048
(`GfxScene3D.cpp:1342`), and spot and point lights share a 4 by 4 atlas of 512-pixel tiles (`RenderTypes3D.hpp:132`).

Why it falls short. One 2048 map over 40 m gives about 2 cm per texel, which blurs contact shadows, and nothing
casts a shadow beyond 40 m. The engine's own plan lists stable cascades, blending and contact shadows as still to do
(`docs/notes/PLAN.md:31`).

Good enough. Three or four cascades by default for 3D games, cascade transforms snapped to shadow-map texels so
edges do not shimmer when the camera moves, a blend band between cascades, a normal-offset bias, and short
screen-space contact shadows for the first two metres (section 11). Size: S-M.

### 4.7 LODs come from vertex clustering [S-M]

What exists. `SimplifyMesh` clusters vertices (`core/src/render/Mesh3D.cpp:121-147`); the models module builds two
coarser levels for primitives above a triangle threshold and skips skinned and instanced targets
(`modules/models/src/ModelsModule.cpp:296-308`). Meshoptimizer, which can simplify properly, is vendored for
decoding only; simplification is marked "later" (`build.zig:331`).

Why it falls short. Clustering merges thin parts such as railings, fingers and antennas and does not preserve UV
seams. Skinned meshes, usually the closest to the camera, get no LOD at all.

Good enough. Meshoptimizer simplification with attributes locked at seams and borders, per-level error thresholds,
LODs for skinned meshes that keep joint weights, selection by screen-space size with hysteresis, and impostors for
far distances (already declared at `core/include/macro/core/render/Render3D.hpp:42`). Size: S-M.

### 4.8 Audio propagation is a single-band approximation with hard-coded rules [S-M for the first fixes]

What exists. The acoustic environment is taken from player 0's listener (`modules/spatial_audio/src/SpatialAudioModule.cpp:48-67`).
Occlusion applies a fixed gain cut, `1 - 0.7 × occlusion`, and a low-pass at `20000 × 0.05^occlusion` Hz
(`SpatialAudioModule.cpp:105-106`). Air absorption depends on distance only (`core/include/macro/core/audio/Dsp.hpp:191-192`).
The first-order early-reflection function is implemented (`core/include/macro/core/audio/Acoustics.hpp:62-64`) but no
runtime code calls it; only a test does (`tests/core_tests.cpp:2879`). Reverb is one reverberation time estimated from
64 rays and mapped to a Freeverb model (`core/src/audio/Acoustics.cpp:94-118`), and materials carry one absorption and
one transmission number (`Acoustics.hpp:21-24`).

Why it falls short. A curtain and a concrete wall occlude alike. Players two to four hear the room of player one.
A long corridor and a square hall of equal volume sound the same.

Good enough. Stages 0 to 3 of section 6: three-band materials, occlusion from the material's transmission, air
absorption from the atmosphere field, and early reflections wired in.

### 4.9 Textures are uploaded uncompressed [M]

What exists. Four pixel formats, none compressed (`core/include/macro/core/render/RenderTypes.hpp:23`). KTX2 files
with Basis data are transcoded to RGBA8 (`modules/media/src/Ktx2.cpp:1-3`).

Why it falls short. A 2048 by 2048 colour texture with mipmaps takes 22.4 MB as RGBA8 and 5.6 MB as BC7 (estimate,
`scripts/estimates.py`). Memory, bandwidth and web download size all scale with it.

Good enough. BC1, BC4, BC5 and BC7 on desktop GPUs, ASTC on mobile, transcoded at load from the Basis data the
pipeline already reads, with RGBA8 as the fallback where a format is unsupported. Size: M.

### 4.10 Multiplayer lacks three features named in its own header [L]

What exists. The replicator sends state and inputs. Its header says networked events, per-peer delta encoding and
prediction smoothing "are still to come" (`modules/net/include/macro/net/Replication.hpp:2-3`).

Why it falls short. Remote players move in steps when packets arrive unevenly, one-shot actions such as a gunshot
must be encoded as state flags, and each update sends a full state to every peer.

Good enough. The three named items, plus client prediction and reconciliation for the local player, which this audit
did not verify. Size: L.

### 4.11 The editor shows the world from above [M for the view, S for the image widget]

What exists. A hierarchy, an inspector of reflected components, JSON scenes with prefabs, undo and redo,
play-in-editor, and a top-down X/Z scene view (`apps/editor/main.cpp:1-10`). The UI toolkit has buttons, sliders,
text fields, tables, plots and colour pickers, and no image widget (`core/include/macro/core/ui/Imui.hpp:99-160`).

Why it falls short. A 3D level cannot be framed from the game's camera. Nothing in the editor can show a texture.

Good enough. A perspective view with orbit and fly navigation, mesh picking, gizmos, the image widget, and thumbnails
in the asset browser. Play-in-editor already lets a game link its own systems (`apps/editor/main.cpp:11`). Size: M
and S.

### 4.12 The 2D pipeline is unlit and strip-based [M]

What exists. Sprites, shapes, meshes, text, clipping rectangles, blend modes and custom material shaders
(`core/include/macro/core/render/IRenderer2D.hpp:43-118`). Sprite animation runs over a horizontal strip
(`core/include/macro/core/render/RenderComponents.hpp:19-26`).

Why it falls short. There are no 2D lights or shadows, animations must be laid out as one row, and there is no
tilemap.

Good enough. Point, area and directional lights with shadows and sprite normal maps (section 10.1), animations from
atlas frames in any layout, and tilemaps. Size: M.

### 4.13 Fixed-step physics has no render interpolation [S]

What exists. The engine computes the fraction between the last two fixed steps (`runtime/src/Engine.cpp:599`) into
`FrameTime::interpolation` (`core/include/macro/core/Scheduler.hpp:33`). A search for uses of that field finds the
definition, the assignment and unrelated glTF and USD sampler code; no renderer or transform system reads it.

Why it falls short. With physics at a fixed rate below the display rate, bodies move in visible steps.

Good enough. Previous and current transforms stored per body, and rendered transforms blended by the interpolation
factor. Size: S.

### 4.14 Smaller weak spots

| Spot | What exists | Good enough |
| --- | --- | --- |
| Native windows have no touch input | Touch events come from the web window only (`modules/input/src/InputModule.cpp:66`); `modules/platform/src/rgfw/RgfwWindow.cpp` contains no touch code. | Touch in the native window backend, so the same input code runs on every platform. |
| Four fixed audio buses | `AudioBus { Master, Sfx, Music, Ui }` (`modules/audio/include/macro/audio/IAudioDevice.hpp:27`). | User-defined buses with sends, so a game can route reverb and dialogue groups. |
| Screen-space reflections are short | 24 steps, 30 m, fallback to the ambient sky (`RenderTypes3D.hpp:260-266`); off by default. | A fallback reflection probe (4.4) and a longer hierarchical march. |
| Sprite animation | One horizontal strip per animation (`RenderComponents.hpp:19-26`). | Atlas-based frames. |

---

## 5. Tools and convenience: what matters most for a first shipped game (question 3)

A small team's first game is limited less by rendering features than by how long each asset takes to make, check and
put in a level. The ranking below follows the order in which a team hits each need. Sizes as in section 0.

### 5.1 Needed before content production starts

| Rank | Tool | Why it matters for a first game | What exists | Size |
| --- | --- | --- | --- | --- |
| 1 | Perspective 3D view in the editor | Every 3D level is built and checked here. Today the view is top-down (`apps/editor/main.cpp:7`). | Editor with hierarchy, inspector, prefabs, undo, play (`apps/editor/main.cpp:1-10`). | M |
| 2 | Image widget in Imui | Thumbnails, sprite pickers, material previews and curve editors all draw a texture. | No image widget (`core/include/macro/core/ui/Imui.hpp:99-160`). | S |
| 3 | Asset browser with thumbnails | Finding one mesh or texture among hundreds by file name is slow. | The Assets panel lists scenes and prefabs (`apps/editor/main.cpp:10`). | M |
| 4 | Sprite-sheet cutter and atlas packer | A 2D team cuts and packs hundreds of frames before the first scene exists. | Font glyph packer only (`modules/render/src/Font.cpp:154`). | S-M |
| 5 | Save games | Without saves every playtest restarts from the beginning, which wastes test time from the first playable. | Scene files (`core/include/macro/core/SceneFile.hpp:1-22`); cloud save API (`core/include/macro/core/online/IOnlineService.hpp:74-77`). | S-M |
| 6 | Crash reports and minidumps | The only way to see what breaks on players' machines. | Not found (section 3, Shipping). | S |
| 7 | Tilemap runtime and editor | Painting a 2D level tile by sprite is slow and error-prone. | Not found (section 3, Rendering 2D). | M + M |
| 8 | Material viewer | Artists check each material under the sky, with every PBR slot, before it goes in a level. | `apps/model_viewer/main.cpp` (665 lines). | M |

### 5.2 Needed during production

| Rank | Tool | Why it matters | What exists | Size |
| --- | --- | --- | --- | --- |
| 9 | Animation timeline and graph editor | Blends and transitions are tuned by eye against time. | Graphs are written in code (`core/include/macro/core/anim/AnimGraph.hpp:6-8`). | M |
| 10 | Audio mixer and user buses | Mixing by editing numbers in code is slow; buses are fixed at four (`modules/audio/include/macro/audio/IAudioDevice.hpp:27`). | Bus volume and effects calls (`IAudioDevice.hpp:127`, `:146-147`). | S-M |
| 11 | Particle editor | Emitters are tuned with a live preview. | GPU particles (`core/include/macro/core/render/RenderTypes3D.hpp:349-350`). | M |
| 12 | Localisation editor | Translators work faster with the string shown in context. | Fluent-style localisation (`core/include/macro/core/Localisation.hpp`). | S |
| 13 | Skin-weight painting and automatic weights | Needed only if the game has characters whose weights must be fixed in-engine. | IK and retargeting (`core/include/macro/core/anim/BodyIk.hpp`, `Retarget.hpp`). | M |
| 14 | Cutscene sequencer | Scripted camera and animation on tracks; most first games use a handful of cutscenes. | Not found (section 3, Camera). | M |

### 5.3 Needed to ship

| Rank | Tool | Why it matters | What exists | Size |
| --- | --- | --- | --- | --- |
| 15 | Installers and signing | Players expect an installer; macOS blocks unnotarised apps. | `tools/package.py:2-17` builds archives and an ad hoc `.app`. | S-M |
| 16 | Opt-in telemetry | Shows where players stop or get stuck. | Not found (searched: telemetry, analytics). | S |
| 17 | DLC and content-pack pipeline | Needed only if the game plans expansions. | Mod layering (`modules/mods/include/macro/mods/ModManager.hpp:72`). | M |

### 5.4 Already there and worth keeping in view

These are conveniences a first game would otherwise have to build:

- **Hot reload of assets and game code.** `AssetManager::PollHotReload()` reloads changed files in place
  (`core/include/macro/core/Assets.hpp:90`, `core/src/Assets.cpp:311`); game modules reload under rules in
  `core/include/macro/core/GameModule.hpp:8`, with `hotReload` on by default (`core/include/macro/core/Module.hpp:84`).
- **Play in editor with undo and redo** (`apps/editor/main.cpp:2-3`).
- **Frame profiler** keeping about 17 seconds of per-frame timings, including GPU time and power
  (`core/include/macro/core/Profiler.hpp:2-8`), with an in-engine panel (`docs/notes/TODO.md:126`).
- **Manual test scenes** for each 3D feature (`apps/lab3d/main.cpp:1-6`).
- **Command-line tools**: packaging, budget checks, deterministic replays and network simulation (`tools/package.py`,
  `tools/budgets/check_budgets.py`, `tools/tas/run_tas.py`, `apps/tools/net_sim`).
- **Input rebinding screen** (`modules/ui/include/macro/ui/Markup.hpp:45`), **subtitles and sound captions**
  (`core/include/macro/core/Subtitles.hpp:2-4`), and an accessibility setting that reduces camera shake and flashing
  (`runtime/src/Engine.cpp:370`).
- **Vulkan pipeline cache** kept between runs (`lib/gfx/src/vulkan/VulkanBackend.cpp:319`).

The three that matter most after the perspective view are the sprite-sheet cutter, the asset browser and the material
viewer. They are small, and each one removes a repetitive manual step that every artist performs many times a day.

---

## 6. Ray-traced audio done properly (question 4)

### 6.1 What exists, and where it stops

| Stage | State in the engine | References |
| --- | --- | --- |
| Materials | One absorption and one transmission number; no bands, no scattering. | `core/include/macro/core/audio/Acoustics.hpp:21-24` |
| Occlusion | A fixed gain cut and a low-pass driven by an occlusion fraction. | `modules/spatial_audio/src/SpatialAudioModule.cpp:105-106` |
| Transmission | Wall entry and exit paired within 1 m; the product of transmission values. No delay, one sound speed. | `core/src/audio/Acoustics.cpp:64-84`, `Acoustics.hpp:66` |
| Reverb | One RT60 from 64 rays (Eyring), mapped to a Freeverb model. | `Acoustics.hpp:54`, `Acoustics.cpp:94-118` |
| Early reflections | First-order image sources, implemented and tested, never called at runtime. | `Acoustics.hpp:62-64`, `Acoustics.cpp:120-151`, `tests/core_tests.cpp:2879` |
| Air absorption | A low-pass that depends on distance only. | `core/include/macro/core/audio/Dsp.hpp:191-192` |
| Doppler | Implemented for the direct path, with one sound speed (343 m/s). | `SpatialAudioModule.cpp:113-117`, `core/src/audio/Dsp.cpp:141`, `core/include/macro/core/audio/ISpatialAudio.hpp:94` |
| Binaural | Partitioned convolution for the HRTF (Wefers 2015). | `core/include/macro/core/audio/Hrtf.hpp:18-21` |
| Environment | Wind, temperature, pressure and humidity exist for ballistics only. | `core/include/macro/core/Projectiles.hpp:25-31`, `:86-87` |
| Diffraction, structure-borne sound, refraction, shockwaves | Not found (searched: diffraction, UTD, BTM, structure-borne, refraction, shockwave, Mach cone, N-wave, Friedlander, overpressure). | Section 3, Audio |

The pieces worth keeping are the ray-traced occlusion, the convolution engine and the Eyring estimate as a fallback.
The missing piece is a per-listener impulse response that every source shares.

### 6.2 The target signal chain

For one source heard by one listener, the engine would compute a set of propagation paths and turn them into one
filtered, delayed copy of the source:

1. **Direct path.** Distance attenuation, air absorption in each band along the path length, Doppler, and a bend if
   the atmosphere is not uniform (6.8).
2. **Specular reflections.** For each bounce, the wall's absorption in each band; with probability equal to the wall's
   scattering, the ray continues diffusely instead.
3. **Edge diffraction.** Paths that bend around corners, door frames and the ends of walls (6.5).
4. **Transmission.** Paths that pass through a wall: level and low-pass from the material's transmission, and a delay
   from the material's own sound speed (6.6).
5. **Diffuse tail.** Everything after the third or fourth order, found by tracing paths from the listener (6.4).

Steps 1 to 4 give a few dozen discrete early paths. Step 5 gives a reverberant tail. Together they form the
listener's impulse response, which is convolved with the sum of all sources. Sources that share a listener share the
response, which is why the cost is counted per listener and not per source.

### 6.3 Frequency bands per material

Steam Audio stores three absorption bands, one scattering value and three transmission bands per material; the bands
are below 800 Hz, 800 Hz to 8 kHz, and above 8 kHz
([material reference](https://valvesoftware.github.io/steam-audio/doc/unity/material.html)). PLAN v2 proposes eight
octave bands (`docs/notes/PLAN.md:48`). Three are the better first step. They cover the audible difference between
materials (a wall that passes lows and blocks highs, a curtain that absorbs highs only), they are what the middleware
and its authoring tools expose, and each band is a separate random quantity in a path tracer, so fewer bands mean less
noise for the same number of paths. The structure should be an array so that eight bands can be added for reference
comparisons without changing the interface:

```cpp
struct AcousticMaterial {                       // replaces Acoustics.hpp:21-24 (suggestion)
    std::array<float, 3> absorption{0.10f, 0.10f, 0.10f};     // below 800 Hz, 800 Hz to 8 kHz, above 8 kHz
    std::array<float, 3> transmission{0.20f, 0.10f, 0.03f};
    float scattering = 0.5f;
    float soundSpeed = 343.0f;                  // inside the material, for structure-borne paths
};
```

The existing single numbers convert to a flat three-band material, so old scenes keep their sound. Scattering is
needed for the path-traced tail: it decides whether a bounce keeps the reflected direction or leaves in a random
direction. Size: S-M.

### 6.4 Path-traced impulse responses

**Method.** Trace paths from the listener, not from each source. Each path records its direction, arrival time and
band energies; reflections use the band absorptions and the scattering value; the result is stored as a short
four-channel (first-order Ambisonics) response of 0.5 to 2 seconds. Every source inside the same region is encoded
into the same four channels, so the response is computed once per listener and reused for all sources.

**Early part.** Keep the image-source method for the first two or three specular orders: it is deterministic and has no
noise. The existing `EarlyReflections` is first order (`Acoustics.cpp:120-151`); extend it to keep the arrival time
and direction of each image and to iterate once or twice.

**Late part.** Path tracing for the diffuse tail. Steam Audio's reference configuration for real-time reflections is
4,096 rays from the listener, 32 diffuse bounces, a 2.0 s response, first-order output, 8 sources and 2 threads; its
baking mode uses 32,768 rays and 64 bounces ([programmer's guide](https://valvesoftware.github.io/steam-audio/doc/capi/guide.html)).
For scenes with many sources, GSound computes diffuse reflections by incremental radiosity and traces paths only for
the remaining transport, with higher-order diffraction accelerated by wavelength-dependent simplification
([project page](https://gamma.cs.unc.edu/HIGHDIFF/)).

**Where to compute it.** The AO bake already builds a ray-tracing scene on the gfx side and traces rays against it
(`modules/render/src/gfx/BakeAo.cpp:30-32`), so the GPU path tracer can produce impulse responses with the same
machinery. Steam Audio moves the convolution itself to the GPU in TrueAudio Next (16 sources, 256 convolutions,
third-order output) ([GPUOpen](https://gpuopen.com/learn/beyond-spatial-audio/)); section 6.10 shows that the
convolution is not the expensive part for a small game, so the GPU is better spent on tracing.

**Fallback.** Keep the Eyring estimate and Freeverb for platforms without ray tracing, for the first frames before an
impulse response exists, and for the software renderer. Resonance Audio takes this route everywhere: box-shaped rooms
with six surfaces, and reverberation times baked per band into probes that "cannot change in runtime"
([developer guide](https://resonance-audio.github.io/resonance-audio/develop/unity/developer-guide)).

**Checks.** Compare the response's decay with the Sabine and Eyring formulas for a rectangular room, and the early
arrival times with the analytic image positions, as PLAN v2 already asks (`docs/notes/PLAN.md:59`). Size: M on the CPU
for the first version, L for the GPU version.

### 6.5 Edge diffraction

Two models are in use. The Uniform Theory of Diffraction (Kouyoumjian and Pathak, 1974) treats an edge as infinite and
represents it with one virtual source on the edge, which is fast but accurate only for large edges. The
Biot-Tolstoy-Medwin model treats a finite edge with many virtual sources along it, which is more accurate and slower
([Antani et al., UNC TR10-011](https://gamma.cs.unc.edu/BTM/BTM.pdf)). The same report cuts the primitives considered
for second-order diffraction by a factor of 2 to 4 with region-based visibility.

Recommendation: UTD for first-order diffraction in real time, applied to a precomputed list of convex edges with
their wedge angles; portals between rooms as the unit of visibility; BTM for doorways and short edges if the budget
allows, otherwise UTD everywhere with a length correction. Ubisoft's GDC 2012 talk describes a lightweight route in
which obstruction is modelled by diffraction and absorption and a virtual source position stands in for the propagated
sound ([GDC Vault](https://www.gdcvault.com/play/1015492/Real-time-Sound-Propagation-in)). Wwise, as a middleware
reference, turns diffraction into a low-pass and transmission loss into a low-pass plus volume
([Audiokinetic](https://www.audiokinetic.com/en/public-library/2026.1.5_9357/?source=SDK&id=spatial_audio_apigeometry_diffract.html)).
Size: M for first order, L for more.

### 6.6 Sound speed in materials

The speeds in the brief, with the values found in opened sources:

| Material | Speed used | Source |
| --- | --- | --- |
| Air | 343.21 m/s at 20 °C | [Wikipedia](https://en.wikipedia.org/wiki/Speed_of_sound) |
| Water | 1,481 m/s at 20 °C | same page |
| Steel | 5,912 ± 97 m/s (stainless steel 304); 5,940 m/s (steel with 1 % carbon, longitudinal) | same page; [Engineering Toolbox](https://www.engineeringtoolbox.com/sound-speed-solids-d_713.html) |
| Concrete | 3,700 m/s longitudinal, 3,200 m/s shear | Engineering Toolbox |
| Wood | 3,300 to 5,000 m/s along the grain; about one fifth to one third of that across it | Engineering Toolbox |

The brief's "concrete ~3400" could not be confirmed; the opened table gives 3,700 m/s for the compression wave.

The timing matters less than the brief suggests for walls, and more for long elements. Sound crosses 0.2 m of steel in
34 microseconds and the same thickness of air in 583 microseconds (estimate, `scripts/estimates.py`), a difference far
below what a listener can resolve. Along a 30 m steel beam the difference is 82 milliseconds, which is clearly audible
as a structure-borne arrival before the air path. So: model transmission through walls as a per-band filter with no
separate delay, and add structure-borne paths only along long thin elements (beams, pipes, rails, floors) where the
path in material exceeds a few metres. Thin plates also carry bending waves whose speed depends on frequency; that is
a refinement to add after the basic model. Size: S-M.

### 6.7 Doppler

Present for the direct path (`SpatialAudioModule.cpp:113-117`). Three additions bring it to reference quality:
apply it per propagation path, because a reflected path has a different direction and therefore a different shift;
smooth the ratio between frames so a source crossing the listener does not click; and hand sources faster than sound
to the shockwave model (6.9), where the ordinary formula no longer applies. One sound-speed function should serve
ballistics and audio, since the projectile system already computes it from temperature (`core/src/Projectiles.cpp:32`)
while audio uses a constant (`Acoustics.hpp:66`). Size: S.

### 6.8 Air absorption and refraction

**Air absorption.** ISO 9613-1 gives the attenuation coefficient for pure tones "as a function of four variables: the
frequency of the sound, and the temperature, humidity and pressure of the air", tabulated from 50 Hz to 10 kHz for
relative humidities from 10 % to 100 %, with wideband sound evaluated at band centre frequencies
([ISO 9613-1:1993](https://www.iso.org/standard/17426.html); the catalogue page refuses automated access, so the
scope was read from a preview copy of the standard). The engine already has the three inputs in
`Projectiles::Atmosphere` and a callback that samples them by position (`core/include/macro/core/Projectiles.hpp:25-31`,
`:86-87`). Implementation: a small table of coefficient per band for a grid of temperature and humidity, the pressure
term applied as a scale, and the attenuation applied along each path length rather than the straight-line distance.
Steam Audio applies air absorption as a three-band equaliser, either from user sliders or from a physical model
described as an exponential falloff with higher frequencies falling off faster
([source reference](https://valvesoftware.github.io/steam-audio/doc/unity/source.html)). This replaces the
distance-only low-pass at `Dsp.hpp:191-192`. Size: S.

**Refraction.** Wind and temperature gradients bend sound rays: the standard treats a uniform atmosphere and leaves
refraction to Part 2 (same preview). In a stratified atmosphere with wind the rays are no longer straight or circular
in the ordinary sense; Gibbons and Warnick show that the problem is one of Finsler geometry and give a mapping to
circles and lines ([arXiv:1102.2409](https://arxiv.org/abs/1102.2409)). For a game the useful approximation is an
effective sound speed per environment cell, the still-air speed plus the wind component along the path, and a ray
stepped through a few cells for long outdoor paths. The audible outcome is a quiet zone upwind or under a strong
temperature lapse, and longer carry downwind or in a temperature inversion. Apply it to direct and first-order paths
longer than a few tens of metres, and skip it indoors. Size: S-M once the environment field of section 7 exists.

### 6.9 Shockwaves

**Bullet crack.** A projectile faster than sound carries a cone of compressed air whose half-angle satisfies
sin α = c / v ([Wikipedia](https://en.wikipedia.org/wiki/Sonic_boom)); the listener hears a short N-wave when the cone
passes. For a listener a perpendicular distance d from the trajectory, the cone passes d / (v tan α) after the
bullet passes the closest point, which equals (d / c) · cos α. Numbers from `scripts/estimates.py` (estimate, bullet
speed constant, no deceleration):

| Round | Mach | Cone half-angle | Crack reaches a listener 2 m to the side | Crack heard before the muzzle report by |
| --- | --- | --- | --- | --- |
| 5.56 mm at 940 m/s | 2.74 | 21.4° | 5.43 ms after the bullet passes | 0.40 ms beside the muzzle, 13.7 ms at 10 m, 87 ms at 50 m |
| 9 mm at 360 m/s | 1.05 | 72.4° | 1.76 ms after the bullet passes | 4.07 ms beside the muzzle, 0.2 ms at 10 m, 5.2 ms at 50 m |
| .22 LR at 330 m/s | 0.96 | none | subsonic, no crack | not applicable |

The crack and the report coincide at one point only, 0.8 m downrange for the fast round and 6.3 m for the slow one;
everywhere else the crack comes first, by about 1.85 ms per metre for the 940 m/s round. That "crack, then report"
order is the cue players use to tell that a shot was fired at a distance.

Implementation: the projectile system already steps flights (`Projectiles.hpp:82-118`). For each live shot faster than
sound, and each listener, find the closest point of the remaining flight, schedule the crack at the time above,
attenuate and low-pass it by distance and air absorption, and play a synthesised N-wave: a sharp positive pressure
peak, a linear fall to a negative peak and a return to zero. The muzzle report follows at its own travel time. The
cost is a few arithmetic operations per shot per listener, with one occlusion query if the trajectory is hidden.

**Explosion blast.** The pressure pulse of a blast wave is the Friedlander form, P(t) = Ps · e^(−t/t*) · (1 − t/t*),
and the wave front travels faster than sound ([Wikipedia](https://en.wikipedia.org/wiki/Blast_wave)). No source opened
for this audit gives overpressure as a function of distance, so the curve of peak pressure against range should be
fitted to reference recordings and marked as a tunable, not derived from a cited law. The same pulse drives the camera
and physics impulse already planned (`docs/notes/PLAN.md:56-58`).

**Thunder.** Treat the lightning channel as a chain of segments. Each segment emits one pulse, delayed by its distance
divided by the sound speed and shaped by the same distance filters. Near segments give the sharp crack, distant ones
and long channels give the rumble, and the delays come from the channel geometry the renderer already draws.

Size: S for all three.

### 6.10 Cost per listener

All figures are estimates from `scripts/estimates.py`; none is a measurement of MacroEngine. The BVH traversal rate
of the gfx ray tracer was not measured in this audit, so the path counts below are the workload to compare against a
measurement.

| Component | Work per listener | Where | Estimate |
| --- | --- | --- | --- |
| Occlusion and transmission | 1 to 8 rays per source per update | CPU | small; already done for one ray |
| Early reflections | Image sources to order 2 or 3, 64 to 256 rays | CPU | about a thousand ray queries per refresh |
| First-order diffraction | One test per source against visible edges | CPU | proportional to edge count after culling |
| Diffuse tail | 1,024 paths × 8 bounces at 10 Hz, or 4,096 × 16 | GPU preferred | 81,920 to 655,360 traversal steps per second |
| Response storage | 2 s at 48 kHz, 4 channels, 32-bit | memory | 1.54 MB |
| Convolution | Block 128, 750 partitions, 4 responses | CPU | 144 million complex multiply-adds per second, about 1.15 GFLOP/s |
| Convolution, full matrix | 16 responses | CPU | 576 million complex multiply-adds per second, about 4.6 GFLOP/s |
| Air absorption, Doppler, shock timing | Arithmetic per path | CPU | negligible |

Two conclusions follow. First, the convolution cost does not depend on the number of sources when all sources share
one response; giving each of 8 sources its own response multiplies the 4-response figure by 8, to about 1.15 billion
complex multiply-adds per second. Second, the tracing workload is modest by graphics standards, so a GPU path-traced
response at 5 to 10 Hz for one to four listeners is realistic, and the CPU is enough for the rest. For a first game
the split should be: CPU for everything, GPU tracing as an option.

### 6.11 What to build first

| Stage | Work | Size | Why this order |
| --- | --- | --- | --- |
| 0 | Wire `EarlyReflections` into the spatial audio module. Take occlusion from the material's transmission per band instead of `1 − 0.7 × occlusion`. Build the environment for each listener, not player 0 only. | S | Removes the four faults in section 4.8 with existing code. |
| 1 | Three-band materials with scattering and sound speed (6.3). | S-M | Everything later reads the material. |
| 2 | Air absorption per band from the atmosphere, along the path length (6.8). | S | Uses data the engine already has. |
| 3 | Listener impulse response: image sources to order 3, first-order UTD diffraction, path-traced tail on the CPU; convolve through the existing `PartitionedConvolver`. | M | This is the feature; the rest refines it. |
| 4 | Shockwaves: crack, blast, thunder (6.9). | S | High impact for the combat games in the plan, no tracing. |
| 5 | Structure-borne paths along long elements (6.6). | S-M | Small effect, cheap once the response exists. |
| 6 | Refraction from the environment field (6.8). | S-M | Needs section 7. |
| 7 | GPU tracing of the response at 5 to 10 Hz; baked responses for fixed rooms. | L | Throughput for many listeners. |
| 8 | BTM diffraction at finite edges, higher orders, portals. | L | Quality last. |

The test for stages 0 to 3 is a rectangular room with known dimensions: the early arrival times must match the
analytic image positions, and the decay time must match Eyring's formula within a stated tolerance.

---

## 7. Atmosphere: what a better simulation takes (question 5)

### 7.1 What exists

| Piece | State | References |
| --- | --- | --- |
| Sky | Rayleigh, Mie and ozone scattering with a multiple-scattering table (Hillaire 2020), a 128 by 32 transmittance table and a 64 by 32 sky-view table; rebaked only when the sun or the settings change. | `modules/render/src/gfx/Atmosphere.hpp:1-4`, `:16-27`, `modules/render/src/gfx/Atmosphere.cpp:13-18`, `:35-36` |
| Image-based lighting | Background, prefiltered reflections and nine spherical-harmonic coefficients from the sky or an HDR file. | `core/include/macro/core/render/RenderTypes3D.hpp:326-333`, `core/include/macro/core/render/Environment.hpp:41-45` |
| Fog | Froxel height fog, shadowed by the sun's shadow map. | `lib/gfx/include/macro/gfx/effects/Fog.hpp:1-4`, `:20`, `:27-33` |
| Atmosphere for ballistics | Pressure, temperature, humidity and wind, sampled by position. | `core/include/macro/core/Projectiles.hpp:25-31`, `:86-87` |

This is a strong base. The sky model is the same family as the production technique Hillaire published, which was
designed to scale "from power-efficient mobile platforms up to PCs with high-end GPUs"
([EGSR 2020](https://sebh.github.io/publications/egsr2020.pdf)). What is missing is everything that makes the
atmosphere change: clouds, weather, and a field shared by the systems that react to it.

### 7.2 One environment field

Today only the projectile system knows the weather (`Projectiles.hpp:25-31`). A shared field is a small struct per
volume cell: wind vector, temperature, pressure, humidity, and a cloud and precipitation amount. It is produced by
three inputs and read by every system that cares.

**Inputs.** The sun's position (time of day), a height profile (temperature falls with altitude), and a weather state
that sets cloud cover, humidity, precipitation and wind. The field is updated on the CPU at one or two hertz and
copied to the GPU for shaders; the projectile system's `atmosphereAt` callback (`Projectiles.hpp:86-87`) becomes a
read of this field instead of a game-provided function.

**Readers.**

| Reader | What it takes from the field |
| --- | --- |
| Ballistics | Wind, pressure, temperature and humidity, as today |
| Sound | Sound speed from temperature; air absorption from humidity and temperature (section 6.8); wind for refraction |
| Fog and clouds | Density and wind drift of the froxel volume |
| Foliage, cloth and flags | Wind direction and strength for sway |
| Precipitation particles | Fall direction and speed |
| Heat shimmer | Temperature near hot surfaces |

Size: M. It should come first because the clouds, weather, foliage and audio items all read it, and because the
ballistics code already defines the data it holds.

### 7.3 Volumetric clouds

**Shape.** A layer between two altitudes whose density is noise: a low-frequency base shape with higher-frequency
detail that erodes its edges, modulated by a weather map that sets coverage, density and height
([Schneider and Vos, Advances 2015, slides](https://advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf),
which names the "Perlin-Worley" noise and recommends storing noise as tiling 3D textures).
The weather map is the join between the cloud renderer and the weather system: a front is a moving region of high
coverage.

**Lighting.** A few samples toward the sun for self-shadowing, and a multiple-scattering approximation so that thick
clouds are bright rather than grey. Two opened sources describe such approximations: one for offline path tracing
with a small number of extra samples ([Wrenninge, Kulla, Lundqvist 2013](https://fpsunflower.github.io/ckulla/data/oz_volumes.pdf)),
and the one already used by the engine's sky (`Atmosphere.hpp:26`). Clouds should be lit by the existing sky tables
and seen through the existing aerial perspective; Frostbite treats both directions, clouds affecting aerial
perspective and the reverse, as part of one system ([Hillaire 2016](https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016-pbs-frostbite-sky-clouds-new.pdf)).

**Integration.** The cheapest route is to add a cloud layer to the froxel fog that exists
(`lib/gfx/include/macro/gfx/effects/Fog.hpp:27-33`) and to trace it at a lower resolution, with the jittered samples
and reprojection that Frostbite's fog uses ([Hillaire 2015](https://advances.realtimerendering.com/s2015/Frostbite%20PB%20and%20unified%20volumetrics.pptx)).
Two cheap items should go in at the same time: cloud shadows on the ground (a two-dimensional coverage texture
sampled in the sun's lighting term) and the reduction of the sky's irradiance under cloud, which the probe system of
7.5 needs.

**Cost.** Frostbite reports its fog at 0.83 to 2.95 ms on a PlayStation 4 at 900p with 64 depth slices, depending on
tile size (authors' figure). The 2015 cloud slides say their demo "renders in about 2 milliseconds, takes 20 mb of
ram" on a PlayStation 4, after optimising a first version that "costs around 20 milliseconds"
([slides](https://advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf));
the 2017 follow-up recalls "under 2 milliseconds" and says the prototype "still lacked the level of
reproducibility and control" an art-directed game needs
([Nubis, Advances 2017](https://advances.realtimerendering.com/s2017/Nubis%20-%20Authoring%20Realtime%20Volumetric%20Cloudscapes%20with%20the%20Decima%20Engine%20-%20Final%20.pdf)).
Both are the authors' figures, not independent measurements. A game on integrated graphics should plan on
clouds being its most expensive pass after the opaque geometry, and should offer a two-dimensional fallback: a
scrolling cloud texture on the sky dome with the same shadow texture. Size: L.

### 7.4 Weather

Weather is a small state machine over presets (clear, fair, overcast, rain, snow, storm) with continuous blending
between them. Each preset sets cloud coverage, fog density and colour, precipitation, wind, temperature and
humidity, and lightning frequency. The systems it has to reach:

| Effect | What it needs | What exists today |
| --- | --- | --- |
| Clouds and fog | Coverage and density from the field | Fog exists; clouds do not (section 3, World) |
| Rain and snow | GPU particles with wind-driven motion | GPU particles (`core/include/macro/core/render/RenderTypes3D.hpp:349-350`) |
| Wet surfaces | A wetness input on the material that lowers roughness and raises sky reflection | `Material3D` has no such input (`RenderTypes3D.hpp:60-77`) |
| Puddles | A mask texture blended into the same input | Not found (searched: puddle, wetness) |
| Lightning | A short extra light in the sky bake, then thunder (section 6.9) | Sky rebake exists (`Atmosphere.hpp:31`) |
| Sound | Rain on roofs, wind level | Ray-traced occlusion exists (section 6) |

Size: S per effect, L for the whole.

### 7.5 Time-of-day lighting probes

The engine's sky is rebaked when the sun moves, and the image-based lighting follows it (`Environment.hpp:41-45`,
`:92`). Local probes (section 4.4) need the same behaviour without rebaking every room every frame. The standard
solution is to bake what does not change and to evaluate what does:

1. Per probe, bake the unoccluded part of the sky as a spherical-harmonic or Gaussian function of direction.
2. Per probe, bake the sun's visibility for a set of directions (for example 32) so that the sun term can be looked
   up for any sun position.
3. At runtime, multiply the first by the sky's current irradiance and the second by the sun's current colour.

That gives correct time-of-day lighting indoors and outdoors from one bake per level. It depends on the lightmap and
probe work of section 4.3 and 4.4. Size: M after those.

### 7.6 Order of work

1. The environment field, with the ballistics reader moved onto it (7.2).
2. A two-dimensional cloud layer with cloud shadows (7.3), which gives moving shadows and a changing sky at a small
   cost.
3. Weather presets with rain, snow and wet surfaces (7.4).
4. Ray-marched clouds at reduced resolution (7.3).
5. Time-of-day probes (7.5).

---

## 8. DLC and content packs on Steam, itch.io and the web (question 6)

### 8.1 What the stores do

**Steam.** "Each piece of downloadable content is identified by its own app ID", and all DLC depots live in the base
application's depot list ([DLC documentation](https://partner.steamgames.com/doc/store/application/dlc)). The game
asks whether the user is subscribed with `ISteamApps::BIsSubscribedApp`; a server checks ownership with the Web API
call `CheckAppOwnership` ([ISteamApps](https://partner.steamgames.com/doc/api/isteamapps)). `BIsDlcInstalled` means
the user owns the DLC and it is installed, and the documentation says it is not for granting in-game items. There are
two ways to ship the files: give them to everyone and unlock them for owners, or put them in a depot that only owners
download. Up to 10 DLC can be excluded from automatic installation and fetched with `InstallDLC`.

**Unreal and Unity.** Unreal ships patches and DLC as `.pak` files divided into chunks, downloaded at runtime by
ChunkDownloader ([documentation](https://dev.epicgames.com/documentation/unreal-engine/patching-content-delivery-and-dlc-in-unreal-engine)).
Unity's Addressables fetch a remote catalogue with a hash per bundle and re-download a cached bundle only when its
hash changes ([manual](https://docs.unity3d.com/Packages/com.unity.addressables@1.20/manual/RemoteContentDistribution.html)).

**itch.io.** It has no native DLC feature. In the community thread opened for this audit, developers describe three
workarounds: a separate project page bundled with the base game, a discount of 100 % limited to owners of the base
project, and download keys ([thread](https://itch.io/t/5179502/question-about-tips-and-future-dlc-releases)).

### 8.2 What the engine has

| Piece | State | References |
| --- | --- | --- |
| Mounts | Directory, picked file, memory and overlay mounts behind one interface; no pack file. | `core/include/macro/core/FileSystem.hpp:82-187` |
| Layering | Game content with enabled mods on top; the last in load order wins. | `modules/mods/include/macro/mods/ModManager.hpp:72` |
| Mod override of game files | Opt in. | `FileSystem.hpp:173-187`, `runtime/src/Engine.cpp:195` |
| Signatures | Optional Ed25519 signatures checked at install. | `ModManager.hpp:44-53`, `:86-89` |
| Online service | Cloud saves, lobbies, friends, user-generated content; no entitlement query. | `core/include/macro/core/online/IOnlineService.hpp:52-105` |
| Steam | App ID defaults to Valve's test application. | `modules/steam/include/macro/steam/SteamModule.hpp:28-30` |

### 8.3 Recommended design

**Pack files.** One file per pack: a header with an identifier and version, a table of file paths, offsets, sizes and
hashes, then the data. The table is signed with the Ed25519 keys the mod system already uses
(`modules/net/include/macro/net/ModSigning.hpp:14-17`). A new pack mount implements `IMount`, so the rest of the
engine reads a pack exactly as it reads a folder.

**Mount order.** From lowest to highest priority: engine defaults, base game, DLC packs, patches, mods. The current
overlay takes game and mods (`ModManager.hpp:72`); it becomes a list of layers, which is what PLAN v2 asks for
("mounted packs with priorities over mods", `docs/notes/PLAN.md:83-84`). Two packs that ship the same path are an
error reported at load, unless the later one lists the earlier one in a `replaces` field.

**Manifest.** Each pack carries a small manifest: identifier, version, the minimum game version, the content it
requires, and whether it is enabled by default. The game lists the content identifiers it knows; the mount list is
the intersection of installed packs, entitled packs and packs the player has enabled.

**Entitlements.** Add one method to the online service, for example `IsContentOwned(contentId)`, and a change
notification. The game supplies a table from content identifier to store product.

| Store | Check | Notes |
| --- | --- | --- |
| Steam | `BIsSubscribedApp(dlcAppId)` for ownership, `BIsDlcInstalled` for installation, `InstallDLC` to download an optional pack | Files shipped to everyone and gated need only the subscription check. |
| Steam, dedicated server | `CheckAppOwnership` on the Web API | Prevents a modified client from joining with content it does not own. |
| itch.io | An installed pack counts as owned | No store API to ask. |
| Web | An installed pack counts as owned | No rights management on the open web; the pack is cached in the browser's storage. |
| Offline | An installed pack counts as owned, or a signed licence file | The offline service exists (`core/include/macro/core/online/OfflineOnlineService.hpp`). |

**Patching.** A remote catalogue lists each pack with its version and hash. At start the game compares it with what is
installed, downloads only what differs, checks the hash and the signature, and swaps the mount in one step so a
failed update leaves the previous version running. On Steam the depot system downloads the files, so this path is
needed for itch.io, the web and direct sales only.

**Saves that reference missing content.** The save system of section 3 should record a content identifier beside every
saved object that comes from a pack. On load, an identifier that is not mounted becomes a placeholder entity that keeps
its name and transform and is not drawn, and the save records it as missing. Nothing is deleted, so a player who buys
the pack later finds the object where it was, and a player who never does keeps a working save.

**Mods.** A mod's manifest gains a list of required content identifiers; a mod whose requirement is absent is skipped
with a message rather than failing. On the web build there is no directory listing
(`core/include/macro/core/mods/ModFiles.hpp:11`), so packs arrive through memory mounts.

Sizes: pack files and mount S-M; layering and manifests M; entitlements S-M; patching M; the save side belongs to
the save system.

---

## 9. Mobile and other platforms (question 7)

### 9.1 What the engine has for mobile

| Area | State | References |
| --- | --- | --- |
| Graphics backends | Vulkan and Metal exist; the build selects Metal for macOS and iOS. | `build.zig:184`, `:207` |
| Graphics API in use | No Android or iOS window, so no surface to present to. | Section 3, Platform |
| Lifecycle events | None. | `modules/platform/include/macro/platform/IWindow.hpp:26-49` |
| Touch | Web window only. | `modules/input/src/InputModule.cpp:66`, `docs/Features.md:59` |
| Audio | The vendored audio library contains an AAudio backend for Android. | `vendor/miniaudio/miniaudio.h:6684-6685` |
| Packaging | Linux, Windows and macOS archives and a web zip. | `tools/package.py:2-17`, `docs/Features.md:164` |
| Gamepads | Buttons, axes, motion sensors and rumble. | `core/include/macro/core/input/InputTypes.hpp:18-33` |

### 9.2 What Android support takes [L]

The work follows the Android Game Development Kit, whose libraries cover frame pacing, game activity, text input,
audio and performance tools ([AGDK overview](https://developer.android.com/games/agdk/overview)).

1. **Entry point and window.** A game activity that creates a window and passes its native surface to the Vulkan
   backend; the Vulkan device and swap chain then follow the code that exists.
2. **Lifecycle.** Pause, resume, stop and destroy events, added to the platform event list
   (`core/include/macro/core/PlatformEvents.hpp:43-70`); the game must save and stop rendering in the background.
3. **Frame pacing.** The Android Frame Pacing library keeps presentation in step with a display whose refresh rate
   changes ([frame pacing](https://developer.android.com/games/sdk/frame-pacing)).
4. **Input.** Multi-touch in the native window, text entry through the Game Text Input library
   ([text input](https://developer.android.com/games/agdk/game-activity/use-text-input)), and on-screen buttons and
   sticks for games without a controller. Unity's on-screen controls are a reasonable reference for the widget set
   ([manual](https://docs.unity3d.com/Packages/com.unity.inputsystem@6.7/manual/introduction-on-screen-controls.html)).
5. **Audio.** Build and verify the AAudio path; handle audio focus loss.
6. **Graphics features.** Decide which renderer features run on phone GPUs: the compute ray tracer, cascaded shadows
   and ray-traced acoustics all need measurements on target hardware. None were made for this audit.
7. **Thermals.** Thermal state monitoring and the Game Mode API from the AGDK, with a quality preset that lowers
   resolution and shadows when the device heats. The frame profiler already records power
   (`core/include/macro/core/Profiler.hpp:7`).
8. **Packaging.** An APK or Android App Bundle with the native library for each CPU architecture, signed with the
   developer's key; `tools/package.py` gains an Android target.

Godot's export guide for Android is a compact checklist of the same items
([guide](https://developer.android.com/games/engines/godot/godot-export)).

### 9.3 What iOS support takes [L]

1. **Entry point and window.** An application delegate and a view whose Metal layer is the swap chain target.
2. **Lifecycle.** Background and foreground transitions, low-memory warnings, and saving when the system suspends
   the app. Apple's life-cycle page was reachable only at title level for this audit, so the exact events were not
   checked here ([Apple](https://developer.apple.com/documentation/uikit/managing-your-app-s-life-cycle)).
3. **Input.** Multi-touch, keyboard and controller, and layout that respects the safe areas around notches.
4. **Audio.** Activation and deactivation of the audio session, and interruption by calls.
5. **Privacy and signing.** App Store signing and the privacy manifest that Apple requires for apps and third-party
   SDKs ([Apple](https://developer.apple.com/documentation/bundleresources/adding-a-privacy-manifest-to-your-app-or-third-party-sdk)),
   also reachable only at title level here.
6. **Packaging.** An Xcode project or an equivalent build that produces a signed application archive.

### 9.4 Other platforms

- **Virtual reality.** OpenXR is vendored; browser VR is listed as absent (`docs/Features.md:146`). The engine's plan
  keeps VR in a later group (`docs/notes/PLAN.md:103-105`).
- **Consoles.** The online service header names them as later platforms
  (`core/include/macro/core/online/IOnlineService.hpp:2-5`); each needs its own SDK and certification, outside this
  audit.
- **Linux, Windows and macOS.** Present and packaged (`tools/package.py:2-17`).

---

## 10. Rendering essentials (question 8)

### 10.1 2D lighting: none today

`IRenderer2D` draws sprites, shapes, meshes and text with blend modes and custom material shaders
(`core/include/macro/core/render/IRenderer2D.hpp:43-118`), and has no light type and no shadow entry point. A 2D game
today is unlit. The pieces to add, in order:

1. **Data.** A `Light2D` component with point, area and directional types (position, radius or rectangle, direction,
   colour, intensity, falloff). A normal map and an optional emissive colour on `Sprite` (`RenderComponents.hpp:8-17`).
2. **Light buffer.** A half or full resolution floating-point texture. Each light adds its contribution over the
   part of the screen it reaches, reading the sprites' colour, normal and layer. Unity's 2D lights combine a colour
   map, a normal map and a mask map on each sprite ([manual](https://docs.unity3d.com/6000.4/Documentation/Manual/urp/LightTypes.html));
   Godot ships a 2D point light as a built-in node ([reference](https://docs.godotengine.org/en/stable/classes/class_pointlight2d.html)).
3. **Shadows.** Occluders are polygons marked as shadow casters. Their signed distance field (10.2, step 2) lets each
   pixel test the light by stepping toward it through the field, which gives soft edges at little cost; the method is
   the sphere-tracking shadow of Inigo Quilez's distance-field articles
   ([raymarching](https://iquilezles.org/articles/raymarchingdf), [soft shadows](https://iquilezles.org/articles/rmshadows)).
   Godot's equivalent is `LightOccluder2D`
   ([reference](https://docs.godotengine.org/en/stable/classes/class_lightoccluder2d.html)). A worked top-down example
   with light and shadow is Catlike Coding's Godot series ([tutorial](https://catlikecoding.com/godot/true-top-down-2d/4-light-and-shadow)).
4. **Materials.** Lighting runs as a pass after the sprites are drawn, so custom `Material()` shaders keep working.

Size: M. Step 3's distance field is the same field radiance cascades consume, so the two features share their most
expensive input.

### 10.2 2D global illumination with radiance cascades

**What it is.** Radiance cascades compute global illumination in a 2D scene as a fixed-cost pass with no noise. The
scene is a signed distance field of occluders plus one or more emissive fields. Radiance is stored in short intervals
along rays around probe points; each cascade covers a shell twice as far out as the last, with coarser probes and
finer angular sampling. The rule behind the design is the penumbra criterion: close to a blocker, high spatial and low
angular resolution resolve the shadow edge; far from it, the reverse. The outermost cascade is computed first, and each
cascade is interpolated and merged into the next one inward, with bilinear interpolation from four probes of the coarser
cascade onto one probe of the finer ([Osborne and Sannikov, arXiv:2408.14425](https://arxiv.org/abs/2408.14425),
sections 2.2 to 2.4). Alexander Sannikov's original write-up introduces the method and states that the memory of all
cascades in 2D is bounded by twice that of cascade 0 ([radiance.wiki](https://radiance.wiki/papers/sannikov-original)).

**Where it goes in MacroEngine.** PLAN v2 already sketches the pipeline (`docs/notes/PLAN.md:26-29`). In engine terms:

| Step | Work | Home |
| --- | --- | --- |
| 1 | The 2D renderer draws emissive sprites into a floating-point texture and occluders into a mask. | `IRenderer2D` |
| 2 | Jump flooding turns the occluder mask into a distance field. | `modules/render/src/gfx/`, with a fragment-shader version for GL and WebGL |
| 3 | Each cascade integrates the emissive field along its intervals, sampling the distance field at a few points. | gfx compute pass |
| 4 | Cascades are merged from the outermost inward by bilinear interpolation. | gfx compute pass |
| 5 | Each pixel sums the cascade 0 radiance over directions against its normal map to get irradiance, then adds the direct lights. | fragment pass |

**Implementations to learn from** (all opened):

| Resource | What it offers |
| --- | --- |
| [Fundamentals of Radiance Cascades](https://m4xc.dev/articles/fundamental-rc) | A detailed walkthrough with a live demo and a discussion of branching factors and artefacts. |
| [Radiance Cascades: Building Real-Time Global Illumination](https://jason.today/rc.html) | A step-by-step implementation article with cost comparisons against naive ray marching. |
| [radiance-cascades.com](https://radiance-cascades.com) | A browser demo with toggles for the bilinear fix, a ringing fix, mipmaps and a two-frame update. |
| [SohoJoe, Godot port](https://github.com/Sohojoe/radiance-cascades-godot) | The Shadertoy version ported to Godot. |
| [ZY4N, Unity demo](https://github.com/ZY4N/Unity-2D-Radiance-Cascade-Demo) | A Unity implementation of the same idea. |
| [Yaazarai, GLSL shaders](https://github.com/Yaazarai/GMShaders-Radiance-Cascades) | Plain GLSL versions, the closest to the engine's GL and WebGL path. |

**Pitfalls.**

| Pitfall | What happens | Remedy |
| --- | --- | --- |
| Ringing at cascade merges | Probes of different cascades disagree where a shadow edge crosses a merge, producing haloes. The m4xc article describes a "visible disconnect between probes between cascades" and ringing; jason.today calls ringing "still an active area of research". | The bilinear fix: interpolate the child cascade's intervals onto the parent probe position before merging. The demo has a separate ringing-fix toggle on top of it. |
| Blocky probe grid | Without interpolation, cascade 0's grid shows as pixels. | Bilinear sampling of the probes when the pixel reads its radiance (jason.today). |
| Sharp shadows | The m4xc article notes the method is "notoriously bad at representing very sharp shadows", because far cascades have coarse spatial resolution. | Draw direct light shadows from the distance field (10.1, step 3) and use cascades for penumbrae and bounce light. |
| Branching factor | With a factor of 1 each cascade has half the rays of the previous one, so total memory stays near twice cascade 0; with a factor of 2 each cascade in 2D has as many rays as cascade 0, so memory grows with the number of cascades (arXiv paper, section 2.4; m4xc article). | Start with the lower factor; raise it if distant shadows are too soft. |
| Cascade 0 settings | Interval length, spacing and ray count of the first cascade are free parameters and must satisfy the penumbra criterion (arXiv paper, section 2.3). | Tune on a test scene with a thin wall and a small bright source. |
| Stale inputs | The emissive and occluder layers must be redrawn whenever anything moves. | Redraw only changed tiles of the layers, or refresh the cascades every other frame as the demo does. |
| Camera motion | Screen-space cascades change as the camera moves. | Keep cascades in world space per chunk, or accept the screen-space cost and budget it. |

**Cost at 1920 by 1080** (estimate from `scripts/estimates.py`, from the structure of the method; no measurement was
made). With probes every 4 pixels and 16 directions in cascade 0, cascade 0 holds 480 × 270 × 16 = 2.07 million
intervals. With the lower branching factor the cascades total about 4.15 million intervals; with the higher one about
8.29 million. At 8 to 16 distance-field taps per interval, one refresh is 33 to 66 million texture taps at the lower
factor and 66 to 133 million at the higher. One full-screen pass at this resolution is 2.07 million pixels, so a
refresh costs between roughly 16 and 64 full-screen passes of texture reads. That is a fixed cost, it can run at 30 Hz
or be split across frames, and probes every 8 pixels divide it by four. For comparison, jason.today reports about 500
million rays for a naive ray march at 1024 by 1024 with 512 rays per pixel, against a cost near that of 16 rays per
pixel with cascades (author's figures).

Size: M-L.

### 10.3 Rendering features ranked by value per effort

The ranking assumes the engine's first rule, performance per watt, and a small or mid-sized game. "Value" is frame time
saved or image quality gained per week of work. Sizes as in section 0.

| Rank | Feature | Why it ranks here | What exists | Size |
| --- | --- | --- | --- | --- |
| 1 | Temporal upscaling with dynamic resolution | Rendering at two thirds resolution draws 45 % of the pixels. TAA, the depth export and the motion buffer that an upscaler needs already exist. Dynamic resolution ties image size to the device's power budget. | TAA (`RenderTypes3D.hpp:220-226`, `GfxScene3D.cpp:1153-1164`); motion buffer (`RenderTypes3D.hpp:278-282`); no render scale (searched: render scale, dynamic resolution, upscale). | S-M |
| 2 | Occlusion for all opaque draws | The pyramid and instance culling exist; only the pre-pass fault keeps them off. Indoors this removes most geometry work. | `GfxScene3D.hpp:71-73`, `GfxScene3D.cpp:2037-2061`. | S-M |
| 3 | Compressed GPU textures | A quarter to an eighth of the memory and bandwidth, and smaller web downloads. Prerequisite for streaming and virtual textures. | No compressed format (`RenderTypes.hpp:23`, `Ktx2.cpp:1-3`). | M |
| 4 | Irradiance and reflection probes from the sky | Fixes the two most visible lighting faults: sky light indoors and flat reflections. Static probes are cheap at runtime. | Sky SH (`Environment.hpp:44-45`); no local probes. | M |
| 5 | Real-time denoiser | One component that makes ray-traced shadows, reflections and ambient occlusion stable at one sample per pixel, and lets the path tracer bake. | Path tracer accumulates over frames (`GfxScene3D.cpp:2393-2440`). | M |
| 6 | Parallax occlusion mapping | Relief on flat surfaces with no extra triangles; a material slot and a shader change. | No height input (`RenderTypes3D.hpp:60-77`). | S-M |
| 7 | Lightmap baking | The best static indirect light for interiors; needs the path tracer materials and UV unwrapping first. | Interface only (`ILightmapBaker.hpp:43-52`). | L |
| 8 | Mesh simplification and impostors | Vertex work on dense scenes; skinned meshes currently get no lower levels. | Vertex clustering (`Mesh3D.cpp:121-147`). | S-M |
| 9 | Asset and level streaming | Needed for large worlds; `StreamingGrid` is in place, the pack files and asynchronous uploads are not. | `SceneManager.hpp:80-141`. | M |
| 10 | Cascaded shadow quality and contact shadows | Removes shimmer at cascade edges and grounds characters. | Cascades exist (`RenderTypes3D.hpp:122-133`). | S-M |
| 11 | Screen-space and ray-traced reflection quality | Already present; reflection probes (rank 4) cover more cases for less work. | SSR and RT reflections (`RenderTypes3D.hpp:151`, `:262-266`). | S-M |
| 12 | Virtual shadow maps | Very large outdoor scenes only; four cascades serve a small or mid-sized game. | Not found (searched: virtual shadow). | L |
| 13 | Virtual textures | Only for texture sets far larger than memory. | Not found (searched: virtual texture). | L |

Items 1, 3 and 5 reduce work per pixel, 2 and 8 reduce work per triangle, and 4, 6 and 7 raise quality per watt.
**Upscaling references:** FSR 1 is the spatial fallback (edge-adaptive upscaling and a sharpening pass, with quality
presets from 1.3 to 2.0 times per axis; [GPUOpen](https://gpuopen.com/fidelityfx-superresolution)); FSR 2 is the
temporal method that replaces TAA and needs depth, colour and motion at render resolution, plus an optional reactive
mask and exposure ([GPUOpen](https://gpuopen.com/fidelityfx-superresolution-2)). PLAN v2 lists the same split
(`docs/notes/PLAN.md:18-19`). **Denoiser references:** Intel's Open Image Denoise
([site](https://www.openimagedenoise.org)) and NVIDIA's Real-Time Denoisers
([repository](https://github.com/NVIDIA-RTX/NRD)) are the two open implementations to compare against.

---

## 11. Technique research: shared write-ups and where each maps

**Method.** Each entry below is a blog article, paper, slide deck or vendor document that was opened on 25 December
2026; what it says was checked against the page or the extracted text. No X (Twitter) thread could be opened, because
the site requires a login, so the list contains the blog and slide versions of techniques that are also discussed
there. Section 13 lists the sources that could not be opened.

**How to read the columns.** "Where it goes" names the engine file or the section of this document that the technique
serves. Cost is a size from section 0 and is an estimate. The basis column separates measurement from folklore:

- **measured**: the source reports a number with its hardware and conditions. It is still the authors' own measurement.
- **authors' figure**: the source gives a number without enough conditions to reproduce it, or a vendor describes its own product.
- **reference**: the entry explains a method and makes no performance claim.
- **opinion**: an argument, with no measurement offered.

### 11.1 Rendering

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| R1 | Dynamic occlusion with signed distance fields. Daniel Wright (Epic), Advances 2015 ([slides](https://advances.realtimerendering.com/s2015/DynamicOcclusionWithSignedDistanceFields.pdf)) | Cones traced through a scene distance field shadow dynamic lights and give sky occlusion; "9 cones is the lowest we could go and still get good quality sky occlusion". A distance field "can only get visibility out of a trace", so it applies where lighting and visibility "can be decoupled". | A second occlusion source beside the depth pyramid (`modules/render/src/gfx/GfxScene3D.hpp:73`, `modules/render/src/gfx/GfxScene3D.cpp:2037-2061`), and the sky visibility term for probes (rank 4 in section 10.3). | M | authors' figure |
| R2 | Percentage-closer soft shadows. Randima Fernando, NVIDIA ([paper](https://developer.download.nvidia.com/shaderlibrary/docs/shadow_PCSS.pdf)) | Blocker search, then a penumbra width `wPenumbra = (dReceiver − dBlocker) ⋅ wLight / dBlocker`, then a filter of that width. "Uses a single light source sample (one shadow map)" and needs no extra geometry. The paper's unoptimised version ran at about 75 frames per second on a GeForce 7800 GTX at 640 by 480. | The filter for point and spot light shadows, beside the cascades that exist (`core/include/macro/core/render/RenderTypes3D.hpp:122-133`). | S | measured, on 2005 hardware |
| R3 | Moment shadow mapping. Christoph Peters and Reinhard Klein, I3D 2015 ([paper](https://momentsingraphics.de/I3D2015.html)); extension, JCGT 2017 ([paper](https://momentsingraphics.de/JCGT2017.html)) | Stores four moments of depth in the filter kernel, so the shadow map can be filtered like a variance shadow map with "substantially higher quality". The extension adds "translucent occluders, soft shadows and single scattering". | Shadow filtering, and shadows through foliage and glass, which a single depth value cannot give. | S-M | reference |
| R4 | Contact shadows. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/contact-shadows-in-unreal-engine)) | "Screen space shadowing to harden shadow contact points", giving "a more accurate approximation of shadowing" where a shadow map is too coarse. | A short ray march through the depth buffer in the light pass, for the contact zone. | S | reference |
| R5 | Spherical area lights, analytic height fog and checkerboard rendering. Guerrilla Games, Advances 2017 ([slides](https://advances.realtimerendering.com/s2017/DecimaSiggraph2017.pdf)) | Sphere lights are shaded with "the light bending trick described by Brian Karis", with a correction because the trick is "not energy conserving". An analytic height fog takes sun and sky light from the precomputed atmosphere. Checkerboard rendering shades "only 50% of the pixels". | A sphere light type in `Light3D` (`core/include/macro/core/render/RenderTypes3D.hpp:79-101`); a height falloff in the fog (`lib/gfx/include/macro/gfx/effects/Fog.hpp:27-33`); checkerboard as an upscaling route where compute shaders are too slow. | S for lights, S-M for fog, M for checkerboard | authors' figure |
| R6 | Lightmaps on structural geometry, probes elsewhere, one light grid. Michal Drobot and Peter-Pike Sloan, Advances 2017 ([slides](https://advances.realtimerendering.com/s2017/Precomputed%20Lighting%20in%20CoD%20IW_20_PPS.pdf)) | Indirect light "is a combination of lightmaps and probe lighting"; "Lightmaps are used fairly sparingly, on big, structural geometry only"; bushes and small geometry "lightmap poorly". Lighting and visibility are stored apart so visibility "can be shared between the copies of the object". A "light grid" serves dynamic objects, "volumetrics, visual effects, decals". | The split for the lightmap bake (`core/include/macro/core/render/ILightmapBaker.hpp:43-52`): bake the large static meshes, probe the rest, and let particles and decals read the same probes. | L for the bake | authors' figure |
| R7 | 2D Catmull-Rom in 4 samples. Giliam de Carpentier ([post](https://www.decarpentier.nl/2d-catmull-rom-in-4-samples)) | Cubic interpolation in 2D "using only four bilinear samples instead of 16 fetches", after a sign-flipping preprocessing of the input. | Any bicubic read: shadow-map lookups and terrain heights. | S | reference |
| R8 | Raymarching distance fields. Inigo Quilez ([article](https://iquilezles.org/articles/raymarchingdf)) | Steps along a ray by the distance to the nearest surface and combines shapes with min and max. | The 2D distance field that sections 10.1 and 10.2 read. | S | reference |
| R9 | Soft shadows from a distance field. Inigo Quilez ([article](https://iquilezles.org/articles/rmshadows)) | Marches from the surface toward the light through the field and renders "soft shadows with penumbra, virtually for free". | 2D light shadows (section 10.1, step 3) without a shadow map. | S | reference |
| R10 | Sphere shadows. Inigo Quilez ([article](https://iquilezles.org/articles/sphereshadow)) | An analytical soft shadow cast by a sphere: "fast and noise free, and it is stable"; spheres are "natural bounding volumes" for other shapes. | A cheap contact shadow on the GL and WebGL path, which has no ray tracing. | S | reference |
| R11 | Spherical Gaussians for precomputed lighting. Matt Pettineo ([part 2 of a series](https://therealmjp.github.io/posts/sg-series-part-2-spherical-gaussians-101)) | A series on "Spherical Gaussians and their applications for pre-computed lighting": diffuse and specular lighting from one such lobe, and approximating radiance and irradiance with several. | The storage format for local probes (rank 4). The sky is already reduced to spherical harmonics (`core/include/macro/core/render/Environment.hpp:44-45`). | S-M | reference |
| R12 | Virtual shadow maps. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/virtual-shadow-maps-in-unreal-engine)) | Shadow maps with "a virtual resolution of 16k x 16k pixels"; for directional lights each clipmap level "covers twice the radius of the previous one". | Rank 12 in section 10.3, for very large outdoor scenes only. | L | reference |
| R13 | Display mapping instead of tone mapping. Alex Tardif ([post](https://alextardif.com/Tonemapping.html)) | Argues for the terms "display mapping" and "image formation", because "there is no 'tone' being 'mapped'". | The structure of the tone-map stage (`core/include/macro/core/render/RenderTypes3D.hpp:229-234`): exposure and the display transform belong to one stage. | S if restructured | opinion |

### 11.2 Lighting and global illumination

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| L1 | A Scalable and Production Ready Sky and Atmosphere Rendering Technique. Sébastien Hillaire, EGSR 2020 ([paper](https://sebh.github.io/publications/egsr2020.pdf)) | The sky, aerial perspective and sun light model that the engine's atmosphere module is built on. | Already implemented (`modules/render/src/gfx/Atmosphere.hpp:16-27`). What remains is to feed the sky into local probes (rank 4) and to bake it over the time of day (section 7.5). | S-M for the extensions | reference |
| L2 | Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite. Hillaire, SIGGRAPH 2016 ([slides](https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016-pbs-frostbite-sky-clouds-new.pdf)) | Treats sky and clouds as one system and lists two goals: "aerial perspective affecting clouds" and "clouds affecting aerial perspective". Clouds "scatter lights many [times]" and "a huge part of their bright and white look is the result of multiscattering". | The cloud layer (section 7.3), lit by the sky tables and drawn through the existing fog. | M | reference |
| L3 | Physically Based and Unified Volumetric Rendering in Frostbite. Hillaire, Advances 2015 ([slides](https://advances.realtimerendering.com/s2015/Frostbite%20PB%20and%20unified%20volumetrics.pptx)) | Frustum-aligned volume tiles, jittered samples (Halton sequence) with reprojection of the previous frame and a 5 % blend. On a PlayStation 4 at 900p with 64 depth slices the fog costs 2.95 ms with 8 by 8 tiles and 0.83 ms with 16 by 16. | The fog exists (`lib/gfx/include/macro/gfx/effects/Fog.hpp:20`, `:27-33`). The missing piece is the volumetric shadow map that lets clouds and fog be shadowed. | M | measured (authors' figures) |
| L4 | Lumen. Epic ([overview](https://dev.epicgames.com/documentation/unreal-engine/lumen-global-illumination-and-reflections-in-unreal-engine), [technical details](https://dev.epicgames.com/documentation/unreal-engine/lumen-technical-details-in-unreal-engine)) | Dynamic global illumination and reflections. Screen traces run first, then hardware ray tracing or software tracing through mesh distance fields. The scene is captured onto cards, "only 12 Cards on a mesh" by default. "Walls should be no thinner than 10 centimeters (cm) to avoid light leaking." The Epic quality level costs "around 8 milliseconds" on next-generation consoles at 1080p internal resolution with temporal upscaling. | The long-term target for dynamic indirect light. Two ideas are useful now: the surface capture as input to the path-tracer bake, and the minimum wall thickness as an art rule. | L | authors' figure |
| L5 | Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields. Majercik, Guertin, Nowrouzezahrai and McGuire, JCGT 2019 ([paper](https://www.jcgt.org/published/0008/02/01/paper-lowres.pdf)) | Probe grids whose irradiance and visibility are ray traced each frame: "6 ms/frame, versus 1 min/frame in this scene (on GeForce RTX 2080 Ti at 1920×1080)". | The dynamic part of the probe system (rank 4): a coarse grid around the player, traced with the compute ray tracer. | M | measured, one scene |
| L6 | Spatiotemporal reservoir resampling (ReSTIR). Bitterli, Wyman, Pharr, Shirley, Lefohn and Jarosz, 2020 ([paper](https://research.nvidia.com/sites/default/files/pubs/2020-07_Spatiotemporal-reservoir-resampling/ReSTIR.pdf)) | Reuses light samples chosen by neighbouring pixels and by earlier frames. A scene with 11,000 emissive triangles renders in 15 ms and one with 3.4 million in 50 ms, both at 1920 by 1080. | The clustered light loop (`modules/render/src/gfx/GfxScene3D.cpp:650`) when emissive surfaces become lights; later, direct lighting in the path tracer. | M | measured (authors' figures) |
| L7 | Four global illumination options. Godot ([introduction](https://docs.godotengine.org/en/stable/tutorials/3d/global_illumination/introduction_to_global_illumination.html), [VoxelGI](https://docs.godotengine.org/en/stable/classes/class_voxelgi.html), [SDFGI](https://docs.godotengine.org/en/stable/tutorials/3d/global_illumination/using_sdfgi.html)) | Baked lightmaps, real-time voxel GI, and a distance-field method that "scales to any world size" but "supports dynamic lights, not dynamic occluders or dynamic emissive surfaces". Bounces are "typically limited to 1 or 2 (or up to 16 when baking lightmaps)". | The order to build in: bake, then probes, then a dynamic method. Each is useful alone. | reference | reference |
| L8 | Adaptive Probe Volumes. Unity ([manual](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/probevolumes-use.html), [Unity 6 post](https://unity.com/blog/engine-platform/new-ways-of-applying-global-illumination-in-unity-6)) | Probes are placed automatically in a volume and baked; Unity 6 "delivered foundational improvements to the light baking backend for greater stability". | The editor side of the probe bake (rank 4): automatic placement instead of hand-placed probes. | M | reference |
| L9 | Radiance cascades. Sannikov; Osborne and Sannikov ([paper](https://arxiv.org/abs/2408.14425), [original write-up](https://radiance.wiki/papers/sannikov-original), [walkthrough](https://m4xc.dev/articles/fundamental-rc), [implementation article](https://jason.today/rc.html), [browser demo](https://radiance-cascades.com)) | Global illumination in 2D without noise, at a fixed cost per frame. | Section 10.2 gives the pipeline, the pitfalls and the estimated cost at 1080p. | M-L | authors' figures and estimates |

### 11.3 Post-processing and upscaling

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| P1 | FidelityFX Super Resolution 1. AMD ([page](https://gpuopen.com/fidelityfx-superresolution)) | Two passes: "An upscaling pass called EASU (Edge-Adaptive Spatial Upsampling)" and "a sharpening pass called RCAS (Robust Contrast-Adaptive Sharpening)". Offered under an MIT licence. | The fallback upscaler on GL and WebGL, where a temporal upscaler's compute passes do not fit. | S-M | reference |
| P2 | FidelityFX Super Resolution 2. AMD ([page](https://gpuopen.com/fidelityfx-superresolution-2), [source](https://github.com/GPUOpen-Effects/FidelityFX-FSR2)) | A temporal upscaler that replaces temporal anti-aliasing. "FSR 2 requires three buffers (depth, color, and velocity) be provided at render resolution, with optional reactive mask and exposure". Dynamic resolution is supported. | Rank 1 in section 10.3. The three inputs exist: the anti-aliasing history, the depth buffer and the motion buffer (`core/include/macro/core/render/RenderTypes3D.hpp:278-282`). | M | reference |
| P3 | FSR SDK 2.2. AMD ([post](https://gpuopen.com/learn/amd-fsr-sdk-2-2-now-available)) | "While the ML-powered features require RDNA 4 architecture-based hardware, analytical fallback (FSR 3) modes are available for upscaling and frame generation". | The split to plan for: a learned upscaler where the hardware allows and an analytical one everywhere else. Not needed for a first game. | later | reference |
| P4 | Temporal super resolution via multisampling. John Hable ([post](https://filmicworlds.com/blog/temporal-super-resolution-via-multisampling)) | Renders 4× MSAA at 1080p "and apply it to a 4k output": 365 µs against 283 µs for a single frame, "on my RTX 3070". It "is only viable if you are already rendering an MSAA target which is a non-starter for most titles". | A possible route on the GL and WebGL path, which has MSAA but no compute shaders. Not a general solution. | S-M to try | measured, one author and one GPU |
| P5 | A Failed Adventure in Avoiding Temporal Anti-Aliasing. Alex Tardif ([post](https://alextardif.com/Antialiasing.html)) | About five months of spare time spent trying to ship without a temporal pass: "I didn't get there". | Supports keeping temporal anti-aliasing (`modules/render/src/gfx/GfxScene3D.cpp:1153-1164`) as the base of the upscaler. | none | opinion |
| P6 | Temporal supersampling and antialiasing. Bart Wronski ([part 1](https://bartwronski.com/2014/03/15/temporal-supersampling-and-antialiasing), [part 2](https://bartwronski.com/2014/04/27/temporal-supersampling-pt-2-ssao-demonstration)) | Treats aliasing as a sampling problem and stabilises a per-frame effect by reprojecting earlier frames, with "history clamping" among the known ways to reject wrong history. | The temporal filter for ambient occlusion (`modules/render/src/gfx/GfxScene3D.cpp:2063-2070`) and for the ray-traced effects the denoiser will stabilise (rank 5). | S | reference |
| P7 | Anti-aliasing and upscaling options. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/anti-aliasing-and-upscaling-in-unreal-engine)) | A table of which anti-aliasing methods each renderer supports on desktop, console and mobile, including temporal upscaling. | A checklist for what the `AntiAlias` setting should offer on each platform (`core/include/macro/core/render/RenderTypes3D.hpp:220-226`). | none | reference |
| P8 | Open Image Denoise. Intel ([site](https://www.openimagedenoise.org)) | "An open source library of high-performance, high-quality denoising filters for images rendered with ray tracing", fed with prefiltered albedo and normal buffers. | Offline denoising of lightmap and probe bakes (rank 5). | S to integrate into the bake tools | reference |
| P9 | Real-time Denoisers (NRD). NVIDIA ([repository](https://github.com/NVIDIA-RTX/NRD)) | An open-source real-time denoising library. | The real-time half of rank 5: ray-traced shadows, reflections and ambient occlusion at one sample per pixel. | M | reference |

### 11.4 Terrain, foliage, water and clouds

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| T1 | GPU-based procedural placement in Horizon Zero Dawn. Jaap van Muijden, Guerrilla Games ([post](https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn)) | Artists define placement rules in a graph editor; the GPU then builds the world around the player as they walk, "complete with sounds, effects, wildlife and game-play elements". | Foliage and props: a placement pass per streaming cell that writes instance buffers for `StreamingGrid` (`core/include/macro/core/SceneManager.hpp:80-141`). | M | reference |
| T2 | Effective Water Simulation from Physical Models. Mark Finch (Cyan Worlds), GPU Gems ([chapter](https://developer.nvidia.com/gpugems/gpugems/part-i-natural-effects/chapter-1-effective-water-simulation-physical-models)) | "A system for simulating and rendering large bodies of water on the GPU": a sum of sines moves the mesh, and below the mesh resolution the same sum is rendered into a normal map. | The smallest useful water: a displaced grid with a normal map. | S | reference |
| T3 | Crest ocean render. Huw Bowles and contributors ([repository](https://github.com/huwb/crest-oceanrender)) | "A class-leading water system implemented in Unity", with displacement textures among its topics. | The water surface for coasts and open water, above the sum-of-sines version. | M-L | reference |
| T4 | Structured volume sampling. Huw Bowles ([repository](https://github.com/huwb/volsample)) | A "sample placement algorithm for real-time volume rendering with low aliasing, for camera-in-volume case". | Sample placement for the fog and cloud layer when the camera is inside the volume (section 7.3). | S | reference |
| T5 | Ocean surface rendering using tiling and blending. Ubisoft ([post](https://www.ubisoft.com/en-us/studio/laforge/news/5WHMK3tLGMGsqhxmWls1Jw/making-waves-in-ocean-surface-rendering-using-tiling-and-blending)) | An HPG 2024 method that renders oceans "using texture synthesis, eliminating repetitive patterns". | Removes the repetition of tiled wave maps. | S-M | reference |
| T6 | Simulating Ocean Water. Jerry Tessendorf ([notes](https://jtessen.people.clemson.edu/reports/papers_files/coursenotes2004.pdf)) | An "introduction to methods of simulating, animating, and rendering ocean water environments"; one method "synthesizes a patch of ocean waves from a Fast Fourier Transform (FFT) prescription". | The reference for generating wave height and normal maps offline. | S-M | reference |
| T7 | The Real-time Volumetric Cloudscapes of Horizon Zero Dawn. Andrew Schneider and Nathan Vos, Advances 2015 ([slides](https://advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf)) | A cloud layer built from "Perlin-Worley" noise, stored as tiling 3D textures, that must "integrate with weather". A first version "costs around 20 milliseconds"; the final one "renders in about 2 milliseconds, takes 20 mb of ram", captured on a PlayStation 4. | The first cloud layer in section 7.3. | L | measured (authors' figures) |
| T8 | Nubis: Authoring Realtime Volumetric Cloudscapes with the Decima Engine. Schneider and Vos, Advances 2017 ([slides](https://advances.realtimerendering.com/s2017/Nubis%20-%20Authoring%20Realtime%20Volumetric%20Cloudscapes%20with%20the%20Decima%20Engine%20-%20Final%20.pdf)) | Adds control for artists: the 2015 prototype "still lacked the level of reproducibility and control for modeling, animating and lighting" that an art-directed game needs. | The authoring layer to add after the first cloud layer. | M, after T7 | reference |
| T9 | Nubis³. Andrew Schneider ([post](https://www.guerrilla-games.com/read/nubis-cubed)) | A voxel-based cloud renderer with "ray march acceleration using compressed signed distance fields" and "fluid simulation-based modeling of clouds", moving past "the now widely adopted 2.5D methods". | The long-term shape of the cloud system once T7 exists. Not a first step. | L | reference |
| T10 | The Real-Time Volumetric Superstorms of Horizon Forbidden West (GDC Vault [talk page](https://gdcvault.com/play/1028023/The-Real-Time-Volumetric-Superstorms)) | Summary only: many systems use a coverage or type map with an optimised ray march; this talk presents a later development of the method. | Further reading for the authoring layer. | none | summary only |
| T11 | Oz: The Great and Volumetric. Wrenninge, Kulla and Lundqvist, Sony Pictures Imageworks ([paper](https://fpsunflower.github.io/ckulla/data/oz_volumes.pdf)) | A multiple-scattering approximation for path-traced volumes that "incurs little render time overhead, adds little extra noise, and can be importance sampled", with artist controls named octaves, attenuation, contribution and eccentricity. | The scattering term for clouds (section 7.3). | S | reference |
| T12 | Unity Hex Map. Catlike Coding ([series](https://catlikecoding.com/unity/tutorials/hex-map)) | A tutorial series that builds hexagon maps step by step: grid, elevation, rivers, roads, water, saving and loading, pathfinding, fog of war. | A gameplay-side reference for the map data the tilemap editor needs. | reference | reference |
| T13 | Directional lights in a custom pipeline. Catlike Coding ([tutorial](https://catlikecoding.com/unity/tutorials/custom-srp/directional-lights)) | Builds shading with up to four directional lights and a BRDF in a minimal pipeline. | A reference for the light loop on GL and WebGL. | reference | reference |

### 11.5 Animation and characters

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| A1 | Learned Motion Matching. Holden, Kanoun, Perepichka and Popa ([paper](https://theorangeduck.com/media/uploads/other_stuff/Learned_Motion_Matching.pdf)) | "A learned alternative to the Motion Matching algorithm which retains the positive properties of Motion Matching but additionally achieves the scalability of neural-network-based generative models". | Later, beyond the animation graph (`core/include/macro/core/anim/AnimGraph.hpp:6-8`). It needs a large motion capture set first. | L | reference |
| A2 | Motion matching on the GPU. Traverse Research ([post](https://traverse.nl/blog/motion-matching-on-the-gpu)) | The game "keeps a database of motion capture and, several times a second, searches it for the frame whose pose and near future path best match what the character is doing". | Variety for crowds; the lab scene's crowd shares one animation set (`apps/lab3d/main.cpp:5`). | M | reference |
| A3 | Animation Compression Library. Nicolas Frechette ([repository](https://github.com/nfrechette/acl)); the Unreal plugin ([documentation](https://dev.epicgames.com/documentation/unreal-engine/animation-compression-library-in-unreal-engine)) "introduces more robust and customizable compression codecs". | Clip compression for skeletal animation. | Clip storage in the asset pipeline; it also reduces the web download. | S-M | reference |
| A4 | Animation Budget Allocator. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/animation-budget-allocator-in-unreal-engine)) | Sets a processing budget and "dynamically throttle[s] Skeletal Mesh Component animation ticking" to stay within it. | An update budget in the animation system: distant characters animate less often. | S-M | reference |
| A5 | Two Bone IK. Unity ([documentation](https://docs.unity3d.com/Packages/com.unity.animation.rigging@6.6/manual/constraints/TwoBoneIKConstraint.html)) | Inverts a two-bone limb "so the Tip of a limb can reach a Target position", with a hint for the bend direction. | A two-bone node beside the existing IK (`core/include/macro/core/anim/BodyIk.hpp`), for hands on props and feet on steps. | S | reference |
| A6 | AnimationTree. Godot ([documentation](https://docs.godotengine.org/en/stable/tutorials/animation/animation_tree.html)) | Blends and transitions between animations, where a plain player allows only "a fixed cross-fade transition time". | A reference for blend and transition nodes in the animation graph. | reference | reference |
| A7 | Massive Crowd on Assassin's Creed Unity: AI Recycling (GDC Vault [talk page](https://www.gdcvault.com/play/1022411/massive-crowd-on-assassin-s)) | Summary only: an AI level of detail and a pooling system for "thousands of replicated, persistent, interactive NPCs". | The update schedule for AI once the navigation and AI layers exist. | none | summary only |
| A8 | Ragdoll system. Godot ([tutorial](https://docs.godotengine.org/en/stable/tutorials/physics/ragdoll_system.html)) | A ragdoll is "A PhysicalBoneSimulator3D node" with "one or more PhysicalBone3D children". | Ragdolls need joints in the engine's physics interface first (section 4.10). | M | reference |

### 11.6 Audio

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| S1 | Steam Audio programmer's guide. Valve ([guide](https://valvesoftware.github.io/steam-audio/doc/capi/guide.html)) | Example settings trace "up to 4096 rays ... from the listener" and store "a 4-channel (1st order Ambisonics) impulse response (IR)". | The reference design for path-traced impulse responses (section 6.4). | M | reference |
| S2 | Steam Audio material. Valve ([page](https://valvesoftware.github.io/steam-audio/doc/unity/material.html)) | Absorption in three bands, "up to 800 Hz", "800 Hz - 8 kHz" and "8 kHz and above", plus a scattering value for how "rough" a surface is. | The three-band material in section 6.3, replacing the single value at `core/include/macro/core/audio/Acoustics.hpp:21-24`. | S | reference |
| S3 | Steam Audio source. Valve ([page](https://valvesoftware.github.io/steam-audio/doc/unity/source.html)) | "Frequency-dependent distance based air absorption", applied per source as "3-band EQ values" from "a physics-based air absorption model" or from user sliders. | Air absorption (section 6.8) as a three-band filter instead of the present low-pass. | S | reference |
| S4 | TrueAudio Next. AMD ([post](https://gpuopen.com/learn/beyond-spatial-audio)) | "16 sources will use 256 total convolution filters running on a reserved portion of the GPU". | A GPU convolution path when many sources need reflections at once (section 6.10). | M-L | authors' figure |
| S5 | Resonance Audio developer guide. Google ([guide](https://resonance-audio.github.io/resonance-audio/develop/unity/developer-guide)) | A room model that "models only box-shaped rooms but can be reconfigured during runtime"; reverb probes hold "the precomputed reverb that has been 'baked'". | The room estimate that exists (`core/src/audio/Acoustics.cpp:94-118`) is of this kind; keep it as the fallback when geometry is missing. | S | reference |
| S6 | High-Order Diffraction and Diffuse Reflections for Interactive Sound Propagation in Large Environments. Schissler, Mehra and Manocha ([project page](https://gamma.cs.unc.edu/HIGHDIFF/)) | Combines radiosity and path tracing for diffuse reflections, and "wavelength-dependent simplification and visibility graph computation" for higher-order diffraction; reports "an order of magnitude performance improvement over previous methods". | The reference for the offline probe bake (section 6.4). | L | authors' figure |
| S7 | Fast Geometric Sound Propagation with Finite-Edge Diffraction. Antani, Chandak, Taylor and Manocha ([report](https://gamma.cs.unc.edu/BTM/BTM.pdf)) | Specular reflections and higher-order edge diffraction with the Biot-Tolstoy-Medwin model, and "efficient algorithms for region-based visibility to cull away primitives". | Edge diffraction in the baked and real-time paths (section 6.5). | M | reference |
| S8 | Using the Geometry API for Simulating Diffraction and Transmission. Audiokinetic ([documentation](https://www.audiokinetic.com/en/public-library/2026.1.5_9357/?source=SDK&id=spatial_audio_apigeometry_diffract.html)) | "Typically, diffraction results in low-pass filtering"; "transmission loss is modeled with a low-pass filter and a volume attenuation". | How a diffraction or transmission value becomes a filter in the spatial audio module. | S | reference |
| S9 | Real-time Sound Propagation in Video Games (GDC Vault [talk page](https://www.gdcvault.com/play/1015492/Real-time-Sound-Propagation-in)) | Summary only: "a new lightweight" method that simulates "the reflection, absorption and diffraction of the sound". | The real-time path of section 6.5. | none | summary only |
| S10 | Uniform theory of diffraction ([encyclopedia article](https://en.wikipedia.org/wiki/Uniform_theory_of_diffraction)) | A high-frequency approximation introduced by Kouyoumjian and Pathak in 1974, extending Keller's geometrical theory of diffraction. | The diffraction coefficient for edges (section 6.5). The 1974 paper itself was not opened. | reference | reference |
| S11 | MetaSounds reference guide. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/metasounds-reference-guide-in-unreal-engine)) | A sound graph in which "the graph functions as a flow graph", unlike the execution graph of Blueprints. | The authoring tool for the audio processing graph (section 5.2). | M-L | reference |

### 11.7 UI and UX

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| U1 | Immediate-Mode Graphical User Interfaces. Casey Muratori ([article](https://caseymuratori.com/blog_0001)) | "I coined the term 'Single-path Immediate Mode Graphical User Interface', borrowing the 'immediate mode' term from graphics programming". | The editor's interface already works this way (`core/include/macro/core/ui/Imui.hpp:99-160`); the same approach suits debug overlays and the in-game HUD. | reference | reference |
| U2 | Dear ImGui. Omar Cornut ([repository](https://github.com/ocornut/imgui)) | "A bloat-free graphical user interface library for C++" with minimal dependencies. | A reference for growing the engine's own interface library. | reference | reference |
| U3 | Input Prompts. Kenney ([asset pack](https://kenney.nl/assets/input-prompts)) | 1,500 glyphs at 64 by 64 under the CC0 licence, covering Xbox, PlayStation, Steam Deck, Switch, keyboard and mouse, and touch gestures. | The glyph set for prompts that follow the active input device (section 5.2). | S | reference |
| U4 | Steam Input. Steamworks ([documentation](https://partner.steamgames.com/doc/features/steam_controller/getting_started_for_devs)) | The configurator "uses in-game actions that the player performs in your game, instead of keys or buttons". | Expose the action mapping of `core/include/macro/core/input/IInput.hpp:30-84` as Steam Input actions. | S-M | reference |
| U5 | On-screen controls. Unity ([documentation](https://docs.unity3d.com/Packages/com.unity.inputsystem@6.7/manual/introduction-on-screen-controls.html)) | On-screen buttons and sticks "simulate Input Devices with UI widgets"; "On-screen controls don't have a predefined visual representation". | Touch controls for mobile (section 9.2), drawn by the UI module and fed into the input system. | S | reference |

### 11.8 Tooling, gameplay and workflow

| # | Technique and source | What the source says | Where it goes in MacroEngine | Cost | Basis |
| --- | --- | --- | --- | --- | --- |
| G1 | Fix Your Timestep!. Glenn Fiedler ([article](https://gafferongames.com/post/fix_your_timestep/)) | Steps the simulation at a fixed interval, clamps long frames to avoid the "spiral of death", and renders an interpolation "between the previous and current physics state based on how much time is left in the accumulator". | The engine computes this factor (`runtime/src/Engine.cpp:599`, `core/include/macro/core/Scheduler.hpp:33`) but no renderer reads it (section 4.13). | S | reference |
| G2 | Crashpad overview. Chromium ([design document](https://chromium.googlesource.com/crashpad/crashpad/+/HEAD/doc/overview_design.md)) | A handler that "runs in a separate process from the client"; clients "register with the handler to allow it to capture and upload their crashes". | Crash reporting (`docs/notes/PLAN.md:87`), with symbols matched to each build. | M | reference |
| G3 | Live Coding. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/using-live-coding-to-recompile-unreal-engine-applications-at-runtime)) | "A system that can rebuild your application's C++ code and patch its binaries while the engine is running", also in a packaged desktop build attached to the editor. | The engine reloads game modules already; the packaged-build case is the one to add. | M | reference |
| G4 | Remote content distribution. Unity Addressables ([documentation](https://docs.unity3d.com/Packages/com.unity.addressables@1.20/manual/RemoteContentDistribution.html)) | With a remote catalog, assets can change "without forcing users to update and reinstall the entire game"; an update build makes clients "only need to download the changed bundles". | Patching (section 8.5). | M | reference |
| G5 | World Partition. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/world-partition-in-unreal-engine)) | Stores "your world in a single persistent level separated into grid cells" and loads and unloads cells by distance from a streaming source. | Streaming (rank 9): cells on `StreamingGrid` (`core/include/macro/core/SceneManager.hpp:80-141`). | M | reference |
| G6 | Patching, Content Delivery and DLC. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/patching-content-delivery-and-dlc-in-unreal-engine)) | Content can be "divide[d] ... into .pak files and deliver[ed] ... to users separately from the main executable", for DLC and patches. | Content packs (section 8.3). | M | reference |
| G7 | Overwatch Gameplay Architecture and Netcode (GDC Vault [talk page](https://www.gdcvault.com/play/1024001/-Overwatch-Gameplay-Architecture-and)) | Summary only: an entity-component architecture that the team uses "to curtail complexity" while every hero "must stand on their own in terms of depth". | A reference for organising gameplay systems. | none | summary only |
| G8 | Environment Query System. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/environment-query-system-quick-start-in-unreal-engine)) | Lets behaviour trees "poll the environment through a variety of Tests" before choosing where to move. | A query layer for the AI system. | M | reference |
| G9 | Using NavigationAgents. Godot ([tutorial](https://docs.godotengine.org/en/stable/tutorials/navigation/navigation_using_navigationagents.html), [reference](https://docs.godotengine.org/en/stable/classes/class_navigationagent3d.html)) | Nodes that combine "pathfinding, path following and agent avoidance"; "Avoidance is computed before physics", using RVO. | Navigation agents: path following kept apart from local avoidance. | M | reference |
| G10 | VehicleBody3D. Godot ([reference](https://docs.godotengine.org/en/stable/classes/class_vehiclebody3d.html)) | A car body "based on the raycast vehicle system commonly found in physics engines". | Vehicles can be built with ray casts on the existing rigid bodies before a joint-based vehicle exists. | M | reference |
| G11 | Tile maps. Epic ([documentation](https://dev.epicgames.com/documentation/unreal-engine/paper-2d-tile-sets-and-tile-maps-in-unreal-engine)); Godot ([reference](https://docs.godotengine.org/en/stable/classes/class_tilemaplayer.html)) | A tile set made from a texture and a tile map as a grid; Godot batches "all TileMap updates ... at the end of a frame". | The tilemap editor and its data. | M | reference |
| G12 | Cinemachine and Timeline. Unity ([documentation](https://docs.unity3d.com/Packages/com.unity.cinemachine@2.8/manual/CinemachineTimeline.html)) | A timeline activates and blends between cameras to build cutscenes; when it finishes "control returns to the Cinemachine Brain". | The cutscene sequencer and camera rigs. | M | reference |
| G13 | Frame Pacing library. Android ([documentation](https://developer.android.com/games/sdk/frame-pacing)) | A library, also called Swappy, that helps "OpenGL and Vulkan games achieve smooth rendering and correct frame pacing on Android". | The frame loop of the Android build (section 9.2). | S | reference |
| G14 | Android Game Development Kit. Android ([overview](https://developer.android.com/games/agdk/overview)) | Game Activity for C and C++, Oboe for audio with lower latency, and Android Performance Tuner to find quality problems by device model. | The libraries to build the Android port on (section 9.2). | M | reference |

---

## 12. Bugs noticed on the way

These were met while reading for the gaps. Each is one line; none was fixed, because this review changes no code.

1. `docs/Features.md:87` says "TAA planned", but temporal anti-aliasing is implemented and is the default mode (`core/include/macro/core/render/RenderTypes3D.hpp:225`, `modules/render/src/gfx/GfxScene3D.cpp:1153-1164`).
2. `docs/Features.md:48`, `:59` and `:146` mark support with an emoji that the engine's own text rasteriser has no glyphs for (`core/src/text/ColorGlyphs.cpp:1-3`).
3. `modules/platform/include/macro/platform/IWindow.hpp:3` says "Web via Emscripten"; `README.md:5` says the web build uses no Emscripten.
4. `THIRD_PARTY.md:11` lists "LOD simplification" among what the vendored library provides; `build.zig:331` marks that step as later.
5. `modules/render/src/gfx/GfxScene3D.cpp:1171-1173`: the depth pre-pass that feeds occlusion culling runs only when `forcePrePassForTests` is set (the switch is described at `modules/render/src/gfx/GfxScene3D.hpp:71-72`), so in normal play the culling works from stale depth.
6. `modules/render/src/gfx/BakeAo.cpp:36-43`: baked ambient occlusion is written into the vertex colour, so it darkens direct light as well as indirect light (`docs/notes/TODO.md:106` records the problem).
7. `core/include/macro/core/audio/Acoustics.hpp:62-64`: the image-source `EarlyReflections` has no caller outside the tests (`tests/core_tests.cpp:2879`).
8. `modules/spatial_audio/src/SpatialAudioModule.cpp:48-67`: the room is estimated from player 0 only, so every listener is placed in the same acoustic environment.
9. `runtime/src/Engine.cpp:599`: the render interpolation factor is computed each frame, but no renderer or transform system reads it, although `core/include/macro/core/Scheduler.hpp:33` documents it as "for rendering"; `docs/notes/TODO.md:129` still lists interpolation as open.
10. `core/include/macro/core/audio/Acoustics.hpp:66` fixes the speed of sound at 343 m/s, while `core/src/Projectiles.cpp:32` computes it from air temperature: one constant, two definitions.
11. `modules/render/src/gfx/GfxScene3D.hpp:73`: documentation comments for several other members are joined onto the line that declares `kOcclusionInstances`.
12. `docs/notes/PLAN.md:51` gives about 3,400 m/s for the speed of sound in concrete; the table opened for this audit gives 3,700 m/s for longitudinal waves.

## 13. Sources opened, and sources that could not be opened

Every link in this document was requested on 25 December 2026 and its opening text read before it was cited. Papers and slide decks were read as full text where the download completed.

**Read in full:** the Hillaire 2020 paper; the Frostbite 2016 course slides; the Advances 2015 and 2017 slide decks on distance-field occlusion, Infinite Warfare lighting, Decima lighting, the 2015 and 2017 cloud talks and Frostbite volumetrics; the DDGI, ReSTIR and PCSS papers; the radiance-cascade paper; the BTM report; the Oz paper; the Tessendorf notes; the Learned Motion Matching paper; the ISO 9613-1 preview.

**Read as page text:** the Steam Audio, Steamworks, Audiokinetic, Epic, Unity, Godot, Android, AMD GPUOpen and Resonance Audio documentation; the Wikipedia articles; the blog posts cited in section 11; the GitHub repositories' front pages.

**Title and summary only** (the body did not render or needs an account); cited only for what the title and summary say: the three GDC Vault talk pages in section 11; the four Apple developer pages in section 9.

**Not opened, and therefore not cited:**

| Source | Result | How it was handled |
| --- | --- | --- |
| X (Twitter) threads | None could be opened; the site requires a login | Section 11 uses blog articles, papers, slide decks and vendor documents instead |
| `https://www.unrealengine.com/tech-blog/virtual-shadow-maps-in-fortnite-battle-royale-chapter-4` | HTTP 403 | Dropped; the Epic documentation page on virtual shadow maps is cited |
| `https://www.unrealengine.com/blog/exploring-metasounds-a-new-high-performance-audio-system-in-unreal-engine` | HTTP 403 | Dropped; the MetaSounds reference guide is cited |
| `https://www.iso.org/standard/17426.html` | HTTP 403 to automated access | The scope of ISO 9613-1 was read from a preview copy of the standard |
| `https://ieeexplore.ieee.org/document/1451581` (Kouyoumjian and Pathak, 1974) | No content returned | The paper is named through the Wikipedia article on the uniform theory of diffraction |
| `https://www.slideshare.net/slideshow/physically-based-and-unified-volumetric-rendering-in-frostbite/51840934` | HTTP 403 | Replaced by the course slides on advances.realtimerendering.com |
| `https://bgolus.medium.com/normal-mapping-for-a-triplanar-shader-10bf39dca05a` | HTTP 403 | Dropped |
| `https://www.youtube.com/watch?v=Cp5WWtMoeKg` and `https://www.youtube.com/watch?v=ToCozpl1sYY` | No title or text returned | Dropped |
| `https://gameaccessibilityguidelines.com/full-list` | No response | Dropped |
| `https://www.guerrilla-games.com/read/the-real-time-volumetric-cloudscapes-of-horizon-zero-dawn` and `https://www.guerrilla-games.com/read/nubis-authoring-real-time-volumetric-cloudscapes-with-the-decima-engine` | No response at the final check | Replaced by the slide PDFs of the same talks |
| `https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-in-unreal-engine` | Title only | Dropped |
| Svensson and others, 1999, analytic edge diffraction impulse responses | Paper page not obtained | Not cited |
