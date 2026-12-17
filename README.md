# MacroEngine

A modular, interface-driven 2D game engine in C++23, built with Zig. Every subsystem is a replaceable module behind an interface, so the same code runs on desktop (Windows, Linux, macOS), in the browser (WebAssembly, no Emscripten) and headless (for reinforcement learning).

```
core/      maths & compile-time screen units, PCG32 random, logging, URI virtual file system, events,
           ECS, scheduler, services, assets, data channels, job system, SIMD kernels,
           module & game-module contracts                                              (no dependencies)
runtime/   Engine (main loop, fixed timestep), GameModuleHost (game DLL + hot reload), command line
modules/   platform | render | audio | physics | input  -- each: include/ = interfaces, src/ = module + backends
           net | spatial_audio  -- designed interfaces only (not implemented yet)
apps/      host (desktop composition root), sim (headless C API), web (browser host + JS runtime)
vendor/    RGFW, minigamepad, Box2D 3.2, miniaudio, stb  (vendored, nothing to download)
tools/     uml/uml_gen.py (UML from code), build_doc.py (design document PDF)
docs/      design document, generated UML, diagrams
tests/     core unit tests, module integration tests, interface compile checks
```

| Interface | Backends |
|---|---|
| `IWindow`, `IGraphicsContext` | `RgfwWindow`/`RgfwGLContext` (desktop), `WebWindow`/`WebGLContext` (browser) |
| `IRenderer2D` → `IRenderDevice` | `BatchRenderer2D` (records a frame as data) → `GLRenderDevice` (instanced, GL 3.3 / GLES 3 / WebGL2; optional render thread), `NullRenderDevice` |
| `IAudioDevice` (+ `ISoundEffect`, `IMusicTrack`, `ISynthVoice`) | `MiniaudioDevice`, `NullAudioDevice` |
| `IPhysicsWorld` | `Box2DPhysicsWorld` |
| `IGamepadBackend`, `IInput` | `MinigamepadBackend`, `GameControllerBackend` (macOS), `WebGamepadBackend`, `NullGamepadBackend`; `InputModule` |
| `IJobSystem` | `InlineJobSystem` (single-threaded), `ThreadPoolJobSystem`, `WebJobSystem` (Web Workers on shared memory) |

**The rule:** a module may include only `core/` and its own headers. `build.zig` enforces this through include paths, so cross-module coupling does not compile. Modules talk to each other only through events, components and interfaces in the service registry.

## Build

Requires Zig 0.17. On Linux, the window code needs the X11 development headers at build time (the libraries
themselves are loaded at run time, so players need nothing extra):

```
sudo apt install libx11-dev libxrandr-dev libxcursor-dev libxi-dev libxext-dev libxrender-dev libglx-dev   # Ubuntu / Debian
```

```
zig build                                   # libraries, macro_host, macro_sim
zig build test                              # core unit tests + module integration tests + a short fuzz round
zig build tas                               # the scripted app tests headless (tests/tas/*.tas; a display or
                                            #   xvfb-run is needed, MACRO_SAMPLE_MODELS for the {m} runs)
zig-out/bin/macro_host --help               # options: --size WxH, --fullscreen, --threads N, --single-threaded, ...
zig build -Dtarget=x86_64-windows-gnu       # Windows from any OS
zig build -Dtarget=wasm32-wasi              # engine libraries for the Web (a game links apps/web)
```

`zig build test` runs the unit and integration tests plus a short fixed-seed fuzz round (a few seconds), so a
parser crash shows up in every test run; the full fuzzers stay at `zig build fuzz`. The TAS tests drive the real apps
with scripted input and checks (how CI runs them: tools/ci/ci_runner.py's tas_job).

Games are separate repositories that depend on this package (see Turbo Racers). A game can brand the host (`host_name`, `default_game` build options: Turbo Racers ships it as `TurboRacers`, which loads its game library without `--game`). Their `zig build run` launches the host with the game library, and `zig build --watch` hot-reloads it while the game runs.

## Documentation

`docs/DesignDocument.pdf` is the architecture and design specification. Regenerate the UML and the PDF from the code with:

```
PLANTUML_JAR=path/to/plantuml.jar python tools/build_doc.py --game ../TurboRacers
```

This needs `pip install libclang markdown weasyprint`, plus Java and Graphviz for PlantUML.
