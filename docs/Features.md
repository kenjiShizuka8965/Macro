# MacroEngine features (kept current; TODO item 22)

What is finished and tested. Plans and half-done work live in TODO.md, not here.

## Core and runtime
- C++20, built with Zig (`zig build`, `-Doptimize=fast`), Windows cross-build, Visual Studio solution generator
  (`tools/vs/generate_vs.py`, VS 2022/2026 toolsets), WebAssembly build (`zig build web`, threaded and single-threaded).
- Composition root (`apps/host`) + game as a hot-reloadable library; modules with Initialize/Begin/End/Shutdown, owners,
  services, events, ECS world, system scheduler with phases (input, fixed steps, update, late update, render).
- Tweens, easing curves and keyframe curves (`core/Tween.hpp`).
- Background frame-rate cap while the window is unfocused (`display.backgroundFps`).
- Job system (thread pool, Web Workers on the web, inline fallback) with **thread budgets**: each heavy consumer uses
  only as many threads as pay off, calibrated during play (fewest within 5% of the fastest) and saved per machine.
- Virtual file system with URI schemes (`game://`, `save://`, `config://`, `logs://`, `screenshots://`, `exports://`,
  `picked://`...), OS user folders, portable mode, web storage mirror + downloads; native file dialogs.
- Command line: window, renderer, threads, simulation, diagnostics (`-v`, `-q`, `--log-level`, `MACRO_DEBUG`),
  did-you-mean hints for mistyped options.
- Frame profiler: per-frame CPU/GPU/wait/value/thread samples, overlay (Ctrl+Shift+O), recordings (Ctrl+Shift+L,
  automatic on hitches) with display mode and thread info, viewer (`tools/profiler/viewer.html`), power readings
  (Linux amdgpu/RAPL, macOS GPU energy).

## Platform and input
- Windows (RGFW, Win32), Linux (X11/Wayland), macOS (Cocoa, native fullscreen, menu/resize keep the game running),
  web canvas, terminal output (kitty graphics, text, ASCII).
- Window placed on its own monitor, scaled default size; `--size` in pixels on every platform.
- Input actions with bindings (keyboard, mouse, gamepads via minigamepad/GameController), rebinding with capture,
  conflicts, reset, saved to `config://input.txt`.

## Rendering
- 2D renderer (`IRenderer2D`): sprites, shapes, text, materials written in kernel ops; batched and instanced.
- Fonts: TrueType baked to signed distance fields (sharp at any size), plus the built-in debug font.
- OpenGL 3.3 device and the gfx frame-graph renderer: lazy frame graph -> compiler (dead work removal, fusion,
  graph simplification, memory aliasing, plan cache) -> backends:
  - Vulkan (SPIR-V emitter), Metal (MSL emitter), WebGPU (WGSL emitter), software (threaded SIMD interpreter);
  - vertex programs (GPU-side instance expansion), raster programs, kernels, histories, readback, timestamps.
- Software renderer drawing to a window (BGRA blit) at playable rates on multi-core CPUs.
- F12 screenshots (PNG in the user's Pictures folder) on every renderer; rounded rectangles (SDF).
- CRT simulation (beam, masks, persistence, curvature, convergence, halation) + beam simulator.

## UI
- `modules/ui`: screens written in an HTML subset + CSS subset (flexbox layout, :hover/:focus/:active, specificity,
  inheritance), driven by mouse, keyboard and gamepad, actions as events; `ui_demo --page file.html` with live reload.
- Engine settings with metadata (`core/Settings.hpp`) for options menus; saved in `config://settings.txt`.

## Audio and physics
- miniaudio playback: sounds, music with pause/resume, volumes.
- Box2D v3 physics module: bodies from components, collision/trigger enter and exit events (also when a partner is
  destroyed), deterministic, solver threads configurable.

## Game (Turbo Racers demo)
- Simulation and arcade modes, AI drivers (neural, trained with the C++ trainer), item pickups, menus, settings,
  HUD, generated sounds, web build.
