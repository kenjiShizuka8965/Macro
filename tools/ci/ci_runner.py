#!/usr/bin/env python3
"""MacroEngine CI runner for real hardware (the developer's Mac, GPU boxes): new commit -> build -> test -> bench ->
results as JSON on the repo's `ci-results` branch, where tools/ci/ci_report.py (or anyone with the repo) reads them.

    python3 tools/ci/ci_runner.py --machine m5-air                 # loop: check for new commits every 2 minutes
    python3 tools/ci/ci_runner.py --machine xtx-linux --once       # test the newest commit once and exit
    python3 tools/ci/ci_runner.py --machine xtx-linux --once --no-push   # dry run: results stay local

What it does, every --interval seconds:
  1. `git fetch` in its own clone (--home, default ~/.macro-ci/repo; your working copies are never touched);
  2. if origin/main has a commit it has not tested: check it out (build caches kept), then run the jobs below,
     each with a timeout, output saved under --home/logs/<commit>/;
  3. writes results/<machine>/<commit>.json + latest.json on the `ci-results` branch (a separate worktree) and
     pushes (rebasing on other machines' results; each machine only writes its own folder, so they never conflict).

Jobs (fixed list - the runner only ever runs these commands, never anything read from results or the network),
in three groups:
  correctness  test    zig build test -Doptimize=fast (core, module and gfx tests: software + this machine's GPU
                       backend - Vulkan on Linux/Windows, Metal on macOS; accuracy numbers per check)
               fuzz    zig build fuzz (parsers under UBSan + hardened libc++)
               web     the WebGPU suite in headless Chrome (only when Chrome and `websocket-client` are installed)
               browsers the web test pages in every browser found, through WebDriver (tools/web/webdriver_tests.py:
                       Chrome, Edge, Firefox / LibreWolf / Floorp / Waterfox / Zen, Safari; their drivers on PATH)
  net          a headless net_test server and two clients over UDP on this machine (replication end to end)
  validate     spirv-val over the Vulkan backend's SPIR-V and the Vulkan validation layer over the gfx tests, with
               whatever of spirv-val / glslangValidator / naga / tint / dxc / vulkaninfo / xcrun metal is on PATH
  sizes        bytes of every built program and library, per commit (results JSON "sizes")
  counters     every test program, TAS script and usage run reports hardware counters and energy where the machine
               gives them (tools/ci/counters.py: Linux perf + RAPL + amdgpu power, macOS powermetrics with sudo)
  perf         raster  zig-out/bin/gfx_raster_bench (software renderer)
               compile build times: nothing changed, one module .cpp changed, a core header changed
               (the test job also prints GPU-synced timings: compute, loops, storage)
  usage        usage   the apps on real models (Khronos glTF samples, fetched once into --home/assets with a
                       sparse git clone): model_viewer on gl / gfx / software, a UTF-8 file name, ui_demo,
                       audio_lab - exit code, frame times p50 / p99, input-to-present latency, peak RAM, errors
               stress  apps/stress scenarios from tests/stress/stress.txt (one line per run): entity churn, audio
                       voices, physics, asset loading, 2D sprites - [Stress] numbers + frame times + counters
               render-validate tools/ci/render_validate.py: the same representative scenes on every renderer this
                       machine has (gl / gfx / software), the identical frame compared image against image
  plus         probe   OS, CPU + SIMD flags, GPUs, Vulkan device + extensions (video codecs, ray tracing ...)
               build   zig build -Doptimize=fast (everything else needs it)
The runner updates itself: after each fetch it restarts into the newest tools/ci/ci_runner.py of its clone, so
starting it once is enough.

Needs: git with access to the repo (your usual SSH key / credential helper: it pushes to `ci-results` only),
zig 0.17.x on PATH (or --zig), Python 3.9+. Trust: it builds and runs whatever is on the repo's main branch, as a
developer would after `git pull` - run it only for repos you control.
"""
import argparse
import glob
import datetime
import json
import os
import platform
import re
import shutil
import signal
import subprocess
import threading
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import counters  # hardware counters + energy per run (tools/ci/counters.py)
import time
from pathlib import Path

FALLBACK_REPO = "git@github.com:kenjiShizuka8965/Macro.git" # SSH: uses the machine's SSH key
# git must never wait for a password: no prompt, fail with a message (SSH: no host-key question either).
os.environ["GIT_TERMINAL_PROMPT"] = "0"
os.environ.setdefault("GIT_SSH_COMMAND", "ssh -o BatchMode=yes")


def default_repo():
    """The URL of the checkout this script was started from (so SSH clones use SSH), else the SSH URL."""
    here = Path(__file__).resolve().parent
    code, out, _, _ = run(["git", "-C", str(here), "remote", "get-url", "origin"], timeout=30)
    url = out.strip() if code == 0 else ""
    return url if url and "macro-ci" not in str(here) else FALLBACK_REPO
RESULTS_BRANCH = "ci-results"
SCHEMA = 1
# Output lines that carry no information (driver chatter); everything else from the tests is kept as metrics.
NOISE = re.compile(r"^\[vulkan\]\s+(warning: running on a CPU emulation|run `vulkaninfo|\(|  )|^\s*$")
# Real failures only: test CHECK failures, compiler / zig errors, crashes, mismatch markers. (Accuracy lines such as
# "worst error: 2e-7" are metrics, not failures.)
FAIL = re.compile(r"\bFAILED\b|\bFAIL\b|^error:|: error:|Assertion|Segmentation fault|panic|terminate called|\bMISMATCH\b|\bWRONG\b|TIMEOUT")


def log(msg):
    print(f"[ci {datetime.datetime.now().strftime('%H:%M:%S')}] {msg}", flush=True)


ZIG_BUILD_JOBS = 0 # >0: every `zig build` gets -jN (profiles.json "build_jobs": machines with little RAM)


def end_stale_binaries(repo):
    """Windows: a program of ours still running from zig-out/bin (left over from an earlier run that lost its
    process tree) keeps its .exe locked, and the build then fails to install over it ("AccessDenied"). End them.
    Returns the names ended."""
    if os.name != "nt":
        return []
    folder = str((Path(repo) / "zig-out" / "bin").resolve())
    script = ("$f = $args[0]; Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($f, 'OrdinalIgnoreCase') } | "
              "ForEach-Object { $_.ProcessName; Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }")
    try:
        out = subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", script, folder],
                             capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    return [l.strip() for l in out.splitlines() if l.strip()]


def with_build_jobs(cmd):
    """`zig build ...` (also when wrapped, e.g. by a counter tool) with -jN inserted after `build`."""
    if ZIG_BUILD_JOBS <= 0:
        return cmd
    cmd = list(cmd)
    for i in range(len(cmd) - 1):
        if Path(str(cmd[i])).name.startswith("zig") and cmd[i + 1] == "build" and not any(str(a).startswith("-j") for a in cmd):
            return cmd[:i + 2] + [f"-j{ZIG_BUILD_JOBS}"] + cmd[i + 2:]
    return cmd


# Settings every engine app the runner starts gets (--set KEY=VALUE): quiet audio - a TAS that opens a menu with music
# must not blast whoever sits next to the machine. The runner's --app-set replaces the list.
APP_SETTINGS = ["audio.master=5"]
ENGINE_FLAGS = {"--tas", "--frames", "--page", "--bench", "--screenshot-at", "--renderer"}


def with_app_settings(cmd):
    """An engine app's command line (a zig-out/bin program given engine flags) with APP_SETTINGS added after it."""
    cmd = list(cmd)
    if not any(str(a) in ENGINE_FLAGS for a in cmd):
        return cmd
    for i, a in enumerate(cmd):
        if "zig-out" in str(a) and Path(str(a)).parent.name == "bin":
            extra = [x for kv in APP_SETTINGS for x in ("--set", kv)]
            return cmd[:i + 1] + extra + cmd[i + 1:]
    return cmd


