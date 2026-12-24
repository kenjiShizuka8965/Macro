# Systems after Turbo Racers: interfaces now, implementations later

The user's order of importance: Steamworks, then mods, then lightmap baking, then voxels. Each has an interface in
core today, so games and tools can be written against it. The implementation is a module added after Turbo Racers is
submitted. The architecture rule holds: modules depend on core only.

## Online (`core/online/IOnlineService.hpp`) {#online}
- **Status (24 Dec 2026): implemented.** `modules/steam` (SteamModule: the service, a Steam Networking Messages
  transport, Workshop items as mod folders) and `OfflineOnlineService` in core. Tested here without a Steam client
  (the offline path, and every flat-API symbol resolving against the SDK's library); a signed-in run needs a user
  machine with Steam (MANUAL_TESTS).
- **Module:** `modules/steam` loads `steam_api64.dll` / `libsteam_api.so` / `libsteam_api.dylib` at run time
  (DynamicLibrary). The Steamworks SDK licence lets us redistribute the redistributable library with a game, never
  the headers. So we declare the flat C API (`SteamAPI_*` / `SteamAPI_ISteamUserStats_*`) ourselves, exactly as the
  SDK's `steam_api_flat.h` documents it. No SDK code goes in the repository.
- **Offline fallback:** with no store client (or no store), `OfflineOnlineService` keeps achievements, stats and
  leaderboards in the save folder (JSON). Games behave the same either way.
- **Threading:** Steam callbacks are pumped in `Update()` on the main thread, and results reach the
  `std::function` callbacks there.
- **Pitfalls:**
  - `steam_appid.txt` is only for development builds.
  - `SteamAPI_RestartAppIfNecessary` runs at start-up.
  - Store stats are rate-limited: commit at checkpoints.
  - The overlay needs a swapchain present on the same thread (Vulkan: the overlay layer); pause while
    `OverlayActive()`.
  - Leaderboard uploads must use `KeepBest` for time trials, with details for replay ids.
- **Tie-ins:** the Replay system gives leaderboard ghost replays (the replay file goes to UGC or cloud, its id goes in
  the details). The networking module uses lobbies for matchmaking and Steam Datagram Relay as a transport option.

## Mods (`core/mods/IModSystem.hpp`) {#mods}
- **Content:** a mod folder is mounted as a FileSystem layer above the game's data, in load order. Assets resolve
  through the same virtual paths, so models, textures, audio, localisation and CSS UI can all be overridden with no
  game code.
- **Behaviour:** scripts run in the scripting / dialogue runtime, sandboxed. The manifest declares permissions and the
  player grants them. Native plug-ins (GameModuleHost DLLs) need an explicit per-mod opt-in, with a warning.
- **Manifest:** `mod.json` holds id, version, game semver range, dependencies, conflicts and an entry script.
  Dependencies are resolved by topological sort; problems are reported rather than crashing.
- **Determinism:** `Fingerprint()` goes into replay and multiplayer headers. A mismatch refuses playback or joining.
- **Steam Workshop:** IOnlineService UGC items are scanned like local folders, and publishing goes through
  `PublishItem`.
- **Tooling:** the packager exports a "mod kit" (asset formats, schema files, an example mod) and validates mods
  (`macro_pack --check-mod`).

## Lightmaps (`core/render/ILightmapBaker.hpp`) {#lightmaps}
- **UV2:** made with xatlas (MIT) when a mesh has none, with padding for bilinear filtering and mip-mapping.
- **Bake:**
  - The scene BVH is built once (`gfx::RtScene`, already tested against brute force).
  - Per texel: a position and normal from rasterising UV2 (conservative, to catch thin triangles); then N paths,
    cosine-weighted, next-event estimation to lights, Russian roulette after 2 bounces.
  - Work runs in slices (`Step(budget)`) so the editor stays interactive and results refine live.
- **Denoise:** a texel-space à-trous filter guided by normal and position, then dilation into the padding.
  Optionally OIDN (Apache-2.0) later, if licence and size are fine.
- **Output:** RGB16F atlas pages (KTX2 when stored). GfxScene3D samples them by UV2 (the vertex layout already has
  colour / spare slots; the second UV gets a real attribute). Directional maps are optional for normal-mapped
  surfaces.
- **Later:** irradiance probe grids (SH L1) for dynamic objects, from the same tracer.

## Voxels (`core/world/IVoxelWorld.hpp`) {#voxels}
- **Storage:** chunks of 32^3 hold palette-compressed material ids (and densities for smooth worlds), with a sparse
  hash map of chunks and RLE on disk.
- **Meshing:** greedy meshing for blocks, naive surface nets for smooth worlds; run on JobSystem workers; seams
  between LODs closed with skirts.
- **LOD:** rings around the viewer at half resolution each (Transvoxel-style transitions for smooth worlds later).
- **Physics:** chunk meshes become static triangle colliders in Box3D, rebuilt with the mesh.
- **Rendering:** chunk meshes go through IRenderer3D (instancing for repeated props); GPU-driven culling where
  available.
- **Edits:** `FillSphere` / `FillBox` mark the chunks they touch; remeshing is prioritised by distance; edits are saved
  as chunk diffs on top of the generator.
