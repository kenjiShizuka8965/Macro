# MacroEngine feature coverage

This is the honest map of what the engine does today: what's finished, what's partly there, and what's missing. If
you're deciding whether MacroEngine fits your game, read the area you care about. If you're contributing, the 🟡
and ❌ rows are the to-do list. Plans in more detail live in TODO.md. This page only claims what the code does.

**Status:** ✅ done and tested · 🟡 partial (works, with gaps listed in Notes) · ❌ missing

**Platforms:** **W** Windows · **L** Linux · **M** macOS · **Web** browser (WebAssembly) · **H** headless (no window,
servers and training) · **All** = every one of these where the feature makes sense.

**Tested by:** *unit* = `zig build test` (core / module / gfx suites) · *TAS* = scripted runs of the real apps
(`tests/tas`, on 4 CI machines) · *manual* = checked by hand (docs/testing/).

---

## Core and runtime

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| Game as a hot-reloadable library (code and assets) | ✅ | W L M | TAS, manual | World survives a reload. The web host links the game statically |
| ECS (entities, components, resources, queries) | ✅ | All | unit | Components are plain data (checked at compile time) |
| Scheduler with phases (input, fixed step, update, late update, render) | ✅ | All | unit | 120 Hz fixed step by default (`--hz`) |
| Events (publish / subscribe, owners) | ✅ | All | unit | Handlers removed with their owner on unload |
| Services (interfaces between modules) | ✅ | All | unit | |
| Job system with per-consumer thread budgets | ✅ | All | unit | Thread pool; Web Workers on shared memory; calibrated and saved per machine |
| Virtual file system (`game://`, `save://`, `config://`, ...) | ✅ | All | unit | OS user folders, portable mode, IndexedDB on the web, native file dialogs |
| Assets (sync + async loading, loaders per type, hot reload) | ✅ | All | unit | |
| Settings with metadata (menus, `--set`, `--list-settings`) | ✅ | All | unit, TAS | Saved by name in `config://settings.txt` |
| Localisation (Fluent `.ftl`) | ✅ | All | unit | |
| Subtitles and sound captions | ✅ | All | unit | Drawn by the render module; accessibility settings |
| Random (seeded PCG32), tweens, easing, timers, state machines, dialogue | ✅ | All | unit | |
| Replays (record input + frame times, exact playback, desync report) | ✅ | All | unit, manual | |
| TAS scripts (scripted input + log checks) | ✅ | All | TAS | One fixed step per frame: the same every run |
| Frame profiler (overlay, recordings, viewer, power readings) | ✅ | All | manual | Power: Linux amdgpu / RAPL, macOS GPU energy |
| Mods (`mods://` overriding game assets) | 🟡 | W L M | unit | Opt-in per game; no mod manager UI |

## Platform and windowing

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| Windows | ✅ | W L M Web | TAS, manual | RGFW; Win32, X11 / Wayland, Cocoa; the web canvas |
| Fullscreen, monitor placement, HiDPI | ✅ | W L M Web | manual | |
| Terminal output (kitty graphics, text, ASCII) | ✅ | L M | manual | Software renderer into the terminal |
| Clipboard (copy / paste text) | ✅ | W L M Web | TAS, manual | |
| Text input, any layout (incl. Option / AltGr characters) | ✅ | W L M Web | TAS, manual | |
| IME (Japanese / Chinese composition), dead keys | 🟡 | W L M | manual | Committed text works; no composition window; macOS dead keys missing |
| Emoji (colour glyphs) | ❌ | | | Fonts fall back to system fonts, but colour emoji don't draw |

