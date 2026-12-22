# CI on real hardware

`ci_runner.py` tests every new commit on `main` on the machine it runs on, and publishes the results on the
`ci-results` branch. `ci_report.py` reads them back. You need Python 3.9 or newer, git, and zig 0.17.x. It uses
nothing else.

## Start a runner (once per machine)

```sh
# macOS (M5): Metal, NEON, VideoToolbox
python3 tools/ci/ci_runner.py --machine m5-air

# Linux / Windows with the 7900 XTX: real Vulkan, AVX2 / AVX-512, VCN video
python3 tools/ci/ci_runner.py --machine xtx-linux        # or xtx-windows (py tools\ci\ci_runner.py ...)
```

- `--machine` is the folder the results go to. Use one name per machine and OS.
- The first run clones the repo into `~/.macro-ci/repo`. Your own checkouts are never touched.
- It then checks for new commits every 2 minutes (`--interval`).
- Stop it with Ctrl+C. To try one run without publishing anything, add `--once --no-push`.
- Linux needs the usual build deps, plus `vulkaninfo` (vulkan-tools) for the GPU probe.

### A low-end Linux laptop (Fedora KDE; e.g. a ThinkPad with a 10th-gen i5, Intel graphics, 8 GB)

It runs the `low` profile (`profiles.json`): build, tests, usage/TAS, stress and per-op timings, i.e. how the engine
does on the hardware most players have. Builds use 4 parallel jobs (`build_jobs`) so 8 GB of RAM is enough. Builds
are slow there, so it tests only the commits where a full run is due (`full_only`: every 25 commits, the same commits
the other machines run in full); zig's cache keeps those builds incremental, so after the first one they are shorter.

```sh
sudo dnf install git python3 vulkan-loader mesa-vulkan-drivers vulkan-tools xorg-x11-server-Xvfb
# H.264 / AAC for the video tests: Fedora's own ffmpeg-free lacks them; RPM Fusion's libraries have them
sudo dnf install https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$(rpm -E %fedora).noarch.rpm
sudo dnf swap ffmpeg-free ffmpeg --allowerasing
# zig 0.17.x is not packaged: unpack the official tarball and put it on PATH (or pass --zig /path/to/zig)
python3 tools/ci/ci_runner.py --machine thinkpad
```

- Keep it on mains power and stop it sleeping (System Settings, Power Management: "When inactive: do nothing" on AC),
  or runs stop half way. Battery-saver profiles also skew timings: use the balanced or performance power profile.
- The first start asks for sudo once to make the CPU's performance counters and energy readings available
  (`--no-sudo` to skip; then those numbers are missing).
- `vulkaninfo --summary` should list the Intel GPU (Mesa ANV). If it shows only llvmpipe, the GPU tests run on the CPU.

The runner clones from the same remote URL as the checkout you start it from. If you cloned with SSH (`git@github.com:...`),
it uses your SSH key, so check `ssh -T git@github.com` works. Over HTTPS it needs a credential helper or token, or
pass `--repo git@github.com:kenjiShizuka8965/Macro.git`. It never waits at a password prompt: a clone or push it
can't authenticate fails at once with a message. It pushes only to `ci-results`.

## What a run contains

You start it once. After each fetch the runner restarts into the newest `tools/ci/ci_runner.py` from its clone,
so improvements to the suite reach your machines on their own. A commit with a broken runner is not restarted into.

Each run writes `results/<machine>/<commit>.json` and `latest.json`:

- **host:** OS, CPU and its SIMD flags (AVX2/AVX-512/NEON features), GPUs, Vulkan device and driver, and the
  Vulkan extensions that matter (video decode/encode, ray query/tracing, cooperative matrix, mesh shaders, atomics,
  float16/int8).
- **correctness:**
  - `test`: core, module and gfx tests on software and on this machine's GPU backend (Metal on macOS, Vulkan
    elsewhere), with an accuracy number per check;
  - `fuzz`: the parsers under UBSan and hardened libc++;
  - `web`: the WebGPU suite in headless Chrome. It runs only when Chrome and `pip install websocket-client` are
    there. On the Mac this is WebGPU on real Metal.
