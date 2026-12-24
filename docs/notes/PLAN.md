<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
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
3. Item 7 rest: HDR display output [done 24 Dec: Vulkan scRGB / HDR10 + hdr metadata, Metal EDR, HDR tone-map peak; MACRO_HDR=1; WebGPU extended canvas left]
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
