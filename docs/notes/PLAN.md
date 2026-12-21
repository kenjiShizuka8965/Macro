<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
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
