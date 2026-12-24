<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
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