- **perf:**
  - `raster`: software renderer timings;
  - `compile`: build time with nothing changed, with one module `.cpp` changed, and with a core header changed;
  - the `test` lines also carry GPU-synced compute, loop and storage timings.
- **usage:** the real apps on real models: Fox, CesiumMan, DamagedHelmet, Sponza, MorphPrimitivesTest and the
  UTF-8-named Unicode test model, on gl, gfx and software, plus ui_demo and audio_lab. Each gets its exit code,
  frame-time p50/p99, CPU time, input-to-present latency, peak RAM and error lines. The models are Khronos
  glTF-Sample-Assets, fetched once into `~/.macro-ci/assets` with a sparse clone (only those folders).
  Linux without a display uses `xvfb-run`.

Each job records its exit code, time, failure lines, every metric line, and the end of its output. Full logs stay
on the machine in `~/.macro-ci/logs/<commit>/`. The last 30 runs are kept (`--keep`). Before each run a zig cache (the clone's `.zig-cache` or the global one) over 30 GB is deleted whole (`--cache-limit-gb`), and the glTF sample clone is never narrowed again once it holds every model (it used to re-fetch them each coverage run). `--jobs test,usage` runs a
subset.

## Which jobs a machine runs

`tools/ci/profiles.json` assigns each machine a profile. Each run reads it from the commit being tested, so to
change what a machine runs, edit the file and push; the runners follow on their next commit.

| Profile | Jobs | Machines |
|---|---|---|
| light | probe, build, test, usage | m5-air |
| perf | probe, build, test, raster, usage, compile | macmini (steady timings) |
| heavy | everything, plus `coverage` | xtx-linux (16 cores) |

Machines not listed get `default`. `--jobs a,b` on the command line overrides the profile.

## What each run tests

Most commits touch one corner of the tree, so a run tests only what changed. Each job lists the paths it depends on
(`JOB_PATHS` in `ci_runner.py`). It runs when one of those changed since the last commit on which that job
**passed**, so a failing job keeps running until it is fixed, and a job skipped for many commits still sees
everything that changed in between. `test` picks only the affected test programs (`core-test`, `gfx-test`,
`module-test`). A docs-only commit runs nothing. A `build.zig` change re-runs the compile and correctness jobs,
but not the perf ones. Skipped jobs appear in the results with the reason and `lastPassed`.

Every 25 commits of main history (`FULL_EVERY`) each runner does a **full run** of everything in its profile,
whatever changed, to keep the whole engine tracked. Commits are counted with `git rev-list --count`, which every
runner sees the same, so they all do their full run at the first commit they test past each multiple of 25 (usually
the same commit), and full runs can be compared across machines. A machine's first run, `--full`, `--once` and `--jobs` are full runs too. The
whole-engine compile timing (`compile`) runs only in full runs.

`p2p` (machine to machine over IPv6 and IPv4; needs `~/.macro-ci/p2p-shared.key`, the same on every CI machine)
runs on its own thread, started right after the build, so waiting on other machines never holds up the other jobs.
Its result is collected before the run is published.

It also tests the rendezvous + relay server across the machines. The machine named in `profiles.json` `p2p_relay`
(xtx-linux) keeps `macro_relay` running on UDP 47800, restarting it only when its binary changes. Every machine keeps
a resident member in room `ci`, and each run joins briefly to ping every member. It reports whether each pair ended up
direct, through a player or through the server, with round trips and loss.

`coverage` (heavy) runs every Khronos sample model, in every variant, through the loader. That's about 2 GB of
models, fetched once. Each file comes out as ok, loaded with warnings, failed, or crashed, and the job builds a
table of which extensions are ignored and which are required by models that then fail to load. Every model that
loads is also drawn for 5 frames on gfx. Missing features count as data; only crashes fail the job.

## Read the results

```sh
python3 tools/ci/ci_report.py                    # latest per machine, plus numbers that moved > 10% since its last run
python3 tools/ci/ci_report.py --machine m5-air --all-metrics
```

## Safety

The runner only runs the fixed commands listed above: zig build/test/fuzz, the WebGPU test script, the engine's
own apps and bench binaries, and the probe tools. It never runs anything it reads from results or from the network. It does build and run whatever is on
`main`, the same as `git pull` and then building. So only point it at repositories you control.
