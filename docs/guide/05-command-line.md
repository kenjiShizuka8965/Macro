# 5. The command line

Every MacroEngine program (the host, the test apps, your own) shares one set of engine options, and each adds its
own on top. `--help` always tells the truth for the program you run, because the help text is generated from the
options themselves.

```
macro_host --help        # the program's options + examples + the common engine options
macro_host --help-all    # every engine option
```

## The options you'll use most

| Option | What it does |
|---|---|
| `--size 1600x900` | window size (the size the renderer draws at) |
| `--fullscreen` | start fullscreen (F11 toggles) |
| `--renderer gl\|gfx\|software` | OpenGL, the gfx renderer (Vulkan / Metal / WebGPU), or the CPU. Only the renderers compiled in are offered |
| `--no-vsync` | don't wait for the display, to see the real frame rate |
| `--list-settings` | print every setting, its allowed values, the current value and help, then quit |
| `--set KEY=VALUE` | change one setting for this run (not saved). Repeat for more |
| `--portable` | keep settings, saves and logs in `user/` next to the program |
| `--seed N` | fix the random seed: the same run every time |
| `-v`, `-v -v`, `-q` | more log detail (debug, trace), or warnings only |
| `--game NAME --dir PATH` | the host: which game library to load, and from where |

## Settings from the command line

```
$ macro_host --game stars --list-settings
...
Audio
  audio.music                       80 %
      0..100 %  - Music volume
...
Game
  stars.paddleSpeed                 14 m/s
      4..30 m/s  - How fast the paddle moves

Change one for a run: --set KEY=VALUE (e.g. --set audio.music=50). Saved choices live in config://settings.txt.
```

What `--set` accepts depends on the setting's kind:

```
--set audio.music=50                 # a number in its range
--set display.vsync=off              # a toggle: on/off, true/false, yes/no
--set render.renderer=Software       # a choice, by name
```

A value set this way shows `(--set)` in `--list-settings`, and the player's saved value is left alone.

## Writing your own program's options

If you write your own program (a tool, a test app, a host that composes modules itself), `CommandLine` gives it
argparse-style options merged with the engine's:

```cpp
#include "macro/runtime/CommandLine.hpp"

int main(int argc, char** argv) {
    EngineConfig config;
    std::string level = "intro";
    int lives = 3;
    bool god = false;
    CommandLine cli("my_tool", "Plays a level of My Game.");
    cli.Option("--level", "NAME", "the level to start in", level)
       .Option("--lives", "N", "lives at the start (1..9)", lives, 1, 9)      // checked: out of range is an error
       .Flag("--god", "can't lose", god)
       .Example("--level castle --lives 9", "start in the castle with 9 lives");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }      // --help printed, or a bad option
    Engine engine(config);
    // ... add modules, Initialize(), Run()
}
```

You also get `Choice` (one of a fixed list, by name or number), `Positional` (a bare argument such as a file name)
and `Option` with your own parsing function. A misspelt engine option gets a "did you mean" hint.

## Scripted tests (TAS)

A TAS script plays a program with scripted input, one fixed step per frame, and checks what happens through the
log. Because the timing is exact, the same script gives the same result every run, on every machine.

```
# tests/tas/example_stars.tas
# ci: macro_host --game stars --seed 7          <- how CI starts the program for this script
@0 wait log "[Stars] ready" 30s                 # wait (up to 30 s) for a log line
+10 key D down                                  # 10 ticks later: hold D
+60 key D up                                    # 60 ticks later: let go
+0 wait log "[Stars] round over" 30s
+5 quit
```

Run one yourself:

```
macro_host --game stars --tas tests/tas/example_stars.tas --no-vsync
```

Commands include `key NAME down|up|tap`, `text "typed text"`, `click X Y`, `scroll DX DY`, `focus on|off`,
`wait log "text" TIME`, `expect nolog "text"` and `quit`. `Command` as a key name means Cmd on macOS and Ctrl
elsewhere, so one script works on every platform. Every script with a `# ci:` line runs in `zig build tas` and on
the CI machines.

## Measuring performance

```
macro_host --game stars --profile                                  # a frame-time overlay (Ctrl+Shift+O)
macro_host --game stars --frames 3000 --no-vsync --bench out.json   # percentiles + per-system costs
```

While a game runs, **Ctrl+Shift+L** saves a profiler recording, which `tools/profiler/` can show.

## Replays

```
macro_host --game stars --record run.replay      # play, then quit
macro_host --game stars --replay run.replay      # watch the exact same run again
```

A replay records frame times and input. Playback reports the first frame where the game diverges, which is the
fastest way to catch accidental non-determinism.

**Next:** [6. Your own game repository](06-own-repository.md).
