<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
# TODO - rebuilt 24 Dec 2026 17:40 to match PLAN.md "ACCEPTED full plan" (same letters A-Q)
# The old file (1217 lines, done items, superseded roadmaps, dated user notes) is in TODO_ARCHIVE_2026-12-24.md
# (local) and in git history (docs/notes/TODO.md before e79325b+1). Done work goes to HISTORY, not here.

## Answered 25 Dec 13:34 - status
1. AI: INavigation with GridNavigation + NavMeshNavigation (Recast/Detour vendored 25 Dec) - done.
2. No native mods. Mod headers per capability + C++ SDK parts, set from build.zig (-Dmod-caps / -Dmod-sdk-parts) - done.
3. macro_pack keygen/build/verify/header - done (key file gitignored; header holds public + encryption key only).
4. Steam DLC as an Entitlements service - done; needs your Steam session (MANUAL_TESTS).
5. Mud on Turbo Racers grass - done. Open: a separate 3D demo app for vehicles/ropes/aero/snow.
6. Colour-vision filter (3D renderer, gfx backend) + settings - done. Open: 2D/UI overlays, GL/software renderers.

## New 26 Dec 00:43 (user)
- [ ] FTLC compiler (github.com/rysana-os/ftlc, MIT, all source in the repo, no vendored deps): read the source, build
      it from source (docs/build.md) in its own directory, then try the engine with it - build time, binary size,
      ops / perf numbers vs zig's clang; note C++20 coverage, wasm and Windows output, flags. Vendor claims unverified.
- [ ] Neural path tracing experiment (radiance caching family, ~10K-param MLP learned online per scene or baked):
      gfx MLP training kernels (forward / backward / Adam, fused in workgroup memory) with a function-fitting test,
      then a neural radiance cache in the lab3d gallery vs the current RT; after voxel radiance sweeping.

- [ ] GLM native-API report (docs/research/reports/2026-12-26-glm-native-api-features.md) top ten, in its order:
      1 dependency-based barriers DONE on Vulkan 26 Dec (+ step reordering by level DONE; todo: Metal/WebGPU equivalents; watch TestFluid splash outliers on CI); 2 MTLBinaryArchive: in, but serialize fails in the apps on CI Macs ("Failed to generate machO") -> archive dropped; find which pipelines; build-time binaries not done
      (150-542 ms first-use hitches on the Macs); 3 load-time warm-up DONE 26 Dec (compute; check xtx-win first-use ms); GPL + pipeline_binary not done
      (663-705 ms on xtx-win); 4 memory budget/priority/pageable DONE 26 Dec; 5 raster chains in native images to present;
      6 OIT per-pixel lists DONE (2026-12-26; lab3d key 5 knot demo done); Metal OIT imageblocks + raster order groups; 7 interlock OIT DONE 26 Dec (Vulkan + Metal ROG; local_read resolve not done) (interlock IS exposed on both
      xtx drivers); 8 WebGPU subgroups DONE 26 Dec (timestamps were in; f16 waits for a user); 9 async compute; 10 BC7 DONE 26 Dec on Vulkan + KTX2 (todo: Metal ASTC/BC7, WebGPU bc, encode PNG at pack time).
      Also: refresh GpuInterface.md (lags the code), timeline semaphores, VRS opt-in, MetalFX.
- Leftovers status 26 Dec 07:50: OIT demo DONE (lab3d key 5), Windows build + wine DONE, xtx-win checked (fuzz fixed,
  BC7 crash fixed; Listen port flake + chat-web remain), 10k-light timing DONE (1.4-4.4 ms GPU), ray effects: jitter
  tried and dropped (scheme anisotropy: try diamond difference or S8), GPU light injection: open.
- ORDER (user, 26 Dec 03:45): GLM top ten -> five leftovers (lab3d OIT demo, Windows cross build, xtx-win check,
  10k-light CI timing, sweep ray effects / GPU injection) -> glim read -> own path tracer + lightmap baker with glim's
  ideas -> neural renderer. Decisions: neural renderer = per-pixel G-buffer features (depth, normals, albedo, light
  directions, shadows...) -> colour, PRETRAINED per scene against our path tracer then fine-tuned live; UV2 unwrap =
  OUR OWN (charts + packing, no xatlas); hardware-only GLM features ON behind capability checks + fallbacks, verified
  on CI machines.
