# Brief for GLM: game-engine gap audit + technique research (25 Dec 2026)

## What we want

A read-only review of MacroEngine (github.com/kenjiShizuka8965/Macro, branch `main`) answering one question: **what
does a team shipping a small-to-mid 2D/3D game (PC, web, Mac; later mobile and VR) need from an engine that MacroEngine
does not have yet, or has only in a weak form?** Rank the answers by how much they block a real game.

Your 14 Dec audit (`docs/audit/2026-12-14-glm-audit.md`) found real bugs; this one is about **missing features and
weak spots**, not line-level bugs. You can still report bugs you trip over, in a separate short section.

No code changes. Every claim about MacroEngine cites a file (and a line where it matters), so we can check it.

## How the engine is laid out (so you don't need to rediscover it)

- `core/` - interfaces and engine-neutral code: maths, ECS, assets, files, UI (immediate-mode `ui/Imui`, retained HTML/CSS
  in `modules/ui`), text (OpenType, shaping, bidi, MSDF), audio DSP and ray-traced acoustics (`audio/Acoustics.hpp`),
  animation (pose, graphs, IK, locomotion, retargeting), importers (glTF, USD, FBX, OBJ/PLY/STL), skies / IBL
  (`render/Environment.hpp`), procedural shapes, ballistics (`Projectiles.hpp`), profiler, TAS / replays.
- `lib/gfx` - our own GPU layer (Vulkan, Metal, WebGPU, software): kernels written in C++ expressions, ray tracing,
  path tracer (reference only), matmul.
- `lib/wasm` - WebAssembly runtime (interpreter + x64 / arm64 JITs) for mods.
- `modules/` - audio, input, media (codecs, video), models, mods, net (our UDP transport, mesh P2P, rollback, relay,
  HTTP, WebSocket), physics (2D Box2D) / physics3d (Box3D), platform (windows), render (gfx renderer + GL/WebGL), spatial
  audio, steam, ui, vr (OpenXR).
- `apps/` - editor, lab3d (renderer showcase), model_viewer, voice_chat, twitch_chat, tools (relay, net_sim, mod_tool...).
- `TODO` and plans: `docs/notes/TODO.md`, `docs/notes/PLAN.md` (PLAN v2 at the top is the current list - do not just
  repeat it back; tell us what it is missing or ranks wrong).

## What we already know is missing (confirm or correct, then go beyond)

Navmesh + pathfinding; AI (behaviour trees / state machines / utility AI); vehicle physics in the engine; ragdolls;
crash reports / minidumps; temporal upscaling (TAAU / FSR-style) and a real-time denoiser; parallax occlusion
mapping; reflection / light probes and a GI bake; foliage / grass instancing; water; a versioned save-game system;
level streaming and a packager / installers; mobile (Android / iOS) platforms; tilemaps; sprite-sheet cutting / atlas
packing; a material editor / viewer; skin-weight painting / automatic weights; DLC / content packs; camera rigs
(spring arm, framing, shake); occlusion culling (Hi-Z / GPU); a cutscene sequencer.

## Questions

1. **Gap list.** Compare against what Godot 4, Unity 6 and Unreal 5 give a small team out of the box (runtime +
   editor + pipeline). For each gap: what it is, why a game needs it, what MacroEngine has today (file refs), size
   (S / M / L), and the dependency order (what must exist first).
2. **Weak spots.** Features we have that are below "usable in a shipped game" (e.g. the path tracer is diffuse-only;
   the AO bake has a known bug; the editor is basic). Say what "good enough" would be.
3. **Tools and convenience.** The day-to-day tools that save artists and designers time: sprite-sheet cutter, texture
   packer, material editor, skin weights, particle editor, animation timeline, tilemap editor, asset browser with
   thumbnails, localisation editor, audio mixer UI, input-rebinding UI, settings menus, controller glyphs. Which ones
   matter most for a first shipped game?
4. **Ray-traced audio, done properly.** Today: occlusion with per-material transmission, Eyring RT60, first-order
   image-source reflections. We want it to behave like light transport: frequency bands per material (absorption,
   transmission, scattering), path-traced impulse responses (many bounces), edge diffraction (UTD / BTM), **sound
   travelling through materials at their own speed** (steel ~5900 m/s, concrete ~3400, wood ~3300, water ~1480, air
   ~343: so a knock through a wall arrives earlier or later than the airborne path, and thick walls low-pass),
   Doppler, air absorption by humidity / temperature (ISO 9613-1), sound bending with temperature / wind gradients,
   **shockwaves**: the supersonic crack of a bullet (Mach cone, N-wave) arriving before the muzzle report (it should
   use `core/Projectiles.hpp` flights), explosion blast waves (Friedlander pulse, overpressure falling with distance),
   thunder. Recommend the techniques (papers, open implementations such as Steam Audio, Resonance, GSound), their cost
   per listener on a CPU and a GPU, and what to build first.
5. **Atmosphere.** Today: physical sky (Rayleigh / Mie), aerial perspective, sun, moon, stars, eclipses, volumetric
   height fog. What would "a better atmospheric simulation" take: volumetric clouds (Schneider / Hillaire), weather
   (fronts, rain, snow, wet surfaces, puddles), a shared wind / temperature / pressure field that also drives
   ballistics, foliage and sound propagation, time-of-day lighting probes?
6. **DLC and content.** How should DLC / expansions / content packs work across Steam (DLC app ids), itch, web and
   our mod system (`modules/mods`, signed mod files): mounting, priorities, entitlement checks, patching, saves that
   reference missing content.
7. **Mobile and other platforms.** What does Android / iOS support take for this engine (windowing, input, audio,
   Vulkan / Metal already exist; packaging, lifecycle, touch UI)?
8. **Rendering essentials we lack.** 2D lighting (none today) and 2D GI with radiance cascades (Sannikov 2023):
   what implementations exist, pitfalls (ringing, cascade merge artefacts, bilinear fix), cost at 1080p. Upscaling, denoising, POM, probes, GI, occlusion culling, virtual textures,
   streaming, LOD generation, cascaded / virtual shadow maps, SSR / RT reflections quality: rank by value per effort
   for a performance-per-watt focused engine.

## Technique research (part two)

Search for **widely shared posts that explain known rendering / audio / gameplay techniques**, especially on X/Twitter
(graphics programmers and tech artists often post threads, GIFs and short breakdowns: e.g. accounts of people at
Activision, Epic, Ubisoft, independent shader artists), plus blog posts and talk slides they link to (GDC, SIGGRAPH,
Digital Foundry breakdowns, Inigo Quilez, Alex Tardif, Bart Wronski, Jasper Flick / Catlike Coding, Ben Golus,
Sebastian Lague, Acerola, the "Advances in Real-Time Rendering" course). Collect techniques we could adopt cheaply:
for each, a one-line summary, the source link, how it maps onto MacroEngine (where it would go), and cost. Group them:
rendering, lighting / GI, post / upscaling, terrain / foliage / water, animation, audio, UI / UX, tooling. We want
breadth here: 50+ entries is fine. Mark anything that is folklore rather than measured.

## What to hand back

One Markdown file, `docs/audit/2026-12-25-glm-gap-audit.md`:

1. Summary (one page): the top 15 gaps, in the order you would build them.
2. Gap table: area | gap | why it matters | what exists (file refs) | size | depends on.
3. Weak spots (answers to question 2).
4. Sections for questions 3-8.
5. Technique research list.
6. Bugs noticed on the way (file:line, one line each).

Keep claims checkable. Where you are unsure whether something exists in the code, say "not found (searched: ...)".
