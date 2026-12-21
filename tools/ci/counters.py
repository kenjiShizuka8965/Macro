"""Hardware counters and energy around one command, for the CI runner (efficiency tracking per test).

    m = Measure(tag, folder)          # before the run
    cmd = m.wrap(cmd)                 # Linux with perf: perf stat around it
    ... run cmd ...
    stats = m.finish()                # {"instructions": ..., "ipc": ..., "energy_j": {...}, ...}
    line = summary(stats)             # one readable line for the job's metrics

What each platform gives:
  Linux   perf stat (needs `perf` and /proc/sys/kernel/perf_event_paranoid <= 2): cycles, instructions (IPC), branches
          and branch misses, cache references / misses, L1d load misses, last-level cache misses, context switches,
          CPU migrations, page faults, task-clock. Energy: RAPL package / core / DRAM from /sys/class/powercap
          (root-only on newer kernels: `sudo chmod a+r /sys/class/powercap/*/energy_uj`, or a udev rule), and AMD GPU
          power (amdgpu hwmon power1_average / power1_input, sampled at 10 Hz and integrated).
  macOS   energy from `powermetrics` (CPU, GPU, ANE power, sampled) when `sudo -n` works for it (a sudoers line:
          `<user> ALL=(root) NOPASSWD: /usr/bin/powermetrics`).
  all     CPU user / system seconds and peak RAM (POSIX), wall time.
"""
import glob, os, platform, re, shutil, subprocess, sys, threading, time

EVENTS = ["task-clock", "cycles", "instructions", "branches", "branch-misses", "cache-references", "cache-misses",
          "L1-dcache-loads", "L1-dcache-load-misses", "LLC-load-misses", "context-switches", "cpu-migrations", "page-faults"]
_perf_ok = None


def perf_available():
    """perf is installed and may count this user's processes (cached)."""
    global _perf_ok
    if _perf_ok is None:
        _perf_ok = False
        if platform.system() == "Linux" and shutil.which("perf"):
            try:
                r = subprocess.run(["perf", "stat", "-x", ";", "-e", "instructions", "--", "true"], capture_output=True, timeout=30)
                _perf_ok = r.returncode == 0 and b"not supported" not in r.stderr and b"<not counted>" not in r.stderr
            except (OSError, subprocess.TimeoutExpired):
                pass
    return _perf_ok


def _rapl_domains():
    out = []
    for d in sorted(glob.glob("/sys/class/powercap/intel-rapl:*")):  # (AMD CPUs use the same interface name)
        try:
            name = open(os.path.join(d, "name")).read().strip()
            energy = int(open(os.path.join(d, "energy_uj")).read())
            top = int(open(os.path.join(d, "max_energy_range_uj")).read())
            out.append((d, f"{name}{'' if d.count(':') == 1 else '-' + d.rsplit(':', 1)[1]}", energy, top))
        except (OSError, ValueError):
            pass
    return out


def _gpu_power_files():
    files = []
    for hw in glob.glob("/sys/class/drm/card*/device/hwmon/hwmon*"):
        try:
            if open(os.path.join(hw, "name")).read().strip() != "amdgpu":
                continue
        except OSError:
            continue
        for f in ("power1_average", "power1_input"):
            p = os.path.join(hw, f)
            if os.path.exists(p):
                files.append(p); break
    return files


def _sudo_powermetrics():
    if platform.system() != "Darwin" or not os.path.exists("/usr/bin/powermetrics"):
        return False
    try:
        return subprocess.run(["sudo", "-n", "/usr/bin/powermetrics", "-n", "1", "-i", "50", "--samplers", "cpu_power"],
                              capture_output=True, timeout=20).returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


_pm_ok = None


