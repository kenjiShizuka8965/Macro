<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
# PLAN additions (26 Dec 2026 16:10) - after the GLM ten / leftovers / glim / path tracer + baker / neural stage 1
# (all done today). GLM briefs sent 16:10 (save replies to docs/research/reports/2026-12-26-glm-<name>.md):
#   - docs/research/briefs/2026-12-26-glm-path-tracer-parity.md   (Cycles parity, Bistro-driven build order)
#   - docs/research/briefs/2026-12-26-glm-neural-rendering.md     (hash grid, bf16/fp16/fp8, live NRC, specular chains)
#   - docs/research/briefs/2026-12-26-glm-volumetric-smoke.md     (CS2 smoke: flood fill + ray-marched volume)
#   - docs/research/briefs/2026-12-26-glm-gfx-api-footguns.md     (frame-graph hazards: same-name Storage etc.)
NEXT, in order (re-rank when the reports land):
1. gfx compiler: same-name Storage in one frame -> ONE resource. FrameBuilder::Storage de-duplicates by name within a
   frame (returns the first node; a later call with data/version merges or asserts on conflict), or the compiler orders
   every node sharing a persistent name in record order. Today the second handle is NOT ordered after compute writes
   to the first (MlpGpuTrainer read stale weights). Plus a debug assert when a Storage span's data changes before
   EndFrame (the freed-vector bug).
2. Neural renderer: unclipped HDR training target (the path tracer's accumulation, scene-referred, not the tone-mapped
   view); live fine-tuning (a few GPU steps per frame on the newest path samples); bf16 training where supported /
   fp16 + loss scaling elsewhere (fp32 master + moments), fp16 inference; hash-grid encoding; specular-chain queries.
3. Path tracer: dielectric BSDF (glass / liquids, Fresnel, refraction, TIR, rough transmission, nested media), then
   area / mesh lights with MIS + light tree, then volumes; caustics after (MNEE or light tracing).
4. Bistro (ORCA, CC-BY 4.0; FBX only - the user downloads and exports glTF from Blender, or we fix our FBX import):
   test scene for 1-3. Needs: BVH > 150k triangles (two-level instancing), > 8 textures in the path tracer, never
   committed (size), attribution in THIRD_PARTY when used.
5. Cycles parity checklist doc (Apache 2.0 code readable; EEVEE GPL = ideas only), worked through in Bistro order.
6. CS2-style volumetric smoke as the first user of a general volume-field component (fog banks, dust, clouds).
7. vsync / lowLatency live (swapchain recreate); render-device soft restart so device-level switches apply live.

# PLAN v3 (25 Dec 2026 04:20) - PLAN v2 (below) re-ranked by the GLM gap audit (docs/audit/2026-12-25-glm-gap-audit.md,
# accepted) plus the user's 04:09 additions. v2 keeps the detail of each item; this list is the ORDER. Machines while
# the user sleeps: m5-air + macmini only (xtx-win / xtx-linux off) - Windows items wait.

## Tier 0 - small, unblocks shipping (do first)
1. [x] Crash reports: signal / SEH handler, backtrace + log tail to save://crashes, report on next start; minidumps on
   Windows (MiniDumpWriteDump) when xtx-win is back; symbols per build
2. [x] Versioned save games: slots, autosave, schema version + migrations, settings apart from progress, content ids on
   saved objects (placeholders for missing DLC), cloud copy through IOnlineService
3. [x] Render interpolation (FrameTime::interpolation is computed, unread): previous/current transforms per body
4. [x] Physics joints in IPhysicsWorld (2D) and IPhysicsWorld3D (revolute, prismatic, distance/rope, weld, wheel, motor,
   spring); heightfield shape in 3D (Box3D height_field.c vendored)
5. [x] Audio stage 0: wire EarlyReflections, occlusion from material transmission, environment per listener (not player
   0), one sound-speed function shared with ballistics (fixes audit bugs 7, 8, 10)
6. [x] (25 Dec) Small doc / code fixes from the audit's bug list (Features.md TAA, Emscripten comment, THIRD_PARTY LOD line,
   GfxScene3D.hpp comment joins, concrete 3,700 m/s)

## Tier 1 - CI and correctness (user 04:09)
7. [DONE 25 Dec: differential programs x 6 engines, unfused spec pass, ASan wasm run; SIMD/atomics differential still to add] Full-ops wasm test matrix: every opcode (MVP + SIMD + bulk memory + threads/atomics where supported) checked
   interpreter vs x64 JIT vs arm64 JIT vs superinstructions on/off, with edge values (NaN payloads, -0, INT_MIN/-1,
   shift counts, saturating converts, unaligned / out-of-bounds traps); differential fuzzing (random modules, all
   engines agree); run on every CI machine
8. [MOSTLY DONE 25 Dec: lib/wasm path triggers, --fs web tests, sanitize wasm; module-test ASan subset still open] CI coverage of everything added this month: ballistics, imui widgets, async image decode, net web tests, EXR, GL IBL
   render check (gallery shot), rollback NetModule, relay tokens - each in the right CI job; render-validate shots for
   new scenes; ASan / UBSan runs for module + gfx tests (time-boxed subsets)