- [x] glim read 26 Dec (MIT): docs/research/reports/2026-12-26-glim-notes.md
- [ ] Lightmap baker: unwrapper, texel finding (Morton), direct + lighting-cache bounces, dilation, drawing (Vertex3D
      lightmapUv, Material3D::lightmapTexture) DONE 26 Dec. Denoise + leak fix + lab3d key 6 room DONE. Next: textured albedo (meta pass), Sobol-Burley sampling, seam stitch,
      block fill, BC6H, directional (dominant direction / L1 SH) lightmaps, emissive surfaces, bitmap packing.

## A. TODO prune - done 24 Dec 17:40 (this file)

## B. Deadlines (Turbo Racers by 1 Jan; coursework Part 2 due Mon 4 Jan 2027 23:59)
- [ ] xtx-win: TAS + layout dumps green since e79325b. Left: gfx dtypes on Vulkan / AMD Windows driver: f16 and
      fp8e5m2 encode of NaN wrong in the 4-wide store path only (scalar path right; RADV fine). Message now prints the
      4-wide value; likely NaN not preserved by the driver (Vulkan only guarantees it with float-controls
      shaderSignedZeroInfNanPreserveFloat32) -> skip NaN probes for 4-wide unless the device reports it, or encode NaN
      from the bits only. Also build: AccessDenied replacing net_probe.exe (a running net_probe holds it). p2p on xtx-win: user has not put the p2p key there yet (expected red).