def run(cmd, cwd=None, timeout=None, env=None, check=False):
    """Runs a command (a list: no shell), returns (exit code, combined output, seconds, timed out)."""
    t0 = time.time()
    cmd = with_app_settings(with_build_jobs(cmd))
    try:
        if os.name == "nt": # (subprocess.run's timeout kills only the child, then waits for the pipe: a grandchild that
            # holds it - a browser's helper process - would hang the runner forever; end the whole tree instead)
            p = subprocess.Popen(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            try:
                raw, _ = p.communicate(timeout=timeout)
            except subprocess.TimeoutExpired:
                subprocess.run(["taskkill", "/PID", str(p.pid), "/T", "/F"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
                try:
                    raw, _ = p.communicate(timeout=60)
                except subprocess.TimeoutExpired:
                    raw = b""
                out = raw.decode("utf-8", "replace") + f"\n[ci] TIMEOUT after {timeout} s (process tree ended)\n"
                return -1, out, time.time() - t0, True
            out = raw.decode("utf-8", "replace")
            if check and p.returncode != 0:
                raise RuntimeError(f"{' '.join(map(str, cmd))} failed ({p.returncode}):\n{out[-2000:]}")
            return p.returncode, out, time.time() - t0, False
        p = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        out = p.stdout.decode("utf-8", "replace")
        if check and p.returncode != 0:
            raise RuntimeError(f"{' '.join(map(str, cmd))} failed ({p.returncode}):\n{out[-2000:]}")
        return p.returncode, out, time.time() - t0, False
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b"").decode("utf-8", "replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        return -1, out + f"\n[ci] TIMEOUT after {timeout} s\n", time.time() - t0, True
    except FileNotFoundError as e:
        return -2, f"[ci] not found: {e}\n", time.time() - t0, False


def git(repo, *args, check=True, timeout=600):
    code, out, _, _ = run(["git", "-C", str(repo), *args], timeout=timeout, check=check)
    return out.strip() if code == 0 else None


# ------------------------------------------------------------------------------------------------- machine probe

def first_line(cmd):
    code, out, _, _ = run(cmd, timeout=30)
    return out.strip().splitlines()[0].strip() if code == 0 and out.strip() else None


def probe(zig):
    info = {"os": platform.platform(), "machine": platform.machine(), "python": platform.python_version(), "cpus": os.cpu_count()}
    info["zig"] = first_line([zig, "version"])
    info["git"] = first_line(["git", "--version"])
    system = platform.system()
    flags = []
    if system == "Linux":
        try:
            text = Path("/proc/cpuinfo").read_text(errors="replace")
            m = re.search(r"^model name\s*:\s*(.+)$", text, re.M)
            info["cpu"] = m.group(1).strip() if m else platform.processor()
            m = re.search(r"^(flags|Features)\s*:\s*(.+)$", text, re.M)
            flags = m.group(2).split() if m else []
        except OSError:
            pass
        code, out, _, _ = run(["lspci"], timeout=30)
        if code == 0:
            info["gpus"] = [l.split(": ", 1)[-1] for l in out.splitlines() if re.search(r"VGA|3D|Display", l)]
    elif system == "Darwin":
        info["cpu"] = first_line(["sysctl", "-n", "machdep.cpu.brand_string"])
        code, out, _, _ = run(["sysctl", "hw.optional"], timeout=30)
        if code == 0:
            flags = [l.split(":")[0].replace("hw.optional.", "") for l in out.splitlines() if l.strip().endswith(": 1")]
        code, out, _, _ = run(["system_profiler", "SPDisplaysDataType"], timeout=60)
        if code == 0:
            info["gpus"] = [l.split(":", 1)[1].strip() for l in out.splitlines() if "Chipset Model" in l]
            metal = [l.strip() for l in out.splitlines() if "Metal" in l]
            if metal:
                info["metal"] = metal[0]
    elif system == "Windows":
        ps = ["powershell", "-NoProfile", "-Command"]
        info["cpu"] = first_line(ps + ["(Get-CimInstance Win32_Processor).Name"])
        code, out, _, _ = run(ps + ["(Get-CimInstance Win32_VideoController).Name"], timeout=60)
        if code == 0:
            info["gpus"] = [l.strip() for l in out.splitlines() if l.strip()]
    # memory: a peak-RAM number means little without it (swapping turns frame times into disk times)
    try:
        if system == "Linux":
            m = re.search(r"^MemTotal:\s+(\d+) kB", Path("/proc/meminfo").read_text(), re.M)
            info["ram_gb"] = round(int(m.group(1)) / 1024 / 1024, 1) if m else None
        elif system == "Darwin":
            info["ram_gb"] = round(int(first_line(["sysctl", "-n", "hw.memsize"]) or 0) / 2**30, 1)
        elif system == "Windows":
            info["ram_gb"] = round(int(first_line(["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory"]) or 0) / 2**30, 1)
    except (OSError, ValueError, TypeError):
        pass
    interesting = {"sse4_2", "avx", "avx2", "fma", "f16c", "avx512f", "avx512bw", "avx512vl", "avx512_bf16", "avx_vnni",
                   "asimd", "fp16", "asimdhp", "asimddp", "sve", "sve2", "i8mm", "bf16", "neon", "arm.FEAT_FP16",
                   "arm.FEAT_DotProd", "arm.FEAT_I8MM", "arm.FEAT_BF16", "arm.FEAT_SME", "arm.FEAT_SME2"}
    info["cpu_flags"] = sorted(f for f in flags if f in interesting or f.startswith("arm.FEAT_SME"))
    # Vulkan: device + the extensions that decide features (ray tracing, cooperative matrix, video codecs ...)
    code, out, _, _ = run(["vulkaninfo", "--summary"], timeout=60)
    if code == 0:
        info["vulkan_summary"] = [l.strip() for l in out.splitlines() if re.search(r"deviceName|driverName|driverInfo|apiVersion|deviceType", l)][:24]
        code, full, _, _ = run(["vulkaninfo"], timeout=120)
        if code == 0:
            ext = sorted(set(re.findall(r"\b(VK_(?:KHR|EXT|NV|NVX|AMD|AMDX|MESA|INTEL|QCOM|ARM|IMG|HUAWEI|GOOGLE|VALVE|MSFT|FB|SEC|ANDROID)_[A-Za-z0-9_]+)", full)))
            wanted = re.compile(r"video|ray_query|ray_tracing|acceleration_structure|cooperative_matrix|mesh_shader|"
                                r"shader_float16|shader_integer_dot|subgroup|descriptor_buffer|shader_atomic|8bit|16bit|"
                                r"maintenance|external_memory|timeline|buffer_device_address|interlock|tile_image|tile_shading|"
                                r"local_read|rasterization_order|fragment_shading_rate|shader_object", re.I)
            info["vulkan_extensions"] = [e for e in ext if wanted.search(e)]
            info["vulkan_extensions_all"] = ext # (every device extension vulkaninfo lists: features are picked from these)
    return info


# ------------------------------------------------------------------------------------------------------- jobs

# Summary lines kept whatever the cap (the wasm runtime's spec totals and speed came last in `zig build test` and fell
# off the 400-line window, so its numbers never reached the reports).
PINNED = re.compile(r"^(spec \(passes|performance|\s*fib\(|wasm tests:|all \w+ tests passed|mod manager|fuel instrumentation|dtypes \(|layout dump|\s*FAIL|\s*\d+ spec modules instrumented|\s*resource caps)")


def metrics_from(text):
    """Every informative line (accuracy, timings, counts) - the test programs print one per check."""
    keep, pinned = [], []
    for line in text.splitlines():
        if NOISE.search(line) or len(line) > 400:
            continue
        (pinned if PINNED.search(line) else keep).append(line.rstrip())
    return pinned + keep[-400:]


ASSETS_REPO = "https://github.com/KhronosGroup/glTF-Sample-Assets.git"
ASSET_MODELS = ["Fox", "CesiumMan", "DamagedHelmet", "Sponza", "MorphPrimitivesTest", "Unicode❤♻Test"]
# usage scenarios: name -> (app, arguments); {m} = the models folder. Frame counts keep each run under ~30 s.
USAGE = [
    ("fox-anim-gl", "model_viewer", ["{m}/Fox/glTF-Binary/Fox.glb", "--anim", "--renderer", "gl"], 600),
    ("fox-anim-gfx", "model_viewer", ["{m}/Fox/glTF-Binary/Fox.glb", "--anim", "--renderer", "gfx"], 600),
    ("cesium-gfx", "model_viewer", ["{m}/CesiumMan/glTF-Binary/CesiumMan.glb", "--anim", "--renderer", "gfx"], 600),
    ("cesium-software", "model_viewer", ["{m}/CesiumMan/glTF-Binary/CesiumMan.glb", "--renderer", "software"], 60),
    ("helmet-gl", "model_viewer", ["{m}/DamagedHelmet/glTF-Binary/DamagedHelmet.glb", "--renderer", "gl"], 600),
    ("helmet-gfx", "model_viewer", ["{m}/DamagedHelmet/glTF-Binary/DamagedHelmet.glb", "--renderer", "gfx"], 600),
    ("sponza-gl", "model_viewer", ["{m}/Sponza/glTF/Sponza.gltf", "--renderer", "gl"], 300),
    # Gaussian splats ({s} = generated clouds, tools/ci/make_splats.py): sort + projection + raster per frame
    ("splats-1m-gl", "model_viewer", ["{s}/splats-1m-sh0.ply", "--renderer", "gl"], 200),
    ("splats-1m-gfx", "model_viewer", ["{s}/splats-1m-sh0.ply", "--renderer", "gfx"], 200),
    ("splats-250k-sh3-gl", "model_viewer", ["{s}/splats-250k-sh3.ply", "--renderer", "gl"], 200),
    ("splats-250k-sh3-gfx", "model_viewer", ["{s}/splats-250k-sh3.ply", "--renderer", "gfx"], 200),
    ("sponza-gfx", "model_viewer", ["{m}/Sponza/glTF/Sponza.gltf", "--renderer", "gfx"], 300),
    # gfx vs GL at a small size (fill vs per-vertex cost)
    ("sponza-gfx-small", "model_viewer", ["{m}/Sponza/glTF/Sponza.gltf", "--renderer", "gfx", "--size", "320x180"], 300),
    ("sponza-gl-small", "model_viewer", ["{m}/Sponza/glTF/Sponza.gltf", "--renderer", "gl", "--size", "320x180"], 300),
    ("morph-gfx", "model_viewer", ["{m}/MorphPrimitivesTest/glTF-Binary/MorphPrimitivesTest.glb", "--renderer", "gfx"], 300),
    ("utf8-name-gl", "model_viewer", ["{m}/Unicode❤♻Test/glTF-Binary/Unicode❤♻Test.glb", "--renderer", "gl"], 120),
    ("vr-avatar-gfx", "vr_lab", ["--vr-sim", "--avatar", "{m}/CesiumMan/glTF-Binary/CesiumMan.glb", "--renderer", "gfx"], 300),
    ("ui-gl", "ui_demo", ["--renderer", "gl"], 300),
    ("ui-gfx", "ui_demo", ["--renderer", "gfx"], 300),
    # media + timeline page: a <model> rendered into a view target, timed text (players log "[UI] <tag> ..." on failure)
    ("ui-media-gl", "ui_demo", ["--page", "tests/ui/media.html", "--renderer", "gl"], 400),
    ("ui-media-gfx", "ui_demo", ["--page", "tests/ui/media.html", "--renderer", "gfx"], 400),
    ("ui-scene-gfx", "ui_demo", ["--page", "tests/ui/scene.html", "--scene", "tests/ui/scene.yarn", "--renderer", "gfx"], 300),
    ("audio-lab", "audio_lab", [], 300),
]
# Runs one command and reports its peak RAM (POSIX: the wrapper is the app's only parent, so RUSAGE_CHILDREN is it).
RSS_WRAPPER = (
    "import resource, subprocess, sys\n"
    "code = subprocess.call(sys.argv[1:])\n"
    "kb = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss\n"
    "kb = kb // 1024 if sys.platform == 'darwin' else kb\n"
    "print(f'[ci-rss-kb] {kb}', file=sys.stderr)\n"
    "sys.exit(code)\n")


def ensure_assets(home, full=False):
    """The glTF sample models: a sparse, shallow clone - only the usage models, or every model (coverage)."""
    dst = home / "assets"
    if not (dst / ".git").exists():
        log("fetching glTF sample models (sparse clone, once)")
        code, out, _, _ = run(["git", "clone", "-q", "--depth", "1", "--filter=blob:none", "--sparse", ASSETS_REPO, str(dst)], timeout=1800)
        if code != 0:
            log("could not fetch the glTF samples: usage scenarios with models are skipped")
            return None
    want = ["Models"] if full else [f"Models/{m}" for m in ASSET_MODELS]
    marker = dst / ".macro-ci-sparse"
    # Only ever widen: once every model is checked out, keep it (switching the sparse set back and forth made git
    # fetch the full set again on every coverage run - packs piled up into 100+ GB).
    if marker.exists() and marker.read_text() == "Models":
        return dst / "Models"
    if not marker.exists() or marker.read_text() != "\n".join(want):
        if full:
            log("fetching every glTF sample model (coverage; once)")
        git(dst, "sparse-checkout", "set", *want, check=False, timeout=3600)
        marker.write_text("\n".join(want))
    return dst / "Models"


def dir_bytes(path):
    """Size of a folder (du when there is one: much faster than walking millions of cache files in Python)."""
    if not path.exists():
        return 0
    if shutil.which("du"):
        code, out, _, _ = run(["du", "-sk", str(path)], timeout=600)
        if code == 0 and out.split():
            return int(out.split()[0]) * 1024
    return sum(f.stat().st_size for f in path.rglob("*") if f.is_file())


def trim_caches(home, repo, limit_gb):
    """Zig's caches grow with every commit tested and are never pruned by zig: a cache over the limit is deleted whole
    (the next build is a full one, then hits again). Also compacts the asset clone's git objects."""
    zig_global = Path(os.environ.get("ZIG_GLOBAL_CACHE_DIR", Path.home() / ".cache" / "zig"))
    for cache in (repo / ".zig-cache", zig_global):
        size = dir_bytes(cache)
        if size > limit_gb * 1e9:
            log(f"{cache} is {size / 1e9:.1f} GB (limit {limit_gb} GB): deleting it")
            shutil.rmtree(cache, ignore_errors=True)
    # Cache epoch: zig's cache can keep objects compiled against an old struct layout after a header change (seen 23
    # Dec: SettingInfo grew a vector and the stale objects freed a double as a pointer - exit -6 / 250 everywhere).
    # tools/ci/cache_epoch.txt is bumped by hand after such a change; a new value clears the repo's .zig-cache once.
    epoch_file, seen_file = repo / "tools" / "ci" / "cache_epoch.txt", home / "cache_epoch_seen.txt"
    epoch = epoch_file.read_text().strip() if epoch_file.exists() else ""
    seen = seen_file.read_text().strip() if seen_file.exists() else ""
    if epoch and epoch != seen:
        log(f"cache epoch {seen or '-'} -> {epoch}: clearing {repo / '.zig-cache'}")
        shutil.rmtree(repo / ".zig-cache", ignore_errors=True)
        seen_file.write_text(epoch + "\n")
    assets = home / "assets"
    if (assets / ".git").exists() and dir_bytes(assets / ".git") > 4e9:
        log("compacting the glTF sample clone's git objects")
        git(assets, "gc", "-q", "--prune=now", check=False, timeout=3600)


def pick_display(repo):
    """Where the apps can open a window: the runner's own session, else the machine's desktop (:0 - a real GPU, as
    when started over SSH), else a virtual X server (xvfb-run: Vulkan still uses the GPU, OpenGL is software there).
    Each candidate is tried with a 3-frame ui_demo. Returns (label, env, command prefix) or None."""
    candidates = []
    if not sys.platform.startswith("linux"):
        return ("desktop", dict(os.environ), [])
    if os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        candidates.append(("session " + os.environ.get("DISPLAY", os.environ.get("WAYLAND_DISPLAY", "")), dict(os.environ), []))
    # The desktop's X server or Xwayland (Wayland sessions): every display socket, with every auth file it may use.
    uid = os.getuid()
    run_dir = Path(f"/run/user/{uid}")
    auths = [None, Path.home() / ".Xauthority", run_dir / "gdm" / "Xauthority"] + sorted(run_dir.glob(".mutter-Xwaylandauth.*")) + sorted(run_dir.glob("xauth_*"))
    for sock in sorted(Path("/tmp/.X11-unix").glob("X*")):
        for auth in auths:
            if auth is not None and not auth.exists():
                continue
            env = dict(os.environ, DISPLAY=":" + sock.name[1:])
            if auth is not None:
                env["XAUTHORITY"] = str(auth)
            candidates.append((f"desktop :{sock.name[1:]}" + (" (Xwayland)" if auth and "Xwayland" in auth.name else ""), env, []))
    if shutil.which("xvfb-run"):
        candidates.append(("xvfb (OpenGL is software here)", dict(os.environ), ["xvfb-run", "-a", "-s", "-screen 0 1600x900x24 +extension GLX"]))
    exe = repo / "zig-out" / "bin" / "ui_demo"
    for label, env, prefix in candidates:
        code, _, _, _ = run(prefix + [str(exe), "--frames", "3", "--size", "320x240"], cwd=repo, timeout=60, env=env)
        if code == 0:
            return (label, env, prefix)
    return None


def ensure_splats(home, repo):
    """The synthetic splat clouds for the usage runs (made once: deterministic, ~10 s for the 1M one)."""
    folder = home / "splats"
    folder.mkdir(parents=True, exist_ok=True)
    for name, count, degree in (("splats-1m-sh0.ply", 1_000_000, 0), ("splats-250k-sh3.ply", 250_000, 3)):
        if not (folder / name).exists():
            run([sys.executable, str(repo / "tools" / "ci" / "make_splats.py"), str(folder / name), str(count), str(degree)], timeout=600)
    return folder


def usage_job(home, repo, logs):
    exe = ".exe" if platform.system() == "Windows" else ""
    models = ensure_assets(home)
    splats = ensure_splats(home, repo)
    lines, failures, worst = [], [], 0
    t0 = time.time()
    display = pick_display(repo)
    if display is None:
        msg = ("no display for the apps: start the runner from a terminal in the desktop session (best: real GPU), "
               "or install xvfb (sudo apt install xvfb; OpenGL is software there)")
        return {"exit": -1, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": [msg], "metrics": [f"usage: {msg}"], "tail": []}
    label, env, prefix = display
    lines.append(f"usage display: {label}")
    all_counters = {}
    for name, app, args, frames in USAGE:
        if models is None and any("{m}" in a for a in args):
            lines.append(f"usage {name}: skipped (no models)")
            continue
        extra_env = dict(a[4:].split("=", 1) for a in args if a.startswith("env:"))
        argv = [a.replace("{m}", str(models)).replace("{s}", str(splats)) for a in args if not a.startswith("env:")]
        if any(a.endswith((".glb", ".gltf", ".ply")) and not os.path.exists(a) for a in argv):
            lines.append(f"usage {name}: skipped (model missing)")
            continue
        report = logs / f"usage-{name}.json"
        report.unlink(missing_ok=True)
        size = [] if "--size" in argv else ["--size", "1280x720"]
        cmd = [str(repo / "zig-out" / "bin" / (app + exe)), *argv, *size, "--frames", str(frames), "--no-vsync", "--bench", str(report)]
        if platform.system() != "Windows":
            cmd = [sys.executable, "-c", RSS_WRAPPER, *cmd]
        meter = counters.Measure(f"usage-{name}", logs)
        code, out, secs, timed_out = run(prefix + meter.wrap(cmd), cwd=repo, timeout=300, env=dict(env, **extra_env))
        stats = counters.run_record(meter.finish(), report)
        all_counters[name] = stats
        (logs / f"usage-{name}.log").write_text(out, encoding="utf-8")
        m = re.search(r"\[ci-rss-kb\] (\d+)", out)
        rss = f", peak RAM {int(m.group(1)) / 1024:.0f} MB" if m else ""
        errors = [l.strip() for l in out.splitlines() if "[ERROR]" in l or FAIL.search(l)][:8]
        errors += [l.strip() for l in out.splitlines() if "[UI] <" in l][:4] # (a UI media player that could not start)
        skipped = sum(1 for l in out.splitlines() if "frame needs" in l or "frame skipped" in l)
        if skipped: # the renderer refused frames (heap too small, invalid frame): the run drew nothing real
            errors.insert(0, f"{skipped} frames not drawn (e.g. {next(l.strip() for l in out.splitlines() if 'frame needs' in l or 'frame skipped' in l)})")
        if app == "model_viewer" and "[Viewer] loaded" not in out:
            errors.insert(0, "the model was not loaded (no '[Viewer] loaded' line)")
        try:
            b = json.loads(report.read_text())
            rows = {r["name"]: r for r in b.get("rows", [])}
            lat = next((r for k, r in rows.items() if "latency" in k.lower()), None)
            perf = (f", frames {b['frames']}, p50 {b['p50_ms']:.2f} ms, p99 {b['p99_ms']:.2f} ms, cpu {b['cpu_avg_ms']:.2f} ms" +
                    (f", latency {lat['avg']:.2f} ms" if lat else "") + f", simd {b.get('simd', '?')}")
        except (OSError, ValueError, KeyError):
            perf = ", no bench report"
        lines.append(f"usage {name}: exit {code}{' TIMEOUT' if timed_out else ''} in {secs:.1f} s{perf}{rss}" + (f", {len(errors)} error lines" if errors else ""))
        lines.append(f"usage {name} | counters: {counters.summary(stats)}")
        try: # where the time goes: GPU timings and the renderer's own steps (the 10 biggest)
            rows = [r for r in json.loads(report.read_text()).get("rows", []) if re.match(r"(gpu|gfx|render: (execute|present)|system: Render)", r.get("name", ""))]
            for r in sorted(rows, key=lambda r: -r.get("avg", 0))[:10]:
                lines.append(f"usage {name} | {r['name']}: avg {r['avg']:.3f} max {r['max']:.3f}")
        except (OSError, ValueError, KeyError):
            pass
        if code != 0 or timed_out:
            failures.append(f"usage {name}: exit {code}" + (f" ({errors[0]})" if errors else ""))
        failures += [f"usage {name}: {e}" for e in errors[:3]]
        if code != 0 or timed_out or errors:
            worst = code if code != 0 else -1 # a run that exits 0 but drew nothing or logged errors fails too
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures[:60], "metrics": lines, "tail": [],
            "runs": all_counters}


def stress_job(home, repo, logs):
    """apps/stress scenarios from tests/stress/stress.txt: one line = one run (arguments), measured with
    counters.Measure + --bench like the usage runs. A run counts when it exits 0 and logs its [Stress] result."""
    exe = ".exe" if platform.system() == "Windows" else ""
    script = repo / "tests" / "stress" / "stress.txt"
    runs = []
    if script.exists():
        for raw in script.read_text(encoding="utf-8").splitlines():
            raw = raw.strip()
            if raw and not raw.startswith("#"):
                runs.append(raw.split())
    lines, failures, worst, all_counters = [], [], 0, {}
    t0 = time.time()
    if not runs:
        return {"exit": -1, "seconds": 0.0, "timed_out": False, "failures": ["no runs in tests/stress/stress.txt"],
                "metrics": ["stress: no runs in tests/stress/stress.txt"], "tail": []}
    display = pick_display(repo)
    if display is None and not all("--headless" in a for a in runs):
        msg = ("no display for the windowed stress runs: start the runner from a terminal in the desktop session, "
               "or install xvfb (sudo apt install xvfb)")
        return {"exit": -1, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": [msg], "metrics": [f"stress: {msg}"], "tail": []}
    label, env, prefix = display if display else ("none (headless runs only)", dict(os.environ), [])
    lines.append(f"stress display: {label}")
    for i, args in enumerate(runs):
        scen = args[args.index("--scenario") + 1] if "--scenario" in args else f"run{i}"
        report = logs / f"stress-{scen}-{i}.json"
        report.unlink(missing_ok=True)
        cmd = [str(repo / "zig-out" / "bin" / ("stress" + exe)), *args, "--no-vsync", "--bench", str(report)]
        if "--headless" not in args and "--size" not in args:
            cmd += ["--size", "640x360"]
        meter = counters.Measure(f"stress-{scen}-{i}", logs)
        code, out, secs, timed_out = run(prefix + meter.wrap(cmd), cwd=repo, timeout=600, env=env)
        stats = counters.run_record(meter.finish(), report)
        all_counters[f"{scen}-{i}"] = stats
        (logs / f"stress-{scen}-{i}.log").write_text(out, encoding="utf-8")
        errors = [l.strip() for l in out.splitlines() if "[ERROR]" in l or FAIL.search(l)][:8]
        result_line = next((l.strip() for l in out.splitlines() if "[Stress] " in l and " scale " in l), "")
        try:
            b = json.loads(report.read_text())
            perf = f", p50 {b['p50_ms']:.2f} ms, p99 {b['p99_ms']:.2f} ms, cpu {b['cpu_avg_ms']:.2f} ms"
        except (OSError, ValueError, KeyError):
            perf = ", no bench report"
        lines.append(f"stress {scen}: exit {code}{' TIMEOUT' if timed_out else ''} in {secs:.1f} s{perf}")
        lines.append(f"stress {scen} | {result_line if result_line else 'no [Stress] result line'}")
        lines.append(f"stress {scen} | counters: {counters.summary(stats)}")
        if not result_line:
            failures.append(f"stress {scen}: no '[Stress] <scenario> scale <N>: ...' result line")
        if code != 0 or timed_out:
            failures.append(f"stress {scen}: exit {code}" + (f" ({errors[0]})" if errors else ""))
        failures += [f"stress {scen}: {e}" for e in errors[:3]]
        if code != 0 or timed_out or errors or not result_line:
            worst = code if code != 0 else -1
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures[:60],
            "metrics": lines, "tail": [], "runs": all_counters}


OWN_PROCESSES = ("python", "zig", "op_bench", "gfx_tests", "core_tests", "module_tests", "macro", "lab3d", "ui_demo", "model_viewer",
                 "stress", "net_test", "xvfb", "Xvfb", "perf", "clang", "ld", "ps", "sh", "bash", "git")


def machine_load():
    """What else the machine is doing (perf results from a busy machine are muddied: someone transcoding video, a
    build): the 1-minute load average and the busiest other processes (ps, Unix only)."""
    info = {"cpus": os.cpu_count() or 1}
    try:
        info["load1"] = round(os.getloadavg()[0], 2)
    except (OSError, AttributeError):
        pass
    if platform.system() != "Windows":
        code, out, _, _ = run(["ps", "-Ao", "pcpu=,comm="], timeout=20)
        others = []
        for line in out.splitlines() if code == 0 else []:
            parts = line.strip().split(None, 1)
            if len(parts) != 2:
                continue
            try:
                cpu = float(parts[0])
            except ValueError:
                continue
            name = os.path.basename(parts[1].strip())
            if cpu >= 30.0 and not name.startswith(OWN_PROCESSES):
                others.append((cpu, name))
        others.sort(reverse=True)
        info["others"] = [f"{n} {c:.0f}%" for c, n in others[:4]]
    busy_cpu = sum(float(o.rsplit(" ", 1)[1].rstrip("%")) for o in info.get("others", [])) / 100.0
    info["busy"] = busy_cpu >= 0.5 or info.get("load1", 0.0) > 0.75 * info["cpus"]
    return info


def gpu_clock_sampler():
    """While a GPU op runs: the highest memory / shader clock levels the amdgpu driver reports as active
    (pp_dpm_mclk / pp_dpm_sclk, the line marked '*'), sampled every 20 ms - is the memory clock up when bandwidth
    looks low? Returns (start, stop) where stop() gives {"mclk_mhz": .., "sclk_mhz": ..} or {} without amdgpu."""
    import glob
    import re as _re
    import threading
    files = {k: sorted(glob.glob(f"/sys/class/drm/card*/device/pp_dpm_{k}")) for k in ("mclk", "sclk")}
    if not files["mclk"]:
        return (lambda: None), (lambda: {})
    best, stop_flag = {}, threading.Event()

    def poll():
        while not stop_flag.is_set():
            for k, paths in files.items():
                try:
                    for line in open(paths[0], encoding="utf-8"):
                        if "*" in line:
                            m = _re.search(r"(\d+)\s*Mhz", line, _re.I)
                            if m:
                                best[k + "_mhz"] = max(best.get(k + "_mhz", 0), int(m.group(1)))
                except OSError:
                    pass
            stop_flag.wait(0.02)
    thread = threading.Thread(target=poll, daemon=True)

    def stop():
        stop_flag.set()
        thread.join(1.0)
        return dict(best)
    return thread.start, stop


def ops_job(home, repo, logs, machine):
    """Per-op perf "unit tests" (apps/gfx_demo/op_bench.cpp): every gfx op on its own, on the software backend and the
    GPU, one process per op so counters.Measure gives its energy (joules per op = process energy / iterations).
    Compared with this machine's previous result on the ci-results branch: a median more than 25% slower (and
    beyond 4x the run's spread) is reported; more than 60% slower fails the job (noise rarely does that)."""
    exe = ".exe" if platform.system() == "Windows" else ""
    bench = repo / "zig-out" / "bin" / ("op_bench" + exe)
    t0 = time.time()
    if not bench.exists():
        return {"exit": -1, "seconds": 0.0, "timed_out": False, "failures": ["op_bench is not built"], "metrics": [], "tail": []}
    code, out, _, _ = run([str(bench), "--list"], timeout=60)
    lines_list = [l for l in out.splitlines() if l.strip()]
    gfx_ops = [l.split()[0] for l in lines_list if not l.rstrip().endswith("(cpu)")]
    cpu_ops = [l.split()[0] for l in lines_list if l.rstrip().endswith("(cpu)")]
    previous = {}
    git(repo, "fetch", "-q", "origin", RESULTS_BRANCH, check=False)
    old = git(repo, "show", f"origin/{RESULTS_BRANCH}:results/{machine}/latest.json", check=False)
    try:
        for key, rec in (json.loads(old)["jobs"].get("ops", {}).get("runs", {}) if old else {}).items():
            previous[key] = rec
    except (ValueError, KeyError, AttributeError):
        previous = {}
    lines, failures, runs, worst = [], [], {}, 0
    # Energy per op (GLM audit 2026-12-22, section 3): each domain's idle power is measured once, then an op's energy is
    # what its own domain drew above idle - the GPU board for GPU ops, the CPU package for software / CPU ops - over
    # its iterations. (Before: whole process, CPU + GPU, idle included: impossible-looking watts.)
    def domain_j(energy, gpu):
        keys = [k for k in energy if (k.startswith("gpu") if gpu else (k.startswith("package") or k == "cpu"))]
        return sum(energy[k] for k in keys) if keys else None
    idle_w = {}
    meter = counters.Measure("ops-idle", logs)
    run(meter.wrap([sys.executable, "-c", "import time; time.sleep(3)"]), cwd=repo, timeout=60)
    idle = meter.finish()
    for gpu in (True, False):
        j = domain_j(idle.get("energy_j", {}), gpu)
        if j is not None and idle.get("wall_s"):
            idle_w[gpu] = j / idle["wall_s"]
    import glob as _glob
    lines.append("ops GPU telemetry: power " + (", ".join(counters._gpu_power_files()) or "none readable") + "; clocks " +
                 (", ".join(_glob.glob("/sys/class/drm/card*/device/pp_dpm_mclk")) or "no pp_dpm_mclk"))
    if idle_w:
        lines.append("ops idle power: " + ", ".join(f"{'GPU' if g else 'CPU package'} {w:.1f} W" for g, w in idle_w.items()))
    for backend, ops in (("software", gfx_ops), ("gpu", gfx_ops), ("cpu", cpu_ops)):
        for op in ops:
            key = f"{op}-{backend}"
            report = logs / f"ops-{key}.json"
            report.unlink(missing_ok=True)
            meter = counters.Measure(f"ops-{key}", logs)
            cmd = [str(bench), "--backend", backend, "--op", op, "--seconds", "2", "--json", str(report)]
            clock_start, clock_stop = gpu_clock_sampler() if backend == "gpu" else ((lambda: None), (lambda: {}))
            clock_start()
            code, out, secs, timed_out = run(meter.wrap(cmd), cwd=repo, timeout=600)
            clocks = clock_stop()
            stats = meter.finish()
            (logs / f"ops-{key}.log").write_text(out, encoding="utf-8")
            try:
                r = json.loads(report.read_text())["ops"][0]
            except (OSError, ValueError, KeyError, IndexError):
                failures.append(f"op {key}: no result (exit {code}{' TIMEOUT' if timed_out else ''})")
                worst = worst or (code or -1)
                continue
            if not r.get("ok"):
                lines.append(f"op {op} ({backend}): skipped")
                continue
            rec = {"median_ms": r["median_ms"], "min_ms": r["min_ms"], "mad_ms": r["mad_ms"], "throughput": r["throughput"],
                   "unit": r["unit"], "iterations": r["iterations"], "device": r["device"], "what": r["what"],
                   "first_frame_compile_ms": r["first_frame_compile_ms"], "timing": r.get("timing", ""),
                   "peak_share": r.get("peak_share", 0.0)}
            if r.get("steps"):
                rec["steps"] = r["steps"] # multi-step ops: [name, ms] per step (where the time goes)
            energy = stats.get("energy_total_j")
            if energy and r["iterations"]:
                rec["j_per_op_process"] = round(energy / r["iterations"], 6) # (the old figure: whole process, idle included)
            gpu_op = backend == "gpu"
            own = domain_j(stats.get("energy_j", {}), gpu_op)
            if own is not None and r["iterations"] and stats.get("wall_s") and gpu_op in idle_w:
                above = max(0.0, own - idle_w[gpu_op] * stats["wall_s"])
                rec["j_per_op"] = round(above / r["iterations"], 6)
                rec["watts_above_idle"] = round(above / stats["wall_s"], 2)
                rec["energy_domain"] = "gpu" if gpu_op else "cpu"
            rec["counters"] = stats # wall / CPU time, cycles, cache and branch misses, energy (whatever this machine allows)
            if clocks:
                rec["gpu_clocks"] = clocks # (highest active amdgpu levels seen while it ran)
            runs[key] = rec
            thr = f", {r['throughput']:.2f} {r['unit']}" if r["throughput"] else ""
            if r.get("peak_share"):
                thr += f" ({r['peak_share'] * 100:.0f}% of peak)"
            jpo = f", {rec['j_per_op'] * 1000:.3f} mJ/op ({rec['energy_domain'].upper()} above idle, {rec['watts_above_idle']:.1f} W)" if "j_per_op" in rec else ""
            clk = f" [mclk {clocks.get('mclk_mhz', '?')} / sclk {clocks.get('sclk_mhz', '?')} MHz]" if clocks else ""
            line = f"op {op} ({backend}): {r['median_ms']:.3f} ms{thr}{jpo}{clk}"
            prev = previous.get(key)
            if prev and prev.get("median_ms") and prev.get("device") == r["device"] and prev.get("what", r["what"]) == r["what"]:
                change = r["median_ms"] / prev["median_ms"] - 1.0
                line += f" ({change * 100:+.1f}% vs previous)"
                noise = 4.0 * max(r["mad_ms"], prev.get("mad_ms", 0.0), 0.002)
                if change > 0.25 and r["median_ms"] - prev["median_ms"] > noise:
                    lines.append(f"op {op} ({backend}): SLOWER than the previous run: {prev['median_ms']:.3f} -> {r['median_ms']:.3f} ms")
                    if change > 0.60:
                        failures.append(f"op {op} ({backend}): {change * 100:.0f}% slower than the previous run")
                        worst = worst or 1
            lines.append(line)
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures[:60],
            "metrics": lines, "tail": [], "runs": runs}


def render_validate_job(home, repo, logs):
    """tools/ci/render_validate.py: representative scenes on every renderer this machine has, one exact frame each,
    compared image against image (against the software render). Writes side-by-side + difference PNGs into logs."""
    code, out, secs, timed_out = run([sys.executable, str(repo / "tools" / "ci" / "render_validate.py"),
                                      "--repo", str(repo), "--logs", str(logs), "--models", str(home / "assets" / "Models")],
                                     cwd=repo, timeout=3600)
    (logs / "render-validate.log").write_text(out, encoding="utf-8")
    failures = [l.strip() for l in out.splitlines() if l.startswith("FAIL ") or "[ERROR]" in l or "-> FAIL" in l or "png missing" in l][:60]
    metrics = [l.rstrip() for l in out.splitlines() if l.startswith(("render-validate", "scene ", "compare ", "PASS ", "FAIL "))][:200]
    return {"exit": -1 if timed_out else code, "seconds": round(secs, 1), "timed_out": timed_out, "failures": failures,
            "metrics": metrics, "tail": out.splitlines()[-40:]}


def binary_sizes(repo):
    """Bytes of every program and library the build installed (tracked per commit: size regressions, strip)."""
    sizes = {}
    for sub in ("bin", "lib"):
        folder = repo / "zig-out" / sub
        if not folder.is_dir():
            continue
        for f in sorted(folder.iterdir()):
            if f.is_file() and (sub == "lib" or os.access(f, os.X_OK) or f.suffix in (".exe", ".dll", ".so", ".dylib")):
                sizes[f"{sub}/{f.name}"] = f.stat().st_size
    return sizes


def validate_job(home, repo, logs, zig):
    """Shader and API validation with the tools this machine has (looked up on PATH; their absence is reported):
    spirv-val over every SPIR-V module the Vulkan backend creates during the gfx tests (gfx_tests --dump-spirv=DIR), and
    the Vulkan validation layer over the same tests (--vk-validation; errors are VUID lines)."""
    t0, lines, failures = time.time(), [], []
    tools = {}
    for tool in ("spirv-val", "spirv-dis", "spirv-opt", "glslangValidator", "naga", "tint", "dxc", "vulkaninfo"):
        tools[tool] = shutil.which(tool)
    if platform.system() == "Darwin":
        tools["xcrun metal"] = "xcrun" if run(["xcrun", "--find", "metal"], timeout=30)[0] == 0 else None
    found = [k for k, v in tools.items() if v]
    lines.append(f"validate tools found: {', '.join(found) or 'none'}; missing: {', '.join(k for k, v in tools.items() if not v) or 'none'}")
    worst = 0
    if platform.system() != "Darwin":
        dump = logs / "spirv"
        shutil.rmtree(dump, ignore_errors=True)
        dump.mkdir(parents=True)
        code, out, secs, _ = run([zig, "build", "gfx-test", "-Doptimize=fast", "--", f"--dump-spirv={dump}", "--vk-validation"], cwd=repo, timeout=3600)
        (logs / "validate-gfx.log").write_text(out, encoding="utf-8")
        modules = sorted(dump.glob("*.spv"))
        vuids = [l.strip() for l in out.splitlines() if "VUID" in l or "Validation Error" in l]
        layer = "validation layer NOT installed" if "validation layer is not installed" in out else "validation layer on"
        lines.append(f"validate vulkan: {len(modules)} SPIR-V modules dumped, {len(vuids)} validation messages ({layer}); gfx tests exit {code}")
        failures += [f"vulkan validation: {v[:300]}" for v in vuids[:20]]
        if tools["spirv-val"] and modules:
            bad = []
            for m in modules:
                c, o, _, _ = run([tools["spirv-val"], "--target-env", "vulkan1.2", str(m)], timeout=60)
                if c != 0:
                    bad.append(f"{m.name}: {o.strip().splitlines()[0][:300] if o.strip() else 'exit ' + str(c)}")
            lines.append(f"validate spirv-val: {len(modules) - len(bad)} / {len(modules)} modules valid")
            failures += [f"spirv-val {b}" for b in bad[:20]]
        if failures:
            worst = 1
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures, "metrics": lines, "tail": [],
            "tools": {k: bool(v) for k, v in tools.items()}}


P2P_PORT = int(os.environ.get("MACRO_CI_P2P_PORT", "47777")) # fixed: a restarted listener keeps its address (+ its key: identity)
P2P_LISTEN = 1800 # seconds each runner's listener keeps answering (machines that arrive later dial it)
P2P_MARGIN = 90   # dial only listeners with at least this long left (a dial takes up to ~60 s)
P2P_BUDGET = 300  # hard cap on the job's dialling, however many entries there are
# No waiting for the others: whichever machine of a pair arrives second dials the first (its listener is still up),
# so runners that are out of step never stall on each other; a machine alone just reports "nothing to dial".


def p2p_job(args, home, repo, logs):
    """Machine to machine over our UDP transport (apps/tools/net_probe): each runner listens, posts its addresses +
    identity to the results branch (p2p/<machine>.json), then dials every other machine that posted recently, over
    IPv6 and IPv4 separately: handshake, round trips, loss, an 8 MB transfer on a low-priority lane. The listener keeps
    answering for 15 minutes so machines that arrive later can still dial this one.
    The results branch is PUBLIC, so the entries are sealed (net_probe --seal) with ~/.macro-ci/p2p-shared.key, 64 hex
    characters that only the CI machines hold (make one with `openssl rand -hex 32` and copy it to each machine).
    Without that file the job is skipped: machine addresses never go out in the clear."""
    t0, lines, failures = time.time(), [], []
    exe = ".exe" if platform.system() == "Windows" else ""
    app = repo / "zig-out" / "bin" / ("net_probe" + exe)
    if not app.exists():
        return {"exit": 1, "seconds": 0, "timed_out": False, "failures": ["no net_probe binary"], "metrics": [], "tail": []}
    shared = home / "p2p-shared.key"
    if not shared.exists():
        return {"exit": 0, "seconds": 0, "timed_out": False, "failures": [], "tail": [],
                "metrics": [f"p2p: skipped - no {shared} (64 hex characters, the same on every CI machine: openssl rand -hex 32)"]}
    info = logs / "p2p-info.json"
    info.unlink(missing_ok=True)
    listener_log = open(logs / "p2p-listener.log", "w")
    pid_file = home / "p2p-listener.pid"
    try: # (one listener per machine: the previous run's is replaced, so they never pile up)
        old = int(pid_file.read_text())
        if platform.system() == "Windows":
            subprocess.run(["taskkill", "/F", "/PID", str(old)], capture_output=True)
        else:
            os.kill(old, signal.SIGTERM)
    except (OSError, ValueError):
        pass
    for port in (P2P_PORT, P2P_PORT, P2P_PORT, 0): # (the old listener may take a moment to let go of the port; last resort: any)
        listener = subprocess.Popen([str(app), "--listen", str(port), "--seconds", str(P2P_LISTEN), "--info", str(info), "--key", str(home / "p2p.key"), "--map"],
                                    cwd=repo, stdout=listener_log, stderr=subprocess.STDOUT, start_new_session=True)
        for _ in range(150): # (--map may spend a few seconds asking the router first)
            if (info.exists() and info.stat().st_size > 0) or listener.poll() is not None:
                break
            time.sleep(0.1)
        if info.exists() and info.stat().st_size > 0:
            break
        if listener.poll() is None:
            listener.kill()
        time.sleep(1)
    pid_file.write_text(str(listener.pid))
    try:
        me = json.loads(info.read_text())
    except (OSError, ValueError):
        return {"exit": 1, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": ["net_probe listener did not start"], "metrics": [], "tail": []}
    sha = git(repo, "rev-parse", "HEAD", check=False) or ""
    entry = dict(me, machine=args.machine, commit=sha, time=time.time(), until=time.time() + P2P_LISTEN)
    relay_host = relay_host_of(repo)
    if relay_host == args.machine: # this machine keeps the rendezvous + relay server running for the others
        relay = ensure_relay(home, repo)
        if relay:
            entry["relay"] = relay
            lines.append(f"p2p relay: {args.machine} runs macro_relay on UDP {relay['port']} as {relay['identity']}")
        else:
            failures.append("p2p relay: macro_relay did not start")
    v6, v4 = sum(":" in a for a in me["addresses"]), sum(":" not in a for a in me["addresses"])
    lines.append(f"p2p: {args.machine} listens as {me['identity']} ({v6} IPv6, {v4} IPv4 candidates)")
    lines.append(f"p2p: router port mapping {me.get('mapProtocol') or 'none (no PCP / NAT-PMP / UPnP answer)'}") # (the protocol only: the address stays sealed)
    if args.no_push:
        return {"exit": 0, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": [], "metrics": lines + ["p2p: --no-push: nobody can find this machine"], "tail": []}
    wt = results_worktree(home, repo)
    ident = ["-c", f"user.name=Macro CI ({args.machine})", "-c", "user.email=ci@localhost"]
    (wt / "p2p").mkdir(exist_ok=True)
    plain = logs / "p2p-entry.json"
    plain.write_text(json.dumps(entry) + "\n", encoding="utf-8")
    if run([str(app), "--seal", str(shared), str(plain), str(wt / "p2p" / f"{args.machine}.sealed")], cwd=repo, timeout=30)[0] != 0:
        return {"exit": 1, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": ["p2p: could not seal the address entry"], "metrics": lines, "tail": []}
    plain.unlink(missing_ok=True)
    git(wt, "add", "-A")
    git(wt, *ident, "commit", "-q", "-m", f"ci {args.machine}: p2p address", check=False)
    for attempt in range(5):
        if git(wt, "push", "-q", "origin", f"HEAD:{RESULTS_BRANCH}", check=False, timeout=120) is not None:
            break
        git(wt, "fetch", "-q", "origin", RESULTS_BRANCH, check=False)
        git(wt, *ident, "rebase", "-q", f"origin/{RESULTS_BRANCH}", check=False)
        time.sleep(2 + attempt * 3)
    tried, deadline = {}, time.time() + P2P_BUDGET
    git(wt, "fetch", "-q", "origin", RESULTS_BRANCH, check=False, timeout=120)
    names = (git(wt, "ls-tree", "--name-only", f"origin/{RESULTS_BRANCH}", "p2p/", check=False) or "").split()
    fresh = {}
    for name in names:
        if not name.endswith(".sealed"):
            continue
        sealed, opened = logs / "p2p-peer.sealed", logs / "p2p-peer.json"
        sealed.write_text(git(wt, "show", f"origin/{RESULTS_BRANCH}:{name}", check=False) or "", encoding="utf-8")
        if run([str(app), "--open", str(shared), str(sealed), str(opened)], cwd=repo, timeout=30)[0] != 0:
            continue # (another key, or damaged: not one of ours)
        try:
            peer = json.loads(opened.read_text())
        except (OSError, ValueError):
            continue
        finally:
            opened.unlink(missing_ok=True)
        if peer.get("machine") and peer["machine"] != args.machine and peer.get("until", 0) - time.time() > P2P_MARGIN:
            fresh[peer["machine"]] = peer
    for machine, peer in fresh.items():
        if machine in tried:
            continue
        if time.time() > deadline:
            lines.append(f"p2p: dialling budget ({P2P_BUDGET} s) used up; {machine} not dialled")
            continue
        for attempt in range(2): # (a second try after 10 s with a re-read entry: the peer may have just restarted its listener)
            if attempt:
                time.sleep(10)
                git(wt, "fetch", "-q", "origin", RESULTS_BRANCH, check=False, timeout=120)
                sealed, opened = logs / "p2p-peer.sealed", logs / "p2p-peer.json"
                sealed.write_text(git(wt, "show", f"origin/{RESULTS_BRANCH}:p2p/{machine}.sealed", check=False) or "", encoding="utf-8")
                if run([str(app), "--open", str(shared), str(sealed), str(opened)], cwd=repo, timeout=30)[0] == 0:
                    try:
                        peer = json.loads(opened.read_text())
                    except (OSError, ValueError):
                        pass
                    opened.unlink(missing_ok=True)
                lines.append(f"p2p {args.machine} -> {machine}: retrying")
            addrs_all = [a.strip("[]") for a in peer.get("addresses", [])] # (older entries carried IPv6 in brackets)
            families = {"IPv6": [a for a in addrs_all if ":" in a], "IPv4": [a for a in addrs_all if ":" not in a]}
            results = []
            for family, addrs in families.items():
                if not addrs:
                    continue
                targets = ",".join((f"[{a}]" if ":" in a else a) + f":{peer['port']}#{peer['identity']}" for a in addrs)
                out_json = logs / f"p2p-{machine}-{family}.json"
                code, out, _, _ = run([str(app), "--connect", targets, "--bulk", "8", "--seconds", "25", "--json", str(out_json), "--key", str(home / "p2p.key")],
                                      cwd=repo, timeout=60)
                (logs / f"p2p-{machine}-{family}.log").write_text(out, encoding="utf-8")
                try: # a family works when any of its addresses connected and confirmed the transfer (others may be VPN / container ones)
                    probes = json.loads(out_json.read_text()).get("probes", [])
                except (OSError, ValueError):
                    probes = []
                code = 0 if any(p.get("bulk_ok") for p in probes) else 1
                for l in out.splitlines():
                    if l.startswith("net_probe: ") and "identity" not in l:
                        metrics = l.split(": ", 2)[-1] if l.count(": ") >= 2 else l
                        metrics = re.sub(r"\[[0-9a-fA-F:.]+\](:\d+)?|\b\d{1,3}(\.\d{1,3}){3}(:\d+)?", "<addr>", metrics)
                        lines.append(f"p2p {args.machine} -> {machine} {family}: {metrics}") # (the address part dropped: results are public)
                results.append(code == 0)
            if any(results):
                break
        tried[machine] = any(results)
        if not tried[machine]:
            failures.append(f"p2p {args.machine} -> {machine}: no address family connected with a confirmed transfer")
    if not tried:
        lines.append("p2p: no other machine is listening right now (nothing to dial; later arrivals dial this one)")
    relay_test(args, home, repo, logs, app, entry if relay_host == args.machine else fresh.get(relay_host), lines, failures)
    return {"exit": 1 if failures else 0, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures, "metrics": lines, "tail": []}


P2P_RELAY_PORT = 47800


def relay_host_of(repo):
    try:
        return json.loads((repo / "tools" / "ci" / "profiles.json").read_text()).get("p2p_relay")
    except (OSError, ValueError):
        return None


def restart_background(home, name, cmd, cwd, log_path):
    """One long-lived helper process per name (pid file in home): the previous one is stopped first."""
    pid_file = home / f"{name}.pid"
    try:
        old = int(pid_file.read_text())
        if platform.system() == "Windows":
            subprocess.run(["taskkill", "/F", "/PID", str(old)], capture_output=True)
        else:
            os.kill(old, signal.SIGTERM)
        time.sleep(0.5)
    except (OSError, ValueError):
        pass
    p = subprocess.Popen(cmd, cwd=cwd, stdout=open(log_path, "w"), stderr=subprocess.STDOUT, start_new_session=True)
    pid_file.write_text(str(p.pid))
    return p


def ensure_relay(home, repo):
    """macro_relay kept running (members stay joined across runs; clients rejoin on their own after a restart): it is
    restarted only when its binary changed or it died. Fixed port + key file = the same address and identity."""
    exe = ".exe" if platform.system() == "Windows" else ""
    binary = repo / "zig-out" / "bin" / ("macro_relay" + exe)
    if not binary.exists():
        return None
    stamp, log_path = home / "relay.binary", home / "relay.log"
    alive = False
    if platform.system() != "Windows": # (Windows: os.kill(pid, 0) would stop it - restarted each run there instead)
        try:
            os.kill(int((home / "macro-relay.pid").read_text()), 0)
            alive = True
        except (OSError, ValueError):
            alive = False
    current = f"{binary.stat().st_mtime_ns}"
    if not alive or not stamp.exists() or stamp.read_text() != current:
        restart_background(home, "macro-relay", [str(binary), "--port", str(P2P_RELAY_PORT), "--key", str(home / "relay.key"), "--stats", "60"], repo, log_path)
        stamp.write_text(current)
        time.sleep(1)
    for _ in range(30):
        m = re.search(r"listening on UDP (\d+) as (mcr:[0-9a-f]+)", log_path.read_text(errors="replace") if log_path.exists() else "")
        if m:
            return {"port": int(m.group(1)), "identity": m.group(2)}
        time.sleep(0.2)
    return None


def scrub(text):
    """Addresses out of a line bound for the public results branch (IPv4 / IPv6, ports kept off too)."""
    text = re.sub(r"\[?[0-9a-fA-F]{0,4}(:[0-9a-fA-F]{0,4}){2,7}\]?(:\d+)?", "<addr>", text)
    return re.sub(r"\b\d{1,3}(\.\d{1,3}){3}(:\d+)?\b", "<addr>", text)


def relay_test(args, home, repo, logs, app, relay_entry, lines, failures):
    """Rendezvous + relay across the machines: each keeps a resident member in room "ci" (answers pings, rejoins if
    the relay restarts) and briefly joins as a probe that pings every member, reporting how each pair ended up
    connected (direct / through a player / through the server), round trips and loss."""
    if not relay_entry or "relay" not in relay_entry:
        lines.append("p2p relay: no relay entry yet (its host has not run this job recently)")
        return
    relay = relay_entry["relay"]
    addrs = [a.strip("[]") for a in relay_entry.get("addresses", [])]
    addrs = sorted(addrs, key=lambda a: ":" in a) # (IPv4 first: every machine here has one)
    if not addrs:
        lines.append("p2p relay: its host advertised no address")
        return
    a = addrs[0]
    target = (f"[{a}]" if ":" in a else a) + f":{relay['port']}#{relay['identity']}"
    restart_background(home, "p2p-resident", [str(app), "--join", target, "--room", "ci", "--name", args.machine, "--seconds", str(P2P_LISTEN),
                                              "--key", str(home / "p2p-resident.key")], repo, home / "p2p-resident.log")
    time.sleep(3) # (the resident joins first: it is one of the members the probe should find)
    # twice: as a normal member (direct links where possible), then relay-only (every message through the server)
    for mode, extra in (("", []), ("relay-only", ["--relay-only"])):
        out_json = logs / f"p2p-relay{'-' + mode if mode else ''}.json"
        code, out, _, _ = run([str(app), "--join", target, "--room", "ci", "--name", f"{args.machine}-probe{'-' + mode if mode else ''}", "--seconds", "30", "--json", str(out_json),
                               "--key", str(home / "p2p-probe.key"), *extra], cwd=repo, timeout=90)
        (logs / f"p2p-relay{'-' + mode if mode else ''}.log").write_text(out, encoding="utf-8")
        try:
            result = json.loads(out_json.read_text())
        except (OSError, ValueError):
            failures.append(f"p2p relay{' ' + mode if mode else ''}: the probe produced no result (exit {code})")
            continue
        if not result.get("joined"):
            failures.append(f"p2p relay{' ' + mode if mode else ''}: could not join the relay")
            continue
        residents = [m for m in result.get("members", []) if "-probe" not in m.get("name", "")]
        lines.append(f"p2p relay{' ' + mode if mode else ''}: joined room ci with {len(residents)} resident members")
        for m in residents:
            lines.append(f"p2p relay{' ' + mode if mode else ''} {args.machine} -> {m['name']}: {m['route']}, rtt p50 {m['rtt_p50_ms']:.1f} / p95 {m['rtt_p95_ms']:.1f} ms, loss {m['loss'] * 100:.1f}%")
            if m["loss"] >= 0.5:
                failures.append(f"p2p relay{' ' + mode if mode else ''} {args.machine} -> {m['name']}: {m['route']}, {m['loss'] * 100:.0f}% loss")
            if mode and m["route"] != "through the server":
                failures.append(f"p2p relay-only {args.machine} -> {m['name']}: went {m['route']} (relay-only must use the server)")
        if mode and any(m["loss"] >= 0.5 for m in residents): # diagnosis (no addresses: the lines are scrubbed)
            for l in [x for x in out.splitlines() if x.startswith("net_probe")][-6:]:
                lines.append(f"p2p relay-only probe log: {scrub(l)}")
            relay_log = home / "relay.log"
            if relay_log.exists():
                for l in relay_log.read_text(errors="replace").splitlines()[-3:]:
                    lines.append(f"p2p relay log (if this machine hosts it): {scrub(l)}")


def health_job(args, home, repo, logs):
    """Code health (tools/dev/codehealth.py): code lines per area (vendor separately), largest files, markers,
    compiler warnings from this run's build log, and the rule linter (a lint problem fails the job). Also the growth
    since this machine's previous published result, so bloat shows up commit by commit."""
    t0 = time.time()
    code, out, secs, timed_out = run([sys.executable, str(repo / "tools" / "dev" / "codehealth.py"), "--json", str(logs / "health.json"),
                                      "--build-log", str(logs / "build.log")], cwd=repo, timeout=300)
    lines = [l for l in out.splitlines() if l.startswith("health ")]
    failures = [] if code == 0 else [l for l in lines if "lint problems" in l] or [f"codehealth exited {code}"]
    try: # growth against the previous published run of this machine
        prev = json.loads(git(repo, "show", f"origin/{RESULTS_BRANCH}:results/{args.machine}/latest.json", check=False) or "{}")
        old = {m.split(":")[0]: int(re.search(r": (\d+)", m).group(1)) for m in prev.get("jobs", {}).get("health", {}).get("metrics", [])
               if m.startswith("health loc ") and re.search(r": (\d+)", m)}
        new = {l.split(":")[0]: int(re.search(r": (\d+)", l).group(1)) for l in lines if l.startswith("health loc ") and re.search(r": (\d+)", l)}
        if old.get("health loc total"):
            d = new.get("health loc total", 0) - old["health loc total"]
            lines.insert(1, f"health growth since {prev.get('commit', '?')[:12]}: {d:+d} code lines ({d / old['health loc total'] * 100:+.1f}%)")
            for key in sorted(new, key=lambda k: -abs(new[k] - old.get(k, 0))):
                if key != "health loc total" and abs(new[key] - old.get(key, 0)) >= 300:
                    lines.insert(2, f"health growth {key[len('health loc '):]}: {new[key] - old.get(key, 0):+d} lines")
    except (ValueError, AttributeError):
        pass
    return {"exit": 1 if failures else 0, "seconds": round(time.time() - t0, 1), "timed_out": timed_out, "failures": failures, "metrics": lines, "tail": out.splitlines()[-20:]}


NETSIM_PUBLISH_MAX = 128 # traces of games up to this size go to the results branch (bigger ones stay on the machine)


def netsim_job(args, home, repo, logs):
    """Many-peer emulation (apps/tools/net_sim): 4 network profiles x 1..512 peers x p2p / p2p-direct / server, all
    in one process over the simulated network. The scenarios are split across the machines listed in
    profiles.json "netsim" (balanced by cost), so each runs a third and CPU load from one long run never skews
    another machine's numbers. Findings (a hostile network delivering little) are data, not failures; a crash, or
    a perfect network (LAN) not delivering everything, fails the job."""
    t0 = time.time()
    exe = ".exe" if platform.system() == "Windows" else ""
    app = repo / "zig-out" / "bin" / ("net_sim" + exe)
    try:
        machines = json.loads((repo / "tools" / "ci" / "profiles.json").read_text()).get("netsim", {}).get("machines", [])
    except (OSError, ValueError):
        machines = []
    if args.machine not in machines:
        return {"exit": 0, "seconds": 0, "timed_out": False, "failures": [], "tail": [],
                "metrics": [f"netsim: {args.machine} is not in profiles.json netsim.machines ({', '.join(machines) or 'none'}): nothing to run"]}
    shard = machines.index(args.machine)
    out_dir = logs / "netsim"
    shutil.rmtree(out_dir, ignore_errors=True)
    out_dir.mkdir(parents=True)
    summary = out_dir / "summary.json"
    code, out, secs, timed_out = run([str(app), "--shard", f"{shard}/{len(machines)}", "--json", str(summary), "--trace", str(out_dir)], cwd=repo, timeout=2700)
    (logs / "netsim.log").write_text(out, encoding="utf-8")
    lines, failures = [], []
    try:
        rows = json.loads(summary.read_text())
    except (OSError, ValueError):
        rows = []
        failures.append(f"netsim: no results (exit {code})")
    for r in rows:
        lines.append(f"netsim {r['scenario']}: delivered {r['delivered']:.3f}, latency p50 {r['latency_p50_ms']:.0f} / p95 {r['latency_p95_ms']:.0f} ms, "
                     f"stretch {r['stretch_p50']:.2f}, pairs {r['direct']} direct / {r['relayed']} relayed / {r['unreachable']} unreachable, "
                     f"up p50 {r['up_kbps_p50']:.0f} max {r['up_kbps_max']:.0f} kbps, server {r['server_kbps']:.0f}, relay max {r['relay_kbps_max']:.0f}, "
                     f"{r['cpu_ms_per_sim_s']:.0f} ms CPU per simulated s")
        if r["profile"] == "lan" and r["size"] > 1 and r["delivered"] < 0.99:
            failures.append(f"netsim {r['scenario']}: a perfect network delivered only {r['delivered']:.3f}")
    if code != 0 and not failures:
        failures.append(f"netsim exited {code}" + (" (timeout)" if timed_out else ""))
    lines.insert(0, f"netsim: shard {shard + 1}/{len(machines)}, {len(rows)} scenarios in {secs:.0f} s")
    return {"exit": 1 if failures else 0, "seconds": round(time.time() - t0, 1), "timed_out": timed_out, "failures": failures,
            "metrics": lines, "tail": out.splitlines()[-10:]}


def publish_netsim(home, folder, result):
    """net_sim's per-scenario summary always (small); its traces (for tools/net/net_viz.html) on full runs only, for
    games up to NETSIM_PUBLISH_MAX players, gzipped: results/<machine>/netsim/."""
    src = home / "logs" / result["commit"][:12] / "netsim" # (a local path: never put into the published result)
    if "netsim" not in result.get("jobs", {}) or not (src / "summary.json").exists():
        return
    import gzip
    dest = folder / "netsim"
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src / "summary.json", dest / "summary.json")
    if not result.get("full"):
        return
    for old in dest.glob("*.json.gz"):
        old.unlink()
    for trace in sorted(src.glob("*.json")):
        if trace.name == "summary.json":
            continue
        try:
            size = int(trace.stem.split("-")[1])
        except (IndexError, ValueError):
            continue
        if size <= NETSIM_PUBLISH_MAX:
            with open(trace, "rb") as f, gzip.open(dest / (trace.name + ".gz"), "wb", compresslevel=9) as g:
                shutil.copyfileobj(f, g)


def net_job(home, repo, logs):
    """Two real processes over UDP on this machine: a headless net_test server and two clients; each client must see
    every replicated mover and follow it (apps/net_test)."""
    t0, lines, failures = time.time(), [], []
    exe = ".exe" if platform.system() == "Windows" else ""
    app = repo / "zig-out" / "bin" / ("net_test" + exe)
    if not app.exists():
        return {"exit": 1, "seconds": 0, "timed_out": False, "failures": ["no net_test binary"], "metrics": [], "tail": []}
    port = str(27200 + os.getpid() % 500)
    server_log = open(logs / "net-server.log", "w")
    server = subprocess.Popen([str(app), "--server", port, "--headless", "--movers", "2000", "--seconds", "12", "--portable"], cwd=repo, stdout=server_log, stderr=subprocess.STDOUT)
    time.sleep(1.0)
    clients = []
    for i in range(2):
        f = open(logs / f"net-client{i}.log", "w")
        clients.append((subprocess.Popen([str(app), "--connect", f"127.0.0.1:{port}", "--headless", "--movers", "2000", "--seconds", "8", "--portable"],
                                         cwd=repo, stdout=f, stderr=subprocess.STDOUT), f))
    worst = 0
    for i, (p, f) in enumerate(clients):
        try:
            code = p.wait(60)
        except subprocess.TimeoutExpired:
            p.kill(); code = -9
        f.close()
        text = (logs / f"net-client{i}.log").read_text(errors="replace")
        verdict = next((l.split("] ", 1)[-1] for l in text.splitlines() if "[NetTest] PASS" in l or "[NetTest] FAIL" in l), "no verdict")
        lines.append(f"net client {i}: exit {code}: {verdict}")
        if code != 0:
            worst = 1
            failures.append(f"net client {i}: exit {code}: {verdict}")
    try:
        server.wait(30)
    except subprocess.TimeoutExpired:
        server.kill()
    server_log.close()
    joined = (logs / "net-server.log").read_text(errors="replace").count("joined")
    lines.append(f"net server: {joined} players joined")
    if joined < 2:
        worst, failures = 1, failures + [f"net server saw {joined} of 2 clients join"]
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures, "metrics": lines, "tail": []}


def compile_job(repo, zig):
    """Build times a developer feels: nothing changed, one module .cpp changed, a core header everything includes."""
    lines, worst = [], 0
    t0 = time.time()
    code, _, secs, _ = run([zig, "build", "-Doptimize=fast"], cwd=repo, timeout=3600)
    lines.append(f"compile no-op: {secs:.1f} s (exit {code})")
    for label, rel in (("one module .cpp", "modules/render/src/RenderModule.cpp"), ("core header", "core/include/macro/core/Module.hpp")):
        path = repo / rel
        if not path.exists():
            continue
        original = path.read_bytes()
        try:
            path.write_bytes(original + f"\n// ci compile probe {time.time()}\n".encode())
            code, out, secs, _ = run([zig, "build", "-Doptimize=fast"], cwd=repo, timeout=3600)
            lines.append(f"compile {label} changed: {secs:.1f} s (exit {code})")
            worst = worst or code
        finally:
            path.write_bytes(original)
        run([zig, "build", "-Doptimize=fast"], cwd=repo, timeout=3600) # back to the commit's state (cache hits)
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": [], "metrics": lines, "tail": []}


def tas_job(home, repo, logs):
    """tests/tas/*.tas (core/include/macro/core/Tas.hpp): scripted input with checks, on the real apps. Each script
    (models: only those in ASSET_MODELS are there outside the coverage job)
    names its runs in comment lines: `# ci: APP ARGS...` ({m} = the glTF sample models folder)."""
    exe = ".exe" if platform.system() == "Windows" else ""
    models = ensure_assets(home)
    t0 = time.time()
    lines, failures = [], []
    display = pick_display(repo)
    if display is None:
        return {"exit": -1, "seconds": 0.0, "timed_out": False, "failures": ["tas: no display"], "metrics": ["tas: skipped (no display)"], "tail": []}
    label, env, prefix = display
    all_counters = {}
    for script in sorted((repo / "tests" / "tas").glob("*.tas")):
        runs = [l[len("# ci:"):].split() for l in script.read_text(encoding="utf-8").splitlines() if l.startswith("# ci:")]
        for run_args in runs:
            if not run_args:
                continue
            app, args = run_args[0], [a.replace("{m}", str(models)) for a in run_args[1:]]
            name = f"{script.stem} ({app} {' '.join(a for a in run_args[1:] if not a.startswith('{m}'))})".replace("  ", " ").strip()
            if models is None and any("{m}" in a for a in run_args):
                lines.append(f"tas {name}: skipped (no models)")
                continue
            # --portable: saves, settings and screenshots under <repo>/user (not the machine owner's Pictures folder)
            bench = logs / f"tas-{script.stem}-{app}.bench.json"
            bench.unlink(missing_ok=True)
            cmd = [str(repo / "zig-out" / "bin" / (app + exe)), *args, "--tas", str(script), "--no-vsync", "--size", "640x360", "--portable", "--bench", str(bench)]
            shots_dir = repo / "user" / "screenshots" # (--portable: <game dir = cwd>/user)
            before = set(shots_dir.glob("*.png")) if shots_dir.exists() else set()
            meter = counters.Measure(f"tas-{script.stem}-{app}", logs)
            code, out, secs, timed_out = run(prefix + meter.wrap(cmd), cwd=repo, timeout=600, env=env)
            all_counters[name] = stats = counters.run_record(meter.finish(), bench)
            # screenshots this run took: kept for the gallery (results/<machine>/gallery.html), named by script and app
            new = sorted(set(shots_dir.glob("*.png")) - before) if shots_dir.exists() else []
            gallery = logs / "shots"
            for k, shot in enumerate(new):
                gallery.mkdir(exist_ok=True)
                tag = re.sub(r"[^A-Za-z0-9_.-]+", "_", f"{script.stem}-{app}-{' '.join(run_args[1:])}")[:80]
                shutil.copy2(shot, gallery / f"{tag}-{k + 1}.png")
            (logs / f"tas-{script.stem}-{app}.log").write_text(out, encoding="utf-8")
            failed = [l.split("TAS failed: ", 1)[1].strip() for l in out.splitlines() if "TAS failed: " in l]
            if code == 0 and not timed_out:
                ticks = re.search(r"finished at tick (\d+)", out)
                lines.append(f"tas {name}: ok in {secs:.1f} s ({ticks.group(1) if ticks else '?'} ticks); {counters.summary(stats)}")
            else:
                why = failed[0] if failed else ("TIMEOUT" if timed_out else f"exit {code}")
                lines.append(f"tas {name}: FAILED {why}")
                lines += [f"    | {l[:200]}" for l in [l for l in out.splitlines() if l.strip()][-6:]] # (the last words, for a missing TAS line)
                failures.append(f"tas {name}: {why}")
    return {"exit": 1 if failures else 0, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures,
            "metrics": [f"tas display: {label}"] + lines, "tail": [], "runs": all_counters}


def coverage_job(home, repo, logs):
    """Feature coverage: every Khronos sample model in every variant (.gltf / .glb / Draco / KTX-Basis / Meshopt /
    quantised ...) through the engine's loader (gltf_info): loads, loads with warnings (an extension ignored or not
    supported), fails (one it requires), or crashes. Then each model that loads is drawn for a few frames on gfx
    (crashes, errors, refused frames). A table per extension shows what is missing. Crashes fail the job; missing
    features are data."""
    exe = ".exe" if platform.system() == "Windows" else ""
    models = ensure_assets(home, full=True)
    t0 = time.time()
    if models is None:
        return {"exit": -1, "seconds": 0, "timed_out": False, "failures": ["no models"], "metrics": [], "tail": []}
    info = str(repo / "zig-out" / "bin" / ("gltf_info" + exe))
    files = sorted(p for p in models.glob("*/*/*") if p.suffix in (".gltf", ".glb"))
    lines, failures, worst = [], [], 0
    counts = {"ok": 0, "warnings": 0, "failed": 0, "crashed": 0}
    extensions = {} # name -> {"ignored": n, "required": n}
    loadable = []
    for f in files:
        rel = f"{f.parent.parent.name}/{f.parent.name}"
        code, out, secs, timed_out = run([info, str(f)], timeout=120)
        warns = [l.split("warning:", 1)[1].strip() for l in out.splitlines() if "warning:" in l]
        for w in warns:
            m = re.search(r"\b((?:KHR|EXT|MSFT|ADOBE|AGI|CESIUM|FB|GOOGLE|NV)_[A-Za-z0-9_]+)", w)
            if m:
                extensions.setdefault(m.group(1), {"ignored": 0, "required": 0})["ignored"] += 1
        if code < 0 or timed_out or code > 1:
            status = "crashed"
            failures.append(f"gltf_info crashed on {rel}/{f.name} (exit {code})")
            worst = -1
        elif code != 0:
            status = "failed"
            reason = next((l.strip() for l in out.splitlines() if l.strip() and not l.startswith("  ")), "").replace(str(f), "").strip(": ")
            m = re.search(r"unsupported extension (\S+)", out)
            if m:
                extensions.setdefault(m.group(1), {"ignored": 0, "required": 0})["required"] += 1
            lines.append(f"coverage gltf {rel}: FAILED {reason[:160]}")
        else:
            status = "warnings" if warns else "ok"
            loadable.append((rel, f))
            lines.append(f"coverage gltf {rel}: {status}" + (f" ({'; '.join(warns)[:200]})" if warns else ""))
        counts[status] += 1
    lines.insert(0, f"coverage gltf summary: {len(files)} files, ok {counts['ok']}, with warnings {counts['warnings']}, "
                    f"failed {counts['failed']}, crashed {counts['crashed']}")
    for name, c in sorted(extensions.items(), key=lambda kv: -(kv[1]["required"] * 1000 + kv[1]["ignored"])):
        lines.insert(1, f"coverage gltf extension {name}: required (load fails) {c['required']}, ignored {c['ignored']}")
    # draw what loads: a few frames each on gfx
    display = pick_display(repo)
    if display is None:
        lines.append("coverage render: skipped (no display)")
    else:
        label, env, prefix = display
        drawn = bad = 0
        for rel, f in loadable:
            if f.suffix != ".glb" and f.parent.name != "glTF":
                continue # one variant per model is enough for drawing
            cmd = [str(repo / "zig-out" / "bin" / ("model_viewer" + exe)), str(f), "--renderer", "gfx", "--frames", "5", "--no-vsync", "--size", "320x240"]
            code, out, secs, timed_out = run(prefix + cmd, cwd=repo, timeout=120, env=env)
            problems = [l.strip() for l in out.splitlines() if "[ERROR]" in l or "frame needs" in l or "frame skipped" in l][:2]
            drawn += 1
            if code != 0 or timed_out or problems:
                bad += 1
                lines.append(f"coverage render {rel}: exit {code}{' TIMEOUT' if timed_out else ''}" + (f" ({problems[0][:160]})" if problems else ""))
                if code < 0 or code > 1 or timed_out:
                    failures.append(f"model_viewer crashed on {rel} (exit {code})")
                    worst = -1
        lines.insert(1, f"coverage render summary: {drawn} models drawn on gfx ({label}), {bad} with problems")
    lines = media_coverage(home, repo) + css_coverage(repo, display) + lines
    if any("media_info crashed" in l for l in lines):
        failures.append("media_info crashed")
        worst = -1
    (logs / "coverage.txt").write_text("\n".join(lines), encoding="utf-8")
    return {"exit": worst, "seconds": round(time.time() - t0, 1), "timed_out": False, "failures": failures[:60], "metrics": lines[:1500], "tail": []}


# Media coverage: one small file per format, made once with ffmpeg's test sources (a format whose encoder this
# machine's ffmpeg lacks is "not generated", not a failure). name -> ffmpeg arguments after the input.
VIDEO_IN = ["-f", "lavfi", "-i", "testsrc2=size=320x240:rate=30", "-t", "1"]
IMAGE_IN = ["-f", "lavfi", "-i", "testsrc2=size=320x240", "-frames:v", "1"]
AUDIO_IN = ["-f", "lavfi", "-i", "sine=frequency=440:duration=1", "-ac", "2", "-ar", "48000"]
MEDIA = [
    ("image.png", IMAGE_IN, []), ("image.jpg", IMAGE_IN, []), ("image.bmp", IMAGE_IN, []), ("image.tga", IMAGE_IN, []),
    ("image.gif", IMAGE_IN, []), ("image.ppm", IMAGE_IN, []), ("image.tiff", IMAGE_IN, []), ("image.qoi", IMAGE_IN, ["-c:v", "qoi"]),
    ("image.webp", IMAGE_IN, ["-c:v", "libwebp"]), ("image.avif", IMAGE_IN, ["-c:v", "libaom-av1", "-still-picture", "1"]),
    ("image.jxl", IMAGE_IN, ["-c:v", "libjxl"]), ("image.exr", IMAGE_IN, ["-c:v", "exr", "-pix_fmt", "gbrpf32le"]),
    ("image.hdr", IMAGE_IN, ["-c:v", "hdr", "-pix_fmt", "gbrpf32le"]),
    ("audio.wav", AUDIO_IN, []), ("audio.flac", AUDIO_IN, []), ("audio.mp3", AUDIO_IN, ["-c:a", "libmp3lame"]),
    ("audio.ogg", AUDIO_IN, ["-c:a", "libvorbis"]), ("audio.opus", AUDIO_IN, ["-c:a", "libopus"]), ("audio.m4a", AUDIO_IN, ["-c:a", "aac"]),
    ("audio.aiff", AUDIO_IN, []),
    ("video-h264.mp4", VIDEO_IN, ["-c:v", "libx264", "-pix_fmt", "yuv420p"]), ("video-h265.mp4", VIDEO_IN, ["-c:v", "libx265", "-pix_fmt", "yuv420p"]),
    ("video-av1.mp4", VIDEO_IN, ["-c:v", "libsvtav1", "-pix_fmt", "yuv420p"]), ("video-av1.webm", VIDEO_IN, ["-c:v", "libaom-av1", "-cpu-used", "8"]),
    ("video-vp9.webm", VIDEO_IN, ["-c:v", "libvpx-vp9"]), ("video-h264-10bit.mkv", VIDEO_IN, ["-c:v", "libx264", "-pix_fmt", "yuv420p10le"]),
    ("video-mjpeg.avi", VIDEO_IN, ["-c:v", "mjpeg"]),
]


def media_coverage(home, repo):
    exe = ".exe" if platform.system() == "Windows" else ""
    folder = home / "media"
    folder.mkdir(parents=True, exist_ok=True)
    ffmpeg = shutil.which("ffmpeg")
    lines, made = [], []
    for name, source, codec in MEDIA:
        out = folder / name
        if not out.exists() and ffmpeg:
            run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", *source, *codec, str(out)], timeout=300)
        if out.exists() and out.stat().st_size > 0:
            made.append(out)
        else:
            lines.append(f"coverage media {name}: not generated (" + ("no ffmpeg" if not ffmpeg else "this ffmpeg lacks the encoder") + ")")
    counts = {"ok": 0, "unsupported": 0, "failed": 0}
    if made:
        code, out, _, timed_out = run([str(repo / "zig-out" / "bin" / ("media_info" + exe)), *map(str, made)], timeout=600)
        for l in out.splitlines():
            if ": " not in l:
                continue
            path, verdict = l.split(": ", 1)
            status = "failed" if verdict.startswith("FAILED") else "unsupported" if verdict.startswith("UNSUPPORTED") else "ok"
            counts[status] += 1
            lines.append(f"coverage media {Path(path).name}: {verdict}")
        if code < 0 or timed_out:
            lines.append(f"coverage media: media_info crashed (exit {code})")
    lines.insert(0, f"coverage media summary: {len(MEDIA)} formats, decoded {counts['ok']}, unsupported {counts['unsupported']}, failed {counts['failed']}, "
                    f"not generated {len(MEDIA) - len(made)}")
    return lines


def css_coverage(repo, display):
    """HTML/CSS coverage: each tests/ui/coverage/*.html page in ui_demo; the UI logs the CSS properties it ignores."""
    exe = ".exe" if platform.system() == "Windows" else ""
    pages = sorted((repo / "tests" / "ui" / "coverage").glob("*.html"))
    if not pages:
        return []
    if display is None:
        return ["coverage css: skipped (no display)"]
    label, env, prefix = display
    used, unsupported, lines = set(), set(), []
    for page in pages:
        css = "\n".join(re.findall(r"<style>(.*?)</style>", page.read_text(encoding="utf-8"), re.S))
        props = set(re.findall(r"(?:^|[;{\s])([a-z-]+)\s*:(?!:)", re.sub(r"@media[^{]*", "", css)))
        used |= props
        code, out, _, timed_out = run(prefix + [str(repo / "zig-out" / "bin" / ("ui_demo" + exe)), "--page", str(page), "--frames", "10", "--size", "320x240"],
                                      cwd=repo, timeout=120, env=env)
        ignored = sorted({p.strip() for l in out.splitlines() if "CSS properties not supported" in l for p in l.split("(ignored):", 1)[1].split(",")})
        unsupported |= set(ignored)
        lines.append(f"coverage css {page.stem}: exit {code}{' TIMEOUT' if timed_out else ''}, {len(props)} properties, ignored {len(ignored)}: {', '.join(ignored)}")
    lines.insert(0, f"coverage css summary: {len(used)} properties used by the pages, {len(used - unsupported)} supported, {len(unsupported)} ignored")
    return lines


def load_profile(repo, machine):
    """The jobs for this machine from tools/ci/profiles.json of the tested commit (None: no file - run everything)."""
    try:
        cfg = json.loads((repo / "tools" / "ci" / "profiles.json").read_text(encoding="utf-8"))
        name = cfg.get("machines", {}).get(machine, cfg.get("default"))
        global ZIG_BUILD_JOBS
        ZIG_BUILD_JOBS = int(cfg["profiles"][name].get("build_jobs", 0))
        return name, cfg["profiles"][name]["jobs"]
    except (OSError, ValueError, KeyError, TypeError):
        return None, None


def full_runs_only(repo, machine, sha, state):
    """A profile with "full_only" (slow machines: builds take long) tests only the commits where a full run is due
    (every FULL_EVERY commits of history, like everyone's full runs); returns why it skips this commit, or None."""
    try:
        cfg = json.loads(git(repo, "show", f"{sha}:tools/ci/profiles.json", check=False) or "{}")
        profile = cfg.get("profiles", {}).get(cfg.get("machines", {}).get(machine, cfg.get("default")), {})
    except ValueError:
        return None
    if not profile.get("full_only"):
        return None
    count = int(git(repo, "rev-list", "--count", sha, check=False) or 0)
    last = state.get("full_count")
    if last is None or count // FULL_EVERY > last // FULL_EVERY or count < last:
        return None
    return f"full runs only: next at commit {(count // FULL_EVERY + 1) * FULL_EVERY} (this is {count})"


def web_available():
    """A DevTools-protocol browser (Chrome, Chromium, Edge, Brave; PATH or the usual install folders). The tests talk
    to it with tools/web/minews.py (standard library only), so no Python package is needed."""
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "web"))
    try:
        import browserfind
    except ImportError:
        return False
    return browserfind.find_chromium() is not None


