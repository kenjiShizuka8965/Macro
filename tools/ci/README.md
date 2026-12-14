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
- `--assets ~/glTF-Sample-Assets/Models` also runs the engine frame-time benchmarks (`tools/dev/bench.py`).
- Linux needs the usual build deps, plus `vulkaninfo` (vulkan-tools) for the GPU probe.

The runner pushes with your normal git credentials (SSH key or credential helper), and only to `ci-results`.

## What a run contains

Each run writes `results/<machine>/<commit>.json` and `latest.json`, with:

- **host:** OS, CPU and its SIMD flags (AVX2/AVX-512/NEON features), GPUs, Vulkan device and driver, and the
  Vulkan extensions that matter (video decode/encode, ray query/tracing, cooperative matrix, mesh shaders, atomics,
  float16/int8).
- **jobs:** `build`, `test` (core, module and gfx tests on software and on this machine's GPU backend: Metal on
  macOS, Vulkan elsewhere) and `raster` (software renderer timings). Each job records its exit code, time,
  failure lines, every metric line (accuracy and timing numbers), and the end of its output.

Full logs stay on the machine in `~/.macro-ci/logs/<commit>/`. The last 30 runs are kept (`--keep`).

## Read the results

```sh
python3 tools/ci/ci_report.py                    # latest per machine, plus numbers that moved > 10% since its last run
python3 tools/ci/ci_report.py --machine m5-air --all-metrics
```

## Safety

The runner only runs the fixed commands listed above: zig build, zig build test, the bench binaries, and the probe
tools. It never runs anything it reads from results or from the network. It does build and run whatever is on
`main`, the same as `git pull` and then building. So only point it at repositories you control.