- [ ] wasm JIT on Win64: the ABI path has never run on Windows - check the wasm job on xtx-win
- [x] Turbo Racers on engine 0a420ab, local work committed (993379a). [ ] User: fresh clone + zig build (checks the
      GitHub fetch, which the sandbox proxy can't do); playtest; does the game repo get a remote?
- [ ] Turbo Racers demo rubric: hazards / projectiles / lives / game over / restart; game feel (reverse after a short
      stop, acceleration / engine braking, animated front tyres); health pickups; knocked-out cars in results;
      start-up hitch (build the track before the first frame)
- [x] CMake generator fixed + regenerated (full clang build, core tests pass); physics Exit / destroy-mid-frame tests
      already exist (TestCollisionExitAndDestruction); valgrind: 600 headless game frames, 0 errors, all freed (24 Dec);
      VS generator lists every source (225 files, none missing); notes updated (vendor list, CMake, --fork)
- [ ] Coursework left: MSVC compile of the VS projects (needs Windows: user or xtx-win), final notes read-through,
      archive (MacroEngine/ + TurboRacers/ side by side, no PII files except the notes PDF the user submits)
- [ ] Optional for the game: 'R' gear on the HUD, macOS .app bundle with icon, PPO tuning, arcade RL driver

## C. Networking
- [x] Allocation-free receive (NetPayload views, subsystem_stress net = 0 allocations). [x] Mesh received messages in an arena (25 Dec)
- [x] HTTP client (HttpClient: keep-alive, chunked, redirects, timeouts, cancel, streaming, decompressor hook).
      [x] async DNS (HttpClient + WebSocket client). [x] PeerTransport::Connect by name (background lookup), HttpClient::UseCodecs (25 Dec). [x] browser fetch backend (net_web_tests in the CI web job)
- [x] TLS through the OS (OpenSSL 3 dlopen / Secure Transport / SChannel) + https + wss:// client.
      [ ] SChannel never run (xtx-win off): check the http test there; macOS: Network.framework instead of the
      deprecated Secure Transport (TLS 1.3); TLS server sessions only on OpenSSL; online check (real CAs) in CI
- [ ] p2p relay-only loss towards Mac residents (intermittent, CI): resident keepalive / rejoin on silence, per-member
      server counters; also the xtx relay-only 74-100% loss - check the relay host
- [ ] CI p2p oddity: m5-air -> xtx-linux IPv4 45% ping loss while the 8 MB transfer is fine
- [x] Invite QR code (core QrCode, <img src="qr:...">, voice_chat). [ ] scan with a camera (no camera API yet)
- [x] Invite by sound (audio::AcousticModem; voice_chat Invite sound / Hear invite). [ ] user: real phone-call
      test; faster mode (32-FSK or OFDM) if 6-8 s feels long; WAV export button
- [ ] Perf: (Poly1305 radix-2^44 tried 24 Dec: 0.78 vs 0.80 ms/MB AEAD on the sandbox Xeon - not worth the code; retry only with a SIMD multi-block Poly1305 if CI shows crypto hot), Windows USO/URO + WSASendMsg batching, send pacing (token bucket)
- [ ] Mesh: relay spreading (re-measured 25 Dec, broadband p2p 64/128/256: max relay 323/258 kbps, net_sim wall 3.3/7.1/13.0 s for 3 s - linear now; 512 and the 441-route case not re-run)
- [ ] macro_relay: [x] room limits, room keys, access token (--token-file), --max-rooms, --relay-kbps (25 Dec). [ ] run it on a CI
      runner and have the others join; ThinkPad runner into netsim machines once it reports
- [x] UPnP / NAT-PMP / PCP port mapping (PortMapping), IPv6 (dual-stack sockets)
- [x] RollbackSession driven by NetModule (UseRollback, 25 Dec)
- [ ] Two-machine voice test over the CI relay with real microphones. [x] per-person volume / mute, push-to-talk (V), mic / output pickers (25 Dec)

## D. wasm
- [x] libmacro_wasm (lib/wasm) + modules/mods; IModSystem in core is the seam for another runtime
- [x] Security: fuzz target, Spectre v1 masking (JITs + interpreter), browser caps (CapResources), host API review
- [ ] Interpreter: [x] superinstructions (and+load, load+add, add+add, add/sub+br_if; 25 Dec: countdown 2.64 -> 2.14 ns, loads 5.5 -> 4.6 ns). [ ] segment batching; vectorised dense BufLoad
- [ ] Disk cache of compiled code (true AoT); deterministic code paths without fast-math (ReleaseFast = -Ofast)
- [x] CompileOptions::speculationSafe. [ ] lazy compile (compile functions on first call)

## E. Media codecs
- [x] Animated GIF (stb) / APNG (own) / WebP (libwebpdemux, ImageIO); UI <img> animates.
      [x] animated AVIF (libavif), async animation decode (25 Dec). [x] browser decode (ImageDecoder) for WebP / AVIF, media_web_tests (25 Dec). [ ] WIC (Windows) animation; audio format gaps

## F. Demo app
- [ ] Twitch chat viewer (7TV / BTTV / FFZ emotes), web first: retained UI, media parsing, HTTP/wss. [x] web build (twitch_chat.html?channel=, 25 Dec; not yet seen against real Twitch from a browser)

## G. glTF
- [x] EXT_texture_avif + preferred/fallback image choice (decode only what is used), KHR_xmp_json_ld (2026-12-24)
- [x] KHR_texture_basisu, spec-gloss -> metal-rough (texel conversion), PBR extension textures (22:00 24 Dec)
- [ ] PBR extension textures (clearcoat normal, sheen / specular / transmission / thickness maps), refraction + tint,
      iridescence, anisotropy, dispersion; native BC7/ASTC uploads; WebGPU native textures

## G2. Shapes and sky (user 21:57)
- [x] Procedural shape library (core/render/Shapes.hpp, 24 Dec)
- [x] Skybox manager + image-based lighting (SkyManager, gfx renderer, 24 Dec)
- [x] IBL on the GL renderer (sky background, SH irradiance, prefiltered reflections, crossfade; 25 Dec). [x] EXR everywhere (tinyexr, 25 Dec)

## H. USD and others
- [x] OBJ (+MTL) / PLY / STL importers (core MeshFormats, 2026-12-24)
- [x] USDA + USDZ import (core/Usd, 2026-12-24)
- [x] USDC crate reader, FBX import via ufbx (24 Dec)
- [x] USD composition, UsdSkel, UsdLux, cameras, implicit shapes, transform animation (24 Dec)
- [x] USD inherits / specializes, blend shapes, PointInstancer (24 Dec)

## I. Steamworks
- [x] steam module (runtime-loaded flat API, no SDK needed to build; 24 Dec) - signed-in checks in MANUAL_TESTS. Was: identity /
      friends / avatars, achievements, rich presence, overlay, lobbies, Networking Sockets transport, Workshop as a
      mod source

## J. CI and code quality
- [x] GCC build job (gcc_build.py, full runs). [ ] MSVC build (needs Windows); gcov line-coverage job
- [ ] Tests where coverage is low: imui (61%), Environment GPU paths (Bindings, OpenType CFF, MSDF, Shaping Arabic/Hebrew goldens done 25 Dec)
- [ ] chat-web hidden-tab test on xtx-linux; xtx-linux needs Chrome + websocket-client (user's machine)
- [ ] render-validate on xtx-linux: standing gallery gfx vs gl mismatch (mean 14.6/255)
- [ ] m5-air benchmark method (median-of-N after cool-down, or energy); energy attribution wrong for sub-ms ops
- [ ] CI gates: GPU step gaps, uploads MB/frame, programs built per frame, device waits; LRU for m_litPrograms
- [ ] Split module_tests.cpp, gfx_tests.cpp ([x] Document.cpp into six parts, 25 Dec)
- [ ] gfx tests under ASan (time / subset); module tests under ASan (Vulkan / GL loader suppressions); stress: audio
      voices, UI documents
- [ ] Cache misses ~30% in CI counters: which jobs, L1 vs LLC
- [ ] Periodic heavy runs on all machines; GLM leftovers (ui_demo GL screenshot, slow software gallery)
- [ ] macOS CPU power: IOReport mJ channels read 0 on the M5; power on Windows AMD/Intel (ADLX / IGCL)

## K. Renderer and GPU perf
- [ ] F3 scene depth as a lit-pass output + readable depth per 3D view (SSAO, DoF, soft particles, outlines)
- [ ] F7 uniforms as one uvec4 load, F8 float4 instance / attribute loads; range analysis drops more checks
- [ ] F4 raster chain in one native image; narrower Vulkan barriers; frame recording with spans (no copies)
- [ ] F10 software backend tiling through L2, swizzled textures
- [ ] Compute BVH4 + ordered descent + short stack; skinned / instanced / VAT meshes in the RT BVH (refit);
      selective RT (compacted pixel list); RT benchmark ops (incoherent rays, 1M triangles)
- [ ] AO bake fix (vertex on an occluder face reads open); AO into ambient only; lightmaps, probes, GI bake
- [ ] Path tracer: specular / metal / emissive, textures, denoiser
- [ ] matmul: bigger shared memory (KC32 / double buffering); subgroups cap; fp16 storage; workgroup-size knob + BEAM
- [ ] Post: colour grading (3D LUT), vignette / grain / chromatic aberration; lens dirt + flare ghosts
- [ ] Octahedral impostors for far LODs; splat LOD (octree) + streaming, GPU radix sort on all gfx backends
- [ ] GPU path rendering for SVG (fills / strokes / dashes / clip paths)
- [ ] UI Node hot/cold split (SoA), cached wrapped lines

## L. Video and HDR
- [ ] FFmpeg Vulkan hwaccel on our VkDevice; VideoToolbox -> Metal; WebCodecs importExternalTexture; P010 / BT.2020;
      VUI colour matrix / range from the bitstream; FFmpeg on Windows / macOS (dlopen, off by default)
- [ ] HDR on WebGPU (rgba16float + extended); Windows SDR white level; Metal headroom on screen change; settings toggle

## M. Web
- [ ] Keep ticking in background tabs; WebRTC voice (browser Opus + AEC); wasm size (wasm-opt -Oz, brotli)
- [ ] Web fonts: rasterise missing glyphs with the browser canvas; transports SSE -> WebTransport -> WebRTC
- [ ] Optional: "Save as..." via showSaveFilePicker; OPFS caches

## N. Engine features
- [ ] Multi-window (window list, swapchain per window, window-tagged input); Turbo Racers 2P split screen
- [ ] imui: [x] tables, colour edit / picker, line / bar plots, keyboard navigation (25 Dec). [x] profiler panel (imui::ProfilerPanel; lab3d F4 > Profiler)
- [ ] UI: right-click menu on text fields; flex / grid content-based sizing; Ladybird as a CSS reference
- [ ] macOS dead keys / IME via NSTextInputClient
- [ ] Physics at a fixed rate with render interpolation
- [ ] Frame arenas (GfxScene3D::Record vectors); SoA audit of hot loops; Json Run+Wait latency
- [x] Projectile system (core Projectiles.hpp, 25 Dec): G1/G7 drag, moist-air density, wind, sub-tick spawns, swept hits on heightfield / BVH boxes / capsules, lag-compensated hitbox history; 229 ns per shot-step (7,500 shots at 240 Hz = 0.4 core). [ ] job-system parallel Step, fire-event replication, triangle-exact world hits
- [ ] Editor: local transforms relative to the parent (drops the always-on prefab override), real meshes in the 3D view
- [ ] Streaming (textures, meshes, audio, level chunks); packager / installers (.app, AppImage, Windows, web bundle)

## O. Characters and VR
- [ ] Report E ranking: 1 predictive walk cycle (spring trajectory, whiskers at footfall) ...
- [ ] Body IK: capsules fitted to the skin, arm-arm self collision, VRM avatars
- [ ] Retarget in model_viewer; finger curl check
- [ ] Gaze filter tuned from real CSVs; VR perf (~53 fps, render: execute 12-17 ms); round fovea, OpenXR 1.1
      foveated view config; GL foveation; avatar load stall
- [ ] Research VRChat-like communities (avatars, VRM, Resonite ...)

## P. Documentation pass
- [ ] Guide chapters since 21 Dec (text / bidi / emoji, mods + mod_tool, editor + 3D view, scenes / prefabs, docking,
      wasm runtime + browser bridge, lint rules); header reference index; doc-comment lint rule; API docs site later

## Q. Later / needs the user
- [ ] Decisions: NEDO cloth, .blend import, distributed baking, WarGames homage, visual novel, mascot NPC, ML module,
      voxel mode, hitboxes / scopes, CRT signal stage extras (composite bleed, interlace, phosphor shapes)
- [ ] User checks: macOS DualSense + clean quit, macOS IME, HDR on PSVR2 / real HDR display, file dialogs on real
      machines, CRT look, manual tests M1-M16 (25 Dec: VR, Starlink WAN), Firefox file:// message
- [ ] User: p2p key (~/.macro-ci/p2p-shared.key) on xtx-win

- FTLC: link blocked by its bug (ufbx.c + std::function<void(const void*)>; repro in ftlc-build/repro) - report
  upstream (user decides: rysana.com/ftlc/issues), retry with a newer FTLC, then time a full engine build + run tests.

- [ ] macmini coverage: model_viewer aborts (exit -6) on glTF NodePerformanceTest (job new since ed80e378).

- [later, after neural renderer] Neural texture compression decoded at load (Synth-6K / NTC style: 2 latent grids + 2x64 MLP -> GPU BC7). Notes: docs/research/reports/2026-12-26-synth6k-notes.md. Also: pack material channels into 2 BC7 textures.
- [done 26 Dec] Baker: textured albedo for bounces (meta pass).
- Neural renderer next: GPU training (live fine-tune: backward pass kernels + Adam in storage), hash-grid encoding
  (multi-resolution, much better than frequency), unclipped path HDR readback for targets, view-dependent/specular
  inputs, integrate into GfxScene3D (View3D setting), lab3d demo key, Vulkan/Metal run of NeuralShade in a test.
- Neural: mixed precision (bf16 where supported - no loss scaling; fp16 + loss scaling elsewhere; fp32 master + moments),
  fp16 inference; live fine-tune per frame; specular-chain queries; hash-grid encoding.
- Path tracer: dielectric (glass) BSDF with refraction + Fresnel; caustics (light tracing / photons); Bistro test scene
  (CC-BY, ORCA; not committed; BVH > 150k tris, > 8 textures).
- CS2-style volumetric smoke: voxel flood fill from the grenade (budgeted BFS blocked by geometry), ray-marched noise
  volume, holes carved by bullets/HE.
- Feature parity review against Cycles (Apache 2.0: ideas + code can be read) / EEVEE (GPL: ideas only).
- vsync / lowLatency live (swapchain recreate); render-device soft restart for device-level switches.
- gfx compiler: same-name f.Storage in one frame must be one resource (dedupe by name in FrameBuilder::Storage, or
  order nodes sharing a persistent name); debug assert when Storage data changes before EndFrame. (PLAN NEXT 1)
- GLM briefs sent 26 Dec 16:10 (path tracer parity, neural rendering, volumetric smoke, gfx API footguns): fold in
  the replies when they land (save to docs/research/reports/).
- Neural: unclipped HDR training target (path accumulation, not the tone-mapped view).