def jobs_for(args, home, repo, zig):
    """(name, group, command or callable, timeout) in run order."""
    exe = ".exe" if platform.system() == "Windows" else ""
    jobs = [
        ("build", "build", [zig, "build", "-Doptimize=fast"], 3600),
        ("test", "correctness", [zig, "build", "test", "-Doptimize=fast"], 3600),
        ("fuzz", "correctness", [zig, "build", "fuzz"], 1800),
        ("raster", "perf", [str(repo / "zig-out" / "bin" / ("gfx_raster_bench" + exe))], 900),
        ("usage", "usage", None, 3600),
        ("compile", "perf", None, 7200),
        # Windows builds from here too (the coursework is marked on Windows): Windows-only compile errors show at once.
        ("cross", "correctness", [zig, "build", "-Dtarget=x86_64-windows-gnu", "-Doptimize=fast", "--prefix", str(home / "cross-windows")], 3600),
        ("coverage", "coverage", None, 7200),
        ("tas", "usage", None, 3600),
        ("stress", "perf", None, 1800),
        # Every core subsystem on a doubling load until a step passes 0.5 s: time per item, heap allocations, peak RSS,
        # and a leak check (live heap after a second pass) - exit 1 on a leak.
        ("subsystem-stress", "perf", [str(repo / "zig-out" / "bin" / ("subsystem_stress.exe" if os.name == "nt" else "subsystem_stress")), "--budget", "0.5"], 1200),
        # The engine built by the system GCC through CMake, core + module tests run (skips without g++ / cmake).
        ("gcc", "correctness", [sys.executable, str(repo / "tools" / "ci" / "gcc_build.py"), str(home / "gcc-build")], 7200),
        # Line coverage of the core tests (g++ --coverage + gcov): total, per area, least covered files.
        ("line-coverage", "coverage", [sys.executable, str(repo / "tools" / "ci" / "line_coverage.py")], 3600),
        # ASan + UBSan + LeakSanitizer build of the core and gfx tests (system g++; skips where it has no libasan).
        ("sanitize", "correctness", [sys.executable, str(repo / "tools" / "ci" / "sanitize.py")], 7200),
        ("ops", "perf", None, 1800),
        ("render-validate", "perf", None, 3600),
    ]
    # The web build always (a wasm-only compile error fails the job); its tests in a browser when one is installed.
    browser = web_available()
    jobs.insert(3, ("web", "correctness", [sys.executable, "-c",
                 "import subprocess, sys; "
                 f"r = subprocess.call([{zig!r}, 'build', '-Dtarget=wasm32-wasi', '-Doptimize=fast', '--prefix', {str(home / 'web')!r}], cwd={str(repo)!r}); "
                 + (f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'run_gfx_web_tests.py')!r}, {str(home / 'web' / 'web')!r}]); "
                    # mods in the browser's own WebAssembly engine (macro_web.js's bridge)
                    f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'run_gfx_web_tests.py')!r}, {str(home / 'web' / 'web')!r}, '--mods']); "
                    # net::HttpClient over fetch()
                    f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'run_gfx_web_tests.py')!r}, {str(home / 'web' / 'web')!r}, '--net']); "
                    # save:// storage (IndexedDB, then the localStorage fallback)
                    f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'run_gfx_web_tests.py')!r}, {str(home / 'web' / 'web')!r}, '--fs']); "
                    f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'run_gfx_web_tests.py')!r}, {str(home / 'web' / 'web')!r}, '--fs-noidb']); "
                    # WebP / AVIF through the browser's ImageDecoder
                    f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'run_gfx_web_tests.py')!r}, {str(home / 'web' / 'web')!r}, '--media']); "
                    # the voice chat in two real Chrome instances through macro_relay's WebSocket port (fake microphone)
                    f"r = r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'chat_web_test.py')!r}, {str(home / 'web' / 'web')!r}, {str(repo / 'zig-out' / 'bin' / ('macro_relay' + exe))!r}]); "
                    # (again with one page in a background tab: runInBackground keeps it ticking)
                    f"sys.exit(r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'chat_web_test.py')!r}, {str(home / 'web' / 'web')!r}, {str(repo / 'zig-out' / 'bin' / ('macro_relay' + exe))!r}, '--same-browser']))"
                    if browser else "print('web: built; no Chrome / Chromium / Edge here: browser tests not run'); sys.exit(r)")], 3600))
    # Every browser installed here (Chrome, Edge, Firefox and Gecko forks like LibreWolf, Safari) through WebDriver.
    # (builds the web output first: cached when the web job already built this commit)
    jobs.insert(4, ("browsers", "correctness", [sys.executable, "-c",
                 "import subprocess, sys, os; "
                 f"r = subprocess.call([{zig!r}, 'build', '-Dtarget=wasm32-wasi', '-Doptimize=fast', '--prefix', {str(home / 'web')!r}], cwd={str(repo)!r}); "
                 f"sys.exit(r or subprocess.call([sys.executable, {str(repo / 'tools' / 'web' / 'webdriver_tests.py')!r}, {str(home / 'web' / 'web')!r}, '--json', {str(home / 'browsers.json')!r}]))"], 3600))
    jobs.insert(4, ("net", "correctness", None, 300))
    jobs.append(("netsim", "perf", None, 2700))
    jobs.insert(1, ("health", "correctness", None, 300))
    jobs.insert(1, ("p2p", "correctness", None, 900)) # (right after the build: it runs on its own thread, alongside the rest)
    jobs.insert(4, ("validate", "correctness", None, 3600))
    profile, profile_jobs = load_profile(repo, args.machine)
    wanted = set(args.jobs.split(",")) if args.jobs else (set(profile_jobs) if profile_jobs else None)
    if not args.jobs and profile:
        log(f"profile '{profile}': {', '.join(j for j in [x[0] for x in jobs] if wanted is None or j in wanted)}")
    return [j for j in jobs if wanted is None or j[0] in wanted]


