# MacroEngine

A modular, interface-driven game engine in C++20 (MSVC-safe), built with Zig. Every subsystem is a replaceable
module behind an interface, so the same game runs on desktop (Windows, Linux, macOS), in the browser (WebAssembly,
no Emscripten), in VR (OpenXR) and headless (reinforcement learning, dedicated servers). 2D and 3D, with a
GPU-agnostic renderer (gfx) that compiles one frame description for Vulkan, Metal, WebGPU or the CPU.

```
core/      maths, random, logging, URI virtual file system, events, ECS, scheduler, services, assets, job system,
           SIMD kernels, glTF, animation / body IK, TAS scripts, settings, module & game-module contracts
runtime/   Engine (main loop, fixed timestep), GameModuleHost (game library + hot reload), command line
lib/gfx/   the gfx renderer: frame graph -> compiler -> backends (Vulkan, Metal, WebGPU, software), effects,
           ray tracing, particles / fluids
modules/   platform | input | render | audio | media | physics | physics3d | models | net | ui | vr | spatial_audio
           -- each: include/ = interfaces, src/ = module + backends
apps/      host (desktop composition root), sim (headless C API), web (browser host + JS runtime),
           test apps: ui_demo, lab3d, model_viewer, vr_lab, audio_lab, gfx_demo
vendor/    RGFW, minigamepad, Box2D, Box3D, miniaudio, stb, OpenXR loader, ENet, basisu, meshoptimizer, draco, SMAA
           (vendored, nothing to download; licences in THIRD_PARTY.md)
tools/     CI runner, packager, TAS runner, profiler viewer, Visual Studio generator, UML / document builders
tests/     unit tests, module integration tests, TAS scripts (tests/tas), fuzzers
```

| Interface | Backends |
|---|---|
| `IWindow`, `IGraphicsContext` | `RgfwWindow` (desktop), `WebWindow` (browser), `TerminalWindow` |
| `IRenderer2D`, `IRenderer3D` → `IRenderDevice` | `GfxRenderDevice` (Vulkan / Metal / WebGPU / software), `GLRenderDevice` (GL 3.3 / GLES 3 / WebGL 2), `NullRenderDevice` |
| `IAudioDevice` | `MiniaudioDevice`, `NullAudioDevice` |
| `IPhysicsWorld` / 3D | `Box2DPhysicsWorld` / `Box3DPhysicsWorld` |
| `IInput`, `IGamepadBackend` | `MinigamepadBackend`, `GameControllerBackend` (macOS), `WebGamepadBackend` |
| `IVrSystem` | `OpenXrVr`, `SimulatorVr` |
| `IJobSystem` | `InlineJobSystem`, `ThreadPoolJobSystem`, `WebJobSystem` (Web Workers on shared memory) |

**The rule:** a module may include only `core/` and its own headers. `build.zig` enforces this through include
paths, so cross-module coupling does not compile. Modules talk to each other only through events, components and
interfaces in the service registry.

**New here?** Start with the guide in [`docs/guide/`](docs/guide/README.md): build the engine, run the example game
(`zig build stars`), then read it line by line and make your own.

## Build

Requires Zig 0.17. On Linux, the window code needs the X11 development headers at build time (the libraries
themselves are loaded at run time, so players need nothing extra):

```
sudo apt install libx11-dev libxrandr-dev libxcursor-dev libxi-dev libxext-dev libxrender-dev libglx-dev   # Ubuntu / Debian
```

```
zig build -Doptimize=ReleaseFast            # libraries, macro_host, macro_sim, the test apps
zig build test                              # unit + integration tests + a short fixed-seed fuzz round
zig build core-test | module-test | gfx-test   # one suite (fast)
zig build tas                               # the scripted app tests (tests/tas/*.tas; needs a display or xvfb-run)
zig build stars                             # the example game (examples/stars)
zig-out/bin/macro_host --help               # options and examples; --help-all for all; --list-settings
zig build -Dtarget=x86_64-windows-gnu       # Windows from any OS
zig build -Dtarget=wasm32-wasi              # engine libraries for the Web (a game links apps/web)
```

### Build options

| Option | What it does |
|---|---|
| `-Dgraphics=...` | Graphics APIs compiled in: `opengl`, `vulkan`, `metal`, `webgpu` (the software rasteriser is always in). Default: what the target offers — macOS `metal`, Web `webgpu,opengl` (WebGL 2 as the fallback), Windows / Linux `vulkan,opengl`. Only those backends' code and system libraries are built and linked. |
| `-Dhost_modules=...` | Engine modules in the host: `platform,input,physics,net,audio,media,render,ui`. What a module needs comes with it (render brings platform and media). Default: all but `ui`. |
| `-Dhost_name=`, `-Ddefault_game=`, `-Dapp_name=`, `-Dorganization=` | Brand the host for a game: its executable name, the game library it loads without `--game`, and the per-user folder names. |

Zig builds only what an artifact actually reaches, so a game compiles just the modules and backends it uses.
The engine's own assets follow the modules too: the `engine_assets` folder a game installs
(`engine.namedWriteFiles("engine_assets")`) holds only what the host's modules read (the UI's font only with `ui`).

## Making a game

Games are separate repositories that depend on this package — see
[Turbo Racers](https://github.com/kenjiShizuka8965/TurboRacers). In the game's `build.zig.zon`:

```
zig fetch --save=macro_engine https://github.com/kenjiShizuka8965/Macro/archive/<commit>.tar.gz
```

The first `zig build` downloads that engine commit and checks it by hash. In `build.zig`:

```zig
const engine = b.dependency("macro_engine", .{
    .target = target, .optimize = optimize,
    .host_name = "MyGame", .default_game = "my_game",
    .host_modules = "input,audio,render",   // a 2D game without physics or networking
    .graphics = "vulkan,opengl",            // optional: the target's default otherwise
});
// the game library links macro_core (+ macro_gfx for materials) and sees the modules' interfaces only
game.root_module.linkLibrary(engine.artifact("macro_core"));
b.installArtifact(engine.artifact("MyGame"));               // the host
b.installDirectory(.{ .source_dir = engine.namedWriteFiles("engine_assets").getDirectory(),
                      .install_dir = .bin, .install_subdir = "engine_assets" });
```

Working on the engine and the game together: `zig build --fork=../MacroEngine` builds against a local checkout
instead of the pinned commit. `zig build --watch` hot-reloads the game library while it runs, and
`python tools/package.py` makes player packages (Linux tar.gz / AppImage, Windows zip, macOS .app, Web zip).

## Documentation

[`docs/guide/`](docs/guide/README.md) is the place to start: getting started, your first game, how the engine
fits together, recipes, the command line, and setting up your own game repository. `docs/` also holds the feature list (`Features.md`), testing notes (`docs/testing/`), research and generated UML.
The design document is built from the code with:

```
PLANTUML_JAR=path/to/plantuml.jar python tools/build_doc.py --game ../TurboRacers
```

This needs `pip install libclang markdown weasyprint`, plus Java and Graphviz for PlantUML.

## Licence

MacroEngine is under the [zlib licence](LICENSE): use it for anything, commercial or not. Credit in your game is
appreciated but not required. The libraries in `vendor/` are all permissive (MIT, zlib, BSD, Apache-2.0, public
domain). Some of them require their notices to travel with your game. A game build installs them as `licenses/`,
and [`THIRD_PARTY.md`](THIRD_PARTY.md) explains exactly what's needed.
