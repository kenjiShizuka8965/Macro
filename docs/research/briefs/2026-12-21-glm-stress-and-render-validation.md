# Brief for GLM: stress tests and cross-backend render validation — one patch

Same working rules as the earlier briefs:
- Start from the latest main and say which commit you used.
- C++20, MSVC-safe, no `thread_local` in core, no `std::fstream` in code that builds for wasm.
- Log through the engine logger, never `stderr`.
- Before handing back the patch, run these and put the exit codes and the last lines of each output in the report:
  - `zig build test -Doptimize=fast`
  - `zig build tas -Doptimize=fast`
  - `zig build -Dtarget=wasm32-wasi -Doptimize=fast --prefix /tmp/webrel`
- **Run every new program and script yourself** before handing it back, and paste its output. The last patch had
  scripts that were never run, with guessed click positions and expectations. A test that wasn't run doesn't count.
- If a test finds a real bug, don't fix it: leave the test in, mark it as a known failure, and describe the bug in
  the report.

## 1. Stress tests (`apps/stress`, one program with scenarios)

A new app `stress`:
- It uses `CommandLine`, with `--scenario NAME` and `--scale N`, and `Example(...)` lines in its help.
- It runs one scenario for a fixed number of frames (`--frames`, the engine option).
- At the end it logs one result line: `[Stress] <scenario> scale <N>: <numbers>`.
- With `--bench FILE` the engine already writes frame-time percentiles. Use that, don't time things yourself.
- The CI runner's counters (tools/ci/counters.py) will add instructions, cache misses and energy.

Scenarios (each logs what it did, so a regression shows in numbers):

| Scenario | What it does | Logs |
|---|---|---|
| `entities` | N entities (default 100 000) with Transform + a small game component; a system moves them every fixed step; 10 % are destroyed and re-created every second; `Each<A, B>` over them | entities alive, creates / destroys per second, ms per Each pass |
| `voices` | N audio voices at once (default 256): short generated clips (no files, like apps/audio_lab), `PlayCallback` voices too; positions change every frame with the spatial-audio module | voices playing, voices refused, mixer time if available |
| `physics2d` | N dynamic bodies (default 5 000 circles and boxes) falling into a box of static walls | bodies, steps, ms per step, sleeping bodies at the end |
| `physics3d` | the same with Box3D (default 2 000 boxes into a pit) | same |
| `assets` | writes N small PNG / WAV / glTF files into a `MemoryMount` (generated in code), then loads them all with `LoadAsync` while frames run, then again with `Load` | files, seconds to all-loaded for each way, peak frame time while loading |
| `sprites` | N sprites (default 50 000) drawn through `IRenderer2D` | draws, frame time |

Add a `# ci:`-style list for the CI runner as `tests/stress/stress.txt`: one line per run (app arguments), with
small scales so the whole list runs in under two minutes on a laptop. Then add a `stress` job to
`tools/ci/ci_runner.py`:
- copy the shape of `usage_job`;
- each run is measured with `counters.Measure` like the usage runs;
- the job writes one metrics line per run;
- in `tools/ci/profiles.json`, add it to the "perf" and "heavy" profiles.

## 2. Render validation across backends (`tools/ci/render_validate.py` + a scene app mode)

**Goal:** the same representative scenes, drawn on every backend this machine has, should give images that agree.
- Vulkan and software on Linux / Windows, Metal and software on macOS, WebGPU in Chrome.
- The OpenGL path is also included as a reference where it is compiled in.

**Scenes:**
- `lab3d --scene gallery` (PBR, shadows, fog off);
- `lab3d --scene physics` (paused at a fixed frame);
- a 2D scene: `ui_demo` with `tests/ui/coverage/*.html`;
- `model_viewer` on the DamagedHelmet sample (the CI runner fetches the glTF samples; see `ensure_assets`).

**Getting one exact frame:**
- Add an engine option `--screenshot-at N FILE` (runtime/src/CommandLine.cpp + Engine): at frame N, write the
  rendered frame as PNG to FILE, then quit.
- The render module already writes F12 screenshots: reuse that path.
- Fix everything that moves for these runs: `--seed 1 --hz 120 --time-scale` as needed, and the TAS "one fixed
  step per frame" mode (`--tas` with a script that only waits, or a new `--fixed-frames` option that does the same
  without a script).
- Animations, particles and the camera must land on the same pose on every backend.

**Comparing:**
- `tools/ci/render_validate.py` runs each scene on each available renderer (`--renderer gl|gfx|software`).
- Compare every pair against the software image: per-channel mean absolute difference, max difference, and the
  share of pixels that differ by more than 8/255.
- Also a simple structural check: the mean and standard deviation of 16×16 blocks.
- Pass/fail thresholds go in a small table per scene.
- Write a side-by-side + difference image for each pair into the CI logs (the results gallery shows PNGs).
- **The images are not compared to stored reference images in the repo.** Backends are compared with each other.
- Add a `render-validate` job to the runner and to the "perf" and "heavy" profiles.

## Report

For each scenario and each scene:
- the command;
- the output on your machine;
- the numbers;
- any differences you found and what you think causes them. Don't change renderer code to make them pass.