# What a commit touched decides what is worth running (most commits change one corner of the tree). Each job lists
# the paths it depends on; it runs when one of them changed since the last commit on which that job PASSED (so a
# failing job keeps running until it is fixed, and a job skipped for a while still sees everything that changed).
# Every FULL_EVERY commits of main history each runner does a full run of everything regardless, to keep the whole
# engine tracked. Counted on the history (git rev-list --count), which every runner sees the same: all runners do
# their full run at the first commit they test past each multiple, so the full runs line up across machines.
DOCS_ONLY = re.compile(r"^(docs/|.*\.md$|THIRD_PARTY|LICENSE|\.github/)")
FULL_EVERY = 25
_B = r"|^build\.zig" # (a build-script change re-runs the compile + correctness jobs; perf jobs wait for the full run)
CODE = r"^(core|lib|modules|runtime|vendor|apps|examples|user|tests|assets|sdk)/" + _B
TEST_STEPS = { # `zig build test` = all of these (+ a short fuzz round); a partial run picks the steps that changed
    "core-test": r"^(core/|vendor/meshoptimizer/|tests/core_tests)" + _B,
    "gfx-test": r"^(core/|lib/gfx/|vendor/vulkan/|tests/gfx_tests)" + _B,
    "module-test": r"^(core|lib|modules|runtime|vendor|assets)/|^tests/(module_tests|interface_tests|data/|models/|ui/|ui_ref/)" + _B,
    "wasm-test": r"^(core/|lib/wasm/|sdk/mods/|tests/(wasm_tests|mods/|data/wasm_spec))" + _B,
}
WEB = r"^(core|lib|modules|runtime|vendor|apps/web|apps/voice_chat|tools/web)/|^apps/tools/macro_relay|^tests/(gfx_web|fs_web)" + _B
APPS = r"^(core|lib|modules|runtime|vendor|apps|assets)/|^tests/(ui|tas|ui_ref)/"
GFX = r"^(core/|lib/gfx/|vendor/vulkan/|apps/gfx_demo/)"
JOB_PATHS = {
    "build": CODE,
    "test": "|".join(TEST_STEPS.values()),
    "fuzz": r"^(core/|lib/wasm/|modules/(ui|media|net)/|vendor/meshoptimizer/|tests/fuzz_parsers)" + _B,
    "web": WEB, "browsers": WEB,
    "raster": GFX, "ops": GFX,
    "usage": APPS, "tas": APPS,
    "stress": r"^(core|lib|modules|runtime|apps/stress|tests/stress)/",
    "cross": CODE,
    "coverage": r"^(modules/(ui|media)/|tests/ui/)",
    "render-validate": r"^(core/|lib/gfx/|modules/(render|models|ui)/|vendor/vulkan/|apps/(lab3d|model_viewer|ui_demo)/)",
    "validate": r"^(core/|lib/gfx/|vendor/vulkan/|tests/gfx_tests)" + _B,
    "net": r"^(core/|modules/net/|apps/net_test/)",
    "p2p": r"^(core/|modules/net/|apps/tools/net_probe|tools/ci/ci_runner\.py)",
    "netsim": r"^(modules/net/|apps/tools/net_sim)",
    "health": r"^(?!docs/)", # (any change outside docs: it is cheap)
}
FULL_ONLY = {"compile", "gcc", "line-coverage"} # (whole-engine compile timing, the second-compiler build: only in full runs)