## Tier 2 - editor and content production
9. [Imui Image/ImageButton DONE 25 Dec] Imui image widget, then the perspective 3D editor view (orbit / fly, picking, gizmos), asset browser + thumbnails
10. [DONE 25 Dec: core/media/ImageOps.hpp; xBR/hq not done (EPX Scale2x/3x instead)] Image helpers (core/media): resize (box / Lanczos), upscale (Lanczos, xBR / pixel-art scale2x/hq), aspect change
    (pad / crop / fit), crop, palette quantise + remap (median cut / k-means), dithering (Floyd-Steinberg, Bayer,
    blue noise), colour adjustments; used by the sprite tools and the editor
11. [DONE 25 Dec: core/media/SpriteSheet.hpp + SpriteClip component] Sprite-sheet cutter (grid + islands) and atlas packer (maxrects); atlas-frame sprite animation (not strips)
12. [DONE 25 Dec: core/Tilemap.hpp, TilemapLayer, Tiled JSON, editor Tiles tool] Tilemap runtime (chunks, autotiling, batching, collision) + tilemap editor
13. Material creator / viewer; animation timeline; particle editor; localisation editor; audio mixer with user buses
14. UI polish across every app (editor, lab3d, model_viewer, voice_chat, twitch_chat, tools): consistent theme,
    spacing, icons, empty states, keyboard paths; hover menus with a "safe triangle" (trapezoid between the item and
    its open sub-menu, so the pointer can travel diagonally without closing it) in imui and the retained UI

## Tier 3 - game AI and gameplay (user 04:09: all the essentials)
15. [DONE 25 Dec: core/ai/Behaviour.hpp (rules, triggers, BT, utility, GOAP, perception); HFSM = StateMachine.hpp] AI toolkit (core/ai): agent architectures - simple reflex / reactive, trigger-based (events, volumes, timers),
    model-based, goal-based (GOAP planner), utility AI; FSM + hierarchical FSM (StateMachine exists), behaviour trees
    with blackboard; perception (sight cones with occlusion, hearing through the acoustics, memory / forgetting)
16. [MOSTLY 25 Dec: grid A*/JPS, smoothing, flow fields, INavigation, navmesh (Recast/Detour vendored); HPA*, off-mesh links, tiled/dynamic navmesh open] Pathfinding: grid A* / JPS, hierarchical (HPA*), navmesh generation (voxelise -> regions -> polys) with A* +
    funnel, flow fields for crowds, dynamic obstacles / off-mesh links
17. [DONE 25 Dec: core/ai/Steering.hpp incl. ORCA crowds; ORCA static obstacles open] Steering behaviours (Reynolds): seek / flee / arrive / pursue / evade / wander / path follow / obstacle + wall
    avoidance / separation / alignment / cohesion (flocking), weighted + prioritised blending; RVO / ORCA avoidance
18. [DONE 25 Dec: core/CameraRigs.hpp; ThirdPersonRig used by drive_range] Camera rigs: first person (head bob, lean, ADS), third person (spring arm with collision, shoulder swap, lock-on),
    top-down / isometric, side-scroller (dead zones, look-ahead), orbit / RTS, cinematic rails, shake (trauma),
    framing groups; accessibility hooks (reduce shake / motion)
19. [ragdolls + active-ragdoll hit reactions DONE 25 Dec: physics3d/Ragdoll.hpp, lab3d T/Y/U; glTF character wiring open] Ragdolls (needs 4) and hit reactions; save games (2) used by the demos
20. [sequencer DONE 25 Dec: core/Sequencer.hpp; animation improvements open] Cutscene sequencer (tracks: transform, animation, camera, audio, events, subtitles) + animation improvements
    (blend spaces, additive layers, two-bone IK node, root motion, animation budget)

## Tier 4 - physics models (user 04:09)
21. [MODEL + DEMO DONE 25 Dec: Vehicle.hpp, apps/drive_range; Physics3D component + soft body open] Vehicles: raycast-wheel car with suspension, a real tyre model (slip ratio / angle, Pacejka-style curves, load
    sensitivity), drivetrain (engine torque curve, clutch, gearbox, differentials), weight transfer, aero downforce -
    "better than racing games, below BeamNG"; soft-body / deformation later
22. [DONE 25 Dec: core/physics/Aero.hpp; environment-field wind hookup open] Aerodynamics: lift / drag / moment from airfoil curves (incl. stall), control surfaces, thrust, a flight model for
    planes / gliders; drag + buoyancy for any body; uses the environment field (air density, wind)
23. [ropes DONE 25 Dec: core/physics/Rope.hpp; sandbox tools open] Elasticity / restitution materials, ropes and chains (XPBD), springs, motors, welds, constraint tools for a
    Garry's-Mod-like sandbox (spawn, weld, rope, thruster, wheel)
24. [DONE 25 Dec: SoftGround.hpp, rendered in drive_range (heightfield + compaction tint), Turbo Racers mud] Deformable terrain: dirt / snow / sand (height + density field: tyre ruts, footprints, compaction, digging),
    affecting vehicle grip and rendering

