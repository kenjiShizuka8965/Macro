# MacroEngine codebase rules

These rules are strict: the coursework requires them and so does the project owner. `tools/dev/lint.py` checks the
ones a script can check (rule ids R1-R8 below). Run it before every commit; `tools/dev/check.sh` runs builds and tests.

## 1. Goals, in order

1. **Performance per watt.** Do the least work: skip what didn't change, no per-frame allocations in hot paths, no
   busy waiting, measure before and after (profiler, `compare.py`, budgets).
2. **Learnability.** Someone new reads a subsystem in an afternoon: small interfaces, plain data, comments that say
   *why*, references to the papers / talks an algorithm comes from.
3. Everything else (features, convenience) after those two.

## 2. Architecture: interfaces + backends, loose coupling

Layout: `core/` (no dependencies) - `lib/` (engine libraries, e.g. `lib/gfx`; no IModule; depend only on core) -
`modules/` (subsystems: IModule + backends; depend only on core, their backends may use vendor code and lib/) -
`runtime/` (engine loop) - `apps/` (composition roots: host, tools, demos) - `vendor/` (third-party code).

- **Core holds plain code and the subsystem interfaces.** Utilities that have no alternative implementations (maths,
  ECS, events, JSON / glTF parsing, the kernel IR, text editing) are ordinary classes in core - no interface needed.
  The interfaces of subsystems live in core too (`core/render/`, `core/input/`, `core/Clipboard.hpp`, ...), so any
  module can use another subsystem through its interface without depending on that module.
- **Every subsystem (graphics, audio, IO / platform, input, physics, media codecs, ...) is an interface class with one or
  more backend implementations.** Game code and other systems talk
  only to the interface (`IRenderDevice`, `IRenderer2D`, `IRenderer3D`, `IPhysicsWorld`, `IPhysicsWorld3D`, `IAudioDevice`,
  `IWindow`, `IClipboard`, `IInput`, `IGamepadBackend`, `IFileDialogs`, ...). Backends (OpenGL, gfx/Vulkan/Metal/WebGPU/
  software, Box2D, Box3D, miniaudio, RGFW, minigamepad, web, terminal) implement it.
- **Interfaces** live in core (`include/macro/core/<subsystem>/`) when other modules use them, otherwise in the
  module's `include/macro/<module>/`. Interface names start with `I`. Plain data types used by an interface sit
  beside it.
- **Include paths are qualified** (`macro/core/render/IRenderer2D.hpp`, `macro/physics3d/IPhysicsWorld3D.hpp`): no clashes
  with vendor or game headers of the same name, the owner of every header is visible at the include, and lint R1 can
  check module dependencies from them.
- **Backends** live in `src/` only, in an anonymous namespace (or a backend-private namespace), and are created
  through a factory function declared with the interface (`CreateDefaultPhysicsWorld()`, `CreateBox3DPhysicsWorld()`).
  No backend type, and no third-party header, ever appears in a public header (lint R3, R6).
- **Modules depend only on `core`** (lint R1). A module never includes another module's headers. Shared small types
  go into `core` (e.g. `core/PhysicsTypes.hpp` for body / shape ids used by both physics modules). The current
  exceptions are listed, with their reason, in `ALLOWED_MODULE_DEPS` in `tools/dev/lint.py`; adding one needs the
  owner's agreement.
- **`core` depends on nothing** but the C++ standard library (lint R2): no modules, no runtime, no vendor code.
- **Separate features are separate modules.** 2D and 3D are never folded together: 2D physics (`physics`, Box2D) and 3D
  physics (`physics3d`, Box3D) are separate modules, as are 3D rendering and model loading. A game (or one scene, e.g.
  a 3D scene in the visual-novel frontend) links and loads only the modules it uses; 2D games pay nothing for 3D.
- **Modules are `IModule`s** registered with the engine by the composition root (`apps/host`, a game, a test). They
  publish services (`ctx.services->Provide<IFoo>`) and communicate through the `EventBus`, never through globals.
- **ECS.** Components are plain, trivially copyable data (the `Component` concept enforces it: no `std::string`,
  `shared_ptr`, vectors). Anything owning goes behind an id resolved by a service (e.g. `AudioEmitter::stream` ->
  `IAudioStreams`). Systems are scheduled functions (`Scheduler` phases). Per-frame world-wide outputs of a system
  are world resources (`World::SetResource`, e.g. `AudioEnvironment`).