def changed_files(repo, base, sha):
    """Paths changed between two commits; None: unknown (treat as everything)."""
    if not base or git(repo, "cat-file", "-e", base + "^{commit}", check=False) is None:
        return None
    out = git(repo, "diff", "--name-only", base, sha, check=False)
    return None if out is None else [l for l in out.splitlines() if l.strip()]


def plan_jobs(repo, state, sha, names, full):
    """{job: None (run) or reason it is skipped}, plus the test steps to run. Reads state["passed"][job] = commit."""
    plan, passed, cache = {}, state.get("passed", {}), {}
    def changes(base):
        if base not in cache:
            cache[base] = changed_files(repo, base, sha)
        return cache[base]
    test_steps = None
    for name in names:
        if full:
            plan[name] = None
            continue
        if name in FULL_ONLY:
            plan[name] = f"full runs only (every {FULL_EVERY} commits)"
            continue
        if name == "build":
            continue # (decided below: whenever anything else runs)
        base = passed.get(name)
        files = changes(base)
        pattern = re.compile(JOB_PATHS.get(name, CODE))
        if files is None:
            plan[name] = None
        elif base == sha:
            plan[name] = "passed on this commit"
        else:
            hits = [f for f in files if pattern.search(f)]
            plan[name] = None if hits else f"nothing it depends on changed since {base[:12]}"
        if name == "test" and plan[name] is None and files is not None:
            test_steps = [step for step, rx in TEST_STEPS.items() if any(re.search(rx, f) for f in files)] or None
    if "build" in names:
        plan["build"] = None if any(v is None for k, v in plan.items() if k != "build") else "nothing to test"
    return plan, test_steps


