<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
## NOW (user 23 Dec 02:03): the engine sprint order in PLAN.md (top section)
- [x] 1 splat perf in CI  - [x] 2 networking leftovers  - [x] 3 scene depth  - [x] 4 walk cycle (spring, planner + cache,
  plan in FootPlacement, foot lock + steer, inertialized transitions)
- [~] report E: done 3-4 (avatar params / snapshots / jitter buffer / OSC - game-side hookup to BodyIk + ChatRoom later),
  5 contacts, 6 lip sync, 7 spring bones (cones, grab), 8 state params, 9-10 first pieces (lean, bump, hand hold -
  wired into ProceduralRig 24 Dec through IPoseLayer (ProceduralRig::layers); HoldHands; Hug; SelectGrip - core tests).
  Left: a two-character demo scene (hug / hand hold) to look at; hug arm paths vs the partner's body (no collision yet).
- [~] 5 zero-copy video (NV12 + named hw decoders done)  - [~] 6 compute BVH4 (done) + selective RT + AO bake
- Follow-ups from the 23 Dec visual pass (HISTORY 05:20-09:35):
  - CI: confirm after the cache epoch (m5-air at bacc970: TAS -6 and fox exit 250 gone), xtx catching up (render-
    validate --parity, splat "loaded" line, web job with the new UI); p2p relay-only 100% loss on xtx (diagnostics
    now printed; not reproducible here)
  - web voice chat on swiftshader: presenting WebGPU canvases fails here (shared image), WebGL fine
  - layout: div::before "x" overlaps the text of a fixed-height flex item (interaction2 #list); vertical-rl block
    placed at the right edge (coverage text page); quirks-mode absolute boxes use the parent (by design, noted)
  - viewer HUD stats line runs off narrow windows; gfx text slightly bolder than GL (linear blending)

## NOW (user 22 Dec 15:10): P2P networking layer (design first, from the base up), then zero-copy video
- [x] P2P design decided (user 15:39; docs/design/Networking-P2P.md sections 6-7): common L2 interface, our own stack
      first (ENet scrapped), invite/UPnP/IPv6/peer relay AND a self-hostable rendezvous + relay server, not Steam-only
      (itch.io etc.), 1024 connections / 128 voice, general data (mod sharing, structs, files) through the same pipe.
- [x] (22 Dec 16:06) PeerTransport v1 (798e7a5): handshake + cookies, AEAD, identities + pins, reliable / sequenced /
      unreliable, 16 MB fragmented, lanes, loss detection (adaptive reordering) + PTO, NewReno, timeouts; datagram
      layer (UDP dual-stack + simulated network); tests (sim: 3% loss / jitter / dups, lanes, limits, pin, timeout;
      real UDP localhost) + fuzzing (handshake datagrams, authenticated frames). ENet removed; NetModule uses ours.
- [x] (status 24 Dec, checked against the code) Done since: recvmmsg + GRO, GSO sends, sendmmsg across peers (24 Dec:
      PeerTransport::Flush collects every connection's runs -> IDatagramSocket::SendMany), delay-based congestion
      control (standing-queue detection, BDP drain, loss != congestion), MTU probing, BlobTransfer (progress / hash /
      resume), LanDiscovery, Invite codes, PortMapping (UPnP / NAT-PMP / PCP), Rendezvous + relay (macro_relay waits
      on the socket), Mesh relaying, RollbackSession.
- [ ] Left: send pacing (token bucket at ~1.25 x cwnd / srtt) once CI shows bursts hurting; Windows USO/URO + WSASendMsg
      batching; macOS sendmsg_x; voice transport (128 streams); Steam backend; WebRTC for the browser; macro_relay on a
      CI runner + net_probe --join (real rendezvous across machines).
- Research with fresh-context agents (user: "GLM" swarm wanted; not available here - use the deep-research skill /
  subagents on a fresh context): VRChat-style procedural / interactive characters.
- [ ] Zero-copy / hardware video decode (docs/research/HardwareVideo.md).
  - [ ] RT: instanced / VAT draws into the BVH (every-pixel RT shadows lose the crowd); time hybrid vs every-pixel
        on a real GPU (xtx); benefit-map selection for reflections (blue-noise subset + accumulation)
  - [x] NV12 frames end to end (FFmpeg -> carrier texture -> gfx kernel), GL CPU fallback
  - [ ] VUI colour matrix / range from the bitstream; GL GPU conversion; FFmpeg Vulkan hwaccel on our VkDevice;
        VideoToolbox CVPixelBuffer -> Metal; WebCodecs importExternalTexture
- Added 22 Dec 15:10 (user):
  - [ ] Procedural animation: predictive walk cycle - extrapolate the walking path into the future, cast ray whiskers
        along it to read how the terrain changes ahead (steps, stairs, slopes, gaps) and plan foot placement / stride /
        body height before reaching it, so characters walk up and down stairs properly (core/anim/Procedural.hpp).
  - [ ] Research: the VRChat community and similar (ChilloutVR, Resonite, VRM / VSeeFace, Warudo, Unity avatar
        tooling): mods, write-ups and tools for procedural / interactive characters (PhysBones, contacts, OSC, VRCFury,
        gesture systems, eye/face tracking, full-body IK tricks) - what to learn and support.
  - [ ] Ops / perf testing of Gaussian splats: sort + raster cost per million splats on gl / gfx (xtx, M1, M5, llvmpipe),
        SH degree 0-3, in the CI perf report (no splat numbers exist yet).
  - Ren'Py-like frontend: rest on the BACK BURNER (typewriter, auto-advance, scene save/load, the English-like script).

## Earlier NOW (user 22 Dec 03:26): matrix on the back burner; HTML/CSS correctness next
Plan (docs/research/dtypes-and-html-css.md, Part 2), in order:
- [x] 1. css-syntax-3 tokenizer + parser (CssSyntax.hpp; sheets, style attributes, @keyframes; !important ranked) (22 Dec 03:45)
- [x] 2. property table (inherited?, copy) -> inheritance + inherit / initial / unset / revert (22 Dec 03:55). Left: value parsing still text (component values later)
- [x] 3. cascade origins (UA sheet replaces TagDefaults) + @layer (22 Dec 03:58)
- [x] 4. normal flow in standards mode (<!DOCTYPE html>; user chose the doctype switch 22 Dec 04:15; no doctype = flex
        defaults as before): text nodes, HTML UA defaults, block formatting with margin collapsing, inline formatting with
        line boxes, white-space, baselines, vertical-align, inline boxes as fragments, inline-block (22 Dec 04:17).
        + floats, clear, BFC roots containing floats, margin: auto (22 Dec 04:25). Left: floats inside a line (now they
        start a new block), justify, list markers / ::marker, bidi, overflow-wrap inside a word, inline-block baseline = its
        last line, table layout (tables are blocks for now), auto margins in flex
- [~] 5. intrinsic sizing: min-/max-content + shrink-to-fit for flow containers done; flex + grid still use ContentSize
- [x] 6. tree builder recovery in standards mode (implied end tags, stray end tags, RCDATA textarea/title, '>' in quoted attributes) (22 Dec 04:27). Left: the full tokenizer state machine, adoption agency, foster parenting for tables
- [x] 7. speedups (22 Dec 05:20): rules bucketed by id / rarest class / tag, ancestor + self Bloom filters, cached style
        attributes, shared #text styles, restyle skipped while its inputs hash is unchanged (InvalidateStyles() to force).
        7000 nodes / 545 rules: 80 -> 6 ms full restyle. Left: layout caching (layout is now ~5 ms of an unchanged frame),
        shared style structs (Style copies), typed declaration values instead of text parsed per apply
- [x] tests (22 Dec 05:45): tests/ui_ref/*.html vs *-ref.html (31 pairs, compared by painted boxes + text runs) and
        *.dump layout dumps (Document::DumpLayout; MACRO_UPDATE_DUMPS=1). Found + fixed: position: relative, % heights in
        flow, flex row default in standards mode, + / ~ combinators, grid-auto-rows, abs containing block + static position
- [x] (22 Dec 05:55-06:45) selectors 4 (:is/:where/:has/:not list, of-type, nth-last, :empty, :root, form states,
        :focus-within, :lang, attribute ^= $= *= ~= |= + i), + / ~ combinators; @media full (ranges, and/or/not, prefers-*,
        orientation, aspect-ratio), @supports, @container (re-layout when a container moves), @import + <link> (sheet loader;
        UiScreens::LoadFile wires the VFS), @font-face (UiModule loads the faces through a font resolver on demand), @property;
        logical properties, flex-flow, place-*, grid-template-areas / grid-area, grid-auto-flow column/dense, individual
        transforms, all; counters / counters() / attr() / quotes; text-align-last, tab-size, line-clamp, text-wrap balance,
        decoration thickness / underline offset, object-fit / -position, background-clip / -origin, list-style-position,
        list markers (alpha / roman / start / value), scrollbar-width / -color, scroll-margin / -padding, clip: rect(),
        multi-column (balanced), font-synthesis; tree builder: active formatting reopened, foster parenting; abs containing
        block + static position, position: relative, % heights.
        Still unsupported (reported when not at their initial value): image-rendering (needs a sampler per sprite),
        border-image, background-blend-mode, background-attachment: fixed, box-decoration-break: clone, field-sizing:
        content, font-feature-settings / -variant-numeric / -stretch, scroll-snap, shape-outside, text-emphasis, bidi
        (unicode-bidi / mixed-direction text), anchor positioning, list-style-image url. Layout caching (unchanged frames
        still lay out: ~5 ms at 7000 nodes).
- [x] (22 Dec 14:05) media + timeline for the Ren'Py-like frontend: EmbedRegistry in EngineContext (core/UiEmbeds.hpp);
        <video> (media module), <audio> (audio module, bus=music|sfx|ui|voice), <model>/<splat> (models module, orbit
        camera, glTF animation = media time), <canvas view="x"> / embed="tag" for game views; begin/end/dur/fill with
        syncbase (x.begin / x.end / x.click +- offsets); Document::Command("play|pause|stop|seek|volume|mute|loop|begin|
        end|restart"), TakeTimelineEvents (UiScreens collects them per screen); :playing/:paused/:ended.
        Verified: unit test (fake player), ui_demo + xvfb GL screenshots (model, splat, H.264 video frames).
  - [x] (22 Dec 15:00) gaps closed: ScenePlayer + SceneModule (Yarn on an HTML stage, ui_demo --scene, tests/ui/scene.*),
        enter= / exit= fades + :entering / :exiting, next video frame decoded on a job worker, lip sync to the audio
        device clock, MP4 AAC soundtrack (Linux: demuxer + FFmpeg aac), paused game holds players, CI runs ui-media-gl/
        -gfx + ui-scene-gfx, <model> + <splat> verified on gfx (llvmpipe) too.
  - [ ] Left: zero-copy / hardware video decode (docs/research/HardwareVideo.md); the English-like script language is
        still OPEN (Yarn is what runs today); typewriter text, auto-advance, save/load of scene state (runner variables
        + timeline) for the VN.
- [x] the coverage properties (22 Dec 04:55): filter blur / drop-shadow (offset copies), backdrop-filter (veil),
        clip-path circle / ellipse / polygon (+ hit test), mask-image gradients (strips), mix-blend-mode (Blend::Multiply on
        every backend, premultiplied source), resize (grip + drag), writing-mode (sideways layout, drawn turned), small-caps

## CI red (22 Dec)
- [ ] render-validate on xtx-linux: gallery gfx vs gl differs (mean 14.6/255, 24% of pixels >8) - identical numbers
      for 12+ runs, so a standing gallery-scene mismatch, not a regression; re-runs every cycle because it failed.

## CI follow-ups (23 Dec)
- [ ] xtx-linux has no Chrome / python websocket-client: the web job builds but skips browser tests (incl.
      chat_web_test). Install google-chrome + `pip install websocket-client` there (user's machine).
- [ ] p2p relay-only -> m5-air: intermittent 100% loss through the server (direct always fine) since ~22:45 22 Dec;
      suspect the laptop resident's server link going stale (sleep / Wi-Fi power save). Investigate: resident
      keepalive / server-side link timeout logs.

## Optimisation queue (GLM reports 22 Dec; done items in HISTORY 23 Dec 01:17)
- [ ] frame recording: spans instead of copying vertex/instance data into FrameNodes (Frame.cpp:164) - cache #4
- [ ] UI Node hot/cold split (SoA for layout/draw) - cache #5; cached wrapped lines
- [ ] interpreter: superinstructions + 2-4 segment batching; vectorised dense BufLoad in Memory()
- [x] job system: exact wakes, padded cursor (per-worker queues still open)
- [x] mesh-path: no per-triangle fan, reserve screen (94 -> 80 ms on 65k tris); bins/ends per frame still allocate
- [ ] narrower Vulkan barriers per step kind + CI step-gap metric (frame-path F-1); uploads MB/frame metric (F-2)
- [ ] programs-built-this-frame / device-waits CI gates (F-3, F-8); LRU for m_litPrograms
- [ ] compute BVH: BVH4 + ordered descent + register short stack (7-12x expected); compacted RT pixel list
- [ ] skinned meshes in the RT BVH rebuild every frame (CPU): refit / exclude by default?
- [ ] matmul: bigger shared memory where the device allows (KC32 / double buffering) - measure occupancy
- [ ] scene depth export pass (GLM perf audit section 5)

## Renderer follow-ups (22 Dec, waiting on the GLM perf audit)
- [ ] scene depth as a readable output (depth texture per 3D view: SSAO, DoF, soft particles, outlines, exports)
- [ ] RT benchmark ops: more rays, incoherent directions, 1M-triangle scene; compute walker (wide BVH, short stack
      in workgroup memory, nearest-first); BVH refit quality 28 -> rebuild policy
- [ ] energy per op: attribution looks wrong for sub-ms ops (implied ~500 W)

## Voice chat demo (apps/voice_chat, 22 Dec)
- [x] host/join/invite/LAN, text, positions, Opus voice, 2D DSP, window + selftest + TAS
- [x] web build over WebSocket (macro_relay --ws-port / Host's ws port + tools/web/serve_https.py), CI chat_web_test
- [ ] background tabs: keep ticking the engine (timer) when the page is hidden, or voice stops
- [ ] browser voice through WebRTC media (browser Opus + echo cancellation; GLM report), then WebTransport datagrams
- [ ] wasm size: twiggy, wasm-opt -Oz --strip-debug, brotli precompressed in serve_https.py
- [ ] per-person volume / mute UI (VoicePlayback::SetVolume exists), push-to-talk key, device pickers
- [ ] two-machine test over the CI relay (macro_relay on xtx-linux) with real microphones

## Back burner (collected 22 Dec 03:30 so nothing lives only in chat)
- Matrix units: MatMulTile done (XTX 28.3 TF, M5 1955 GF; default for f16 on matrix-unit GPUs, not M1/M2). Next: 128x128
  tiles / 256 threads, halves staged directly (no f32 shared hop), double buffering; M1 simdgroup path (409 GF) restructure.
- CPU / SIMD: SME2 on the M5; VNNI / i8mm kernels for GGUF quant blocks; register tiling or a JIT for the software
  renderer (its interpreter is memory-bound: AVX-512 gave nothing); multi-accumulator loops are done (Loop with vectors).
- Dtypes: Q2_K, Q3_K, Q5_K and the IQ codebooks on the GPU (the GGUF reader in core/Gguf knows every block size);
  native 8/16-bit storage lowering; typed IR values with real integer compares; image formats (R8, RG16F,
  R11G11B10F, BC/ASTC); matmul in bf16 / int8 / quant blocks; a GGUF -> GPU loader using core/Gguf + lib Dtypes.
- Renderer parity: render-validate gallery gfx vs gl mean 14.6/255 on xtx-linux (only failing CI job left).
- Multi-binding heap for devices with a 128 MB storage-range limit (llvmpipe skips big frames).
- Online / voice / Steam / mods (plan: MacroEngine/docs/research/online-steam-modding-plan.md; user's design asks):
  - [ ] Voice: Opus (vendored libopus), voice channel over NetModule, push-to-talk / push-to-mute / always-on / off,
        voice activity detection, per-person volume + mute, log-scale (dB) gain sliders with a limiter, 64 players
        (decode only the loudest / nearest N), call mode (non-spatial, like a phone call) vs in-world mode (a
        SpatialEmitter: HRTF, proximity, occlusion), 2D games: HRTF placement on screen position
  - [ ] Networking: LAN discovery + invite codes, cross-machine NetModule, RollbackSession driven by NetModule (P2P),
        delta snapshots, P2P mesh routing with a link-cost map (relay through the best peer when a direct link is bad)
  - [ ] steam module: -Dsteamworks_sdk=PATH (SDK at /home/claude/work/sdk/sdk, NEVER committed), flat API, app 480 for
        testing; identity / friends / avatars, stats / achievements, Steam Networking Sockets transport, lobbies + invites,
        overlay, Steam Input gamepad backend, Workshop (UGC) behind IModSource
  - [ ] Mods: mod.json + asset mods via mods://, signed content-addressed distribution (hash per file, publisher keys),
        wasm logic runtime + capability API, `macro mod` CLI (new / build / run / pack / validate / publish), mod
        manager UI (local + Workshop)
  - [ ] Controllers (ask user): vendor SDL3's gamepad + HIDAPI drivers for DS4 / DualSense / Xbox / Steam Controller
        (gyro, touchpad, lightbar, adaptive triggers); Steam Input when running under Steam
- CI: xtx-win runner stale since 19 Dec (ui_focus TAS failing there).

## Next goal: coverage (19 Dec)
- [ ] GLM: feature coverage tests (brief 2026-12-19) -> review the patch
- [x] CSS: the 11 ignored properties in tests/ui/coverage (22 Dec 04:55, see NOW)
- [ ] Web fonts: rasterise missing glyphs with the browser's canvas (no system font files on the web)
- [ ] macOS dead keys / IME (Option+e e = é) via NSTextInputClient (log: "error messaging the mach port for IMKCFRunLoopWakeUpReliable"); some Option characters gibberish / blank on macOS
- [x] Emoji: colour glyphs (sbix / COLR v0 / CBDT) - done 24 Dec
- [ ] UI right-click context menu on text fields (Cut / Copy / Paste / Select all)
- [ ] VR perf: main thread ~12-17 ms "render: execute" + ~5 ms waiting for a desktop swapchain image (GPU-bound?); get a profiler recording (Ctrl+Shift+L) from a headset run
- [ ] VR: why the app runs at ~53 fps (new frame log); GL foveation; avatar load stall

## VR / animation (18 Dec 21:20)
- [ ] Tune the gaze filter from real gaze-test CSVs (sim: filter adds ~20 ms snap latency and ~45 ms pursuit lag; aim: keep jitter low without pursuit lag, e.g. velocity-adaptive cutoff or pursuit detection)
- [ ] Physics at a fixed rate (e.g. 60 Hz XPBD / NeDO / fluid) with render-rate interpolation (now: once per rendered frame with substeps)
- [ ] Body IK: capsules fitted to the skin (needs CPU vertex data kept at load), arm-arm self collision, test with VRM avatars; user test of vr_lab --avatar
- [ ] Retarget: wire into model_viewer (play a clip from another file); finger curl mapping check
- [ ] Round / soft-edged fovea, OpenXR 1.1 foveated view config; golden images after gallery review

## PRIORITY (user, 14 Dec 11:00) - core features first; SIMD as a whole, implement first, profile after
Build: CMake+clang kept for day-to-day iteration (measured: one changed file 3.5 s vs zig 8-13 s, zig 4 s even when
nothing changed); build.zig stays the reference (web, cross builds, VS). Drop CMake if it stops paying off.
1. [DONE 14 Dec 11:30 except AVX2 copies / Math3D move / real-input FFT] core/simd: an internal vectorised maths library (replacing libm use in hot code; tested against libm):
   F32x4 / I32x4 types on SSE2 (x86 baseline, MSVC-safe intrinsics), NEON, WASM SIMD128 (plan the web from the start:
   -msimd128 build + scalar fallback), scalar; vector exp/log/sin/cos/pow/atan2/sqrt/rsqrt/floor + FFT (radix-2/4,
   real-input) for the DSP; per-ISA wider copies (AVX2/AVX-512) through core/Cpu.hpp dispatch. Gradually move the
   gfx software backend's fast maths and Math3D helpers onto it; measure each libm/libc function we drop.
2. [HRTF convolution DONE 11:30; ray-traced occlusion/room/early reflections (core) DONE 11:45 - reflections not yet audible (needs a per-voice tap node); next: interpolated HRIRs, ray-traced audio, VBAP, vectorised mix/biquad/reverb] DSP completed on it: vectorised mixing / biquads / reverb; SOFA HRTF (load .sofa = HDF5-lite subset or a converted
   binary, nearest/interpolated HRIRs, partitioned FFT convolution, crossfade on movement); ray-traced audio
   (occlusion, early reflections, reverb estimate from the scene BVH); VBAP surround 5.1/7.1 [core gains + MixMono DONE 12:00; miniaudio engine multichannel output TODO].
3. [DONE 12:15: import, sparse CPU blend, UpdateMeshVertices GL+gfx, SetMorphWeight, weight animation, viewer M/--morph; next: SIMD blend + GPU path, viseme driver from mic/voice, auto blink] Face blendshapes (glTF morph targets: import, weights in the animator, SIMD CPU blend + GPU path; VRChat visemes/blink).
4. Software renderer on SIMD: tiles (binning), lanes on F32x4/AVX2, threads per tile.
5. Profiling: poop (github.com/andrewrk/poop: cycles, instructions, cache misses, branch misses), perf / Instruments,
   clang -Rpass-missed=loop-vectorize / -Rpass=loop-vectorize reports; fix cache misses, branch misses, missing or
   wasted vectorisation; numbers before/after in HISTORY.
6. Packager / installers (.app, AppImage, Windows installer, web bundle).
7. [slice 1 DONE 15:53: loopback + EcsReplicator; slice 2 DONE 16 Dec: ENet, NetSession client-server, NetModule + --server/--connect, headless dedicated server; LEFT: P2P rollback, delta snapshots] Networking (p2p + client/server, ECS sync, dedicated server), then mods (WASM sandbox: interpreter with SIMD128 ->
   JIT later; generated mod headers).
8. (user 14 Dec 16:51) GPU FEATURE DETECTION AT RUNTIME, like the SIMD dispatch: probe each device at start (subgroups,
   float16/int8 dot, cooperative matrix / tensor cores (VK_KHR_cooperative_matrix, Metal simdgroup_matrix, WebGPU
   subgroups), hardware ray tracing (VK_KHR_ray_query / Metal RT), mesh shaders, bindless, 64-bit atomics, shader
   denorm/FP controls, max heap/buffer size) -> a capability table; gfx ops lowered per capability with a fallback
   path (e.g. ray tracing: hardware RT vs software BVH in compute; ML ops for rendering (denoise/upscale) on matrix
   units vs plain maths). Ties in with "Device capability table" below.
9. (user 14 Dec 16:51) gfx uops "insanity" target: general compute strong enough to e.g. run a Linux kernel (RISC-V
   emulator) on the GPU, or simulate millions of NPCs following routines in a city and draw them. Needs: R-7
   read/write storage buffers + atomics (slice A DONE 17:08), dynamic loop counts / break / while, If with real branches
   (R-8), persistent buffers across frames, GPU-driven draws (instance count from a GPU buffer, indirect), 64-bit int
   or 2x32 helpers, large heaps (device max, not 128 MB).
   PRINCIPLE (user 16:52): the examples show what gfx must do PROFICIENTLY - the unified API must not cap the
   hardware (device limits, native atomics/subgroups/matrix units, in-place buffers, no lowest common denominator).
10. (user 14 Dec 16:51) Content features: more glTF/.glb support (KHR extensions, sparse/quantised attributes,
   texture transforms, cameras/lights...), more HTML/CSS in the UI, more default fonts, harden UTF-8 everywhere
   (a .glb with UTF-8 names/paths can't load/run right now - reproduce and fix; non-ASCII text in the UI).
   FOUND 17:43: the UTF-8 model loads on Linux (CI usage utf8-name-gl ok) -> Windows-only: (1) argv is ANSI (every app's
   main(argc, argv)) - rebuild it from GetCommandLineW as UTF-8 in one core helper called first in each main; (2) narrow
   std::filesystem::path(std::string) / path.string() / std::ifstream(std::string) / fopen use the ANSI code page - 17
   sites (DirectoryMount 52/123/175, model_viewer 56/57/72, GameModuleHost 88/113, host main 84, ...): add
   macro/core/Utf8Path.hpp (PathFromUtf8 via u8string, Utf8FromPath, OpenFileUtf8 -> _wfopen) and use it everywhere.
   The CI scenario utf8-name-gl on a Windows runner checks it.
11. (user 14 Dec 16:51) CLI log paths: print paths so terminals linkify them whole - on Windows "C:\Program Files\..."
   breaks at the space for ctrl+click. Use file:/// URIs with %20 (or quote + OSC 8 hyperlinks where supported),
   forward slashes; one helper used by every log line that prints a path.
12. (user 14 Dec 16:55) HARDWARE MEDIA ENCODE/DECODE: stream H.264/HEVC/AV1 into the GPU's decoder (Vulkan Video
   VK_KHR_video_decode_*, Media Foundation/D3D11 on Windows, VideoToolbox on Mac, WebCodecs on the web) and read the
   decoded frame in gfx shaders with NO copy (decoded image = a gfx input; NV12/P010 -> RGB in the kernel); runtime
   capability check per codec/profile (10-bit, 4:4:4), software fallback. Encode too (replays, streaming, capture).
   Use for animation compression ("geometry videos", Briceno et al. 2003; user's notes from @mcnabbd): cloth / VAT
   vertex positions laid out on a (u, v) grid = an RGB video; 2D-DCT/temporal prediction or a real 10-bit codec
   gives ~50-200x; pitfalls: 8-bit steps (use 10/12-bit or split hi/lo), 4:2:0 chroma (use 4:4:4 or pack X|Y|Z
   side by side in luma), seams (share texels / gutter + seam average), normals from neighbour texels in the
   vertex shader. Needs buffer/texture reads in vertex programs (R-7 slice C). Prototype: our own DCT codec on the
   GPU first (no driver dependency), then hardware decode.
14-progress (15 Dec 23:47): ALSO DONE Linux/mac dlopen webp/avif/jxl/opus, Windows MF audio, own TIFF; LEFT web codecs (needs async loading), video phase 2: VideoToolbox (+ CVMetalTextureCache zero-copy), MF video (+ D3D11->Vulkan or RGBA fallback), FFmpeg Vulkan hwaccel sharing our VkDevice, WebCodecs + importExternalTexture, WebM (nestegg ISC), VUI colour matrix, encode; brief = docs/research/HardwareVideo.md. DONE 16 Dec 00:05: IVideoStream + own MP4 demux + dlopen FFmpeg software decode. 14-progress (22:57): DONE layered IMediaCodecs (system first, by sniffed format), Apple ImageIO + AudioToolbox (decode + streams), WIC images (unbuilt), DecodeAudio + OpenAudio streams (miniaudio, stb_vorbis), QOI, music + sounds + media_info + screenshots via the service. Left: Linux webp/avif/jxl/exr/tiff/opus/aac decoders (own header-only), Windows Media Foundation audio, web (browser codecs, async loading), video (item 12), Mac TIFF failure.
14. (user 14 Dec 19:34) ONE MEDIA SERVICE: IMediaCodecs is meant to be the single, globally available provider of ALL media
   encode/decode. Audit 19:35: images ok in models + render textures (IMediaCodecs); render still declares
   stbi_load_from_memory itself (RenderModule.cpp:29 - check unused, remove); screenshots encode through gfx::EncodePng
   instead of IMediaCodecs::EncodeImage; AUDIO decodes inside the audio module with miniaudio (ma_decoder) - move to
   IMediaCodecs::DecodeAudio / audio streams (PCM out), audio module asks the service; video + hardware enc/dec
   (item 12) land in the same service (backends: stb, miniaudio/dr_libs, platform codecs, GPU decoders); apps/tools/
   media_info then uses only the service. Coverage (CI) shows which formats the service has.
14a. (user 19:48) CODEC PRIORITY inside IMediaCodecs: platform-provided enc/dec first (hardware, OS-maintained, patents and
   licensing handled by the OS, nothing added to our binary), our own header-only ones as the fallback (portable,
   deterministic: servers, headless, tests), and on the web the browser's codecs through JS (WebCodecs VideoDecoder /
   AudioDecoder / ImageDecoder, createImageBitmap, decodeAudioData). Platform backends: macOS/iOS VideoToolbox +
   ImageIO (HEIC/AVIF/WebP/JPEG XL) + AudioToolbox (AAC/Opus); Windows Media Foundation + WIC; Linux has no single
   platform API: Vulkan Video / VA-API for hardware video, our header-only codecs for images and audio; Android
   MediaCodec. Chosen per format from a runtime capability table (same idea as the GPU feature detection, item 8).
   Platform decoders can differ in exact pixels (colour conversion): tests compare with a tolerance. Header-only
   fallbacks: stb_image (+ qoi.h, j40 for JPEG XL, tinyexr), dr_wav/dr_flac/dr_mp3, stb_vorbis; no header-only
   WebP/AVIF/Opus/video -> platform or browser only. CI coverage keeps using ffmpeg to make the test files (fine).
15-progress (23:14): DONE v1 (f9e846e): Tas.hpp parse/player, --tas, exit codes, CI tas job, tests/tas/model_viewer.tas. Left: record mode (.tas from play), .mrp -> .tas, "expect value" (a module-published value / state hash), screenshot image compare, more scripts (ui_demo menus, audio_lab, Turbo Racers lap).
15. (user 19:48) TAS SCRIPTS - tool-assisted input for repeatable tests, next to replays (core/Replay.hpp records every
   frame's dt + full input state, binary, exact). A .tas text file: one line per event, at a fixed-step TICK (not wall
   time: repeatable at any frame rate), at the ACTION level (input bindings: "jump", "ui.confirm", axis values) with
   raw keys/mouse as an escape hatch; plus checks: "expect" (a module's state hash / a value / a log line), "wait until"
   (a condition, with a timeout), "screenshot NAME" (hash or image compare). Record mode writes .tas from real play
   (and a .mrp can be converted to it); playback injects through the input module like replays, on the real game, so
   any build can run it. CI: a `tas` job runs tests/tas/*.tas on each machine (menus navigation, settings, a race
   lap, model viewer orbit) and fails on a failed expect or desync - usage tests with assertions.
13c. GFX PARITY NEXT (20:40): WebGPU mesh-pass chaining (macro_webgpu.js command player: keep the render pass across
   kMesh commands); [DONE 21:03 a750c3e: indexed mesh passes on Vulkan/Metal/software;
   WebGPU indexed + chaining DONE eb14cfe (untested in a browser: XTX needs chromium)]; native sampled textures [DONE 21:40: TextureMode::Filtered on Vulkan + Metal; still: WebGPU bind-group version,
   BC/ASTC/KTX2 compressed, nearest-mag sampler variant, vertex-stage sampling; [DONE 23:04 d2e8a34: textures/meshes freed + space reused]; software backend stores textures as floats (16 B/px)]; Metal CPU "layout, record" 8.4 ms on M1 (XTX 0.66) - profile the Metal encoding path.
13b-progress (22:24): DONE KHR_texture_transform (baked), KHR_lights_punctual, approximated material exts, specGloss, EXT_texture_webp (system decoders). Left: Draco, meshopt, KTX2/BasisU, real sheen/clearcoat/transmission shading, points/lines.
13b. COVERAGE (user 18:48): glTF done (coverage job, heavy profile). Still to add: (1) media coverage - generate test files
   on the runner with ffmpeg if present (h264/h265/av1/vp9 video, avif/webp/jpeg-xl/png/jpeg images, opus/vorbis/flac/
   mp3 audio) and a media_info tool that decodes them with the engine's codecs (MediaModule / IMediaCodecs) -> table;
   (2) HTML/CSS coverage - tests/ui/coverage/*.html pages per feature group (selectors, box model, flex, text, colours,
   images, forms) + the UI logging unsupported properties/tags (one warning per property) -> table, and ui_demo
   --page per file in CI; (3) texture compression (KTX2/Basis, BC/ASTC) + animation compression (geometry videos)
   rows once implemented. Implement next from the glTF table: KHR_texture_transform, KHR_lights_punctual, Draco,
   KHR_materials_* (emissive strength done; transmission/volume/ior/clearcoat/sheen/specular), EXT_meshopt, KTX2.
   GPU PARITY: macmini sponza-gfx GPU-bound 42 ms vs gl 8 ms -> sample persistent textures through real sampled
   images (texture units, hardware bilinear + mips) on Vulkan/Metal/WebGPU instead of heap fetch + shader bilinear.
13a. CI FINDINGS (18:25): bench frame time on a macOS window is capped by the compositor (m5-air 8.2 ms with cpu 1.3) ->
   add GPU time per frame to --bench (Metal/Vulkan timestamps) and an offscreen bench mode; macmini sponza-gfx cpu 43 ms
   (m5 4.8, gl 5.9) - profile on the mini; xtx-linux usage needs a display (desktop session or xvfb).
13. [DONE 17:24, extended 17:43 (self-updating; correctness/perf/usage groups); waiting for the user to start runners] (user 14 Dec 16:59) AUTO CI ON THE USER'S MACHINES: a python script the user starts on the MacBook (M5: Metal,
   NEON, VideoToolbox) and the 7900 XTX server (Linux/Windows: real Vulkan, AVX2/AVX-512, VCN enc/dec) that polls
   github.com/kenjiShizuka8965/Macro for new commits (git fetch; no inbound ports), builds (-Doptimize=fast), runs
   core/module/gfx tests + benches (--bench JSON, gfx_raster_bench, model_viewer RAM/latency) + capability probe,
   and reports back: results as JSON committed to a separate `ci-results` branch (I read it with git; no extra
   service), with machine info (GPU, driver, CPU flags). Flags: --once / --loop, a whitelist of commands (only our
   build/test entry points, never arbitrary code from results), timeout per job, keeps the last N logs. Lets me test
   Vulkan on real GPUs, Metal/MSL, HW encode/decode, AVX2/AVX-512, NEON - closes the TESTING.md gap.
Dev tools as they come up (imgstat, t.sh, viewer --screenshot flag).
gfx MEMORY (CI 17:43: helmet-gfx 256 MB and sponza-gfx 704 MB of heap > llvmpipe's 128 MB -> every frame refused): texture mips /
size cap (2048 default?), then BC7/ASTC; never refuse a whole frame for texture memory - degrade (lower mip) instead.
gfx: RadDoll needs ~1.1 GB GPU heap: MACRO_HEAP_DEBUG=1 shows persistent 993 MB = 9 material textures stored as linear
RGBA16F (8 B/px; CPU copy TextureEntry::rgba is float32 = 16 B/px!), frame images 71 MB, meshes 20 MB. FIX (next): an
sRGB8 texture format in gfx (1 word/px; decode on sample: software backend, SPIR-V, MSL, WGSL emitters + the 2D raster
shader), CPU side keeps the 8-bit sRGB bytes; ~4x less GPU heap and ~4x less RAM. Then consider mips for big textures.
SPLAT SORT: measured 5 M splats ~65 ms (depth+keep 29, keys 6, scatter 25-30); 2-pass 8-bit radix was slower (84 ms),
reused scratch only -5% (+80 MB/thread): needs temporal coherence (re-sort only on camera change / incremental) or GPU sort.
MANUAL SIMD (user 14 Dec 14:42, after compile work; docs/research/ManualSimd-*.md from GLM - check each claim): F16C
Float<->Half in HeapLayout (+NEON FP16, WASM bit-twiddle), SIMD PackPixels RGBA8 (cvtps2dq + packus), explicit FMA
(MulAdd/NegMulAdd) in FFT/ComplexMulAdd + F32x8 AVX2 FFT, interleaved reverb comb bank (all ISAs), 4-pixel span loop,
JSON pcmpeqb scan, NEON FCMA / vld4 / detection of ARM features, WASM relaxed SIMD. Measure each with gfx_raster_bench /
core tests before and after.
GFX IR REPORT [R-2 was already done; R-3 + R-6 DONE 16:06; R-5 loops DONE 16:24; R-7 slice A (storage + compute, software + Vulkan) DONE 17:08; slice B WGSL (exact on WebGPU) + MSL (untested) DONE 17:12; slice C buffer reads in mesh passes + per-draw instancing DONE 15 Dec 19:15 (7d5c481); R-8 LoopWhile DONE 15 Dec (8403b7b); GpuCapabilities DONE 15 Dec; GPU-driven instance counts DONE 15 Dec (vertex cull, all backends); later: true vkCmdDrawIndirect / Metal / WebGPU indirect to skip culled vertex work, software vector fast path for in-range lanes, >4 GB heaps (several bindings)] (user 14 Dec 15:30, docs/research/GfxIrEvaluation.md, GLM): cheap first: post-fusion CSE (R-2), Slang
GetDimensions hoist (R-3); then integer ops (R-6), bounded Loop op (R-5), storage buffers (R-7); FMA (R-1) only with
parity kept (NoContraction / software MulAdd) - the tests compare backends bit for bit; spirv-opt (R-12) optional.
FOVEATED RENDERING in XR (user 14 Dec 12:59): fixed foveation first (XR_FB_foveation / Vulkan fragment density map /
VRS where the runtime offers it; gfx software path: periphery at half/quarter resolution + upscale), eye-tracked
(XR_EXT_eye_gaze_interaction) after; with dynamic VR resolution and late latching from the same list.
OPTIMISATION CHECKLIST (user's list, docs/research/OptimisationTechniques.txt, ~200 items). Have: frame profiler
+ subsystem timers + live overlay, job system (ParallelFor), SIMD dispatch, BVH + frustum culling, mesh LODs
(auto-simplified), instancing (splats), shadow distance, fixed-step physics, sparse ECS sets, audio range culling,
streamed music, mip chains, frame-time p95-style graphs (check). Next candidates, in order of payoff for us:
p95/p99 + worst-frame stats and a fixed benchmark scene (CI regression gate); CPU trace capture (thread waits);
frame arenas for per-frame vectors (gfx m_frameVertices etc.); dirty flags for transforms (gltf UpdateWorld every
frame); animation visibility culling / update-rate LOD; GPU skinning in gfx (vertex kernel) instead of CPU; dynamic
resolution; depth prepass/front-to-back; clustered lights (done 23 Dec: CPU grid; GPU culling of the grid later); shader/pipeline warmup; LTO + PGO builds; startup
audit (gamepad DB 18 M instr, PNG decode 92 M -> lazy / cooked formats).
LATENCY (user 14 Dec 11:39, important): input -> light and input -> sound must be short (CS2 gun sounds ~100 ms is
the example of bad). Ignore the earlier latency impressions (Bluetooth AirPods). Plan: (a) budget + measure every
stage: input poll -> sim -> render submit -> present (frames in flight, vsync/mailbox, swapchain image count) and
event -> voice start -> mix period -> device buffer; (b) audio: device 5 ms x 3 (done 11:45, logged), sounds start
at the next mix callback not next frame (check PlaySoundEvent path: event queued -> Update -> device->Play), convolver
blocks small (HRTF 64 = 1.3 ms), no lookahead limiters on the SFX path; (c) render: 1-frame-in-flight / late input
sampling option, mailbox/immediate present, NVIDIA-Reflex-style frame pacing (wait before input poll); (DONE 13:35: in-engine input -> present metric; render thread off by default = -1 frame) (d) a latency
test: key -> flash + click, recorded by a mic/photodiode (user) and an internal timestamp trace (us).

# TODO (priority order) — rebuilt 5 Dec 2026 01:45, completed 02:40 from the user's pasted exchanges

Sources: the user's messages (3–5 Dec), MEMORY.md, HISTORY.md, docs/design/{Renderer,GpuInterface}.md,
docs/research/*.md, and (02:30) seven earlier assistant replies the user pasted back as attachments. Raw chat
transcripts are not stored in the workspace.

**DECIDED (5 Dec 02:30): all of the base/foundation first; games come later.**
The user's own replies (pasted 02:33) are the authority; items marked "proposal" are mine and still need agreement. Part 1 (design PDF) was submitted 3 Dec. Part 2 (70%, implementation) brief
arrives over the Christmas break: until then documentation is relaxed (markdown notes, no PDF).
Standing rules: do not commit unless asked; keep MEMORY/HISTORY/TODO current; goals = #1 performance per watt,
#2 learnability ("competent in ~3 hours, like tinygrad"); "an engine of passion, not repetition for a grade".



## PLAN (user's problems.txt + notes, 7 Dec; ordered by the 4 Jan deadline, then value). Profiles 7 Dec (7900 XTX,
## vsync 60): gl and gfx/Vulkan both ~16 W (= idle floor), GPU 0.03-0.06 ms/frame, main-thread work 0.45 ms. The
## "Vulkan 1/2-3/4 of GL" gap is uncapped CPU overhead in the gfx path, not GPU work.

### Phase A - coursework-critical (teacher runs it on Windows / Visual Studio) - before Christmas
1. [x] Windows window bugs (done 7 Dec 22:13, confirmed on the user's PC): maximise/restore resize the drawable (no
       RGFW pixelRatio doubling on Win32/X11); frames keep running during the modal move/size loop
       (RGFW_ADVANCED_SMOOTH_RESIZE + refresh callback); centred on the window's own monitor work area; --size used as
       given, only the default size is scaled to the monitor (capped at 85% of the work area); log shows both sizes.
2. [x] Visual Studio (done 7 Dec): tools/vs/generate_vs.py writes .sln/.vcxproj/.filters (engine libs, game DLL, host),
       C++20, toolset = the opening VS's own; builds and runs in VS 2026. Re-run it when source files are added.
3. [~] Demo = Turbo Racers (teacher: the example space shooter is forbidden). First version 7 Dec 22:40, playtested:
       start menu SIM RACE / ARCADE / SETTINGS / EXIT (frozen grid behind), pause / settings / end menus; arcade:
       ArcadeSpec handling, item crates, nitro / oil / rocket / seeker / shield, AI item rules, health, 3 lives,
       wreck + respawn, AI knock-out, GAME OVER + restart, score, 6 sounds (src/Arcade.*, Menu.cpp, Presentation.cpp).
       Further game work is parked (see 'Turbo Racers - PARKED' below).
4. [x] Brief checks (notes = draft). Done 7 Dec 23:05: TestCollisionExitAndDestruction (exit on separation; exit when the partner is
       destroyed mid-frame; triggers; DestroyDeferred during Each); PhysicsModule sends exits for destroyed partners;
       valgrind clean for host --headless --frames 600 and tests/arcade_soak.c (zig build soak; valgrind needs
       -Dcpu=x86_64_v3); MSVC Debug CRT leak report; Pause/ResumeMusicEvent; arcade score.
       (a) DONE 7 Dec 23:05 font assets: macro/render/Font.hpp (Font, FontHandle, BakeFontAtlas), FontLoader (.ttf/.otf,
       stb_truetype v1.28 vendored, 48 px Latin-1 SIGNED DISTANCE FIELD atlas (Valve/Green 2007; Shape::SdfGlyph in GL +
       gfx shaders: sharp at any size, measured 7% edge pixels at 170 px tall), fallback = debug font;
       later: outline / glow / shadow from the same field, MSDF for sharp corners (Chlumsky)), IRenderer2D::DrawText/
       MeasureText(const Font&, ...), TestFontBake (tests/data/fonts/ArchivoBlack, OFL); checked in gl + gfx (title
       drawn with it: centred, 44 px). Game not switched yet (parked). (b) DRAFT 7 Dec 23:10: MacroEngine/docs/Assignment2Notes.md
       (~1570 words; revisit the demo walkthrough when the game is unparked; export to PDF for submission). Was: (b) README / Architecture notes, 2-4 pages: build & run, subsystems + design decisions,
       name mapping brief -> ours (Scene/SceneNode -> ECS + hierarchy, EventDispatcher -> EventBus, ...), deviations
       from Assignment #1 (MacroEngine/docs/DesignDocument.md), demo walkthrough + known limitations.
5. [x] Input rebinding, ENGINE PART (done 7 Dec 23:25; the screen waits for the UI work, user 7 Dec 23:20): IInput
       ActionNames / FindAction / SetBindings / ResetBindings / ResetAllBindings / Conflicts / BeginCapture(devices) /
       TakeCapture / CancelCapture (actions idle while capturing, Escape cancels, stick/trigger direction captured);
       DescribeBinding / BindingToText / BindingFromText / SameSource (modules/input/src/Bindings.cpp); changed actions
       saved to InputModule::bindingsUri (config://input.txt) and re-applied on DefineAction. TestRebinding.
       Controls screen DONE 9 Dec (ui::BuildControlsScreen + Node::binding, UiModule capture flow, conflict note; ui_demo Controls; checked under Xvfb). Turbo Racers adds it to SETTINGS when unparked.

### Turbo Racers - PARKED (user 7 Dec 23:07): leave the game alone while the engine APIs change; resume in time for
### the 4 Jan deadline (the demo is 20%: tuning + notes walkthrough)
- [ ] Game feel: reverse after a short delay at standstill, tune acceleration / engine braking; animated front tyres
       for steering + handling tuning; AI whiskers must stop at the first car hit (Wall<-[A]-[B]: B's whisker passes
       through A); mouse steering within a limited circle around the car, not the whole screen.
- [ ] Arcade RL model (user 7 Dec 22:47): a neural driver that also uses items strategically (when to fire / drop
        oil / nitro / shield). Observations + item, health, nearby cars/projectiles; action + "use item"; train with
        the existing trainer (imitate the rule-based item AI first, then evolve).

- [ ] Arcade tuning from playtests, health pickups, knocked-out cars in the results.
- (removed: "sound on the school PC" - that PC was broken, user 7 Dec 23:07)

### Phase B - engine quality and measurement (December)
7. [x] Uncapped performance (Problems.txt: Vulkan at 1/2-3/4 of OpenGL). RESULT 8 Dec 01:16 on the 7900 XTX: gfx 0.335 ->
       0.160 ms/frame (3000 -> 6240 fps; render thread 0.327 -> 0.149: layout/pack 0.047, submit+present 0.029, acquire
       0.021, record 0.018, expand 0.014, shape hash 0.012); GL 0.108 ms. Left over: driver submit/acquire, staging copy. 7 Dec 23:50, measured here (llvmpipe, so CPU
       numbers only; TurboRacers attract race, --no-vsync, -Doptimize=fast):
       - Text was most of the frame: ~2900 instances, stb_easy_font = ~4.3 stroke quads per character. The debug font is
         now baked once into a 128x64 atlas, one quad per character, pixel-identical (5 px differ on the title screen).
         -> instances 2900 -> ~840-1280; gfx CPU per frame: expand 0.50 -> 0.16 ms, record 0.37 -> 0.21, layout/pack/
         record 0.89 -> 0.49; GL render-thread execute 1.36 -> 0.76 ms.
       - New profiler values: render: draw calls / instances / mesh vertices (also item 7b introspection).
       - Seen: "begin: Platform" (event poll) 1.6 ms with gfx/Vulkan vs 0.02 ms with GL on X11 - lock contention with
         the render thread's present? Check on real hardware.
       8 Dec 00:52 user's 7900 XTX (Linux, uncapped, title screen, ~1450 instances, 8 draws): GL 0.104 ms/frame (~9600
         fps; render thread 0.07), gfx/Vulkan 0.335 ms (~3000 fps; main 0.14, render thread 0.327 = expand 0.112 +
         layout/pack/record 0.097 + record 0.054 + submit/present 0.029 + acquire 0.019 + hash 0.007). GPU time tiny
         (material 0.023 ms). Gap = gfx's CPU front end; event-poll 1.6 ms seen here does NOT happen on real HW (0.002).
       Next: (1) done; (2) GPU instance
       expansion (64-byte instance -> 6 vertices in a vertex program instead of 6 x 18 floats from the CPU) - needs a
       programmable vertex stage in the gfx compiler/emitters (overlaps item 15); (3) Raster(): move vertex data
       instead of copying.
7b. [~] General overhead round + pipeline introspection (Problems.txt). 8 Dec 01:40:
        - Physics: Box2D now runs on one thread by default (PhysicsWorldDesc::threads, EngineConfig::physicsThreads,
          --physics-threads N). Its workers spin-wait between solver stages: on this 2-core box Physics.Step took
          2.04 ms/frame threaded vs 0.023 ms on one thread (Turbo Racers, 6 cars).
        - Introspection: profiler values "draws from <system>" (BatchRenderer2D counts each draw against the running
          system - CurrentSystemLabel() in the scheduler; engine drawing via SetDrawSource), plus draw calls /
          instances / mesh vertices, and "render: sort + batch the frame's draws" (0.04 ms here).
          FOUND: with --profile the overlay itself is ~1140 of ~1500 instances (the game draws ~380) - profiles taken
          with the overlay on include its cost; Ctrl+Shift+O hides it.
        - Seen, not changed (game parked): Turbo.Controls' ParallelFor over 6 AI cars costs 0.11 ms vs ~0.04 inline -
          small parallel loops cost more than they save; maybe JobSystem should run tiny counts inline (needs a cost
          hint) - decide with the thread controls (item 9).
        - 8 Dec 01:44 race, overlay off, gfx, 7900 XTX: 0.127 ms/frame (7860 fps); main thread 0.027 ms; render thread
          0.116 = layout/pack 0.035 + submit/present 0.028 + acquire 0.021 + record 0.014 + shape hash 0.009.
        - Web, M5 Air (user): 2940x1550 px, 60 fps, ~40% GPU - check what the GPU spends that on (full-res passes?).
          8 Dec: layered draws already share one render pass (web + Vulkan). Ctrl+Shift+L on the Web now downloads the
          profile (exports://; was saved in page storage, unreachable). Waiting for a web profile with GPU timings.
        - Tiny ParallelFor (Turbo.Controls): engine answer = ThreadBudgets (item 9); the game should use a budget when unparked.
8. [~] Software backend: threaded (check + fix), ~2 fps at 1080p -> tiles/SIMD; later on the Web.
   Done 8 Dec: device uses the engine job system (was inline!), vectorised Atan2, per-tri malloc gone, adaptive lane tiles
   (8/16/32 cols), vertex programs share per-instance maths, BGRA present (memcpy). Race 1080p, 2 cores: 256 -> 73 ms.
   Left: user re-profile on many cores; XShm present on X11 (11 ms here, mostly XPutImage); web threads later (item 14).
   macOS present: RGFW sets an NSImage as layer contents each frame (~12 ms at 2904x1634 on M5); use a CGImage/IOSurface.
9. [~] Threads. Done 8 Dec: one pool (every core, idle workers sleep) + named ThreadBudgets (core/ThreadBudget.hpp);
       auto budgets calibrated during play (max then halve, fewest within 5% + 0.05 ms, user's choice), saved per
       machine in config://threads.txt; --threads counts the main thread; --threads-for NAME=N|auto; --calibrate-threads;
       profiler value "threads: NAME". Consumers so far: software-render.
       Left: physics budget is creation-time only (Box2D tasks must all run at once; could recreate the world or calibrate
       across launches); give future parallel work (culling, particles, asset decode, AI batches) budgets; overlay page
       for per-thread usage; dedicated threads (render feeder, audio, loader) listed in the overlay; input stays on the
       main thread (OS requirement) - read it as late as possible instead.
       Heterogeneous cores (user 8 Dec; M5 picked 9 of 10: 10 20.92, 5 29.92, 7 25.08, 8 23.48, 9 21.96 ms):
       a) guided chunks (big first, small at the end) so a slow core never holds the last big chunk;
       b) core types: Linux/Android cpu_capacity, Windows CPU sets EfficiencyClass, macOS hw.perflevel0/1 + QoS;
          workers know their core class, pin/prefer P cores; budgets "N threads, P-only or any", calibrate both.
          Some Snapdragon E cores lack SIMD (slower than scalar) - calibration must be able to exclude them;
       c) score on energy per frame of the consumer's work where a power reading exists (macOS CPU W), with a
          slowdown cap; else keep fewest-within-5%.
10. [x] (8 Dec night) -v/-q/--log-level + MACRO_DEBUG=0..4 (3: renderer plans, 4: shader code), did-you-mean hints.
    Was: CLI: verbosity levels (MACRO_DEBUG=0..n like tinygrad's DEBUG; current output = level 1), clearer --help,
        strict argument errors with suggestions.
11. [x] (8 Dec 13:05) core/Settings.hpp: Define (key, label, category, help, kind toggle/number/choice, live/restart,
        default/min/max/step, unit), Get/Set/SetChoice/Reset/Describe, RestartPending, config://settings.txt (non-default
        values, choices by name), command-line overrides not saved (--set KEY=VALUE, --renderer, --vsync, --fullscreen,
        --max-fps, --threads map to keys), SettingChangedEvent. Built-ins: display.mode/vsync/maxFps, render.renderer,
        performance.threads (engine), audio.master/music/sfx/ui (audio module). Left: Turbo's menu to use it (parked);
        a generic settings screen once the UI module exists.
    Was: Engine settings struct: every built-in setting with default + range + label, so a game picks what to show in
        its menu (renderer, resolution, display, vsync, fps limit, threads, audio...). Default screen selection.
12. [x] (8 Dec night) recordings carry "info": display (px, window/fullscreen, monitor Hz, vsync) + threads; also in the title.
    Was: Profiler: backend + display mode in recordings/overlay (1920x1080@60, window/fullscreen, vsync).
13. [~] Input (8 Dec): TouchEvent/MotionEvent; IInput::Touches() (pressed/released edges, first finger drives the
        mouse so UI works by tapping), Tilt() + bindings tilt:X/Y; Web pointer events + devicemotion (iOS permission on
        first tap, screen-orientation aware); replays record touches + tilt; terminal SGR mouse (buttons, motion,
        wheel). Checked: headless Chrome touch taps start a race through the menu; pty clicks hit ui_demo buttons.
        Fixed on the way: web GL shim lacked glScissor/glReadPixels (render failed on the web after the clip/
        screenshot work). Left: native mobile (no iOS/Android port yet), gestures (pinch/swipe helpers), mic, webcam,
        body trackers.
    Was: Input: touch, IMU / tilt, terminal mouse; later mic, webcam, body trackers.
14. [~] (8 Dec night) resolution control done: MacroWeb.start({scale}) / index.html ?scale=0.25..1 (checked in headless
        Chrome: 0.5 -> 640x260 canvas for 1280x520 CSS px). Left: in-game setting (item 11), web profile from the user.
    Was: Web: resolution control; consider generating the JS shim from the C++ import declarations.

### Phase C - graphics core
15. [~] 8 Dec night: KernelGraph::Simplify (fold at construction, every backend benefits). Inspected WGSL of a
        track-like material (89 nodes): clean SSA, but every value is vec4 (atan2/sin on 4 lanes when 1 is live) and
        textures are sampled by hand from the u32 storage heap (4 loads + unpack + lerp per SampleUV). Ideas, need GPU
        numbers: (a) scalar (f32) emission for splat values in WGSL/MSL/SPIR-V; (b) real textures + samplers for
        sampled images (hardware bilinear, cache) - likely the biggest GPU win, also for the web M5 GPU load.
    Was: Study tinygrad's UOp compiler + Metal/WebGPU renderers; improve our graph compiler and emitters (SPIR-V, WGSL,
        MSL). Policy: own emitters stay (self-reliance, small binary); Slang only offline / as a reference for
        optimisations and emitter logic.
16. [ ] Compute for real workloads: BVH (decided 8 Dec: ray-tracing backend copies tinybvh code (MIT, keep its
      licence notice) or clean-room reimplements its logic for gfx; scene culling keeps core Bvh), ray tracing, particles; noise library (Perlin,
        simplex, value, Worley) on CPU and GPU.
17. [ ] Multi-ISA CPU dispatch: runtime capability check, AVX2/AVX-512/NEON builds of hot code, pick at start.

### Phase D - platform, build and distribution
18. [ ] Packager: build only what a game uses; installers: macOS .app, Linux AppImage, Windows installer, Web bundle;
        later Steam, iOS/Android, embedded, VR (Quest, SteamVR, WebXR).
19. [ ] Static linking, minimal dependencies (evaluate dropping libc++ for our own small runtime); Web: WASI -> plain wasm.
20. [ ] Generated: API docs site (static HTML, docs.tinygrad.org style), language bindings, mod headers, web shim.
21. [ ] Steamworks built in (achievements, overlay, input, networking) next to OpenXR.
22. [x] FEATURES list (docs/Features.md): everything finished, kept current (8 Dec).

### Phase E - large features (2D + 3D variants; simple API stays simple: Flappy Bird needs no HRTF)
23. [ ] Networking: p2p + client/server, ECS state sync, dedicated server build (net + physics + files + game logic,
        no renderer/audio), packager support; majority-vote rejection + validity checks (no-clip, flying).
24. [ ] Mods: WASM sandbox (game chooses what to expose), interpreter first then JIT, generated mod headers.
25. [~] UI (8 Dec 13:20): modules/ui - retained Document (tree of nodes), CSS flexbox layout (grow/shrink with
        min/max freezing, justify/align, gap, margin/padding/border, % and px, text wrap), CSS subset (tag/.class/#id,
        :hover/:focus/:active, descendant and > combinators, specificity, inheritance of color/font-size/text-align,
        inline style), HTML subset (Markup.hpp: style blocks, id/class/style/action/tabindex, entities, <br>, errors
        with line numbers), input (hover/press/click, Tab, directional focus, D-pad, Enter/A, Esc/B "back"),
        UiModule (screens by order, UiActionEvent), apps/ui_demo (--page file.html, live reload). Checked under Xvfb:
        panel centred, hover colour, Tab+Enter -> play, click -> quit. VS generator includes macro_ui.
        + settings binding: setting="key" nodes show Settings::Describe, left/right step, activate/click cycle;
        BuildSettingsScreen (every category, restart note, Back) + kDefaultSettingsCss; ui_demo "Settings" opens it
        (checked: vsync toggled -> config://settings.txt "display.vsync = off", note shown, Esc closes).
        + border-radius: IRenderer2D::DrawRoundedRect (Shape::RoundedRect = 4, SDF in GL + gfx shape programs,
        optional outline); checked GL and software: same corner cut-out (52 vs 48 px of 55 expected).
        + position: absolute (top/left/right/bottom, stretch with left+right), tested.
        + overflow hidden/auto/scroll: IRenderer2D::PushClip/PopClip -> DrawCommand::scissor -> GL glScissor and
        gfx FrameBuilder::SetScissor (Vulkan/WebGPU/Metal/software; gfx test checks software both paths + Vulkan);
        wheel + focus scroll into view, scroll bar, clipped hit tests, CSS automatic minimum size. Checked GL +
        software under Xvfb (content clipped to the panel, wheel scrolls).
        + flex-wrap (lines by base size, line cross = largest item, gap between lines), tested.
        Images DONE 9 Dec (<img src>, natural size / aspect, GL + gfx checked). Left: SDF font
        default, transitions; Turbo's menus on it when the game is unparked.
    Was: UI: HTML+CSS subset, structured canvas, immediate-mode GUI (check what exists).
26. [~] Animation (9 Dec): core/anim pose graph + Animator, procedural set (feet/stairs/terrain, hand on wall, reach, sit + crossed legs, gaze with realistic eyes, breathing, doors). JSON graph files DONE 9 Dec (core/anim/AnimGraphFile: LoadAnimGraph, named errors, fuzzed). Stair look-ahead DONE 9 Dec. Left: motion matching, graph hot reload in the viewer.
27. [~] Audio DSP (9 Dec): core DSP + effects, spatial module, miniaudio per-voice low-pass/binaural + bus chains,
       offline rendering; 9 Dec 02:50 master bus, reverb zones, ducking, microphone input (+ device setting, hot
       plug), audio_lab. Output device setting DONE 9 Dec (live switch, no re-init). Also done: stream voices (mic -> spatial
       voice, audio_lab T), reverb zones, music ducking. Left: SOFA/HRIR convolution panner (partitioned FFT) with
       a small default set, ray-traced audio (occlusion/reflections via the BVH / physics), multichannel (5.1/7.1)
       panning (VBAP), audio overlay meters.
28. [~] Scene manager (16 Dec): SceneManager (preload + swap + release), StreamingGrid, AssetManager::LoadAsync, texture/model loaders split. DONE 16 Dec: EntityIndex, loading screen helper. Left: audio streaming in cells.
29. [ ] Hitboxes, ballistics; scope magnification without the usual quality/perf cost (Bodycam-style).
30. [ ] Voxel mode (meshing/merging).
31. [ ] Mascot: MetaHuman-like character creator (with the mascot items and NEDO cloth above).
Reference: 80.lv "developer's ECS in custom C engine outperforms Unity DOTS" (user link) for the ECS review.
Style question (user 7 Dec): fully qualified names - std:: always written out (already the rule), no `using namespace`
at file scope in headers; engine code inside namespace macro stays unqualified. Answered in chat.

## COURSEWORK PART 2 (brief released 6 Dec; opens 7 Dec 12:00, DUE Mon 4 Jan 2027 23:59) - keep every change compatible
"2D Game Engine Implementation & Playable Demo": implement the Assignment #1 engine in C++20 + a playable 2D demo.
Weighting: 80% engine / 20% demo. Rubric: Architecture/Scene/Memory safety 20, 2D Physics & Collision 25, Audio 15,
Extended Input 20, Demo + documentation 20.
Required (and where we stand):
- Layered decoupling (PAL / core / backends), Dependency Inversion, no third-party types or raw backend pointers in
  gameplay classes. -> have (modules depend only on core; interfaces + backends). Keep it that way.
- Ownership: unique_ptr / shared_ptr, noexcept, leak- and crash-free reverse-order teardown (Scene/SceneNode/Entity).
  -> ECS + hierarchy (Components.hpp); show a leak check (ASan/LSan run) in the notes.
- Subsystems registered with the engine, AssetManager (textures, SFX, music, fonts), EventDispatcher. -> modules,
  asset registry, EventBus (map the brief's names to ours in the notes).
- 2D physics: world/bodies, transform sync, AABB/circle, trigger vs solid, CollisionEnter/Stay/Exit events, no dangling
  pointers when entities die mid-frame. -> Box2D backend, isSensor, events in PhysicsComponents.hpp. Verify Exit event
  and mid-frame destruction tests.
- Audio: IAudioDevice / ISoundEffect / IMusicTrack style, SFX polyphony + volume, BGM loop/start/stop/pause/resume/
  volume, driven by events. -> have (miniaudio backend, PlayMusicEvent...). 
- Input: keyboard + mouse and/or gamepad through an action layer. -> have (actions, gamepads, mouse).
- Demo: "extending the space shooter baseline (or a focused variant on the same engine)": player + enemies/hazards,
  PROJECTILES, collisions with real responses, SFX + looping BGM, HUD score, LIVES/HEALTH + GAME OVER/RESTART, title,
  clean exit. -> Turbo Racers has no projectiles / lives / game-over: GAP - ask the user (add a combat/pickup mode to
  Turbo Racers, or a small shooter demo on the engine).
- User 6 Dec 18:23: likely FORBIDDEN to use the teacher's space-shooter demo (asking teacher 7 Dec). C++20 because the
  classroom Visual Studio is older than VS 2026. Teacher wants VISUAL STUDIO: generate the .sln/.vcxproj with a Python
  script (open question: real MSVC projects - code must compile with cl.exe, untestable here - or VS projects that run
  zig build).
- Deliverables: one archive: C++20 source, build config ("e.g. CMake or VS" - we use Zig; consider a CMakeLists too),
  runtime assets, README/Architecture notes 2-4 pages (build & run with exact steps; subsystems + design decisions +
  deviations from Assignment #1; demo walkthrough + known limitations).
- [x] C++20: switched both build.zig files to -std=c++20 (6 Dec); native, Windows, web and all tests build. std::print only in tests.

## NOW (user request 5 Dec ~01:30)
- [x] Redo research from primary sources (user: the summariser hurts accuracy) -> docs/research/CrtShaders.md,
      SoftwareRasterisers.md, UserDataPaths.md.
- [x] Png via VFS (EncodePng/SaveImage), lossless deflate.
- [x] User folders as URI schemes + identity + portable mode; internal/public; web IndexedDB mirror + downloads.
- [x] File dialogs (IFileDialogs) + picked://. [ ] User: test the macOS panel + Windows dialog on real machines.
- [x] Turbo Racers settings -> config://settings.txt (reads the old bin://user/settings.txt once).
- [x] Software backend: rlsw-style rasteriser + interpreter analyses + fast maths (2.4-5.4x).
- [x] CRT rebuilt (gfx/Crt.hpp) + beam simulator. [ ] User: judge the look; tune defaults together.
- [x] (8 Dec night) software: row-invariant nodes (per-row phase, private row copy of the pixel for .y swizzles),
      two-pass SampleUV (SIMD offsets/weights, gathers only needed components), graph simplification at construction
      (const folding, identities, swizzle/combine rules). CRT tube 16.8 -> 13.4 ms, beam-h 5.5 -> 4.5, bench kernel
      4.2 -> 3.5, material 1080p 36 -> 33 ms (2 cores). Left: SoA spans in the fixed rasteriser.
- [ ] Use Crt() in a real host (render-thread presentation path) once a GPU backend exists; screenshot hotkey
      (F12 -> screenshots://, 16-bit).
- [ ] Optional: "Save as..." on Chromium via showSaveFilePicker; OPFS for large caches; mods overlay UI.

## L1 status (15 Dec 20:52): DONE = R-7C, GPU instance counts, SMAA/FXAA, particles, XPBD cloth/hair (+renderer API),
## compute BVH ray tracing, KTX2 (CPU), GfxScene3D GPU instancing (23:14), PBF liquids (no renderer API yet: IRenderer3D::DrawFluid).
## OPEN = TAA (needs motion vectors), froxel fog, VAT crowds, CRT signal stage, vertex-stage texture sampling, native BC7/ASTC uploads, WebGPU native textures, true
## indirect draws, hair ribbons + guide/follow interpolation, RT shadows/AO in the 3D scene.
## glTF status (15 Dec): done = Draco, meshopt, KTX2/Basis (CPU transcode), points/lines, GPU instancing ext (drawn per copy; GfxScene3D
## GPU instancing later with crowds), variants (no viewer key yet), animation pointer, PBR ext factors. Open: textures of the PBR extensions
## (clearcoat normal, sheen/specular/transmission/thickness maps), refraction + tint for transmission/volume, iridescence, anisotropy,
## dispersion; native compressed GPU textures (BC7/ASTC upload).
## Renderer (agreed direction, see docs/design/Renderer.md)
User's words: OpenGL = simple but old; Vulkan = "a horrific abomination ... a million extensions ... 30-60 calls
per frame"; "proper API design is key ... you should not need to work with the API for 10+ years"; ~3 hours to be
competent in tinygrad tensors. Wants manual UOp writing ("get into gritty work"), per-device available-ops table,
compute shaders (non-HW ray tracing; crowd sims with tens of thousands of NPCs as data in an RGBA image), kernels
in C++ ops (my hybrid C++ ops + Slang answer: "I'll trust your decision"). Earlier wording "focus the low level on
vulkan/dx12 level" -> later simplified backends to Metal, Vulkan, WebGPU, Software, compat GL/WebGL (no D3D12).
Decisions on record: tinygrad shape (lazy frame description -> frame compiler -> thin runtimes); Option A = our own
interface + native backends Metal, Vulkan, WebGPU, Software, + OpenGL/WebGL compat (high level only; Mac GL 4.1
has no compute). Decision table (5 Dec): "Vulkan first, then Metal; WebGPU for the Web". Learnability is a
measurable goal: productive in an afternoon from one document + engine code; debug flags print every decision.
Vulkan feature level = 1.3-class (descriptor indexing, buffer device address, dynamic rendering, sync2, timeline
semaphores) - what DXVK needs, runs on GTX 10-series; NOT Aaltonen's reference impl (needs Vulkan 1.4 + mesh
shaders + VK_EXT_descriptor_heap). GTX 1060 driver frozen at NVIDIA 580 branch (feature baseline); GTX 16-series =
second test card (performance baseline). Kernels: C++ ops (expressions + Select first, loops when needed) -> Slang
("our LLVM"); Slang for loop-heavy kernels (black box to the compiler); Slang can also emit C++ for the software
backend to run Slang kernels.
- [x] Layers 1-2 prototype on the software backend (modules/gfx), Slang codegen, fusion, aliasing, replay.
- [ ] **Layer 1 gaps vs the agreed design** (Renderer.md "core operations"):
      - `Buffer` resource (only images exist) and typed views; 3D/array images, mips.
      - `Copy / Resolve / Mip` ops.
      - `Reduction` access pattern (only pointwise / neighbourhood / gather are inferred).
      - `Program` kernels written in Slang (black boxes with declared inputs/outputs).
      - Raster with a program + state as data (depth test/write, cull), geometry from a buffer or an indirect
        argument buffer written by a kernel.
      - Persistent resources: textures uploaded once (Upload currently copies every frame).
      - `Readback` as a future (no stall); per-node dirty-region skipping; autotune cache.
- [x] Vulkan backend v1 (5 Dec): heap + root offset, SPIR-V emitter, raster via dynamic rendering, histories,
      readback, timestamps, validation-clean on lavapipe, matches software (see GpuInterface.md "As built").
- [ ] Vulkan next (from the user's RX 7900 XTX run: GPU 0.07 ms, frame 3.4 ms = CPU wait + readback):
      VkPipelineCache saved in cache:// (first frame 93 ms of driver compiles), async Readback, persistent textures.
      DONE 5 Dec (afternoon): program cache (UseProgramCache), Texture (persistent, versioned), ReadbackLater.
      DONE 5 Dec: swapchain present (RGFW native handles -> Vulkan surface) + 2 frames in flight. Waiting on the user's
      7900 XTX numbers for `gfx-demo -- window`. Follow-ups: macOS CAMetalLayer surface; software backend presenting to
      a window (blit to an RGFW software surface?); HDR swapchain; present from the last kernel directly (skip staging copy).
      (upload once), raster targets bound directly when the next step reads them (skip the copy into the heap),
      real image formats for sampling where it saves bandwidth, test on a real GPU (user's machines / GTX 1060 class).
- [x] Metal backend: MSL emitter, heap + root offset; all gfx tests pass on the user's M5 (5 Dec 22:33).
- [x] WebGPU backend (5 Dec): WGSL emitter, macro_webgpu.js, HeapLayout shared with Vulkan, browser tests in
      headless Chrome (SwiftShader) all pass vs software. Follow-ups: pool readback/staging buffers, timestamp-query
      feature when present, hook into the game's web host (canvas currently owned by WebGL), test on a real GPU browser. Build step compiles Slang. OpenGL/WebGL = legacy compatibility, high level only;
      compile-time capability check that warns and inserts a translation layer.
- [x] (15 Dec: GpuCapabilities; autotune cache still open) Device capability table filled per device at start-up (+ autotune cache); ops lowered per capability.
- [ ] Escape hatches: manual ops (like tinygrad UOps), schedule hints, raw ops.
- [ ] Compute shaders first-class (crowds, simulations); RGBA image ops; C++ kernel ops lowered to Slang
      (loops later); Slang for loop-heavy kernels.
- [ ] Autotune, per-node dirty skipping, compile kernels at build time.
- [x] 2D renderer on gfx (5 Dec): `--renderer gfx`; raster programs; materials in ops (GL gets generated GLSL).
      Next: user's GPU numbers; make gfx the default once confirmed; GPU instance expansion (vertex programs) instead
      of 6 CPU vertices per sprite; software backend presenting to a window (fallback without Vulkan); web host on
      WebGPU (canvas currently WebGL); decide linear vs gamma blending look (shadows lighter on gfx).
- [ ] Bloom + CRT as the first fused pipeline over the game image; measure watts (M5) and ms (1060).
- [ ] Baseline GTX 1060 class: GPU-driven culling + indirect draws, compute BVH ray tracing, baked lighting.
- [ ] AA options: SMAA (default), TAA/temporal upscaling, FXAA (low end), MSAA (forward/VR/2D), SSAA (screenshots).
- [ ] Denoising + ray/path tracing with upscaling; BVH / AABB trees (Sebastian Lague's videos as a reference).
- [ ] Mixed 2D/3D: 3D renderer = separate library loaded on demand ("iframe" 3D views in 2D games).
- [ ] High-quality uncompressed screenshots (16-bit PNG done in the prototype; photo mode with SSAA; EXR?).
- [ ] Optimisation tools: realtime + saved resource monitor / profiler, overdraw and cost views, budgets as data,
      visualiser of compiler decisions in the in-engine overlay. Write an optimisation guide with sources.
- [ ] Particles and volumetric lighting (froxel fog: Wronski 2014, Hillaire 2015 - verify).
- [ ] Thousands of NPCs (vertex-animation textures + instancing, animation LOD).
- [ ] Precompute: path-traced lightmaps/probes; distributed baking as jobs across machines on a trusted LAN (P2P).
- [ ] Read before 3D: Valve Source shading (radiosity normal mapping, ambient cube), Green 2007 SDF, Vlachos VR
      talks (HL:Alyx techniques), Source VIS/portals. **Identify the Valve shadow paper the user remembers.**
- [ ] Read FSR 3 temporal upscaler before writing ours. PSO caching (no stutter). Frame pacing, dynamic resolution.
- [ ] GpuInterface open questions: heap sizes, device addresses on Vulkan, texture streaming, HDR swapchain,
      GL translation scope. Model kept from Aaltonen: buffers as GPU pointers (GpuPtr<T> = offset into a heap on
      targets without pointers), textures as 32-bit indices into one table, a 4-byte root offset per draw, one
      global barrier type, command lists recorded from job threads. Tiers for phones / WebGPU (texture arrays).
- [ ] GPU-driven rendering on the 1060: compute culling with a depth pyramid (Hi-Z) + indirect draws (Ubisoft /
      Activision / Aaltonen talks). BVH: per-mesh bottom level built once, small top level rebuilt per frame,
      refit for deforming meshes; low-res tracing + denoise + upscale; hardware RT as an optional faster path.
- [ ] Learnability deliverables: one-page list of every layer-1 type/op; effects as readable source (Bloom.cpp,
      Crt.cpp...); tutorial "write a CRT effect from scratch in under an hour"; compiler decisions visible in overlay.

## NEXT (user 5 Dec 20:59, in this order)
- [x] FPS limiter + slider.
- [x] Software renderer presenting to a proper window: `--renderer software` (GraphicsApi::Software, NativeWindow::blitRgba8 ->
      RGFW surface blit; software backend fits/flips/sRGB-encodes). ~10 fps at 720p on the 2-core sandbox: the 2D path on
      the software backend needs optimising (one raster program per draw command over the target).
- [x] Terminal output: `--terminal [auto|kitty|text|ascii]` (TerminalWindow, POSIX). kitty graphics via shared memory
      (t=s) or inline base64 RGB; text = U+2580 half blocks 24-bit, only changed cells; ascii ramp. kitty keyboard
      protocol (flags 11) for releases, legacy presses auto-released. Logs held back until exit. Tested with
      scratch/tty_harness.py (fake terminal in a pty). User to try in kitty/Ghostty/WezTerm. Windows console: not yet.
- [x] WebGPU for the game's web host (21:35): MacroWeb.start({renderer: auto|webgpu|webgl}), index.html ?renderer=;
      auto = WebGPU when the browser has it. WebWindow WebGpuCanvasContext; macro_web_init(..., webgpu). Verified in headless
      Chrome (SwiftShader) with tools/web/run_game_web.py: race runs on gfx/WebGPU; WebGL fallback OK. Web FPS limiter:
      not yet (rAF-paced).
- [~] Metal backend (22:00, UNTESTED - no Mac here): modules/gfx/src/metal/MetalBackend.cpp (C++ over the ObjC runtime,
      Send<R>(obj, "sel:", ...)), MslEmitter.{hpp,cpp} (twin of WGSL), heap Private + per-slot shared staging/readback,
      setBytes root, one encoder per step, 2 frames in flight, CAMetalLayer present (BGRA8, shader sRGB), MathModeSafe.
      Backend::Metal; MACRO_RENDER_BACKEND=metal; tests use kGpu (Metal on Apple); Turbo Racers --renderer gfx on Mac
      -> Metal. MSL checked here with tools/gfx/check_msl.sh (clang + stand-in metal_stdlib): 26 shaders pass.
      22:33 USER: all gfx tests pass on the M5 (Metal vs software). Game on Metal: 60 fps whatever the flags (cap above 60
      not reached even with --no-vsync: likely the windowed compositor - ask to try fullscreen), GPU 70-75% at 60 fps.
      22:40 one render pass per chain of layered draws (Metal, Vulkan, WebGPU): target loaded/stored once per chain
      instead of per draw (each full-target 16F load+store ~39 MB at 2940x1656). Awaiting user's numbers (ask for watts:
      `sudo powermetrics --samplers gpu_power`). 22:46 USER (after the single-pass change): vsync ~1.0 W at ~420 MHz,
      90-95% busy; no-vsync still 60 fps (compositor) but 1.4 GHz, ~3 W. 22:50: present straight from the render target
      on Metal (kMslPresentTexture) and Vulkan (blit from the target) - skips the heap pack + heap-reading present
      (RasterOnlyPresented in HeapLayout). Fullscreen on macOS switched to the NATIVE toggle (user: let the OS own it);
      the game no longer handles Ctrl+Cmd+F itself. 22:53 USER after both changes: ~57% busy at ~670 MHz, 1.16 W -
      the same GPU cycles per second as before (~390 M/s, ~6.5 M cycles/frame): the cost is elsewhere. NEXT: find it
      with per-step GPU timings (Metal counters, = first piece of the frame-time tool) or a Metal System Trace capture.
      22:58 USER: web build on WebGPU (Firefox 160 = wgpu over Metal), canvas 1617x852 pt (~3234x1704 px, as many
      pixels as native): ~205 M cycles/s, 0.44 W = HALF of our native Metal. So our Metal backend wastes ~2x.
      Suspects: MathModeSafe (A/B: MACRO_METAL_FAST_MATH=1), Private heap vs shared, one encoder per step, blit encoders.
      Tool added: MACRO_GPU_PROFILE=1 (Metal: command buffer per step -> [gpu] ms per step; summary every 2 s by
      GfxRenderDevice, sorted). 23:04 USER PROFILE (M5, Metal, per-step cb): material 0 ~4-6 ms, clear 1-3 ms, each
      shapes 1.3-2 ms, present 0.5-2 ms -> chains were NOT forming: Texture steps were scheduled between the draws
      (recording order). FIXED 23:10: the compiler emits Texture steps first (Compiler.cpp) -> clear + material +
      shapes 1..4 now adjacent, in place, one pass. Fast maths: 1.16 W -> 0.79 W (MathModeFast); now the Metal default
      (MACRO_METAL_FAST_MATH=0 = exact; gfx_tests force exact). 23:10 USER: GPU 0.31 W (from 1.16 W), 36% busy at
      the lowest clock (~122 M cycles/s, below Firefox/WebGPU's 205 M); one pass per frame confirmed. Present was the next
      cost (~3 ms at 338 MHz: pow per pixel) -> sRGB drawable (BGRA8Unorm_sRGB), GPU encodes on write (23:15, untested).
      Same idea for WebGPU (rgba8unorm-srgb view of the canvas) and Vulkan (blit already encodes). Other suspects: full-screen track material (heap-buffer bilinear taps per pixel), overdraw, many draw commands.
      Next if still heavy: GPU instance expansion, present from the texture
      (skip pack + heap read), render at 1x scale option.

## Review rounds (user request 5 Dec 22:53) - whole engine + game, one round each, findings into this file
- [ ] Optimisation round: profile first (frame-time tool / Metal System Trace / RGP), then fix the biggest costs;
      measure watts before/after. Include the user's trick: implicit -> explicit state machine conversion (state
      spread over flags/booleans/nested branches turned into an explicit enum state + transition table/switch:
      fewer branches, no impossible flag combinations, easier to read). Candidates: menu/race flow, input
      handling, car AI modes, renderer frame states, terminal input parser.
- [ ] Vulnerability round: every place that reads outside data - asset loaders (PNG, WAV, .mnn models, settings
      8 Dec night: `zig build fuzz` (tests/fuzz_parsers.cpp): bindings, threads.txt, URIs, command line - 300k mutated
      inputs, libc++ bounds checks + UBSan traps, clean. Third-party parsers: stb_truetype documents that it is NOT
      safe on untrusted fonts -> only load fonts from game:// until mods are sandboxed; stb_image / miniaudio decoders
      are fuzzed upstream (still treat mod assets as untrusted).
      text), VFS paths (.. / absolute paths, mods://), command line, web imports from JS, terminal input parser,
      kitty shm names, file dialogs, hot-reload library loading, C API (macro_sim). Fuzz the parsers.
- [ ] Logic-error round: read every module against its documented contract; tests for the edge cases found
      (resize to 0, device loss, empty frames, huge frames, clock jumps, focus loss mid-input, menu during race end).

## ORDER (user 6 Dec 17:18): 1) frame analytics on all platforms + backends, 2) gl vs gfx on Linux + Windows,
## 3) the rest of the TODO.

## Frame-time analytics tool (user request 5 Dec 22:49) - v1 BUILT 5 Dec 23:30
- [x] core/Profiler.hpp FrameProfiler: ring of 1024 frames, Scope, Add(name, Cpu|Gpu|Wait|Value|Thread), Summarize
      (avg, p50/p99/p99.9, max, main-thread work = BeginFrame..EndFrame minus Waits), ToJson (macro-profile-1).
      SpinLock (no std::mutex on the Web). Core test TestProfiler.
- [x] Engine: ctx.profiler; "begin:/end: <module>", "phase: input / fixed steps / update+late+render", every system
      ("system: <name>", SystemScheduler::SetProfiler), "fixed steps per frame", "frame limiter" wait.
- [x] Power: runtime/src/PowerSampler (Linux amdgpu hwmon power1_average, RAPL energy if readable) -> "GPU power (W)".
- [x] Render module: device timings (IRenderDevice::TakeTimings -> "gpu: <step>", "gfx backend: ..."), render thread
      execute/present (Kind::Thread), "wait for the render thread"; overlay Ctrl+Shift+P (graph of 240 frames, lows,
      top 16 rows); Ctrl+Shift+S saves logs://profile-YYYYmmdd-HHMMSS.json; --profile = overlay on + hitch autosave
      (>100 ms frame, at most every 30 s).
- [x] tools/profiler/viewer.html: load/drop recordings, cards (avg, lows, worst, main-thread work, watts), overlaid
      timeline, click a frame -> breakdown, A/B table with B-A and B/A coloured. Tested in headless Chrome.
- [x] 23:45 first real recording (user, M5 Metal): avg 16.75 / p50 16.67 / p99 17.04 ms; one 103 ms start-up frame
      (window 61 ms + first DrawTrack 35 ms). Fixed: backend waits ("[wait]" steps: Metal next drawable, Vulkan acquire)
      are waits, "render: execute (without waits)"; save message + startup line print the real logs folder.
- [x] 23:50 user's 2nd recording (M5, -Doptimize=fast: real numbers): main-thread work 5.2 ms, next-drawable wait 11.5 ms,
      GPU 5.0 ms; render execute 3.8 ms of which backend 0.64 -> ~3.2 ms in the 2D device. Added breakdown: "2D device:
      expand sprites to vertices / record frame / gfx: find the cached plan (or compile) / other". Recordings and the
      overlay now say DEBUG vs release build. The ~3.2 ms in the 2D device is real: next = see the new breakdown, then GPU instance expansion.
- [x] 23:55 3rd recording (release): "find the cached plan" 2.3 ms = mostly FrameContent hashing every vertex float each frame. Back-off added (Renderer::EndFrame: after 8 changed frames only 2 of every 8 hashed); shape-hash, content-hash, Metal commit now itemised.
- [ ] Start-up hitch: loading screen / build the track before the first presented frame.
- [x] 6 Dec: analytics on all backends: Vulkan timestamps (had), Metal MTLCounterSampleBuffer per pass (stage boundary),
      WebGPU timestamp-query per pass (results come back many frames late on slow GPUs: names kept 64 frames, <= 8
      read-backs in flight), GL GL_TIME_ELAPSED whole frame (ring of 4; optional functions, none on WebGL), software
      steps labelled cpu. Power: Linux amdgpu hwmon + RAPL, NVIDIA NVML (Win/Linux), macOS IOReport "Energy Model"
      (GPU/CPU Energy). Hotkeys moved to Ctrl+Shift+O (overlay) / Ctrl+Shift+L (save) - P and S are game keys.
      First-time log lines "[gfx] Metal/WebGPU GPU timestamps: on". UNTESTED on Mac: Metal counters, IOReport.
- [ ] macOS CPU power: IOReport "Energy Model" mJ channels (ECPU, PCPU, CPU Energy, GPU) read 0 J on the M5 (6 Dec); only "GPU Energy" (nJ) counts. Find the source powermetrics uses (other group / PMP) later.
- [ ] Power on Windows AMD/Intel (ADLX / IGCL), WebGL timer ext. (Web recordings download: done 8 Dec.)
- [ ] Next (old): per-step GPU time on Metal without the split mode (MTLCounterSampleBuffer at stage boundaries; separates
      waiting from work - the "present 3 ms" question), WebGPU timestamp-query, macOS power (IOReport), Windows power,
      game-side markers documented (FrameProfiler::Scope s(ctx.profiler, "AI")), events on the timeline (level load,
      hot reload), web build: overlay works, recordings download (exports://) - check.
## Things the goals need (from the "not on the list" table, 5 Dec)
- [~] Shader pre-compilation + pipeline caching (8 Dec): the gfx renderer's program cache (Vulkan VkPipelineCache with
      a validated header) was never switched on in the game path - now IRenderDevice::SetFiles -> UseProgramCache
      (cache://gpu/vulkan-<vendor>-<device>.bin). llvmpipe keeps an empty cache (56 bytes); check the first-frame
      time on the 7900 XTX. Left: Metal binary archives, GL program binaries (GL 4.1+, not WebGL), build-time compiles.
- [ ] Streaming: textures, meshes, audio, level chunks (load only what the camera needs).
- [~] Power + frame pacing: 8 Dec display.backgroundFps (default 15) caps the frame rate while the window is unfocused
      (not verifiable under Xvfb without a window manager - check on a desktop). Left: dynamic resolution, idle in
      menus (game decides), stable frame times.
- [ ] Asset compression: BC7/ASTC via Basis Universal, meshoptimizer, Opus audio ("more games in the same disk").
- [x] Budgets as data (8 Dec): game://budgets.txt ("name = limit", "peak name", "asset .png = 64 MB"), checked
      live by the profiler (overlay rows red + "N OVER BUDGET", log on break/recover every 2 s), saved in recordings;
      tools/budgets/check_budgets.py checks recordings + asset folder (exit 1, per-kind sizes, largest files).
- [ ] LOD + stand-ins: automatic mesh simplification, octahedral impostors.
- [x] Determinism + replays (8 Dec): core/Replay.hpp, --record FILE / --replay FILE. Engine plays recorded frame
      times + seed + fixed Hz, input module records/replaces its state (keys, mouse, wheel, window, pads), engine
      hashes every Transform per frame -> desync report (frame of the first one). Turbo Racers: 700 windowed frames
      with menu + driving input replay with no desyncs; headless too. Web build compiles (C stdio file).
      Left: text-input events, compression (~580 B/frame now), a perf-test runner over recorded runs, seek/rewind.
- [~] Resource monitor (8 Dec): profiler rows memory: process/textures (MB), render: textures, world: entities,
      assets: loaded; tools/profiler/compare.py A.json B.json (regressions, exit 1). Visualiser: core/DebugDraw
      (Ctrl+Shift+V), Box2D shapes/joints. Left: memory per module, power, BVH/probe/overdraw views.
      Was: Resource monitor: live overlay + recordings (frame times, CPU/GPU per pass, memory per module, draws, power)
      comparable between builds (regressions as diffs). Visualiser: BVHs, physics shapes, probes, VIS cells,
      overdraw, LOD - toggled live. Grows into an editor eventually.
- [~] Accessibility + input latency (8 Dec): core/Subtitles (Say/Caption, reading time, fade, wrap, backdrop) drawn by
      the render module; sounds caption themselves from Fluent "sound-<file>" (Turbo: locale/en/captions.ftl);
      settings accessibility.subtitles (Off/Dialogue/+sounds), subtitleSize, subtitleBackground, reduceMotion
      (games read it), display.lowLatency (no render thread). Remappable controls existed. Verified on Turbo (Xvfb).
      Left: colour-blind filters (post-process matrix in every backend), UI text scale, screen reader hooks.
- [~] Screenshots: 8 Dec F12 in any game (RenderFrame::capture -> GL glReadPixels / gfx ReadbackLater -> PNG in
      screenshots://, unique names). Checked under Xvfb: GL identical to the screen, software max 1 off.
      PNG encoding runs on a helper thread (~100 ms at 720p, no hitch). Left: HDR (OpenEXR), tiled captures, photo mode.
- [~] Animation helpers: 8 Dec core/Tween.hpp (Penner easings, Tween<T> with delay/loop/ping-pong, Curve<T> linear or
      Catmull-Rom keyframes, tested). Left: timelines (sequences of tweens with events), UI transitions, skeletal later.

## CRT emulation - stages agreed (5 Dec) vs built (gfx/Crt.hpp)
- [x] Beam: soft spot widening when bright, scanlines; [x] masks (grille/shadow/slot); [x] persistence per channel;
      [x] convergence, halation; [x] curvature, vignette; [x] rolling hum bar; [x] beam simulator (BFI).
- [ ] Signal stage: NTSC composite colour bleed + dot crawl (optional), bandwidth blur, ringing at sharp edges
      (Cathode-Retro, MIT upstream, is the reference to study).
- [ ] Interlacing + flicker; real phosphor shapes/colours; chromatic aberration; glass reflections; rounded
      corners; picture wobble; static, small signal dropouts.

## Engine features (user wishlist, not yet started)
- [ ] 3D + VR groundwork with OpenXR.
- [ ] 3D physics: Box3D with modifications (Jolt was the alternative discussed), Source-engine style feel (like
      Voices of the Void's direction) - "don't impose unneeded work". Behind IPhysicsWorld3D; our game-feel layer on
      top (player movement as a kinematic controller, prop grabbing, impacts, ragdolls, vehicles). Separate optional
      modules: XPBD for cloth/hair/soft bodies, SPH/FLIP fluids on GPU compute.
- [ ] Particles (GPU compute simulation + sorting) and froxel volumetric fog (god rays, lit fog).
- [ ] Crowds (user: "a guy on twitter comparing his C solution to unity ... thousands of NPCs doing the same animation
      ... 100+ FPS and unity barely a couple"): thousands of NPCs at 100+ FPS via vertex animation textures + instancing, per-instance time offsets,
      animation LOD to fewer bones / flat stand-ins.
- [ ] Precompute: path-traced lightmaps, probes, AO, reflection captures (shares code with the real-time tracer);
      distributed baking over a trusted LAN - deterministic jobs split by lightmap chart / probe batch, so any machine
      gives the same result and work can be checked.
- [ ] Networking + local multiplayer + split screen (interfaces designed in Part 1: INetTransport, NetSession,
      EcsReplicator, LocalPlayerInput, SplitScreenViewports; Loopback transport first).
- [x] 2D/3D audio with entity emissions; separate spatial module (9 Dec, see 27).
- [ ] Tools UI: in-engine overlay on our own UI module (HTML/CSS-like flex layout).
- [~] glTF import (8 Dec): core/Json (RFC 8259 reader, safe accessors), core/Math3D (Vec3/4, Quat, Mat4, Aabb,
      Frustum), core/Gltf (.gltf/.glb, data URIs, sparse, quantized, strides, materials, samplers, images, nodes,
      skins, cameras, animations LINEAR/STEP/CUBICSPLINE). gltf_info tool. 11 Khronos samples load (incl. CesiumMan).
      Tests + fuzzed. Left: morph targets, Draco/meshopt, .blend/.usd (below).
- [~] 3D renderer (8 Dec 18:20): Render3D API (IRenderer3D service: meshes, view targets, lights, shadows, explicit
      view/projection for XR eyes), Renderer3D front end (frustum culling, texel-snapped sun shadow fit, sorting),
      GL/WebGL backend GLScene3D (GGX metal-rough, normal/occlusion/emissive maps, hemisphere ambient, 8 lights,
      3x3 PCF shadows, 64-joint skinning, alpha mask/blend, double-sided), Model3D asset (.gltf/.glb loader),
      apps/model_viewer (orbit, animations, --no-shadows/--yaw/--pitch). Verified Xvfb: Box shadows (A/B diff),
      CesiumMan skinned+textured. Left: gfx backends (Vulkan/Metal/WebGPU/software), LOD, scene manager/BVH,
      ECS components, stereo/XR targets, point-light shadows.
- [ ] Asset import: USER asked for "default loaders for .blend and .usd". My proposal (not agreed yet): glTF first;
      USD via a light reader (TinyUSDZ); .blend via headless Blender -> glTF cached by file hash (.blend has no
      stable format), so "drop a .blend in assets" still works.
- [x] Localisation (8 Dec): core/Localisation.hpp - Fluent subset (messages, terms, attributes, placeables, select
      on variables / NUMBER with CLDR plural rules for en-like, fr/pt, ru/uk, pl, cs/sk, ar, ja/zh/ko, exact numbers,
      NUMBER fraction digits + decimal comma per language, multi-line values, junk recovery with line numbers),
      fallback chain (en-GB -> en -> default), Missing() report. Engine loads game://locale/<lang>/*.ftl, setting
      general.language (Auto = LANG). UI: l10n="id" / data-l10n-id; settings screen translatable (settings-*).
      Left: Turbo Racers text in .ftl when unparked; web language from navigator.language; bidi isolation marks.
- [x] (= item 25, 8 Dec) UI layout module: retained tree, HTML/CSS subset (boxes, flex, text styles), maybe Yoga for flex maths -
      fixes "menus don't fit ECS" from the Part 1 reflection.
- [ ] Mods overriding game assets (overlay mount, opt-in).

## Games / built-in experiences (LATER - after the base)
Agreed order then: terminal game -> visual novel -> (split-screen + networking) -> 3D foundation -> OpenXR mascot.
- [ ] WarGames (1983) homage terminal - an homage, not a copy: our own computer name, game titles and lines; none
      of the film's dialogue or logos. Start with a one-page design (name, rules, look, sound) before code.
      Visual: CRT, vector world map with glowing missile arcs, teletype text. Strike: perfectly round expanding
      circle computed per pixel, bright core at once + slow halo spreading/fading, additive into HDR, multi-pass blur
      spilling over map lines. Sound: crisp low hum (40-60 Hz sine + quieter harmonics for laptop speakers, soft
      attack, long tail; stacked strikes slightly detuned so they beat into a drone). Sonification: every simulation
      event makes a sound (pitch from data), teletype ticks, disk/tape chatter, status lights blinking in step -
      sound and visuals driven by the same events on the event bus. Keyboard clatter, modem handshake, chirps, all
      synthesised. Game: deterministic strike/counter-strike/escalation sim; the AI plays thousands of games on the
      job system to reach the "nobody wins" conclusion on screen.
- [ ] Visual novel (Ren'Py-like): English-like script language modelled on Ink / Yarn Spinner (scenes, choices,
      variables, conditions, jumps, `show alice happy at left`, `play music rain`), compiled to a small bytecode
      (same on desktop + web). USER asked for "higher level languages like python or straight up json or an
      English-like text file with a decision tree + media". My proposal (NOT yet agreed): English DSL as the main
      language, JSON accepted, Python avoided (heavy on the web), Lua/Wren later - OPEN, ask before building.
      Its dialogue system becomes the mascot's conversation layer.
- [ ] 3D/VR mascot NPC (original design, OpenXR): hair (guide strands + interpolation, TressFX style), cloth
      (XPBD), skin (subsurface scattering + soft-body where visible); brain behind IDialogueModel (local llama.cpp
      or an API); voice distinctive but obviously synthetic, original (Miku "inspired by" only - Crypton's
      character/voicebank not copied), fully consented: our own parametric/formant synth or a consenting actor,
      never a cloned real voice. Built piece by piece: static model, animation, cloth, hair, dialogue, voice.

## Turbo Racers / Part 1 leftovers
- [ ] (asked 16 Dec, user skipped: not started) Cloth model candidate for the mascot (user 6 Dec): NEDO, Neural Deformable Optimizer (Zhou, Zhou, Cao, Macklin,
      Chen) - https://zhoujingyu.com/nedo/ , https://github.com/zhojyu/nedo (Apache-2.0). ML-based deformable/cloth
      simulation, ~110K-parameter network (user), self-supervised; demos: garments on moving bodies, cloth on spheres,
      robot folding, volumetric elastics. Public repo is a simplified release (no training code yet; Linux + CUDA 12,
      PyTorch checkpoint). Plan: read the paper, then run its network through our own ML module (.mnn + gfx kernels -
      a 110K net is tiny for the GPU) instead of PyTorch; compare with XPBD cloth on cost per watt and quality.
- [ ] User to confirm on macOS: DualSense + clean quit (GameController backend).
- [x] Ctrl+Cmd+F unreliable (user 22:34; user confirmed fixed 22:46; 22:50 replaced by native fullscreen): macOS's own shortcut + lost key-ups while Cmd held. Fixed 22:40 (untested):
      RgfwWindow tracks key state itself, releasing Cmd releases keys pressed with it, focus loss releases all;
      OwnFullscreenMac sets NSWindowCollectionBehaviorFullScreenNone so macOS no longer answers the shortcut.
- [ ] Firefox 'file:///' security message: ask which browser / when it appears.
- [ ] Optional: 'R' gear on the HUD; macOS .app bundle with icon and "Turbo Racers" name; PPO tuning;
      per-agent reward shaping for pack racing.
- [x] Pause menu with volumes (user://settings.txt) - moves to config:// with the file I/O work.

## Done (Part 1, for reference)
- Design document PDF (52 pp) submitted 3 Dec; engine + game + web build + threads + C++ trainer + menu.

## macOS issues reported 5 Dec 18:16 (user's Mac, --renderer gl; gfx has no Mac presenter yet) - fix next session
- [x] (21:05 REPLACED by an FPS limiter on user's request: EngineConfig::maxFps, --max-fps, Turbo Racers menu 'FPS LIMIT' 30/60/75/90/120/144/165/240/360/UNLIMITED saved as fps_limit; PaceMac removed. Web: limiter is a no-op - could skip rAF frames. 20:59 user: still 120 with vsync, 950 without. Earlier: 20:53 user: base M5 MacBook Air = 60 Hz panel, still 120 fps -> NSOpenGL swap interval ignored. 21:00: RgfwGLContext::PaceMac detects presents < 0.75 period for 60 frames and paces to NSScreen.maximumFramesPerSecond, logs once. UNTESTED. Earlier: HUD fps now counts frames per 0.5 s - the old 1/dt average wandered by itself; user to confirm a steady 120 on ProMotion) VSync does not hold one rate: fps wanders around 120. Check whether the display is 120 Hz ProMotion (variable
      refresh: then it is expected and we should cap/pace to a steady rate), and that the GL swap interval /
      CVDisplayLink pacing is applied (RGFW swapInterval on macOS).
- [x] (CONFIRMED by user 20:53; RgfwWindow::SetFullscreenMac = borderless + screen frame + presentationOptions HideDock|HideMenuBar, restores style/frame; syntax-checked with stub headers in scratch/macstub) Fullscreen is not real fullscreen: the menu bar stays visible, so the window content is pushed down and the
      control hints at the bottom fall off screen. Use native fullscreen (toggleFullScreen / NSWindowStyleMaskFullScreen)
      or a borderless window at the screen frame with the menu bar and Dock auto-hidden (presentationOptions);
      size the canvas from the content rect / backing scale, not the screen.
- [x] (CONFIRMED by user 20:53) Clicking the app's menu-bar item freezes the game until you click elsewhere: AppKit runs its own modal
      event-tracking loop for menus and our main loop (driven from the main thread) stops. Fix: drive frames from a
      timer/CVDisplayLink registered for NSEventTrackingRunLoopMode (or common modes), or run the game loop on its own
      thread with the window on the main thread. Same root cause will hit window resizing (live resize).
      Fix as written: EngineContext::pumpFrame -> IWindow::SetBlockedPump; RgfwWindow (macOS) has a CFRunLoopTimer in
      the common modes (60 Hz) that runs a nested engine frame when RGFW_pollEvents has been stuck > 20 ms; the nested
      frame skips the autorelease pool + event polling (PlatformModule::m_pumping). If it misbehaves: check that the
      timer fires in NSEventTrackingRunLoopMode, and that GL swaps from the timer are accepted.

## User requests 8 Dec 17:54
- [x] Text UI input (8 Dec 19:10): core/TextEdit (UTF-8 caret/selection, char/word/line moves, Shift-select,
      Backspace/Delete (+Ctrl word), Ctrl+A/C/X/V/Z/Y/Shift+Z, per-word undo, maxlength, password, multiline Up/Down;
      Cmd/Alt on macOS), IClipboard service (X11/Win/mac via RGFW; web: writeText + paste events; terminal: OSC 52 +
      bracketed paste -> PasteEvent), UI <input>/<textarea> (value, placeholder, maxlength, type=password, rows; click
      caret, drag select, double-click word, Shift+click, blinking caret, selection highlight, horizontal scroll),
      UiTextChangedEvent, Enter submits (action or "submit"), Escape leaves. Verified with xdotool + real X clipboard.
      Left: on-screen keyboard (gamepad/touch), mobile web soft keyboard (hidden <input>), IME composition, web paste e2e test.
- [x] Box3D backend (8 Dec): modules/physics3d, IPhysicsWorld3D (sphere/box/capsule/hull/mesh, rays, contacts, sensors).
      Left: joints, character mover, height fields, debug draw 3D lines, threads (task callbacks).
- [ ] 3D designed for XR: per-eye views (explicit view/projection, asymmetric frusta), stereo targets, pose input.
- [~] Media codecs (8 Dec 20:05): core IMediaCodecs + modules/media (stb_image decode of 9 formats, stb_image_write
      PNG/JPG/BMP/TGA encode), used by render textures and models. Left: audio decode + streaming (move miniaudio's
      decoders behind it), video (pl_mpeg / dav1d), screenshots through it. No FFmpeg (LGPL/GPL).
- [~] gfx 3D (8 Dec): software, Vulkan, WebGPU, Metal mesh passes done (Metal untested on hardware: run
      gfx_tests on the M5). Kept meshes by key/version done (8 Dec 20:40; space of
      deleted/resized meshes is not reclaimed yet, as textures). LOD done (SetLods + SimplifyMesh, 8 Dec 20:55;
      auto LODs in the model loader DONE 9 Dec (ModelLoadOptions; 2 levels above 2000 triangles); left: cross-fade, quadric simplifier). Scene BVH done (core Bvh + Scene3D, 8 Dec 23:25).
      VR interface + simulator + body solver done (8 Dec 23:55). OpenXR backend v1 done (Windows GL, 9 Dec;
      untested on hardware). Vulkan binding DONE 14 Dec (untested on a headset; export path tested on llvmpipe) - plan was (9 Dec): (1) lib/gfx: a process-wide VulkanSetup hook set
      before the Renderer exists (extra instance/device extensions, physical-device picker callback given the
      VkInstance) - OpenXrVr fills it from xrGetVulkanInstance/DeviceExtensionsKHR + xrGetVulkanGraphicsDeviceKHR
      (XR_KHR_vulkan_enable; enable2 later); (2) IRenderDevice::NativeGraphics() (instance, physical, device,
      queue family/index) for XrGraphicsBindingVulkanKHR; (3) gfx frame graph "export" step: copy/blit a view image
      (heap buffer, RGBA16F linear) into an external VkImage (the acquired XR swapchain image, R8G8B8A8_SRGB) inside
      gfx's own command buffer (blit converts + sRGB-encodes), the hook acquiring before Execute and releasing +
      xrEndFrame after; (4) Metal: none (no OpenXR on macOS; visionOS needs its own CompositorServices backend). Then map XR_EXT_hand_tracking, XR_FB/META/HTC/BD body tracking
      (no cross-vendor body extension; XR_FB_body_tracking upper body DONE 9 Dec, META full body / HTC / BD left) and Vive/SlimeVR trackers (XR_HTCX_vive_tracker_interaction DONE 9 Dec: roles -> VrTracker, body roles feed SolveBody, viewer shows them;
      XR_MNDX_xdev_space left) onto VrBody / VrTracker; passthrough XR_FB_passthrough + environment depth
      (XR_META_environment_depth) for AR occlusion), avatar retargeting VrBody -> glTF skin, desktop mirror.
      Also: discard op DONE 9 Dec (Op::Clip / ClipIfNegative: WGSL discard, MSL discard_fragment, SPIR-V OpKill at the end, software kill register; GfxScene3D mask materials use it; shadow passes of mask materials still solid), GPU skinning in gfx.

## Gaussian splats (9 Dec)
- [x] v1: .ply/.splat, GL renderer, CPU counting sort reused across small moves, SH up to 3, model viewer.
- [x] Sort on a job thread (double-buffered order; 9 Dec). [ ] per-view sort when eyes differ a lot.
- [ ] gfx backends (Vulkan/Metal/WebGPU/software): compute preprocess + GPU radix sort (WebSplatter-style
      wait-free scan for WebGPU), opacity-aware culling, tile/compute rasteriser option.
- [~] Compression: SPZ v1-3 DONE 9 Dec (core ParseSpz, IMediaCodecs::Decompress gzip/zlib/deflate via stb; test + fuzz). LEFT: SPZ v4 zstd, and: SPZ (v1 float16 positions, v2 3-byte quats, v3 smallest-three quats, v1-3 gzip, v4 NGSP header
      + TOC + per-attribute zstd streams; MIT reference: nianticlabs/spz load-spz.cc) - decompression through
      IMediaCodecs (add Inflate/Zstd to the media interface, stb zlib + zstd decoder backends), quantised GPU layout (half covariance, 8-bit SH; aras-p style chunks),
      SH degree cap setting, pruning tiny/transparent splats at load.
- [ ] LOD for huge scenes (octree of splat clusters), streaming; foveated splat density in VR.
- [ ] Splats in Scene3D (bounds in the BVH), real-scale placement option in the viewer, lighting/relighting.

## User 16 Dec 14:09 — fit before testing (in order of importance; rest planned)
1. [x] GL >64 joints (joint texture) - 14:20.
2. [x] (14:40, network = reference to 1e-6 on soft/Vulkan/Metal; LEFT: garment meshes on skinned characters (body mesh / capsule colliders from bones), self-contact, perf (fuse layers, fp16, fewer iterations)) NEDO neural cloth (approved): check licence of code + weights, convert checkpoint, run with gfx kernels, compare with XPBD in lab3d.
3. [~] (14:42 DONE: sun shadow rays, glossy reflections with fovea/roughness budget, BVH of nearest draws. LEFT: AO, TAA/accumulation+denoise, TLAS/BLAS instead of rebuild, refit for skinned, lightmap/probe baking path, adaptive "what benefits" selection beyond roughness+fovea) RT in the 3D scene: shadows/AO, then reflections; "selective/foveated RT": pick objects/regions that benefit (glossy, near centre of view) and trace those at higher rate, rest raster; full-quality RT path for baking lightmaps/probes. TAA (depth/velocity prepass) also feeds RT denoise/accumulation.
4. [ ] PBR extension textures, refraction, iridescence, anisotropy, dispersion; native BC7/ASTC uploads; WebGPU native textures; indirect draws; hair ribbons.
5. [ ] Video phase 2 + FFmpeg on Windows/macOS too (dlopen/LoadLibrary of a user-installed or optionally vendored LGPL FFmpeg, off by default).
6. [ ] L4: packager/installers, API docs, tools overlay, TAS record; audio streaming per cell.
7. [ ] CI: more elaborate per-component/feature tests (plan first).
8. [ ] Networking: IPv6 + direct P2P over the internet (hole punching / UPnP-PCP when firewall allows); join by QR code (generate + scan with camera).
9. [ ] UI: use Ladybird (BSD-2) as a reference for CSS behaviour (inline formatting, float, vertical-align, writing-mode).

### Plans for the rest (16 Dec 14:43)
- TAA: jittered projection (Halton 2,3) + a velocity/depth prepass (one extra raster pass writing view-space depth + motion, RGBA16F)
  only when TAA is on; resolve kernel: reproject history, YCoCg neighbourhood clamp, 0.9 blend; also feeds RT reflection
  accumulation (temporal reuse of 1 ray/pixel at half rate) - the "upscaled mode" (render RT at half res, TAA upsample).
- PBR extension textures: add texture slots 5..9 to extended passes (clearcoat, clearcoat roughness, sheen, transmission,
  specular); refraction via screen copy (blended pass reads the opaque colour image); iridescence (thin-film Fresnel,
  Belcour 2017 approx), anisotropy (GGX aniso with tangent), dispersion (3 IOR taps on refraction).
- Native BC7/ASTC: KTX2 transcode target chosen from device caps (BC7 desktop, ASTC Apple/mobile) + gfx texture formats
  in all backends; WebGPU textures natively (no RGBA8 expand). Indirect draws: MeshPass count buffer -> real
  drawIndirect in Vulkan/Metal/WebGPU (now emulated). Hair ribbons: camera-facing strips from XPBD strands.
- Video phase 2: VideoToolbox + CVMetalTextureCache (Mac), Media Foundation IMFSourceReader + DXGI (Win), FFmpeg Vulkan
  hwaccel (Linux), WebCodecs (web), WebM demux (nestegg, BSD), VUI colour matrix; encode later.
  FFmpeg on Win/Mac: same dlopen layer (LoadLibrary avcodec-*.dll / dlopen libavcodec.*.dylib incl. Homebrew paths),
  optional vendored LGPL shared build off by default (packager option), never statically linked.
- L4: packager (zip/AppImage/dmg/msi via zig-built tools), API docs (doc comments -> static HTML), tools overlay
  (in-game panels: stats, entity inspector, console, TAS record), TAS record mode, audio streaming per cell.
- CI: per-module feature matrix (render each lab3d scene headless on gfx + pixel stats, NeDO / RT / fog numeric checks
  on GPUs, net soak with loss, fuzz minutes per run, perf regressions per metric with thresholds).
- Networking: IPv6 dual-stack sockets in ENet transport; direct P2P over the internet: STUN-like reflection via a tiny
  relay/lobby service + UDP hole punching, UPnP-IGD / PCP port mapping when allowed, relay fallback; join by QR code:
  encode "macro://join?addr=..&key=.." (QR encoder in core, camera scan via platform camera + decoder (zxing-cpp Apache-2.0 or own)).
- UI: Ladybird (BSD-2) as behaviour reference for inline formatting (line boxes), float/clear, vertical-align, writing-mode.

## User 16 Dec 16:45 ideas
- [x] gfx std lib (lib/Math.hpp, lib/Nn.hpp Linear/LayerNorm) + effects/ folder (f4e894c).
- [ ] GLM brief sent (docs/research/briefs/2026-12-16-glm-research.md): A IR passes (magic-number division, zero-div/range analysis), B BEAM autotune, C ggml-vulkan, D sim tricks, E toon skin first, F std lib + game utils, G layout review. Act on reports when relayed.
- [x] Reports A–G received 18:49, saved in docs/research/reports. Done: G sim/ split; E toon v1 (ramp/band/rim/hull); A bench.
- [ ] A: read BenchBoundsChecks on xtx CI -> if guards cost >5%: per-buffer 'proven in range' bit in the program key (interval analysis from ThreadId/Loop bounds vs current words; recompile only when the bit flips). Else drop range analysis; do LICM/strength reduction of index maths instead.
- [ ] E next: SDF face shadow (needs face SDF texture + face forward per draw), constant screen-width outline, GL toon path; realistic v1 = pre-integrated skin LUT (Burley profile).
- [ ] F: lib Hash pcg3d/4d, Noise (OpenSimplex2 CC0), Colour (sRGB/ACES/AgX/PBR Neutral/OKLab), Sampling, Pack (octahedral, fp16, int8 xor-0x80), Sdf, Quat; RMSNorm in Nn; game utils: slotmap pool (zlib design), timers (Bevy-style), event double buffer, FSM deferred transitions.
- [ ] B: BEAM needs a workgroup-size knob in backends (fixed 8x8 now) + timing protocol (min of 3, 3x-leader abort, L2 flush); background search with per-frame budget; key incl. driver version.
- [ ] C: NeDO fp16 weights (-40% traffic), horizontal fusion of heads; IR shared memory + barriers is the prerequisite for tiling.
- [ ] D: SDF body collider (atomic-min FloatFlip) for long hair/cloth; inertia scaling in a character frame for cloth; check SpringBones vs VRM centre-space inertia.
- [ ] (old) After reports: IR pass work, runtime BEAM search (needs knobs: unroll, outputs/thread; later shared memory/subgroups), toon skin shading (ramp, SDF face shadow, rim, outlines), game utils (serialisers, timers, tweens, FSM, pools), reduce std dependency later.

## gfx backend plan (17 Dec, user priority: gfx first)
- [x] Range analysis drops provable bounds checks (c9c580b). [x] IDiv/IMod (a2f2b9f).
- [x] (7621f33: Shared + auto barriers, groups of 64 along x) Workgroup level: IR ops LocalId / GroupId / GroupSize, `Shared(name, words)` (workgroup array, float4 slots), SharedLoad/SharedStore/SharedAtomic, Barrier (workgroup scope, memory+execution). Compute(name, gx, gy, ..., groupSize{8,8} default) -> SPIR-V LocalSize from group, Workgroup storage class + OpControlBarrier; MSL threadgroup + threadgroup_barrier(mem_threadgroup); WGSL var<workgroup> + workgroupBarrier(); software: run a group's threads in lockstep phases split at barriers (interpreter per phase). Limits: WebGPU 16 KB / 256 threads, Metal 32 KB, query Vulkan maxComputeSharedMemorySize. Barrier inside divergent control = UB: only allow at top level (validate).
- [ ] Subgroups (optional cap): SubgroupAdd/Max/Min, Shuffle/ShuffleXor, Broadcast, Ballot; SPIR-V GroupNonUniform*, MSL simd_sum/simd_shuffle, WGSL `subgroups` feature (Chrome 134+). Fallback: shared-memory tree.
- [ ] fp16 storage: Load/Store half pairs (pack/unpack in IR), `shader-f16` / VK 16-bit storage / Metal half.
- [~] (Vulkan KHR 16x16x16 f16 done 76ae29c, Metal simdgroup done; Metal 4 tensor ops + autotune pick left) Cooperative matrix / tensor ops: IR MatMulTile(A,B,C) on 16x16 (8x8 on Apple simdgroup_matrix) tiles: VK_KHR_cooperative_matrix (7900 XTX: RDNA3 WMMA fp16), Metal simdgroup_matrix (all Apple GPUs), Metal 4 tensor API (MTLTensor / mpp tensor_ops matmul2d, M5 neural accelerators in GPU cores) - VERIFY the "~2x fp16" claim + API names before building. Fallback: shared-memory tiled loop.
- [ ] Then: NeDO dense layers on tiles (fused 96-wide, fp16 weights), workgroup-size knob + BEAM search (report B), LICM/strength reduction.

## After 19 Dec 04:34
- Fix the 5 ci-off TAS scripts (see HISTORY 04:34).
- Verify on device: hand angle (-40 default; tune via menu), walk/teleport, distant face (alpha mips). If face still missing: check culling bounds of skinned meshes / Blend sorting.
- GL backend: same mip-alpha fix in its shader.

## 21 Dec
- DROPPED (user 23:29): runtime-loaded 3D plugin for the VN - all backends do 2D+3D; the VN build includes everything.
- CLI: done for host/ui_demo/lab3d/model_viewer/audio_lab (CommandLine + examples, --help common / --help-all, --list-settings). vr_lab already used CommandLine (add Examples).
- Guide docs: docs/guide/ 01-06 + examples/stars (+ tests/tas/example_stars.tas).
- Controllers: full DS4/DualSense/Xbox/Steam Controller 2 support (gyro, touchpad, lightbar, adaptive triggers, BT haptics): proposal = vendor SDL3's gamepad + HIDAPI drivers as a backend; Steam Input backend when running under Steam (needs SDK path). Ask user.
- Touch controls: built-in virtual sticks/buttons layout (per game, settings-backed).
- Cross-machine networking (LAN discovery) + P2P rollback through NetModule (NetModule only does client-server).
- Imposters: look at needle-tools/image-3d format.md (fetch limited 21 Dec).

## From 21 Dec 19:00 (user)
- [ ] Voice: libopus vendored, voice channel, voice as a SpatialEmitter (HRTF, proximity, occlusion), push-to-talk / VAD, mute per player
- [ ] LAN discovery beacon; invite code + QR; UPnP/NAT-PMP/PCP port mapping; IPv6 direct
- [ ] RollbackSession driven by NetModule (P2P)
- [ ] steam module (-Dsteamworks_sdk=PATH, flat API, app 480 for testing): identity/friends/avatars, stats/achievements, Networking Sockets transport, lobbies, Steam Input gamepad backend, UGC for the mod manager
- [ ] Mods: mod.json + asset mods via mods://, then wasm logic runtime + capability API, `macro mod` CLI (new/build/run/pack/validate/publish), mod manager UI over IModSource (local, Steam Workshop)
- [ ] CI: periodic heavy runs on all machines for full comparison; glTF coverage verifications across hundreds of models; finish the last ~5 glTF features
- [ ] GLM leftovers: ui_demo GL screenshot missing; render-validate gallery slow on software; clean render-validate rerun
- [ ] Wide PrefixScan (decoupled look-back or more groups per block); GLM stage 2 (GTAO, POM, TAA, terrain); HW ray queries (TraceRay node)
- [ ] (AFTER the coursework, 4 Jan) Cache misses average ~30% in CI perf counters: investigate (which jobs, L1 vs LLC, data layout). Other pure optimisation work also waits until then.
- [ ] User: create ~/.macro-ci/p2p-shared.key (openssl rand -hex 32), same file on every CI machine, to enable the p2p job.
- [ ] Browser transports: confirm order SSE(Datastar-style) -> WebTransport -> WebRTC (browser P2P only).
- [ ] Net perf next: Poly1305 is now the biggest crypto cost (0.58 ms/MB, scalar); Windows USO/URO (UDP_SEND_MSG_SIZE / UDP_RECV_MAX_COALESCED_SIZE), macOS batching; pacing + better congestion control for real links; ack-only packets still one sendto each.
- [ ] Mesh routing from netsim findings: relay budget per node + spreading (one node relays 441 routes); rendezvous
      relay server fallback (hostile: a third of pairs unroutable); a fan-out helper (players with good uplinks or the
      host forward for thin-uplink players); reliable events + voice in the workload; churn (joins/leaves, moving interest).
- [ ] net_sim cost superlinear (256 -> 512 p2p: 27 s -> 124 s): profile.
- [ ] Characters (report E ranking): 1 predictive walk cycle (Holden exact spring trajectory, whiskers at footfall
      phases, footholds on tread centres, stride warping) 2 inertialization transitions + foot lock 3 avatar IK-target
      snapshots (smallest-three quats, root-relative positions, distance tiers 10/5/1 Hz) 4 parameter system (256-bit
      budget) + OSC bus 5 contacts (tag senders/receivers) 6 face/viseme/eye (Unified Expressions names, 15 visemes)
      7 PhysBone-grade spring bones (limits, grab/pose) 8 tracking-type fallbacks 9 world interaction (grips, doors,
      rails) 10 two-avatar kit (bumps, hand-holding, hugs). Probe additions: batched rays with normals + no-hit,
      sphere casts, overlaps with relative velocity, interactable hinge queries, avatar collider registry.
- [ ] ThinkPad runner: add to netsim machines once it reports (an unlisted shard is never run; a listed offline
      machine leaves its shard unrun).
- [ ] Check CI p2p after the fixes; if a Mac never answers inbound, allow net_probe in the macOS firewall.
- [ ] CI p2p oddity: m5-air -> xtx-linux IPv4 showed 45.5% ping loss with the 8 MB transfer fine (pings share the
      process with a second, dead candidate? or xtx busy building) - look at the next runs.
- [ ] Net next: LAN discovery beacon + invite codes; UPnP / NAT-PMP / PCP; rendezvous + relay server binary (the
      p2p-relayserver mode, for real); MTU probing; voice transport; Windows source-address (WSARecvMsg/IN6_PKTINFO).
- [ ] CI: run macro_relay on one runner (address in its sealed p2p entry) and have the others `net_probe --join` it
      (rendezvous + relay across real machines; later the Starlink machine joins too).
- [ ] macro_relay / servers: wait on the socket instead of a 1 ms sleep loop (idle power); room limits / auth tokens.
- [ ] Projectile system (AuthoritativeSim.md): SoA ballistics + atmosphere field, swept segments vs BVH/heightfield on
      the job system, hitbox history + lag compensation, fire events + impacts replication, 7.5k-bullet benchmark;
      server tick loop with timestamped input buffers + socket wait; emulator scenario of 100 players firing.
- [ ] Split candidates (codehealth): modules/ui/src/Document.cpp (4.8k code lines), tests/module_tests.cpp (3.7k), tests/gfx_tests.cpp (3.7k).

## GLM report F (23 Dec, docs/research/reports/2026-12-23-F-gfx-performance-per-watt.md) - gfx perf per watt
- [~] F1 Linux GPU watts + clocks per op: counters.py now prefers power1_input (gpu0 read 0 J), CI prints the telemetry
      files it found; next: gpu_metrics blob, an A/B run with profile_peak (median 526 vs min 712 GB/s = DPM ramping).
- [~] F2 matrix path: register prefetch A/B measured slower on xtx (18.5 vs 28.3 TFLOPS) - removed 24 Dec. f16 staging packing still open.
      fp32: double-buffered staging. (t128 lost on occupancy: check VGPRs with RADV_DEBUG=shaderstats first.)
- [ ] F3 depth export: MRT second output from the lit pass instead of re-running opaque draws; it breaks the lit
      chain (heap copy-out/in per material group); depthFull can stay RGBA16F-sized.
- [ ] F4 raster chain lives in one native image until present / readback; driver copies for pure buffer copies.
- [x] F5 (light form) KernelGraph::flatFrom: the lit pass's material varyings (6..13) are flat on SPIR-V / MSL / WGSL - no interpolation; reading the record in the fragment stage instead would also cut the attribute traffic (later, if CI shows the lit pass varying-bound).
- [x] F6 subgroup ops: Op::SubgroupAdd (SPIR-V / MSL / Slang), op_bench shared.reduce.sg A/B — read CI numbers; xtx A/B: 667 vs 576 GB/s (+16%); lib::PrefixScan group scans now use subgroups (one barrier instead of six).
- note: F7 / F8 low value (RADV already merges scalar loads).
- [ ] F7 uniforms as one uvec4 load; checked vec4 stores via a uvec4 sink; extend range analysis to drop checks.
- [ ] F8 float4 Instance / Attribute loads (LoadWord4 where Aligned4) in vertex programs (forest, VAT, skinning).
- [x] F9 FrameBuilder::CopyStorage: vkCmdCopyBuffer / Metal blit / software memcpy (28 vs 9 GB/s here), WebGPU kernel (8 float4 per thread, workgroup-strided); op_bench mem.copy8 + mem.copy.driver - were skipped on GPU (1-D grid limit 65535*8): compute steps now run in 64-wide groups on Vulkan / Metal / WebGPU and the limit is 65535*64 (24 Dec) - read CI.
- [ ] F10 software backend: tile the graph through L2, swizzled textures; JIT later.

## Future (user 23 Dec 19:46)
- [ ] Post-processing: colour grading (3D LUT) right after the tone map pass; vignette / grain / chromatic
      aberration as small kernels; auto exposure (plan 7).
- [ ] Impostors (octahedral) for far LODs - not implemented yet (LOD list above).
- [ ] Retained-mode UI renderer: a cross-platform app toolkit on the engine (it is nearly an OS already); the
      HTML/CSS renderer folds into it (mostly static documents), the DOM driven from user C++ code instead of JS,
      scrolling everywhere.
- [~] Text renderer, full: DONE own OpenType parser + GSUB/GPOS shaper, MTSDF, UAX #14, UAX #9 bidi, Arabic joining, cursive attachment,
      mirroring. Done 24 Dec too: colour emoji (CBDT, sbix, COLR v0), x-height
      snapping + pixel-row baselines for small text (x stays subpixel). Left: COLR v1, CSS direction / unicode-bidi in
      the HTML module, a bigger bake for large emoji; an SVG renderer.
- [ ] Immediate-mode UI (plan 8) and the Godot-like editor.

## Memory / SoA / testing (user 23 Dec 21:13)
- [x] ASan + UBSan + LSan run (tools/ci/sanitize.py, CI "sanitize"); core clean. [ ] gfx tests under ASan finish time /
      subset; [ ] module tests under ASan (Vulkan / GL loaders: suppressions).
- [x] subsystem_stress (ladder to the limit, heap counts, RSS, leak check). [ ] add: audio mixer voices, UI documents,
      physics bodies, asset loads, net loopback, renderer draw counts (software backend).
- [ ] Static / arena memory: frame arenas for per-frame vectors in GfxScene3D::Record (records, draws, uniforms
      re-allocated every frame), Json parse into an arena, job system Run+Wait latency (~1.5 us: spin before sleep).
- [ ] SoA audit of hot loops (particles CPU paths, anim poses, physics bodies) - most GPU data is SoA already.

## Night sky / celestial simulation (user idea, 23 Dec; after the plan-7 renderer items)
- Sun and moon positions from date, time, latitude, longitude (low-precision ephemeris formulas, ~0.01 deg) driving
  the atmosphere's sun; moon as a lit sphere with phases and earthshine, its own (dim, bluish) light at night.
- Stars from a public-domain catalogue (Yale Bright Star Catalogue, ~9k stars to mag 6.5): positions by sidereal time,
  colour from B-V temperature, brightness from magnitude, twinkle near the horizon, atmosphere extinction; Milky Way
  band; planets from orbital elements.
- Eclipses fall out of the geometry: sun disk occlusion by the moon (solar), earth's shadow on the moon (lunar, the red
  tint from the atmosphere's transmittance); sky dimming during totality.
- Multiple scattering in the sky table (Hillaire's 32x32 LUT) first - night and twilight need it.

## GPU culling follow-ups (24 Dec)
- [done 24 Dec] Vulkan indirect draws; Hi-Z occlusion culling (last frame's depth); shadow cascade culling.
- [done 24 Dec] occlusion against this frame's depth pre-pass (no lag); local shadow tile culling; GPU cluster
  build (>= 256 lights); Metal / WebGPU indirect draws.
- Later: cull the depth pre-pass itself (frustum; needs the motion pass's previous-instance indexing kept); use the
  pre-pass depth as the lit passes' depth (equal test: no overdraw shading); occlusion without a pre-pass.

## Bug: shared pre-pass depth at the far horizon (24 Dec 03:25)
- Repro: GfxScene3D::forcePrePassForTests = true, MACRO_MODULE_TEST=culling. Software: the ground / far boxes at the
  horizon row (~92 m, far 100) come out as clear colour whenever the pre-pass depth push > 0 and occlusion culling is
  on (MACRO_... NOOCC-style switch off -> fine; far = 1000 -> fine). Vulkan (llvmpipe) needs the push (>= 1e-5).
  Suspects: software raster depth near / past the far plane (no far clip? clamp?) vs the pushed pre-pass; m_depth /
  hiz rows at the horizon. When fixed: turn the 512-instance auto pre-pass on (occlusion + shared depth).

## CI issues seen 24 Dec (plan item 11)
- [ ] xtx p2p relay-only: 74-100% loss through the server (all three peers) - check the relay host.
- [~] xtx web job: Snap Chromium "SingletonLock: Permission denied" under ~/.cache - profiles now under ~/snap/chromium/common when Snap Chromium is installed; confirm on the next run.
- note: m5-air run of 2b7f1e0 was ~50% slower on every GPU op (throttled?); fp16 tensor path still 4178 GFLOPS there.

## HDR output (plan item 3, 24 Dec)
- [x] gfx DisplayOutput / Renderer::RequestHdr / Display / FrameBuilder::EncodeForDisplay (scRGB scale; Rec.2020 + PQ), TestDisplayEncoding.
- [x] Vulkan: VK_EXT_swapchain_colorspace, scRGB (RGBA16F extended linear) else HDR10 (A2B10G10R10 PQ), VK_EXT_hdr_metadata. Metal: EDR layer (RGBA16Float, extended linear sRGB, headroom from NSScreen).
- [x] Render: tone map peak = headroom (peak * ACES(x / peak)), unlit / clear pre-inversion matches; IRenderDevice::SetHdrOutput; MACRO_HDR=1 (+ MACRO_HDR_PAPER_WHITE / MACRO_HDR_PEAK).
- [ ] Try on a real HDR display (Windows + HDR on; macOS EDR screen) - needs the user.
- [ ] WebGPU: canvas rgba16float + toneMapping "extended" (check the transfer the browser expects first).
- [ ] Settings UI toggle + reading Windows' SDR white level (DXGI_OUTPUT_DESC1 / DisplayConfig) instead of a fixed 200 nits.
- [ ] Metal: refresh headroom when the window changes screen / brightness (NSWindowDidChangeScreenNotification).
- [ ] F4 (raster chain in one native image) and F10 (software tiling / JIT): deferred after the game - large, and the CI numbers do not point at them yet.

## Item 6 (24 Dec night)
- [x] VAT crowds in the RT BVH (current whole frame per instance; hash rebuilds as frames advance).
- [x] Selective reflections: RayTracingSettings::reflectionRate (benefit x rate, moving IGN noise, 1/p weights; TAA averages).
- [x] Bake tracer: gfx::BakeAo (cosine R2 rays, GPU or software), BakeVertexAo (render module) into vertex colours.
- [ ] AO bake: a vertex exactly on an occluder's face (floor under a wall) reads too open (0.8 vs ~0.5): rays start on the
      wall's plane. Offset the origin a little along the ray too, or ignore hits at t < epsilon * radius.
- [ ] AO into ambient only (a vertex AO channel instead of colour), lightmap texels, probes (then GI bake).
- [ ] Selective RT: compacted pixel list (deferred trace pass) once the lit pass writes a G-buffer; time hybrid vs every pixel on xtx.

## Item 5 video (24 Dec night)
- [x] VUI colour matrix / range from the stream (av_opt "colorspace" / "color_range"), test clips in tests/data/mp4_vui.inc.
- [x] GL: NV12 -> RGBA8 on the GPU (R8 + RG8 planes, one draw into the texture; CPU path stays as the fallback). ui_demo mounts stage:// for plain pages.
- [ ] FFmpeg Vulkan hwaccel on our VkDevice (needs a GPU with video decode: xtx) - frames stay on the GPU.
- [ ] VideoToolbox CVPixelBuffer -> Metal texture (macOS), WebCodecs importExternalTexture (web): need those machines / a browser with H.264.
- [ ] BT.2020 / 10-bit (P010) path.

## Item 8 immediate-mode UI (24 Dec)
- [x] core/ui/Imui: windows (drag, resize, collapse, close, raise, scroll + scrollbar, clipping), Text, Button, Checkbox,
      RadioButton, SliderFloat / Int, InputText (TextEdit), ProgressBar, CollapsingHeader, Combo, Tooltip, ids / PushId,
      WantMouse / WantKeyboard; Render through IRenderer2D; TestImui; lab3d F4 panel.
- [ ] Docking / tabs, tables, drag-floats, colour picker, plots (frame times), keyboard navigation, font assets (not just the debug font), DPI scale.
- [ ] Profiler panel on imui (frame time plot + the GPU step list) as the first real tool.

## Item 8 split screen / multi-window (24 Dec)
- [x] 2D: IRenderer2D::SetViewports / SetViewport / ViewportAt / ViewportToWorld (up to 4; views 2+i, scissored), TestSplitScreen2D.
- [x] Input: PlayerAction / PlayerDevices / ArrowKeysForWasd (p1.* / p2.* action maps, per-player gamepads), TestPlayerActions.
- [x] 3D: a view per player (own culling / shadows / post); lab3d key 2 demo with per-player HUD.
- [ ] Turbo Racers 2P mode (the game is parked until the user unparks it; engine side is ready).
- [ ] Multi-window: platform window list, a swapchain per window (gfx Renderer per window or AttachWindow(id)), window-tagged input.
- fixed on the way: BatchRenderer2D crashed on a draw outside any system before the first labelled one (source counter index).

## Memory & testing / path tracer (24 Dec)
- [x] ASan + LSan over the module tests (CMake + GCC), clean but the miniaudio capture context leak (fixed); CMake lists synced.
- [x] Pooled per-frame records / KeepWords in GfxScene3D (no per-frame allocation for them in a steady scene).
- [x] subsystem_stress: imui ladder (~110 ns per widget per frame, ~35 allocations for 10 frames at any size).
- [x] Json: scratch stacks + exactly sized vectors (24 Dec: 9 -> 5 allocations per object, -30% bytes). [ ] Run+Wait latency (it already spins 64 times then yields: the wake-up dominates); more stress subsystems (audio voices, physics bodies, net loopback).
- [x] Path tracer v1 (RayTracingSettings::pathTrace): diffuse bounces + sun NEE + sky, progressive accumulation, restart on change; TestPathTracer; lab3d panel toggle.
- [ ] Path tracer: specular / metal / emissive materials, textures (base colour maps), skip the raster lighting passes while it runs, a denoiser, CPU-side reference export (EXR).

## Item 13 SVG (24 Dec)
- [x] core/Svg: parser (shapes, paths incl. arcs, transforms, styles, gradients) + signed-area AA rasteriser, stroke union; TestSvg; media DecodeImage reads .svg (2x intrinsic) so UI <img> / textures take SVG.
- [ ] GPU path rendering (tessellate fills / strokes into 2D meshes) for animated vectors; dashes, miter joins, clip paths, <use>, text; UI: rasterise at the element's device size (not 2x intrinsic).

## Item 15 post effects (24 Dec)
- [x] View3D::Lens (vignette, chromatic aberration, film grain, CAS-like sharpen) as one pass after AA; IRenderer3D::SetLens; TestLensEffects; lab3d F4 panel sliders.
- [ ] Lens dirt + flare ghosts (from the bloom chain + a dirt texture), anamorphic streaks.

## Item 14 impostors (24 Dec)
- [x] IRenderer3D::SetImpostor (ImpostorSettings): a ring of baked views (render targets, View3D::keepTarget so 3D materials can sample them in later frames), far copies of Draw / DrawInstanced become camera-facing quads (one instanced draw per view). lab3d F4 "forest impostors": 1.0M -> 76k triangles, looks the same at distance (screenshot).
- [ ] Octahedral (all-around, incl. from above) views + blending between neighbours; bake albedo + normals and relight; cross-fade at the switch distance; GL renderer check (render targets as 3D textures); shadows from impostors; a test.
- gfx device: 3D views can now sample earlier views' targets in the same frame (and kept ones later).
- [x] (24 Dec) Font pair kerning (kern + GPOS pairs, Latin-1) in DrawText / MeasureText: Archivo Black 369 pairs; UI reftests 47/47.
- [ ] tools/dev/gen_cmake.py is stale (still lists ENet, drops most of the render module): CMakeLists.txt was synced by hand 24 Dec (ASan build works); update the generator to read engineModule() lists before using it again.

## From the 24 Dec analysis (docs/Analysis.md)
- [ ] p2p relay-only to Mac residents lossy (CI, intermittent): resident keepalive / rejoin on silence, server per-member counters, long-idle resident case.
- [ ] chat-web hidden-tab test on xtx-linux.
- [ ] xtx-win runner silent since 19 Dec.
- [ ] GCC (or MSVC) build job in CI; gcov line-coverage job.
- [ ] Tests where coverage is low: input bindings, OpenType / shaping goldens per script, imui.
- [ ] wasm runtime / deterministic code without fast-math (zig ReleaseFast = -Ofast).
- [ ] Split Document.cpp and the big test files. (UTF-8 decoder: done 24 Dec, core/Utf8.hpp)
- [ ] m5-air benchmarks: compare energy or median-of-N after cool-down (timings swing 30-60%).

## User 24 Dec 15:59 (proposed into PLAN.md)
- [ ] wasm as its own library (lib/wasm -> libmacro_wasm) behind a core IScriptRuntime interface, so ModManager can host
      another runtime (C#/Mono, Lua) the same way.
- [ ] wasm security pass: decoder + instantiate + call fuzz target in fuzz_parsers (a quick ASan/UBSan run of 6M mutated
      spec modules found nothing, 24 Dec); Spectre-style index masking on memory access (JIT + interpreter); browser
      path memory cap (memory.grow is unbounded there); host API review (every function in AddCoreApi).
- [ ] Invite QR code: encoder (byte mode, ECC M, versions 1-10) + draw in the UI; scan via camera later (no camera API yet).
- [ ] Invite by sound: an acoustic modem (FSK / robust OFDM, 300-3400 Hz for phone calls, FEC + checksum): WAV export,
      play through the speaker, decode from the microphone.
- [ ] Documentation pass: guide chapters for everything since 21 Dec (text, mods, editor, scenes/prefabs, docking,
      web mods), a reference index of every public header, doc comments checked by a lint rule.

## xtx-win 24 Dec
- [ ] gfx dtypes test fails on a Windows backend (tests/gfx_tests.cpp:2670): read the pinned 'dtypes (' line on the next xtx-win run