- **Cross-module data seams live in core** as plain structs + small interfaces (`AudioMix.hpp`: `VoiceMix`,
  `IVoiceMixer`, `AudioVoiceLink`; `core/audio/ISpatialAudio.hpp`). Modules find each other's services at frame time
  (`ctx.services->Get<I...>()` may be null: degrade gracefully), never at link time.
- **Real-time threads (audio callbacks, capture) never allocate, lock or wait.** Parameters cross with atomics /
  `AudioParams<T>` (atomic flag, Take() never waits), sample data with `AudioRingBuffer` (SPSC). No `std::mutex` in
  code that also builds for the web (wasm32 has no threads library).
- **Render-thread work** from other modules goes through `IRenderHooks::AfterExecute` (runs after the device drew the
  frame, context current), not by touching the device from the main thread. Native handles: `IRenderDevice::NativeTexture`.
- **Settings are the user's interface to choices**: built-in settings are defined by the module that applies them
  (`Settings::Define` in Initialize, applied on `SettingChangedEvent`). Device lists that change at run time use
  `Settings::SetChoices` (choice kept by name; a missing device falls back to the default and is restored on return).
- **No circular includes** (lint R8 for core). Forward-declare instead.

## 3. Language and build

- **C++20** (the marking machine runs an older Visual Studio). No C++23 library features in engine code (lint R7).
- Build with Zig 0.17.1: `zig build -Doptimize=fast`. The game builds from its own folder. Visual Studio projects are
  generated by `tools/vs/generate_vs.py` and must keep building.
- Targets that must stay green: Linux, Windows (cross build), macOS (where possible), Web (wasm32, WebGL / WebGPU),
  terminal. `tools/dev/check.sh` runs build, tests, Windows, web, game and the web smoke test.
- Third-party code goes in `vendor/<name>/` with its LICENSE and a VERSION.txt (source, commit or tag, date).
  Permissive licences only (MIT, zlib, BSD, Apache-2.0, public domain).
- No exceptions across module boundaries (the web build has none); report errors with return values / `std::optional`
  and the logger.

## 4. Code style

- Types, functions, methods: `PascalCase`. Members `m_name`, constants `kName`, locals and parameters `camelCase`.
- 4-space indentation, braces on the same line, lines up to about 130 characters.
- Every header starts with `#pragma once` (lint R4); no `using namespace` in headers (lint R5).
- Public API is documented with `///` comments: what it does, units, ownership, threading. File headers explain the
  subsystem in a few lines and show a short usage example.
- Units: metres, seconds, kilograms, radians. 2D: +Y up. 3D: right-handed, +Y up, -Z forward (glTF). Clip depth 0..1.
- UI / screen space uses the 1920x1080 reference resolution with "Expand" scaling. No letterboxing.
- Settings, budgets, localisation, key bindings and UI are data files (game://...), not code.
- Prefer clarity over cleverness; when an optimisation makes code harder to read, comment why it is worth it.

## 5. Tests and verification

- Hardware-dependent features get an offline / null path so they are testable here (audio: `CreateOfflineAudioDevice`
  + `RenderOffline`; microphone: `CreateTestAudioInput` (miniaudio null backend); VR: `SimulatorVr`; GPU: software
  backend), and an entry in `TESTING.md` (command + expected result) for the owner to run on real hardware.
- Every new subsystem gets tests (`tests/core_tests.cpp`, `tests/module_tests.cpp`, gfx tests); parsers also get a seed
  in `tests/fuzz_parsers.cpp` (`zig build fuzz`).
- Rendering and UI are verified with pixel statistics (OpenCV / numpy: colour masks, diffs, bounding boxes) and logs.
  Interactive features are driven with xdotool (desktop), `tools/web/web_touch_smoke.py` (web, headless Chrome) or a pty
  (terminal).
- Performance claims come with numbers from the profiler or a benchmark, before and after.

## 6. Workflow

- Don't commit or push unless the owner asks. Small focused changes; HISTORY.md / TODO.md / MEMORY.md stay current.
- Ask when a decision is the owner's (scope, dependencies between modules, licences, user-visible behaviour).
- Archives: `MacroEngine_TurboRacers_YYYY-MM-DDx.zip` without build outputs (see MEMORY.md).