def test_commit(args, home, repo, zig, sha):
    logs = home / "logs" / sha[:12]
    logs.mkdir(parents=True, exist_ok=True)
    subject = git(repo, "log", "-1", "--format=%s", sha) or ""
    result = {"schema": SCHEMA, "machine": args.machine, "commit": sha, "subject": subject,
              "started": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"), "jobs": {}}
    _, profile_jobs = load_profile(repo, args.machine)
    if ("probe" in args.jobs.split(",")) if args.jobs else (profile_jobs is None or "probe" in profile_jobs):
        log("probe")
        result["host"] = probe(zig)
    ok = True
    state_file = home / "state.json"
    state = json.loads(state_file.read_text()) if state_file.exists() else {}
    jobs = jobs_for(args, home, repo, zig)
    count = int(git(repo, "rev-list", "--count", sha, check=False) or 0)
    last_full = state.get("full_count")
    full = (bool(args.jobs) or getattr(args, "full", False) or getattr(args, "once", False)
            or last_full is None or count // FULL_EVERY > last_full // FULL_EVERY or count < last_full) # (count < last: history rewritten)
    result["commitNumber"] = count
    plan, test_steps = plan_jobs(repo, state, sha, [j[0] for j in jobs], full)
    result["full"] = full
    if not full:
        log(f"partial run: {', '.join(n for n, why in plan.items() if why is None) or 'nothing'}"
            + (f" (tests: {', '.join(test_steps)})" if test_steps else ""))
    passed = state.setdefault("passed", {})
    p2p_thread = None
    for name, group, cmd, timeout in jobs:
        if plan.get(name) is not None:
            result["jobs"][name] = {"group": group, "skipped": plan[name], "lastPassed": passed.get(name)}
            continue
        if name != "build" and result["jobs"].get("build", {}).get("exit", 0) != 0:
            result["jobs"][name] = {"group": group, "skipped": "build failed"}
            continue
        if name == "p2p": # waits on other machines' timing, not on this one: its own thread, alongside the other jobs
            holder = {}
            def run_p2p(holder=holder):
                try:
                    holder["job"] = p2p_job(args, home, repo, logs)
                except Exception as e: # (a thread's exception would otherwise vanish)
                    holder["job"] = {"exit": 1, "seconds": 0, "timed_out": False, "failures": [f"p2p crashed: {e}"], "metrics": [], "tail": []}
            p2p_thread = (threading.Thread(target=run_p2p, name="p2p", daemon=True), holder, group, time.time())
            p2p_thread[0].start()
            log("p2p: started on its own thread")
            continue
        if name == "test" and test_steps and not full:
            cmd = [zig, "build", *test_steps, "-Doptimize=fast"]
        log(f"{name} ({group})")
        load_before = machine_load() if group in ("perf", "usage") else None
        if name == "usage":
            job = usage_job(home, repo, logs)
        elif name == "compile":
            job = compile_job(repo, zig)
        elif name == "coverage":
            job = coverage_job(home, repo, logs)
        elif name == "tas":
            job = tas_job(home, repo, logs)
        elif name == "stress":
            job = stress_job(home, repo, logs)
        elif name == "ops":
            job = ops_job(home, repo, logs, args.machine)
        elif name == "render-validate":
            job = render_validate_job(home, repo, logs)
        elif name == "validate":
            job = validate_job(home, repo, logs, zig)
        elif name == "net":
            job = net_job(home, repo, logs)
        elif name == "p2p":
            job = p2p_job(args, home, repo, logs)
        elif name == "netsim":
            job = netsim_job(args, home, repo, logs)
        elif name == "health":
            job = health_job(args, home, repo, logs)
        else:
            if name == "build":
                ended = end_stale_binaries(repo)
                if ended:
                    log(f"build: ended leftover programs still running from zig-out/bin: {', '.join(sorted(set(ended)))}")
            meter = counters.Measure(name, logs) if name not in ("build", "cross") else None
            code, out, secs, timed_out = run(meter.wrap(cmd) if meter else cmd, cwd=repo, timeout=timeout)
            stats = meter.finish() if meter else None
            (logs / f"{name}.log").write_text(out, encoding="utf-8")
            failures = [l.strip() for l in out.splitlines() if FAIL.search(l) and not NOISE.search(l)][:60]
            if code != 0 and name in ("test", "fuzz"): # a test program that died without a FAIL line: run it alone, keep its last lines
                for m in re.finditer(r'failed command: "?([^"\n]+?(?:(?:core|gfx|module|interface|wasm)_tests|fuzz_parsers)(?:\.exe)?)"?\s*$', out, re.M):
                    exe = m.group(1).replace("\\\\", "\\")
                    exe = str((Path(repo) / exe).resolve()) # (Windows resolves a relative program against the runner's cwd, not cwd=)
                    c2, o2, _, _ = run([exe], cwd=repo, timeout=600)
                    failures += [f"{Path(exe).name} alone (exit {c2}): {l.strip()[:300]}" for l in o2.splitlines()[-12:]]
            job = {"exit": code, "seconds": round(secs, 1), "timed_out": timed_out, "failures": failures,
                   "metrics": metrics_from(out) if name != "build" else [], "tail": out.splitlines()[-40:]}
            if stats:
                job["runs"] = {name: stats}
                job["metrics"].append(f"{name} counters: {counters.summary(stats)}")
        job["group"] = group
        if load_before is not None: # perf numbers are only as clean as the machine was quiet
            job["machine_load"] = load_before
            if load_before.get("busy"):
                job.setdefault("metrics", []).append(f"{name}: machine busy during the run ({', '.join(load_before.get('others', [])) or 'load ' + str(load_before.get('load1'))}): numbers muddied")
        result["jobs"][name] = job
        if job["exit"] == 0:
            passed[name] = sha
        else:
            passed.pop(name, None)
        if name == "build" and job["exit"] == 0:
            result["sizes"] = binary_sizes(repo)
        ok = ok and job["exit"] == 0
        log(f"{name}: exit {job['exit']} in {job['seconds']:.0f} s" + (" (TIMEOUT)" if job.get("timed_out") else ""))
    if p2p_thread is not None:
        thread, holder, group, started = p2p_thread
        thread.join(timeout=max(1, P2P_BUDGET + 240 - (time.time() - started)))
        job = holder.get("job") or {"exit": 1, "seconds": round(time.time() - started, 1), "timed_out": True,
                                    "failures": ["p2p did not finish in time (thread left running)"], "metrics": [], "tail": []}
        job["group"], job["thread"] = group, True
        result["jobs"]["p2p"] = job
        if job["exit"] == 0:
            passed["p2p"] = sha
        else:
            passed.pop("p2p", None)
        ok = ok and job["exit"] == 0
        log(f"p2p: exit {job['exit']} in {job['seconds']:.0f} s (thread)")
    state_file.write_text(json.dumps(state)) # (job passes: main() adds last / full_count)
    result["ok"] = ok
    result["finished"] = datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")
    # keep the last --keep commits' logs
    all_logs = sorted((p for p in (home / "logs").iterdir() if p.is_dir()), key=lambda p: p.stat().st_mtime)
    for old in all_logs[:-args.keep]:
        shutil.rmtree(old, ignore_errors=True)
    return result


# --------------------------------------------------------------------------------------------------- publishing

def results_worktree(home, repo):
    wt = home / "results"
    if (wt / ".git").exists():
        if git(wt, "rev-parse", "--git-dir", check=False) is not None:
            return wt
        # A leftover from an earlier clone (e.g. --home/repo was deleted): its link points nowhere. Rebuild it; the
        # results themselves are on the remote branch.
        log("results worktree is stale: recreating it")
        shutil.rmtree(wt, ignore_errors=True)
    git(repo, "worktree", "prune", check=False)
    if git(repo, "rev-parse", "--verify", "--quiet", f"origin/{RESULTS_BRANCH}", check=False):
        git(repo, "worktree", "add", "--force", "-B", RESULTS_BRANCH, str(wt), f"origin/{RESULTS_BRANCH}")
    else: # first machine ever: an orphan branch with only results in it
        git(repo, "worktree", "add", "--force", "--detach", str(wt))
        git(wt, "checkout", "--orphan", RESULTS_BRANCH)
        git(wt, "rm", "-rf", "--quiet", ".", check=False)
        (wt / "README.md").write_text("CI results from tools/ci/ci_runner.py: results/<machine>/<commit>.json (+ latest.json).\n")
    return wt


GALLERY_HOURS = 6 # screenshots go to the results branch at most this often (they are the bulky part of it)


def publish_gallery(home, folder, result):
    """The TAS runs' screenshots as results/<machine>/gallery/*.jpg (PNG without Pillow) + gallery.html: what each app
    really drew on this machine, to look over (no golden images yet: a person judges them)."""
    shots = sorted((home / "logs" / result["commit"][:12] / "shots").glob("*.png"))
    stamp = folder / "gallery" / ".published"
    if not shots or (stamp.exists() and time.time() - stamp.stat().st_mtime < GALLERY_HOURS * 3600):
        return
    gallery = folder / "gallery"
    shutil.rmtree(gallery, ignore_errors=True)
    gallery.mkdir(parents=True)
    names = []
    try:
        from PIL import Image  # optional: smaller files
    except ImportError:
        Image = None
    for shot in shots:
        if Image is not None:
            name = shot.stem + ".jpg"
            img = Image.open(shot).convert("RGB")
            img.thumbnail((640, 640))
            img.save(gallery / name, quality=80)
        else:
            name = shot.name
            shutil.copy2(shot, gallery / name)
        names.append(name)
    cells = "".join(f'<figure><img src="{n}" loading="lazy"><figcaption>{n.rsplit(".", 1)[0]}</figcaption></figure>' for n in names)
    (folder / "gallery.html").write_text(
        f"<!doctype html><meta charset=utf-8><title>{result['machine']} gallery</title><style>body{{font:14px sans-serif;background:#111;color:#ddd}}"
        f"figure{{display:inline-block;margin:8px;vertical-align:top}}img{{width:480px;display:block}}</style>"
        f"<h1>{result['machine']}: {result['commit'][:12]} {result.get('subject', '')[:80]}</h1>{cells}\n", encoding="utf-8")
    stamp.write_text(result["commit"], encoding="utf-8")


def publish(args, home, repo, result):
    wt = results_worktree(home, repo)
    folder = wt / "results" / args.machine
    folder.mkdir(parents=True, exist_ok=True)
    text = json.dumps(result, indent=1, sort_keys=True)
    (folder / f"{result['commit'][:12]}.json").write_text(text + "\n", encoding="utf-8")
    (folder / "latest.json").write_text(text + "\n", encoding="utf-8")
    publish_gallery(home, folder, result)
    publish_netsim(home, folder, result)
    runs = sorted((p for p in folder.glob("*.json") if p.name != "latest.json"), key=lambda p: p.stat().st_mtime)
    for old in runs[:-args.keep]:
        old.unlink()
    git(wt, "add", "-A")
    ident = ["-c", f"user.name=Macro CI ({args.machine})", "-c", "user.email=ci@localhost"]
    msg = f"ci {args.machine}: {result['commit'][:12]} {'ok' if result['ok'] else 'FAILED'}"
    if git(wt, *ident, "commit", "-q", "-m", msg, check=False) is None:
        log("nothing new to commit")
    if args.no_push:
        log(f"results in {folder} (not pushed: --no-push)")
        return
    for attempt in range(5): # other machines push too: rebase onto theirs (different folders, no conflicts)
        if git(wt, "push", "-q", "origin", f"HEAD:{RESULTS_BRANCH}", check=False, timeout=300) is not None:
            log(f"pushed results to {RESULTS_BRANCH}")
            return
        git(wt, "fetch", "-q", "origin", RESULTS_BRANCH, check=False)
        git(wt, *ident, "rebase", "-q", f"origin/{RESULTS_BRANCH}", check=False)
        time.sleep(3 + attempt * 5)
    log("push failed 5 times: results stay committed locally and go with the next push")


# --------------------------------------------------------------------------------------------------------- main

# The code this process runs, read at start-up: the runner usually runs from its clone, whose file each checkout
# rewrites - comparing against the file on disk would never see an update.
RUNNING_CODE = Path(__file__).read_bytes()


def restart_if_updated(repo):
    """Runs the newest runner: if the commit just checked out has a different tools/ci/ci_runner.py, restart into it
    (same arguments). It must compile first - a broken runner in a commit must not stop the machine's CI."""
    new = repo / "tools" / "ci" / "ci_runner.py"
    if not new.exists():
        return
    try:
        if new.read_bytes() == RUNNING_CODE:
            return
        compile(new.read_text(encoding="utf-8"), str(new), "exec")
    except (OSError, SyntaxError, ValueError) as e:
        log(f"not restarting into the new runner ({e})")
        return
    log("the runner changed in this commit: restarting into it")
    lock = Path(os.environ.get("MACRO_CI_LOCK", "")) if os.environ.get("MACRO_CI_LOCK") else None
    if lock:
        lock.unlink(missing_ok=True)
    env = dict(os.environ)
    if platform.system() == "Windows": # no real exec on Windows: run the new one and exit with its code
        sys.exit(subprocess.call([sys.executable, str(new), *sys.argv[1:]], env=env))
    os.execve(sys.executable, [sys.executable, str(new), *sys.argv[1:]], env)



def ensure_perf_access(allow_sudo=True):
    """Linux: hardware counters (perf_event_paranoid <= 1) and RAPL energy (readable energy_uj) make the perf numbers
    comparable run to run. When they are off and the runner was started from a terminal, ask for sudo once (the
    password prompt is sudo's own) and optionally make it permanent (sysctl.d + a udev rule). Unattended: a warning
    with the command to run."""
    if platform.system() != "Linux":
        return
    try:
        paranoid = int(open("/proc/sys/kernel/perf_event_paranoid").read())
    except (OSError, ValueError):
        paranoid = 0
    rapl = glob.glob("/sys/class/powercap/intel-rapl:*/energy_uj") + glob.glob("/sys/class/powercap/intel-rapl:*/*/energy_uj")
    unreadable = [f for f in rapl if not os.access(f, os.R_OK)]
    if paranoid <= 1 and not unreadable:
        log("perf counters + RAPL energy: available")
        return
    cmd = "sysctl -qw kernel.perf_event_paranoid=1"
    if unreadable:
        cmd += "; chmod a+r " + " ".join(unreadable)
    why = (f"perf_event_paranoid is {paranoid} (counters need <= 1)" if paranoid > 1 else "") + \
          ("; " if paranoid > 1 and unreadable else "") + (f"{len(unreadable)} RAPL energy files are root-only" if unreadable else "")
    if not allow_sudo or not sys.stdin.isatty():
        log(f"WARNING: {why}: perf numbers will be missing or noisy. Fix: sudo sh -c '{cmd}'")
        return
    print(f"[ci] {why}.\n[ci] Enabling them needs root once (sudo will ask for your password): {cmd}", flush=True)
    if subprocess.call(["sudo", "sh", "-c", cmd]) != 0:
        log("WARNING: sudo failed: perf numbers will be missing or noisy")
        return
    try:
        answer = input("[ci] Keep this after reboots (writes /etc/sysctl.d/60-macro-ci.conf and a udev rule)? [y/N] ").strip().lower()
    except EOFError:
        answer = ""
    if answer in ("y", "yes"):
        persist = ("echo 'kernel.perf_event_paranoid = 1' > /etc/sysctl.d/60-macro-ci.conf; "
                   "echo 'ACTION==\"add\", SUBSYSTEM==\"powercap\", RUN+=\"/bin/chmod a+r /sys%p/energy_uj\"' > /etc/udev/rules.d/60-macro-ci-rapl.rules")
        subprocess.call(["sudo", "sh", "-c", persist])
    log("perf counters + RAPL energy: enabled")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--machine", required=True, help="a short name for this machine (results/<machine>/), e.g. m5-air, xtx-linux")
    ap.add_argument("--repo", help="the repository URL (default: the origin of the checkout this script is in, else " + FALLBACK_REPO + ")")
    ap.add_argument("--branch", default="main")
    ap.add_argument("--home", default=str(Path.home() / ".macro-ci"), help="where the runner keeps its clone, logs and state")
    ap.add_argument("--zig", default=shutil.which("zig") or "zig", help="the zig executable (0.17.x)")
    ap.add_argument("--jobs", help="comma list of probe,build,test,fuzz,web,raster,usage,compile (default: all that apply)")
    ap.add_argument("--interval", type=int, default=120, help="seconds between checks in loop mode")
    ap.add_argument("--cache-limit-gb", type=float, default=30.0, help="a zig cache (the clone's or the global one) above this is deleted before a run")
    ap.add_argument("--keep", type=int, default=30, help="runs kept per machine (results branch and local logs)")
    ap.add_argument("--full", action="store_true", help="run every job this machine's profile has, whatever changed (else: what changed, plus a full run every FULL_EVERY commits)")
    ap.add_argument("--once", action="store_true", help="test the newest commit (even if tested before) and exit")
    ap.add_argument("--no-push", action="store_true", help="commit results locally only")
    ap.add_argument("--no-self-update", action="store_true", help="keep running this file (testing changes to the runner)")
    ap.add_argument("--no-sudo", action="store_true", help="never ask for sudo (Linux perf counters / RAPL stay as they are)")
    ap.add_argument("--app-set", help="settings every engine app gets, KEY=VALUE;KEY=VALUE (default: audio.master=5)")
    args = ap.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9._-]{1,40}", args.machine):
        sys.exit("--machine: letters, digits, . _ - only")

    home = Path(args.home).expanduser()
    home.mkdir(parents=True, exist_ok=True)
    lock = home / "runner.lock"
    # One runner per --home. (Windows: os.kill(pid, 0) would send Ctrl+C there, so the lock is only advisory.)
    if lock.exists() and platform.system() != "Windows":
        try:
            pid = int(lock.read_text().strip())
            os.kill(pid, 0) # raises if no such process
            sys.exit(f"another runner (pid {pid}) uses {home}; stop it or pass another --home")
        except (ValueError, ProcessLookupError):
            pass # stale lock
    lock.write_text(str(os.getpid()))
    os.environ["MACRO_CI_LOCK"] = str(lock)
    if args.app_set is not None: # (engine apps get these as --set: see APP_SETTINGS)
        APP_SETTINGS[:] = [kv for kv in args.app_set.split(";") if kv]
    signal.signal(signal.SIGINT, lambda *_: (lock.unlink(missing_ok=True), sys.exit(130)))
    ensure_perf_access(not args.no_sudo)

    repo = home / "repo"
    url = args.repo or os.environ.get("MACRO_CI_REPO") or default_repo()
    os.environ["MACRO_CI_REPO"] = url # (kept when the runner restarts from its clone)
    if not (repo / ".git").exists():
        shutil.rmtree(repo, ignore_errors=True) # a half-made clone from an earlier failed attempt
        log(f"cloning {url} into {repo}")
        code, out, _, _ = run(["git", "clone", "-q", url, str(repo)], timeout=1800)
        if code != 0:
            sys.exit(f"could not clone {url}:\n{out.strip()}\n"
                     "HTTPS needs a credential helper or token; with an SSH key use --repo git@github.com:<owner>/<repo>.git "
                     "(test: ssh -T git@github.com)")
    elif git(repo, "remote", "get-url", "origin", check=False) != url:
        log(f"origin -> {url}")
        git(repo, "remote", "set-url", "origin", url)
    state_file = home / "state.json"
    state = json.loads(state_file.read_text()) if state_file.exists() else {}
    try:
        while True:
            git(repo, "fetch", "-q", "--prune", "origin", check=False, timeout=600)
            sha = git(repo, "rev-parse", f"origin/{args.branch}", check=False)
            if sha and not args.once and state.get("last") != sha and (why := full_runs_only(repo, args.machine, sha, state)):
                log(f"{sha[:12]}: {why}")
                state["last"] = sha # (seen: wait for the next commit)
                state_file.write_text(json.dumps(state))
            elif sha and (args.once or state.get("last") != sha):
                log(f"testing {sha[:12]}")
                git(repo, "checkout", "-q", "--detach", "--force", sha)
                git(repo, "clean", "-q", "-fdx", "-e", ".zig-cache", "-e", "zig-out", check=False)
                trim_caches(home, repo, args.cache_limit_gb)
                if not args.no_self_update:
                    restart_if_updated(repo)
                result = test_commit(args, home, repo, args.zig, sha)
                try:
                    publish(args, home, repo, result)
                except Exception as e: # never let publishing stop the runner: keep the result locally, retry next commit
                    log(f"could not publish the results: {e}")
                    (home / "logs" / sha[:12] / "result.json").write_text(json.dumps(result, indent=1), encoding="utf-8")
                state = json.loads(state_file.read_text()) if state_file.exists() else {} # (test_commit updated "passed")
                state["last"] = sha
                if result.get("full") and result.get("commitNumber"):
                    state["full_count"] = result["commitNumber"]
                state_file.write_text(json.dumps(state))
                log(f"{sha[:12]}: {'OK' if result['ok'] else 'FAILED'}")
            if args.once:
                break
            time.sleep(args.interval)
    finally:
        lock.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
