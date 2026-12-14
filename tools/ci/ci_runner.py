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

Jobs (fixed list - the runner only ever runs these commands, never anything read from results or the network):
  probe   OS, CPU model + SIMD flags, GPUs, Vulkan device + video-codec extensions, zig version
  build   zig build -Doptimize=fast
  test    zig build test -Doptimize=fast   (core, module and gfx tests: software + the machine's GPU backend -
          Vulkan on Linux/Windows, Metal on macOS; the gfx lines carry accuracy and timing numbers)
  raster  zig-out/bin/gfx_raster_bench     (software renderer timings)
  bench   tools/dev/bench.py (engine frame times; only with --assets pointing at glTF-Sample-Assets/Models)

Needs: git with access to the repo (your usual SSH key / credential helper: it pushes to `ci-results` only),
zig 0.17.x on PATH (or --zig), Python 3.9+. Trust: it builds and runs whatever is on the repo's main branch, as a
developer would after `git pull` - run it only for repos you control.
"""
import argparse
import datetime
import json
import os
import platform
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

DEFAULT_REPO = "https://github.com/kenjiShizuka8965/Macro.git"
RESULTS_BRANCH = "ci-results"
SCHEMA = 1
# Output lines that carry no information (driver chatter); everything else from the tests is kept as metrics.
NOISE = re.compile(r"^\[vulkan\]\s+(warning: running on a CPU emulation|run `vulkaninfo|\(|  )|^\s*$")
# Real failures only: test CHECK failures, compiler / zig errors, crashes, mismatch markers. (Accuracy lines such as
# "worst error: 2e-7" are metrics, not failures.)
FAIL = re.compile(r"\bFAILED\b|\bFAIL\b|^error:|: error:|Assertion|Segmentation fault|panic|terminate called|\bMISMATCH\b|\bWRONG\b|TIMEOUT")


def log(msg):
    print(f"[ci {datetime.datetime.now().strftime('%H:%M:%S')}] {msg}", flush=True)


def run(cmd, cwd=None, timeout=None, env=None, check=False):
    """Runs a command (a list: no shell), returns (exit code, combined output, seconds, timed out)."""
    t0 = time.time()
    try:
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
            ext = sorted(set(re.findall(r"\b(VK_(?:KHR|EXT|NV|AMD|MESA)_[A-Za-z0-9_]+)", full)))
            wanted = re.compile(r"video|ray_query|ray_tracing|acceleration_structure|cooperative_matrix|mesh_shader|"
                                r"shader_float16|shader_integer_dot|subgroup|descriptor_buffer|shader_atomic|8bit|16bit|"
                                r"maintenance|external_memory|timeline|buffer_device_address", re.I)
            info["vulkan_extensions"] = [e for e in ext if wanted.search(e)]
    return info


# ------------------------------------------------------------------------------------------------------- jobs

def metrics_from(text):
    """Every informative line (accuracy, timings, counts) - the test programs print one per check."""
    keep = []
    for line in text.splitlines():
        if NOISE.search(line) or len(line) > 400:
            continue
        keep.append(line.rstrip())
    return keep[-400:]


def jobs_for(args, repo, zig):
    exe = ".exe" if platform.system() == "Windows" else ""
    bin_dir = repo / "zig-out" / "bin"
    jobs = [
        ("build", [zig, "build", "-Doptimize=fast"], 3600),
        ("test", [zig, "build", "test", "-Doptimize=fast"], 3600),
        ("raster", [str(bin_dir / ("gfx_raster_bench" + exe))], 900),
    ]
    if args.assets:
        jobs.append(("bench", [sys.executable, str(repo / "tools" / "dev" / "bench.py"), "--assets", args.assets], 3600))
    wanted = set(args.jobs.split(",")) if args.jobs else None
    return [j for j in jobs if wanted is None or j[0] in wanted]


def test_commit(args, home, repo, zig, sha):
    logs = home / "logs" / sha[:12]
    logs.mkdir(parents=True, exist_ok=True)
    subject = git(repo, "log", "-1", "--format=%s", sha) or ""
    result = {"schema": SCHEMA, "machine": args.machine, "commit": sha, "subject": subject,
              "started": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"), "jobs": {}}
    if not args.jobs or "probe" in args.jobs.split(","):
        log("probe")
        result["host"] = probe(zig)
    ok = True
    for name, cmd, timeout in jobs_for(args, repo, zig):
        if name != "build" and result["jobs"].get("build", {}).get("exit", 0) != 0:
            result["jobs"][name] = {"skipped": "build failed"}
            continue
        log(f"{name}: {' '.join(map(str, cmd))}")
        code, out, secs, timed_out = run(cmd, cwd=repo, timeout=timeout)
        (logs / f"{name}.log").write_text(out, encoding="utf-8")
        failures = [l.strip() for l in out.splitlines() if FAIL.search(l) and not NOISE.search(l)][:60]
        job = {"exit": code, "seconds": round(secs, 1), "timed_out": timed_out, "failures": failures,
               "metrics": metrics_from(out) if name != "build" else [], "tail": out.splitlines()[-40:]}
        result["jobs"][name] = job
        ok = ok and code == 0
        log(f"{name}: exit {code} in {secs:.0f} s" + (" (TIMEOUT)" if timed_out else ""))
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
        return wt
    if git(repo, "rev-parse", "--verify", "--quiet", f"origin/{RESULTS_BRANCH}", check=False):
        git(repo, "worktree", "add", "--force", "-B", RESULTS_BRANCH, str(wt), f"origin/{RESULTS_BRANCH}")
    else: # first machine ever: an orphan branch with only results in it
        git(repo, "worktree", "add", "--force", "--detach", str(wt))
        git(wt, "checkout", "--orphan", RESULTS_BRANCH)
        git(wt, "rm", "-rf", "--quiet", ".", check=False)
        (wt / "README.md").write_text("CI results from tools/ci/ci_runner.py: results/<machine>/<commit>.json (+ latest.json).\n")
    return wt


def publish(args, home, repo, result):
    wt = results_worktree(home, repo)
    folder = wt / "results" / args.machine
    folder.mkdir(parents=True, exist_ok=True)
    text = json.dumps(result, indent=1, sort_keys=True)
    (folder / f"{result['commit'][:12]}.json").write_text(text + "\n", encoding="utf-8")
    (folder / "latest.json").write_text(text + "\n", encoding="utf-8")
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

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--machine", required=True, help="a short name for this machine (results/<machine>/), e.g. m5-air, xtx-linux")
    ap.add_argument("--repo", default=DEFAULT_REPO, help="the repository URL (default: %(default)s)")
    ap.add_argument("--branch", default="main")
    ap.add_argument("--home", default=str(Path.home() / ".macro-ci"), help="where the runner keeps its clone, logs and state")
    ap.add_argument("--zig", default=shutil.which("zig") or "zig", help="the zig executable (0.17.x)")
    ap.add_argument("--assets", help="glTF-Sample-Assets/Models folder: also run tools/dev/bench.py")
    ap.add_argument("--jobs", help="comma list of probe,build,test,raster,bench (default: all that apply)")
    ap.add_argument("--interval", type=int, default=120, help="seconds between checks in loop mode")
    ap.add_argument("--keep", type=int, default=30, help="runs kept per machine (results branch and local logs)")
    ap.add_argument("--once", action="store_true", help="test the newest commit (even if tested before) and exit")
    ap.add_argument("--no-push", action="store_true", help="commit results locally only")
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
    signal.signal(signal.SIGINT, lambda *_: (lock.unlink(missing_ok=True), sys.exit(130)))

    repo = home / "repo"
    if not (repo / ".git").exists():
        log(f"cloning {args.repo} into {repo}")
        run(["git", "clone", "-q", args.repo, str(repo)], timeout=1800, check=True)
    state_file = home / "state.json"
    state = json.loads(state_file.read_text()) if state_file.exists() else {}
    try:
        while True:
            git(repo, "fetch", "-q", "--prune", "origin", check=False, timeout=600)
            sha = git(repo, "rev-parse", f"origin/{args.branch}", check=False)
            if sha and (args.once or state.get("last") != sha):
                log(f"testing {sha[:12]}")
                git(repo, "checkout", "-q", "--detach", "--force", sha)
                git(repo, "clean", "-q", "-fdx", "-e", ".zig-cache", "-e", "zig-out", check=False)
                result = test_commit(args, home, repo, args.zig, sha)
                publish(args, home, repo, result)
                state["last"] = sha
                state_file.write_text(json.dumps(state))
                log(f"{sha[:12]}: {'OK' if result['ok'] else 'FAILED'}")
            if args.once:
                break
            time.sleep(args.interval)
    finally:
        lock.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