## Input

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| Input actions (buttons and axes, many bindings each) | ✅ | All | unit, TAS | Keyboard, mouse, gamepad, tilt, "mouse joystick" |
| Rebinding with capture, conflicts, reset, saved | ✅ | W L M Web | TAS | `config://input.txt` |
| Keyboard keys (full 104 / 105-key boards) | ✅ | W L M Web | unit, TAS | Numpad (its own Enter), PrintScreen / ScrollLock / Pause, Menu, F1–F24, the ISO key (`IntlBackslash`) and JIS / Brazilian extra key. **Missing:** media / volume keys. The terminal can't tell numpad keys apart |
| Key combinations as bindings (Ctrl+S) | ✅ | W L M Web | unit | `FromCombo(KeyMod::Command, Key::S)`: Cmd on macOS, Ctrl elsewhere. Plain S yields while Ctrl+S is held; holding a modifier alone never blocks other keys. Rebinding records combos |
| Mouse (buttons, wheel, raw delta) | ✅ | W L M Web | TAS | |
| Touch | ✅ | Web | manual | Touch events and `IInput::Touches()` |
| Gamepads (buttons, sticks, triggers) | ✅ | W L M Web | manual | minigamepad; Apple GameController on macOS; the Gamepad API on the web |
| Local multiplayer (players and their devices) | ✅ | W L M | manual | `LocalPlayers` |
| Phone / tablet motion (accelerometer + gyro) | ✅ | Web | manual | `TiltX` / `TiltY` bindings; raw values in `IInput::DeviceMotion()` |
| Input lab (live view of every input, rumble / haptics / tone tests) | ✅ | W L M | TAS | `zig-out/bin/input_lab` |
| Gamepad motion (gyro / accelerometer) | 🟡 | L M | build only | `GamepadState::gyro / accel`. macOS: GameController (DualSense, DualShock 4, Switch Pro, Joy-Con). Linux: the kernel's "Motion Sensors" device. **Not yet:** Windows (needs raw HID), web. Untested on hardware; axis directions may differ per platform |
| Gamepad touchpad, light bar, battery | ❌ | | | |
| Rumble (two motors) | 🟡 | W L M Web | build only | `IInput::Rumble(pad, low, high, seconds)`. Windows: XInput pads (not DirectInput ones). Linux: force feedback. macOS: Core Haptics. Web: the Gamepad API (Chrome, Edge, Safari; renewed every 5 s). Untested on hardware |
| HD haptics (actuators driven by audio) | 🟡 | W L M | build only | `IControllerHaptics`: a DualSense over USB is a 4-channel sound card, and the game's stereo signal goes to its actuator channels (a fill function or a ring buffer). **Not yet:** Bluetooth (needs HID), Switch HD rumble. Untested on hardware |

## Rendering

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| 2D renderer (sprites, shapes, text, materials, batching, instancing) | ✅ | All | unit, TAS | |
| Fonts (TrueType as signed distance fields, debug font, system fallbacks) | ✅ | All | unit, TAS | Any script through system fonts; CID-keyed CFF faces skipped |
| gfx renderer: frame graph → compiler → backends | ✅ | All | unit | Dead-work removal, fusion, memory aliasing, plan cache |
| Vulkan backend | ✅ | W L | unit, TAS | |
| Metal backend | ✅ | M | unit, TAS | |
| WebGPU backend | ✅ | Web | unit (browser) | |
| Software backend (threaded SIMD) | ✅ | All | unit, TAS | Always present; playable on multi-core CPUs |
| OpenGL 3.3 / GLES 3 / WebGL 2 device | ✅ | W L Web | TAS | The fallback where gfx isn't available |
| Graphics APIs chosen at build time (`-Dgraphics`) | ✅ | All | manual | Defaults per platform (macOS: Metal only) |
| 3D: PBR materials and glTF extensions, shadows, fog | ✅ | All (gfx) | unit, TAS | |
| Ray-traced reflections and shadows, foveated (VR) | ✅ | W L M (gfx) | unit, TAS | |
| Skinning, morph targets, LODs, instancing | ✅ | All | unit, TAS | Auto-LODs skip skinned meshes |
| Gaussian splats | ✅ | All | unit | `.spz` |
| Particles, fluids, XPBD cloth, neural cloth (NeDO), soft bodies | ✅ | All (gfx) | unit | |
| Anti-aliasing (TAA default, SMAA), CRT simulation | ✅ | All (gfx) | unit | temporal upscaling planned |
| Bloom (soft-knee bright pass, downsample chain, additive upsample) | ✅ | All (gfx) | unit (TestBloom), TAS | `render.bloom` setting; lab3d gallery key G. GTAO next |
| Storage dtypes: bool, u8/i8, u16/i16, u32/i32, f16, bf16, f32, fp8 e4m3/e5m2 (+ fnuz); GGUF blocks Q8_0, Q4_0, Q4_1, Q5_0, Q5_1, MXFP4, Q4_K, Q6_K | ✅ (decomposed to word ops: every backend) | All (gfx) | unit (TestDtypes: every 8/16-bit code, encode edge cases, round trips, blocks), op_bench dtype.* / quant.* | `LoadAs`, `LoadAs4`, `StoreAs`, `LoadQuant(4)` in lib/Dtypes.hpp. Next: the other K-quants + IQ codebooks, a GGUF reader, native 8/16-bit storage, typed IR values, image formats |
| Ray tracing: hardware ray queries (Vulkan `VK_KHR_ray_query`, Metal intersector) with a compute BVH walk as the fallback | ✅ Vulkan (tested on lavapipe), Metal untested | Vulkan, Metal; walk elsewhere | unit (TestRayTracing vs brute force, TestRayQuerySpirv), op_bench rt.* | RT shadows / reflections in lab3d scene 2 (T / Y). `--set dev.gfx.rayQueryDevice=off` forces the walk |
| Screenshots (F12) | ✅ | All | manual | |
| Golden-image tests | ❌ | | | Rendering is checked by pixel statistics, not reference images |

