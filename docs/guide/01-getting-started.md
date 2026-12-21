# 1. Getting started

## What you need

- **Zig 0.17** ([ziglang.org/download](https://ziglang.org/download/)). Zig is the build system *and* the C++
  compiler, and it builds for Windows, Linux, macOS and the web from any of them. There's no CMake, vcpkg or
  Visual Studio install to set up first (though Visual Studio works too, see chapter 6).
- **Linux only:** the X11 headers, used at build time (players don't need them):

  ```
  sudo apt install libx11-dev libxrandr-dev libxcursor-dev libxi-dev libxext-dev libxrender-dev libglx-dev
  ```

Everything else (Box2D, miniaudio, the OpenXR loader, ...) is already in `vendor/`. Nothing gets downloaded.

## Build it

```
zig build -Doptimize=ReleaseFast
```

The first build takes a few minutes. After that, Zig only rebuilds what changed. Everything lands in
`zig-out/bin/`:

| Program | What it is |
|---|---|
| `macro_host` | The engine host. It loads a game library and runs it |
| `libstars.so` / `stars.dll` | The example game from this guide |
| `ui_demo` | The UI module's demo and test pages (HTML / CSS screens) |
| `lab3d` | 3D test scenes: physics, a lit gallery, spatial audio |
| `model_viewer` | Shows any glTF / glb model |
| `audio_lab` | Spatial audio and DSP to listen to |
| `vr_lab` | VR test stations (OpenXR headsets, or a desktop simulator) |

## Run the example game

```
zig build stars
```

A paddle and falling stars: move with **A / D**, the arrow keys or a gamepad stick. Miss three and the round
starts again. That's the whole game, and the next chapter takes it apart.

Now try this while it's running:

1. Open `examples/stars/stars.cpp`.
2. Find `Color::Yellow()` in `Draw` and change it to `Color::Red()`.
3. In a second terminal, run `zig build`.

The stars turn red **without restarting**, and the score stays where it was. That's hot reload: the engine
notices the game library changed, unloads the old one and loads the new one, and keeps the world in between.

## Look around with the command line

Every program explains itself:

```
zig-out/bin/macro_host --help         # the common options and examples
zig-out/bin/macro_host --help-all     # everything: threads, simulation, networking, replays, diagnostics
zig-out/bin/model_viewer --help       # each app adds its own options on top
```

Some options you'll use all the time:

```
macro_host --game stars --size 1600x900          # window size
macro_host --game stars --renderer software      # draw on the CPU (no GPU needed)
macro_host --game stars --list-settings          # every setting, its values and what it does
macro_host --game stars --set audio.music=30     # change one setting for this run only
macro_host --game stars -v                       # more log output
```

`--list-settings` is a good way to see what can be changed. Here's a piece of its output, including the setting
Stars defines itself:

```
Game
  stars.paddleSpeed                 14 m/s
      4..30 m/s  - How fast the paddle moves

Graphics
  render.renderer                   OpenGL
      OpenGL|gfx|Software  (needs a restart)  - OpenGL (compatible), gfx (Vulkan / Metal), Software (CPU only)
```

So `--set stars.paddleSpeed=25` gives you a faster paddle. Players change the same settings in a settings
screen (the UI module can build one for you, see chapter 4), and the engine saves them in `config://settings.txt`.

## Run the tests

```
zig build test          # unit + integration tests (a minute or two)
zig build core-test     # just the core library (seconds)
zig build tas           # scripted runs of the real apps (needs a display, or xvfb-run on Linux)
```

The TAS tests drive the real programs with scripted keys and clicks and check their logs. There's one for Stars
in `tests/tas/example_stars.tas`. Chapter 5 shows how to write your own.

## Other platforms

```
zig build -Dtarget=x86_64-windows-gnu        # a Windows build, from any OS
zig build -Dtarget=wasm32-wasi               # the engine libraries for the browser
```

**Next:** [2. Your first game](02-your-first-game.md), where we read Stars together.
