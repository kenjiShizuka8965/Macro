# 6. Your own game repository

Stars lives inside the engine repository for convenience. A real game gets its own repository and uses the engine
as a **Zig package**. [Turbo Racers](https://github.com/kenjiShizuka8965/TurboRacers) is a complete example.

## The layout

```
my_game/
  build.zig          how to build the game library (and get the host from the engine)
  build.zig.zon      the package manifest: which engine commit to use
  src/Game.cpp       your code (start from examples/stars/stars.cpp)
  assets/            textures, sounds, ui pages, locale ... (game:// at run time)
```

## build.zig.zon: the engine, pinned

```zig
.{
    .name = .my_game,
    .version = "0.1.0",
    .fingerprint = 0x0, // the first `zig build` stops and prints the value to put here (a unique package id)
    .minimum_zig_version = "0.17.0",
    .dependencies = .{},
    .paths = .{ "build.zig", "build.zig.zon", "src", "assets" },
}
```

Then let Zig add the engine. It downloads one commit and writes its URL and checksum into the file:

```
zig fetch --save=macro_engine https://github.com/kenjiShizuka8965/Macro/archive/<commit>.tar.gz
```

Every build after that uses exactly that engine version, on every machine, until you fetch a newer commit.

## build.zig

```zig
const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const engine = b.dependency("macro_engine", .{
        .target = target,
        .optimize = optimize,
        .host_name = "MyGame",            // the executable players start
        .default_game = "my_game",        // ...which loads this library without --game
        .app_name = "My Game",            // window title and per-user folder names
        .host_modules = "input,audio,render",   // only what the game uses (render brings the window)
        // .graphics = "vulkan,opengl",   // optional: the target platform's default otherwise
    });

    // The game library: your code, linked against macro_core only.
    const game = b.addLibrary(.{
        .name = "my_game",
        .linkage = .dynamic,
        .root_module = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true, .link_libcpp = true, .pic = true }),
    });
    game.root_module.addCSourceFiles(.{ .root = b.path("src"), .files = &.{"Game.cpp"}, .flags = &.{"-std=c++20"} });
    game.root_module.addIncludePath(engine.path("core/include"));
    game.root_module.addIncludePath(engine.path("modules/audio/include"));   // the modules whose types you use
    game.root_module.linkLibrary(engine.artifact("macro_core"));
    b.getInstallStep().dependOn(&b.addInstallArtifact(game, .{ .dest_dir = .{ .override = .bin } }).step);

    // The host, your assets, and the engine assets your host's modules need.
    b.installArtifact(engine.artifact("MyGame"));
    b.installDirectory(.{ .source_dir = b.path("assets"), .install_dir = .bin, .install_subdir = "assets" });
    b.installDirectory(.{ .source_dir = engine.namedWriteFiles("engine_assets").getDirectory(), .install_dir = .bin, .install_subdir = "engine_assets" });
    b.installDirectory(.{ .source_dir = engine.namedWriteFiles("licenses").getDirectory(), .install_dir = .bin, .install_subdir = "licenses" });

    // zig build run
    const run = b.addRunArtifact(engine.artifact("MyGame"));
    run.step.dependOn(b.getInstallStep());
    run.setCwd(b.path("zig-out/bin"));
    b.step("run", "Build and run the game").dependOn(&run.step);
}
```

`zig build run` builds everything and starts it. Leave it running and run `zig build` again after a change: the
game hot-reloads.

### Choosing what's built

Zig only compiles what your program actually reaches, and these options decide what that is:

- **`host_modules`**: `platform, input, physics, net, audio, media, render, ui`. A 2D puzzle game might want
  only `input,audio,render`. Each module brings what it needs, and the engine assets that go with it (the UI's
  font only comes with `ui`).
- **`graphics`**: `opengl, vulkan, metal, webgpu`. The defaults follow what each platform really offers: Metal on
  macOS, WebGPU with WebGL 2 as the fallback in the browser, Vulkan with OpenGL as the fallback on Windows and
  Linux. The software renderer is always there as the last resort.

## Working on the engine and your game together

```
zig build run --fork=../MacroEngine
```

`--fork` swaps the pinned engine for your local checkout, so your engine changes show up in the game right away.
Nothing in `build.zig.zon` changes. When you're done, push the engine and `zig fetch --save=...` its new commit.

## Other platforms and shipping

```
zig build -Dtarget=x86_64-windows-gnu      # Windows, from any OS
zig build -Dtarget=aarch64-macos           # macOS (on a Mac, for the system frameworks)
```

The engine's `tools/package.py` makes player packages: a Linux tar.gz or AppImage, a Windows zip, a macOS `.app`
and a Web zip. They contain only what players need: the host, your library, `assets/`, `engine_assets/` and `licenses/`.

`licenses/` holds the notices the engine's libraries require with every copy (MIT, BSD and Apache-2.0 ask for that,
even in binaries). Keep it in whatever you ship. MacroEngine itself is under the zlib licence, so credit is
appreciated but not required. See `THIRD_PARTY.md`.

On Windows you can also work in **Visual Studio**:

```
python ../MacroEngine/tools/vs/generate_vs.py --game .     # writes vs/MyGame.sln
```

## Where to go next

- The engine's [`docs/Features.md`](../Features.md) lists everything the engine can do.
- Each module's public headers (`modules/*/include/`) start with a comment explaining how to use them. They're
  the API reference.
- The apps in `apps/` are worked examples: `ui_demo` (UI), `lab3d` (3D, physics, cloth), `model_viewer`
  (models, animation), `audio_lab` (spatial audio), `vr_lab` (VR).

Have fun, and make something!