## Models and animation

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| glTF 2.0 / glb loading (Draco, meshopt, KTX2 / Basis textures) | ✅ | All | unit, TAS | |
| VRM avatars, spring bones | ✅ | All | unit, manual | |
| Animation clips, animation graph (blend trees, layers) | ✅ | All | unit | |
| Retargeting, body IK (VR avatars) | ✅ | All | unit, manual | |
| Image formats | ✅ | All | unit | System decoders (WebP, HEIC, AVIF, JPEG XL, TIFF ...) + stb (PNG, JPEG, ...) |
| Video | 🟡 | W L M | unit | MP4 demuxing; decoding through system codecs only |

## Audio

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| Sounds, music (streamed, fades, pause / resume), buses and volumes | ✅ | All | unit | miniaudio |
| Output and input device choice (hot-plug) | ✅ | W L M | manual | |
| Microphone capture | ✅ | W L M Web | unit, manual | |
| Generated audio, pushed (`PlayStream` + ring buffer) | ✅ | All | unit | You fill a buffer; the device drains it (<0.25 s latency) |
| Generated audio, pulled (the audio thread calls your function) | ✅ | All | unit | `IAudioDevice::PlayCallback`: your function fills each block, on the audio thread |
| Built-in synth voices | ✅ | All | unit | |
| Spatial audio: distance, Doppler, occlusion, air absorption | ✅ | All | unit, manual | `spatial_audio` module |
| Binaural (HRTF), speaker arrays (VBAP) | ✅ | All | unit | |
| Ray-traced room acoustics, reverb zones, DSP (compressor, ducking, convolution) | ✅ | All | unit | |

## Physics

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| 2D physics (Box2D v3): bodies from components, contacts, triggers, ray casts | ✅ | All | unit | Deterministic; solver threads configurable |
| 3D physics (Box3D): bodies, contacts, sensors | ✅ | All | TAS | |
| 3D character controller (steps, slopes, moving platforms) | ✅ | All | TAS, manual | |

## UI

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| HTML / CSS subset screens (flexbox, selectors, transitions, animations) | ✅ | All | TAS | Ignores 11 properties (filters, masks, float, vertical-align ...) |
| Focus navigation (keyboard, mouse, gamepad), actions as events | ✅ | All | TAS | |
| Text fields (selection, undo, word moves, clipboard, max length, textarea) | ✅ | All | TAS | |
| Settings and controls screens built from metadata, pause menu | ✅ | All | TAS | |
| Right-click context menus | ❌ | | | |

## VR

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| OpenXR (headsets on PC) | ✅ | W L | manual | Vulkan (gfx) or OpenGL; tested on PSVR2 through SteamVR |
| Desktop VR simulator | ✅ | All | TAS | |
| Controllers (models, buttons, aim stabiliser) | ✅ | W L | manual | WebXR input-profile models |
| Eye tracking (gaze filter, saccade prediction), foveated rendering | ✅ | W L | unit, manual | |
| Body tracking, avatars with IK, locomotion (walk / teleport) | 🟡 | W L | manual | Hand angle still being tuned |
| WebXR | ❌ | | | |

## Networking

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| Transports: loopback, UDP (ENet) | ✅ | W L M (loopback: All) | unit | No browser transport (WebRTC / WebSocket) yet |
| Client-server sessions, ECS state + input replication | 🟡 | W L M | unit | Networked events, delta encoding, smoothing still to come |
| Peer-to-peer rollback (GGPO-style) | ✅ | W L M | unit | |

## Tooling and shipping

| Feature | Status | Platforms | Tested by | Notes |
|---|---|---|---|---|
| Zig build, cross-compiling (Windows from anywhere, wasm) | ✅ | All | CI | |
| Engine as a Zig package (pinned by hash, `--fork` for local work) | ✅ | All | manual | |
| Only what's used gets built (`host_modules`, `-Dgraphics`, engine assets per module) | ✅ | All | manual | |
| Visual Studio solution generator | ✅ | W | manual | |
| Packager (Linux tar.gz / AppImage, Windows zip, macOS .app, Web zip) | ✅ | W L M Web | manual | Includes `licenses/` |
| CI on 4 machines (Linux, Windows, two Macs) | ✅ | W L M | CI | Unit tests, TAS, web tests |
| Command line (`--help`, `--help-all`, `--list-settings`, examples) | ✅ | All | manual | |
| Fuzzers (parsers) | ✅ | L M | unit (short round) | `zig build fuzz` for the long run |
| Headless C API for reinforcement learning (`macro_sim`) | ✅ | W L M | unit | |
| Learning guide and example game | ✅ | | TAS | `docs/guide/`, `examples/stars` |