class Measure:
    def __init__(self, tag, folder):
        global _pm_ok
        safe = re.sub(r"[^A-Za-z0-9_.-]+", "_", tag)[:80]
        self.perf_file = os.path.join(str(folder), f"perf-{safe}.txt")
        self.rapl0 = _rapl_domains()
        self.gpu_files = _gpu_power_files()
        self.gpu_joules = [0.0] * len(self.gpu_files)
        self.stop = threading.Event()
        self.thread = None
        self.pm = None
        if _pm_ok is None:
            _pm_ok = _sudo_powermetrics()
        if self.gpu_files:
            self.thread = threading.Thread(target=self._sample_gpu, daemon=True)
            self.thread.start()
        if _pm_ok:
            self.pm_file = os.path.join(str(folder), f"powermetrics-{safe}.txt")
            self.pm = subprocess.Popen(["sudo", "-n", "/usr/bin/powermetrics", "-i", "200", "--samplers", "cpu_power,gpu_power"],
                                       stdout=open(self.pm_file, "w"), stderr=subprocess.DEVNULL)
        self.t0 = time.time()
        self.cpu0 = os.times()

    def _sample_gpu(self):
        last = time.time()
        while not self.stop.wait(0.1):
            now = time.time()
            for i, f in enumerate(self.gpu_files):
                try:
                    self.gpu_joules[i] += int(open(f).read()) / 1e6 * (now - last)  # microwatts x seconds
                except (OSError, ValueError):
                    pass
            last = now

    def wrap(self, cmd):
        if perf_available():
            return ["perf", "stat", "-x", ";", "-o", self.perf_file, "-e", ",".join(EVENTS), "--", *cmd]
        return cmd

    def finish(self):
        wall = time.time() - self.t0
        cpu1 = os.times()
        self.stop.set()
        if self.thread:
            self.thread.join(1)
        stats = {"wall_s": round(wall, 3), "child_user_s": round(cpu1.children_user - self.cpu0.children_user, 3),
                 "child_sys_s": round(cpu1.children_system - self.cpu0.children_system, 3)}
        try:
            for line in open(self.perf_file):
                parts = line.strip().split(";")
                if len(parts) < 3 or not parts[0] or parts[0].startswith("<"):
                    continue
                name = parts[2].split(":")[0].replace("-", "_")
                try:
                    stats[name] = float(parts[0])
                except ValueError:
                    pass
            os.remove(self.perf_file)
        except OSError:
            pass
        if stats.get("cycles") and stats.get("instructions"):
            stats["ipc"] = round(stats["instructions"] / stats["cycles"], 3)
        for a, b, key in (("branch_misses", "branches", "branch_miss_pct"), ("cache_misses", "cache_references", "cache_miss_pct"),
                          ("L1_dcache_load_misses", "L1_dcache_loads", "l1d_miss_pct")):
            if stats.get(b):
                stats[key] = round(100.0 * stats.get(a, 0) / stats[b], 3)
        energy = {}
        for (path, name, e0, top), (_, _, e1, _) in zip(self.rapl0, _rapl_domains()):
            energy[name] = round(((e1 - e0) % top if e1 < e0 else e1 - e0) / 1e6, 3)
        for i, j in enumerate(self.gpu_joules):
            energy[f"gpu{i}"] = round(j, 3)
        if self.pm:
            self.pm.terminate()
            try:
                self.pm.wait(5)
                text = open(self.pm_file).read()
                for label, key in (("CPU Power", "cpu"), ("GPU Power", "gpu"), ("ANE Power", "ane"), ("Combined Power", "combined")):
                    vals = [float(m) for m in re.findall(rf"{label}[^:]*:\s*([\d.]+)\s*mW", text)]
                    if vals:
                        energy[key] = round(sum(vals) / len(vals) / 1000.0 * wall, 3)  # average W x seconds
                os.remove(self.pm_file)
            except (OSError, subprocess.TimeoutExpired, ValueError):
                pass
        if energy:
            stats["energy_j"] = energy
        return stats


def summary(stats):
    """One line: what changed matters (instructions, IPC, misses, energy)."""
    parts = []
    if "instructions" in stats:
        parts.append(f"{stats['instructions'] / 1e9:.3f} G instr")
    if "ipc" in stats:
        parts.append(f"IPC {stats['ipc']:.2f}")
    for key, label in (("branch_miss_pct", "branch miss"), ("cache_miss_pct", "cache miss"), ("l1d_miss_pct", "L1d miss")):
        if key in stats:
            parts.append(f"{label} {stats[key]:.2f}%")
    if "LLC_load_misses" in stats:
        parts.append(f"LLC miss {stats['LLC_load_misses'] / 1e6:.2f} M")
    parts.append(f"cpu {stats['child_user_s'] + stats['child_sys_s']:.2f} s")
    for name, j in stats.get("energy_j", {}).items():
        parts.append(f"{name} {j:.2f} J")
    return ", ".join(parts)