## Tier 5 - rendering for performance per watt (audit 10.3 order)
25. [DONE 25 Dec: render scale, TAAU (gfx), spatial + sharpen (gfx, GL/WebGL), dynamic resolution] Temporal upscaling + dynamic resolution (gfx) / FSR1-style spatial (GL/WebGL)
26. [pre-pass bug FIXED + on by default 25 Dec; auto-instancing brings repeated plain draws in; unique meshes open] Occlusion culling: fix the far-horizon pre-pass bug, then all opaque draws
27. Compressed GPU textures (BC1/4/5/7 desktop, ASTC mobile) from the Basis data already read
28. Reflection + irradiance probes (sky visibility, box projection) [local box probes DONE 25 Dec, gfx renderer; GL ignores them], then lightmaps (UV2 via xatlas), time-of-day probes
29. Real-time denoiser; path tracer with shared materials, NEE, emissive (audit 4.1)
30. 2D lights + shadows (distance field) [DONE 25 Dec: render/Lights2D, all devices], sprite normal maps [DONE 25 Dec], then radiance cascades 2D [DONE 25 Dec: Lights2D::SetGlobalIllumination, gfx]; 3D radiance sweeping is
    experimental (fragcoord.xyz/s/3nehib5a, user 04:09; newer voxel version vqi61wms, user 25 Dec 22:07: notes + a
    6-step plan in docs/research/reports/2026-12-25-voxel-radiance-sweeping.md, prototype pending the user's go). [STARTED 26 Dec: steps 1-3 done - gfx::lib::RadianceSweep (S6, 48 directions, shared-memory wavefront sweep) + View3D::RadianceVolume; next: bounces, triangle voxelisation, camera-following cascades, 10k-light stress]. Also research (user 25 Dec, a VRChat
    map maker's note): swept shadows working in fully lightmapped baked scenes, and radiance-cascade fog ("RCFog")
    integration - i.e. dynamic shadows/volumetrics layered over baked lighting
31. Caustics by light-space ray grids (user 04:09: shoot a small grid of rays from the light through glass, stitch
    the landing points into triangles, brightness from how much each triangle shrinks or stretches - additive, no
    temporal smearing) on the gfx ray tracer; many animated overlapping lights stress test
32. Parallax occlusion mapping [DONE 25 Dec, gfx]; mesh simplification (meshoptimizer) + impostors; shadow quality (stable cascades [already], PCSS [DONE 25 Dec],
    contact shadows [DONE 25 Dec]); then the rest of v2 section 2

## Tier 6 - content, accessibility, platforms
33. [DONE 25 Dec: core/Pack.hpp + net/PackCrypto.hpp; Steam entitlements + patch diffs open] Pack files (signed, compressed - zstd/LZ4 - and optionally encrypted), mount layers (base < DLC < patches < mods),
    manifests, entitlements (IsContentOwned: Steam BIsSubscribedApp / CheckAppOwnership, offline licence), patching
34. [colour-vision filter DONE 25 Dec: full-frame pass on gfx + GL, settings] Accessibility: colour-blind palettes / filters (protan / deutan / tritan simulation + correction), high-contrast
    UI theme, audio descriptions (described-video track + screen-reader output of UI), text scale, subtitles exist,
    reduced motion exists; controller glyphs (Kenney CC0 set) and Steam Input actions
35. Mods: C++ headers for native mods (stable C ABI underneath, header-only C++ wrappers), and a mod SDK that exposes
    engine libraries mods can safely use - Math3D, Bvh, noise, colour, text shaping helpers - to wasm (compiled in)
    and native mods alike
36. Installers / signing, telemetry (opt in), app lifecycle events, native touch, mobile (Android then iOS)

## Tier 7 - world, audio, rest of v2
37. Environment field -> 2D cloud layer -> weather -> volumetric clouds -> time-of-day probes (audit 7.6 order)
38. Audio stages 1-8 (audit 6.11: 3 bands first, air absorption, listener IR, shockwaves, structure-borne along long
    elements, refraction, GPU tracing, BTM)
39. Terrain, foliage (GPU placement), water (sum of sines -> FFT); replication events / delta / smoothing
40. Everything else in v2 sections 1-11 (deadlines, carried K/L/M/J/C/D/E/O/P/Q items)

# PLAN v2 (25 Dec 2026 02:40, user) - everything open, in order. Replaces the "ACCEPTED full plan" below (kept for
# history). TODO.md keeps the detail of carried-over items; new items are described here. GLM gap audit briefed in
# docs/briefs/2026-12-25-glm-gap-audit.md - fold its findings in when it lands (re-rank, add what it finds).
#
# Working rules unchanged: perf/watt first, learnability second; targeted tests while working, full checks per batch;
# safe_commit every checkpoint; PII 0; ask when unsure.

## 1. Deadlines and machines (now: xtx-win is back)
- xtx-win: gfx dtypes f16 / fp8e5m2 NaN in the 4-wide store on Vulkan/AMD (fails test job at 272b456); wasm JIT Win64
  ABI path (first run); SChannel https test; MSVC build of the coursework VS projects; net_probe.exe AccessDenied
- Coursework (due Mon 4 Jan 23:59): MSVC compile, final notes read-through, archive (no PII files except the PDF the
  user submits). Turbo Racers (by 1 Jan): demo rubric (hazards / projectiles / lives / game over / restart, game feel,
  health pickups, knocked-out cars in results, start-up hitch); optional 'R' gear, .app bundle, PPO tuning
- User: p2p key on xtx-win; fresh clone + zig build of Turbo Racers; playtest

## 2. Rendering essentials (new, highest value per watt first)
- Temporal upscaling (TAAU on the existing TAA: render at 50-77 %, jittered, upscale + sharpen) on gfx; spatial
  fallback (FSR1-style EASU/RCAS) on GL/WebGL; dynamic resolution from frame time
- Real-time denoiser for RT shadows / reflections / AO (spatio-temporal: SVGF-style variance-guided a-trous + history)
- Parallax occlusion mapping (height maps: steep parallax + binary refine, self-shadowing, silhouette clip option);
  glTF height via KHR extension / material slot; GL + gfx
- Occlusion culling (Hi-Z from last frame's depth, GPU-side for instanced draws)
- Probes: reflection probes (box-projected, blended) and irradiance probe grid (SH) + GI bake; fix the AO bake bug;
  lightmaps (carried)
- 2D global illumination with radiance cascades (Sannikov): emissive / occluder layers drawn by the 2D renderer -> a
  distance field (jump flood) -> cascades merged top-down -> per-pixel irradiance; soft shadows, coloured bounce, no
  noise, cost fixed by resolution; gfx compute first, GL/WebGL fragment fallback; 2D has no lighting today (start
  with point / area lights + normal maps on sprites). Later: 3D (screen-space or world-space probes)
- Path tracer: specular / metal / emissive, textures, denoiser (carried)
- Shadows: cascaded shadow maps quality pass (stable cascades, blend), contact shadows
- Automatic LOD generation (meshoptimizer simplify) + impostors for far LODs (carried)
- Carried K items: F3 scene depth output, F7/F8 loads, F4 raster chain, F10 software tiling, BVH4 + skinned/instanced
  in RT BVH, matmul, post (3D LUT, vignette / grain / CA, lens dirt, flare ghosts), splat LOD + GPU radix sort, GPU SVG
  paths, UI node SoA; PBR extension textures (clearcoat normal, sheen, specular, transmission, thickness, refraction,
  iridescence, anisotropy, dispersion), native BC7 / ASTC uploads, WebGPU native textures
- Video / HDR (carried L): FFmpeg Vulkan hwaccel, VideoToolbox -> Metal, WebCodecs import, P010 / BT.2020, HDR WebGPU

## 3. World and atmosphere
- Volumetric clouds (raymarched, weather map, lit by the physical sky); weather: rain / snow particles, wet surfaces
  and puddles, lightning + thunder (audio below)
- One environment field (wind, temperature, pressure, humidity per cell, slowly varying) used by the sky, fog,
  ballistics (Projectiles atmosphereAt), foliage sway, cloth and sound propagation
- Terrain system: heightfield streaming tiles, splat-mapped materials, holes; foliage / grass instancing (GPU
  scatter, wind, LOD); water (FFT / Gerstner ocean, rivers, refraction, shoreline foam, buoyancy in physics3d)

## 4. Audio: ray-traced audio like light transport (new)
- Frequency bands (e.g. 8 octave bands) per acoustic material: absorption, transmission, scattering
- Path-traced impulse responses (many bounces, stochastic) per listener, convolved (existing convolver); image
  sources kept for early reflections
- Transmission through materials at the material's speed of sound (steel ~5900, concrete ~3700 (longitudinal), wood ~3300, water
  ~1480 m/s): structure-borne paths arrive earlier/later than the air path, thickness low-passes
- Edge diffraction (UTD / BTM) around corners and openings; portals between rooms
- Air absorption (ISO 9613-1 by humidity / temperature), Doppler, refraction by temperature / wind gradients (from the
  environment field)
- Shockwaves: supersonic projectile crack (Mach cone N-wave from Projectiles flights, heard before the muzzle report),
  explosion blast (Friedlander pulse, overpressure vs distance, camera / physics impulse), thunder (from lightning
  channel geometry)
- GPU path (gfx RT) for many listeners / sources; budgets per frame; tests against analytic rooms (Sabine / Eyring)

## 5. Gameplay essentials (new)
- Navmesh generation (Recast-style voxelise -> regions -> polygons) + A* / funnel, dynamic obstacles, crowds (RVO)
- AI: behaviour trees + blackboard, utility AI option, perception (sight / hearing using the acoustics)
- Vehicle physics in physics3d (raycast wheels, suspension, tyre model, gears) - Turbo Racers' learnings
- Ragdolls (physics3d joints from the skeleton, blend to / from animation), hit reactions
- Camera rigs: spring arm with collision, framing / look-ahead, shake (trauma), cinematic rails
- Save games: versioned, schema migration, slots, cloud (Steam), autosave; settings menus with input rebinding UI
  and controller glyphs (ActionMap exists)
- Projectiles follow-ups: job-system parallel Step, fire-event replication, triangle-exact world hits
- Cutscene sequencer / timeline (tracks for transforms, animation, audio, camera, events)
- Physics at a fixed rate with render interpolation (carried)

## 6. Tools and convenience (new, from the user)
- Sprite-sheet cutter (grid and auto-detect islands, pivots, naming, animation clips) + texture atlas packer
- Material creator / viewer (preview sphere / mesh under the skies, all PBR slots, save glTF material / our format;
  node graph later)
- Skin weights: automatic weights (heat diffusion / geodesic voxel), weight painting in the editor, normalise / prune
- Tilemap editor (2D), particle editor, animation timeline / graph editor, asset browser with thumbnails, localisation
  editor, audio mixer UI
- Editor carried: local transforms relative to parent, real meshes in the 3D view

## 7. Platforms, content and shipping
- DLC / content packs: mounted packs with priorities over mods, entitlement checks (Steam DLC app ids, offline
  service), signed packs (ModSigning), saves that tolerate missing content, patches
- Packager / installers (.app, AppImage, Windows installer, web bundle with wasm-opt -Oz + brotli); streaming
  (textures, meshes, audio, level chunks) (carried)
- Crash reporting: minidumps (Windows), signal handler + backtrace (Linux / macOS), symbol upload, report on next start
- Mobile: Android (NativeActivity, Vulkan, AAudio, touch, lifecycle, APK/AAB) and iOS (UIKit view, Metal, touch,
  lifecycle) - after the essentials above
- Multi-window + Turbo Racers 2P split screen; macOS IME (NSTextInputClient) (carried)

## 8. Networking, wasm, media, web, CI (carried, see TODO sections C-E, J, M)
- Net: p2p relay-only loss to Mac residents, xtx IPv4 ping oddity, perf (Windows USO/URO, pacing), mesh relay
  spreading at 512, macro_relay on a CI runner, two-machine voice with real mics, camera QR scan, phone-call invite test
- wasm: segment batching, vectorised dense BufLoad, AoT disk cache, deterministic paths, lazy compile
- Media: WIC animation, audio format gaps
- Web: background-tab ticking, WebRTC voice, web fonts via canvas, SSE -> WebTransport -> WebRTC, save-as, OPFS caches
- CI / quality: MSVC build, coverage (imui, Environment GPU), chat-web hidden tab on xtx-linux, render-validate
  gfx vs gl mismatch, m5 benchmark method, CI gates (GPU gaps, uploads, programs per frame), split module/gfx tests,
  ASan for gfx/module tests, cache misses, periodic heavy runs, macOS/Windows power readings; frame arenas, SoA audit,
  Json latency; UI right-click menu, flex/grid content sizing

## 9. Characters and VR (carried O)
- Predictive walk cycle (report E ranking), body IK (fitted capsules, self collision, VRM), retarget in model_viewer,
  gaze filter from real CSVs, VR perf, OpenXR 1.1 foveation, avatar load stall; research VRChat-like communities

## 10. Research (new)
- Technique sweep of popular posts (X/Twitter threads, blogs, talk slides) for known techniques we can adopt cheaply -
  in the GLM brief; I add my own findings where the sandbox can reach the sources

## 11. Documentation pass, then later / user decisions (carried P, Q)
- Guide chapters since 21 Dec, header index, doc-comment lint, API site
- Decisions: NEDO cloth, .blend import, distributed baking, WarGames homage, visual novel, mascot NPC, ML module,
  voxel mode, hitboxes / scopes, CRT extras. User checks: DualSense / IME / HDR / dialogs / CRT look / M1-M16

# ACCEPTED full plan (24 Dec 17:01: TODO prune moved first, documentation pass moved near the end) - every open item, in order
A. TODO prune: remove done / superseded entries (emoji, docking, LAN discovery + invites, F2, render-validate gallery,
   xtx Chrome, stb_truetype notes, Part 1 leftovers) so TODO matches this plan
B. Deadlines first (Turbo Racers by 1 Jan, coursework Part 2 due Mon 4 Jan 23:59)
  1. Windows back on CI (xtx boots Windows): MSVC-relevant, JIT on Win64, 5 days of untested changes
  2. Turbo Racers on the current engine: bump the pinned engine (57eea51 -> HEAD), fix API breaks, commit the game's
     local changes, playtest; check the brief's demo rubric (hazards / projectiles / lives / game over / restart)
  3. Coursework deliverables: Visual Studio project generation + an MSVC compile, CMake regenerated (gen_cmake.py is
     stale), leak check (LSan) for the notes, physics Exit-event + mid-frame-destroy tests, the 2-4 page notes,
     the archive; personal-info rules as always
C. Networking: allocation-free receive -> HTTP client -> OS TLS -> wss:// -> relay-only loss to Mac residents ->
   invite QR codes -> sound invites (acoustic modem); then net perf (Poly1305 SIMD, Windows USO/URO, send pacing),
   mesh relay budgets, net_sim scaling, macro_relay idle wait + room auth
D. wasm: libmacro_wasm behind a core script-runtime interface; security (fuzz target, speculation masking, browser
   memory cap, host API review); interpreter superinstructions; on-disk compiled-code cache (true AoT)
E. Media codecs: animated GIF / WebP / APNG (own decoders), AVIF, UI image element that animates, audio format gaps
F. Demo app: Twitch chat viewer (7TV / BTTV / FFZ), web first
G. glTF: KHR_texture_basisu, EXT_texture_avif, spec-gloss, xmp; sample-asset coverage report in CI
H. USD (USDA -> USDC -> USDZ) and OBJ / FBX / PLY / STL
I. Steamworks module (identity, achievements, rich presence, overlay, lobbies + Steam networking transport, Workshop)
J. CI and code quality: GCC build job, gcov coverage job, tests where coverage is low, chat-web background tab,
   m5-air benchmark method, energy attribution for sub-ms ops, step-gap / uploads / device-wait CI gates, split
   Document.cpp and the big test files, gfx + module tests under ASan, cache-miss investigation
K. Renderer and GPU perf: depth as a lit-pass output (F3) + readable scene depth, F7 uniforms / F8 vertex loads,
   F4 native raster chains, F10 software tiling, narrower Vulkan barriers, frame recording without copies,
   compute BVH4 + ordered descent, skinned meshes in the RT BVH (refit), selective RT compacted list, AO bake fixes +
   lightmaps / probes, path tracer materials + denoiser, matmul shared-memory tuning, colour grading LUT /
   vignette / grain, lens flare, octahedral impostors, splat LOD / streaming / SPZ v4, GPU vector paths for SVG
L. Video and HDR: FFmpeg Vulkan hwaccel, VideoToolbox -> Metal, WebCodecs, 10-bit P010; HDR on WebGPU, SDR white
   level on Windows, Metal headroom on screen change, settings toggle
M. Web: keep ticking in background tabs, WebRTC voice (browser Opus + AEC), wasm size (wasm-opt, brotli), web fonts
   through canvas, browser transport order (SSE -> WebTransport -> WebRTC)
N. Engine features: multi-window, split-screen 2P in Turbo Racers, imui tables / colour picker / plots / profiler
   panel, UI context menu, macOS IME / dead keys, flex + grid intrinsic sizing, fixed-rate physics with
   interpolation, frame arenas + SoA audit, projectile system (AuthoritativeSim.md), editor: local-space child
   transforms (prefab overrides), real meshes in the 3D view
O. Characters / VR: report E ranking (predictive walk cycle...), Body IK capsules + self collision, retarget in
   model_viewer, gaze filter tuning from CSVs, VR perf (53 fps), round fovea / OpenXR 1.1 foveation
P. Documentation pass: guide chapters since 21 Dec, header reference index, doc-comment lint rule
Q. Later (needs a decision or the user): NEDO cloth, .blend import, distributed baking, WarGames homage, visual novel,
   mascot NPC, ML module work; user checks (macOS DualSense / IME, PSVR2 HDR, manual tests M1-M16, Firefox file://)


# Next plan (user 24 Dec 15:42) - this order; targeted tests while working, one full check at the end
1. Networking
   a. Allocation-free receive: NetEvent payloads as views into pooled buffers (a per-transport arena recycled each
      Poll), no std::vector / std::string per message; Mesh / Session / Replication read the views; a test that counts
      allocations across 10k messages (target 0 after warm-up)
   b. HTTP client (core interface IHttp: fetch-style GET / POST, headers, streaming body, timeouts, cancel), HTTP/1.1
      with keep-alive, chunked, gzip (IMediaCodecs::Decompress); redirects
   c. TLS through the OS: Windows SChannel, macOS Network.framework (or SecureTransport), Linux OpenSSL 3 loaded at
      run time (dlopen; absent -> https unavailable, reported); certificate checks on by default. Web: fetch()
   d. wss:// for WebSocketTransport on the same TLS layer
   e. Relay-only loss to Mac residents (CI): resident keepalive / rejoin, server counters
2. Media codecs
   a. Animated images: GIF all frames + timing; WebP (lossless + lossy, animated) in our own decoder so Linux and the
      web have it; APNG
   b. AVIF: still + animated (AV1 intra via dav1d or the OS; decide after measuring size); JPEG XL later
   c. An IAnimatedImage interface + a UI <img> that plays animations (shared frame cache, decode on the job system)
   d. Audio: Vorbis / FLAC / MP3 status check and gaps
3. Demo app: Twitch chat viewer (apps/chat_viewer): IRC over wss, 7TV / BTTV / FFZ emote sets over https,
   animated emotes inline in the retained UI, badges, colours, emoji; web build first, then native
4. glTF: KHR_texture_basisu (KTX2 path exists), EXT_texture_avif, KHR_materials_pbrSpecularGlossiness (legacy files),
   KHR_xmp_json_ld (metadata), draft KHR_gaussian_splatting / KHR_physics_rigid_bodies / KHR_interactivity when
   ratified; Khronos sample-asset coverage report in CI
5. USD and other formats: USDA (text) reader -> Model3D (meshes, xforms, UsdPreviewSurface, skinning later), USDC
   (crate binary) and USDZ (zip) next; OBJ+MTL, FBX (binary, geometry + skin), PLY meshes, STL
6. Steamworks: modules/steam implementing IOnlineService, SDK loaded at run time (never committed), achievements,
   stats, rich presence, overlay, lobbies / P2P over Steam networking as an INetTransport, Workshop for mods
   (ModManager install source)

# Engine plan (user 24 Dec 02:17) - this order; each item: targeted tests while working, one full check at the end
1. Renderer follow-ups
   a. Lit pass depth output (MRT, report F3): occlusion culling for views without a depth pre-pass (last frame's depth)
   b. Sky: multiple scattering (Hillaire 32x32 LUT); then the night sky - sun / moon ephemeris from date + place,
      moon phases + light, star catalogue (Yale BSC, public domain), Milky Way, eclipses (geometry + red umbra)
   c. Tensor ops: read the m5-air probe log; fix the MSL until it compiles; fp32 A/B decides the default
2. GPU perf/watt report F (docs/research/reports/2026-12-23-F-...): F2 matrix path double buffering, F4 native raster
   chains, F5 per-draw constants from the record, F6 subgroup ops, F7 uvec4 uniforms + vector stores, F8 float4 vertex
   loads, F9 copy kernel shape + driver copy op, F10 software backend tiling - each measured on CI
3. Item 7 rest: HDR display output [done 24 Dec: Vulkan scRGB / HDR10 + hdr metadata, Metal EDR, HDR tone-map peak; display.hdr setting (was MACRO_HDR=1); WebGPU extended canvas left]
4. Item 6: instanced + VAT draws in the RT BVH; selective RT (benefit map, blue-noise subset, compacted pixel list,
   temporal accumulation); bake tracer starting with 1-ray AO (then lightmaps / probes)
5. Item 5: hardware video - VUI colour matrix / range, GL GPU conversion, FFmpeg Vulkan hwaccel on our VkDevice,
   VideoToolbox CVPixelBuffer -> Metal, WebCodecs importExternalTexture
6. Item 4: procedural characters - grip selection, hugs, wire lean / bump / hand hold into ProceduralRig
7. Item 8: immediate-mode UI library (Dear ImGui-like) on the 2D renderer: windows, widgets, docking later
8. Split screen + multiple windows: IViewports (2D) + 3D views per region, per-camera culling, per-player action maps
   / gamepads / HUD canvases / mouse-to-view, Turbo Racers 2P demo; then multi-window (platform window list,
   swapchain per window on every backend, window-tagged input)
9. Networking: allocation-free Poll, recvmmsg / sendmmsg batching, pacing + BBR-lite, blob transfer (progress /
   hash / resume), hole punching, peer relay, rendezvous + relay server, rollback sessions; Steam + WebRTC later
10. Memory & testing: per-frame arenas in GfxScene3D::Record, JSON into an arena, Run+Wait latency, more subsystems in
    subsystem_stress (audio, UI, physics, assets, net, renderer), gfx / module tests under ASan
11. CI issues: p2p relay-only loss, xtx-linux browser tests (Chrome), xtx-win runner, render-validate parity
12. Path tracer (progressive, on the compute BVH / ray queries; denoiser later) - reference renders + bakes
13. SVG renderer (paths, fills / strokes, gradients; on the 2D renderer; feeds the UI + text work)
14. Impostors (octahedral billboards baked from meshes; forests / crowds at distance)
15. Post effects: vignette, film grain, chromatic aberration, lens dirt / flare, sharpen
15b. DECIDED 24 Dec (own runtime: wasm -> IR -> interp + JIT; C ABI + game-chosen profiles; mod manager) - IN PROGRESS. WASM runner for mods / scripts: AoT and / or JiT compilation of wasm, sandboxing +
    host API, mod manager (install, load order, sharing over the P2P blob transfer)
16. DECIDED 24 Dec (toolkit = HTML/CSS + C++ API; OpenType text; imui editor; scene format pending) - Retained-mode UI toolkit and everything around it: DOM driven from C++, the HTML/CSS renderer folded in, scrolling
    everywhere, full text renderer (shaping / kerning, UTF-8, emoji, bidi, hinting, subpixel), then the Godot-like
    editor (scene tree, inspector, asset browser, play mode)
Fixed dates still stand: Visual Studio check with the user (T3) before the game, Turbo Racers by 1 Jan, notes + final CI 3 Jan.

# Engine sprint to the game (user 23 Dec 02:03; promo: 2x usage until 3 Jan, ~50% of this week's quota used)
Finish more engine work before Turbo Racers. Order:
1. [done] Splat perf in CI: sort + raster per million splats, gl / gfx, SH degree 0-3 (xtx, M1, M5, llvmpipe).
2. [done] Networking leftovers (no outside services): UPnP / NAT-PMP / PCP, MTU probing, relay sleeps on the socket,
   Windows source-address replies (WSARecvMsg + IN6_PKTINFO), background browser tabs keep ticking, room limits.
3. [done] Scene depth as a readable output (export pass: linear depth, RGBA16F default; GLM perf audit section 5).
4. Predictive walk cycle (GLM report B), then the procedural-character items of report E.
5. Zero-copy / hardware video decode (docs/research/HardwareVideo.md).
6. Compute BVH4 + ordered descent + register short stack; selective RT (benefit map, blue-noise subset,
   compacted list, accumulation); then the bake tracer starting with 1-ray AO.
7. (user 23 Dec 19:02, "the order looks good") Renderer gaps, docs/research/rendering-features.md "Update 23 Dec":
   0 scene-referred HDR (linear RGBA16F, tone map as a post pass after fog / transparents / bloom - today ACES runs
   per fragment), then motion vectors -> TAA -> GTAO -> CSM -> spot/point shadows -> clustered lights [done] -> auto
   exposure / LUT [done] -> atmosphere [done] -> GPU culling [done: frustum, per instance]; SSR, DoF, motion blur after TAA [done 24 Dec]. HDR display output (scRGB / HDR10)
   once the tone map is a pass.
8. Immediate-mode UI library (Dear ImGui-like) on the 2D renderer: debug panels, tools, the editor's base.
Future (user): a game editor, simpler than Unity, closer to Godot (scene tree, inspector, asset browser, play mode).
GLM brief 23 Dec: docs/research/briefs/2026-12-23-glm-gfx-optimisation.md (gfx performance per watt).
Later: WebRTC voice, Steam backend (outside libraries / accounts). Fixed dates: Visual Studio check with the user
(T3) before the game; Turbo Racers by 1 Jan at the latest; notes + final CI 3 Jan.

# Sprint plan (15 Dec 2026) - token budget: ~49% of this week + next week

## Working rules (token efficiency)
- CI is the test bench. Push, then read one grep of ci_report. Never read whole files or images. Batch edits with python.
- Outsource to GLM: research reports and isolated, well-specified components. I write the spec; GLM returns code or a
  report; I review the diff.
- Borrow from open source for design only (Godot XR, tinybvh, Cathode-Retro, ...). Copy code only under licences the
  user has approved.
- One HISTORY line per finished step. TODO items are closed as they finish.

## Order: bottom-up (each layer is tested on CI before the next starts)
L0 core/platform
  - UTF-8 on Windows: finish the remaining sites + Utf8Args in every main.
  - Multi-ISA dispatch (17).
  - GPU capability table (8): probe at start, lower ops per capability.
  - Software renderer tiles/threads (4, 8).
L1 gfx
  - R-8: branches, dynamic loops.
  - R-7C: buffer reads in raster programs, GPU-driven indirect draws.
  - Compressed textures (KTX2/BC/ASTC).
  - WebGPU: native textures.
  - AA: SMAA/TAA.
  - Particles (GPU).
  - Froxel fog.
  - Crowds: VAT + instancing.
  - BVH ray tracing (tinybvh-style).
  - Lightmaps/probes.
  - CRT signal stage.
L2 media
  - Linux decoders (webp/avif/jxl/opus/aac): licence question Q2.
  - Windows Media Foundation.
  - Web codecs.
  - Hardware video decode to GPU (12).
L3 modules
  - physics3d game-feel layer: DONE 16 Dec (CharacterController3D).
  - Networking: DONE 16 Dec (ENet, client-server, rollback P2P, NetModule, --server/--connect, headless dedicated).
  - XR: DONE 16 Dec (docs/design/XrAudit.md).
  - UI CSS coverage: DONE 16 Dec (all but offscreen-pass effects, rotate, inline formatting: float/vertical-align/writing-mode, resize, small-caps).
  - Audio leftovers.
  - Scene manager / streaming / LOD.
  - Mods (WASM).
  - Asset import (.usd / .blend).
L4 tools
  - Packager / installers.
  - API docs site.
  - Profiler / tools UI overlay.
  - TAS record mode.
DECISIONS (user, 15 Dec 18:20)
- Licences: permissive ones (MIT, BSD, zlib, Apache-2.0, public domain) are fine, with notices in THIRD_PARTY.
  Forbidden: anything restricting commercial use or copyleft (GPL/LGPL, non-commercial, fdk-aac style).
- GLM: research reports + review/audit passes only (not code).
- Sprint = engine systems the wishlist experiences need: hair / cloth / liquid sims (XPBD, SPH/FLIP), particles,
  ray tracing, crowds, scripting/dialogue runtime, etc. Plus ALL missing glTF features (Draco, meshopt, KTX2/BasisU,
  sheen/clearcoat/transmission/... real shading, points/lines, the rest of the coverage failures).
- XR work follows docs/research/OpenXR-and-XPBD.md (Godot flow, pitfall list 1.8); XPBD hair/cloth per part 2.
- AFTER Turbo Racers (which comes last in this sprint, for 4 Jan): the experiences (WarGames, visual novel, mascot,
  character creator); Steamworks > Mods > Lightmap baking > Voxel (interfaces + design notes now, build after);
  USD import via TinyUSDZ.

L5 games
  - Turbo Racers polish (coursework 4 Jan): LAST in the sprint, from about 1 Jan at the latest.
USER TEST SESSIONS (user 15 Dec 18:47): before Turbo Racers, and woven in, not saved for the end
  - T1 after L1+L2: visual checks across backends (gfx vs GL, glTF samples, AA/particles/fog), media playback.
  - T2 after L3: XR on the headset, audio (subjective: HRTF, reverb, music streams), input devices, UI.
  - T3 after L4: Windows/VS build, packaged installers, tools overlay.
  Each session gives a bug list -> fix round -> re-check, THEN Turbo Racers.
L6 with the user (inside T1-T3)
  - VR headset, Windows/VS build, macOS dialogs, DualSense, CRT look, visual checks, power readings.

## Review passes (after L3)
- Security: every loader is fuzzed.
- Logic: every module against its contract.
- Performance: profile per backend.

## Decisions 15 Dec 23:40
- Linux video: the system FFmpeg (libavformat / libavcodec) loaded with dlopen at run time. User approved: not shipped or
  linked, and a missing library disables video. Mac uses VideoToolbox, Windows Media Foundation, web WebCodecs.
- GLM: research brief on zero-copy hardware video (prompt sent to the user 23:40). Save the reply to docs/research/HardwareVideo.md.
