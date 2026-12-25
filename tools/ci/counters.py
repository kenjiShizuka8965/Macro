"""Hardware counters and energy around one command, for the CI runner (efficiency tracking per test).

    m = Measure(tag, folder)          # before the run
    cmd = m.wrap(cmd)                 # Linux with perf: perf stat around it
    ... run cmd ...
    stats = m.finish()                # {"instructions": ..., "ipc": ..., "energy_j": {...}, ...}
    line = summary(stats)             # one readable line for the job's metrics

What each platform gives:
  Linux   perf stat, or without the perf tool the same counters straight from the kernel (perf_event_open; needs
          /proc/sys/kernel/perf_event_paranoid <= 2: `sudo sysctl kernel.perf_event_paranoid=2`, Ubuntu ships 4):
          cycles, instructions (IPC), branches
          and branch misses, cache references / misses, L1d load misses, last-level cache misses, context switches,
          CPU migrations, page faults, task-clock. Energy: RAPL package / core / DRAM from /sys/class/powercap
          (root-only on newer kernels: `sudo chmod a+r /sys/class/powercap/*/energy_uj`, or a udev rule), and AMD GPU
          power (amdgpu hwmon power1_average / power1_input, sampled at 10 Hz and integrated).
  macOS   energy from `powermetrics` (CPU, GPU, ANE power, sampled) when `sudo -n` works for it (a sudoers line:
          `<user> ALL=(root) NOPASSWD: /usr/bin/powermetrics`).
  Windows the command runs inside a Job Object (winjob.py; no admin): CPU user / kernel seconds of the whole process
          tree, reference cycles (QueryProcessCycleTime), page faults, I/O and peak memory. With AMD uProf installed
          (AMDuProfPcm, its driver loaded) also instructions / IPC, system-wide (best effort: its CSV is parsed by
          column names).
  all     CPU user / system seconds and peak RAM (POSIX), wall time.
"""
import ctypes, glob, os, platform, re, shutil, struct, subprocess, sys, threading, time

EVENTS = ["task-clock", "cycles", "instructions", "branches", "branch-misses", "cache-references", "cache-misses",
          "L1-dcache-loads", "L1-dcache-load-misses", "LLC-load-misses", "context-switches", "cpu-migrations", "page-faults"]
_perf_ok = None

# AMD Zen (family 17h / 19h): the generic cache-references / cache-misses are a mixed L2 ratio there (all L2 requests
# vs L2 misses from L1 misses only; GLM report 2026-12-22-glm-cpu-cache.md) and LLC events do not exist. These are
# AMD's recommended pairs instead: (perf name, raw config = umask << 8 | event).
ZEN_EVENTS = [("l2_cache_accesses_from_dc_misses", 0xE860), ("l2_cache_misses_from_dc_misses", 0x0864),
              ("l2_cache_misses_from_ic_miss", 0x0164), ("l1_data_cache_fills_from_memory", 0x4844),
              ("l1_dtlb_misses", 0xFF45), ("l2_dtlb_misses", 0xF045)]


def amd_zen():
    """True on AMD family 17h / 19h (Zen 1-4) under Linux."""
    try:
        text = open("/proc/cpuinfo").read()
    except OSError:
        return False
    m = re.search(r"^cpu family\s*:\s*(\d+)", text, re.M)
    return "AuthenticAMD" in text and m is not None and int(m.group(1)) in (0x17, 0x19)


_events = None


def perf_events():
    """EVENTS plus the Zen events perf accepts here (each probed once: one unknown event fails the whole perf stat)."""
    global _events
    if _events is None:
        _events = list(EVENTS)
        if amd_zen():
            for name, _ in ZEN_EVENTS:
                try:
                    r = subprocess.run(["perf", "stat", "-x", ";", "-e", name, "--", "true"], capture_output=True, timeout=30)
                    if r.returncode == 0 and b"not supported" not in r.stderr and b"<not counted>" not in r.stderr:
                        _events.append(name)
                except (OSError, subprocess.TimeoutExpired):
                    pass
    return _events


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


# ---- perf_event_open without the perf tool (Linux): user-space counters of this process's future children
_SYSCALL = {"x86_64": 298, "aarch64": 241, "arm64": 241}
_EVENTS = [  # (name as perf stat prints it, type, config)
    ("task-clock", 1, 1), ("cycles", 0, 0), ("instructions", 0, 1), ("branches", 0, 4), ("branch-misses", 0, 5),
    ("cache-references", 0, 2), ("cache-misses", 0, 3), ("L1-dcache-loads", 3, 0 | (0 << 8) | (0 << 16)),
    ("L1-dcache-load-misses", 3, 0 | (0 << 8) | (1 << 16)), ("LLC-load-misses", 3, 2 | (0 << 8) | (1 << 16)),
    ("context-switches", 1, 3), ("cpu-migrations", 1, 4), ("page-faults", 1, 2)]
_libc = None


def _paranoid():
    try:
        return int(open("/proc/sys/kernel/perf_event_paranoid").read())
    except (OSError, ValueError):
        return None


class KernelCounters:
    """Opens the events on this thread with inherit (children count into them), enables them around one run."""

    def __init__(self):
        global _libc
        self.fds = []
        nr = _SYSCALL.get(platform.machine())
        if platform.system() != "Linux" or nr is None:
            return
        if _libc is None:
            _libc = ctypes.CDLL(None, use_errno=True)
        events = _EVENTS + ([(n.replace("_", "-"), 4, c) for n, c in ZEN_EVENTS] if amd_zen() else []) # (4 = PERF_TYPE_RAW)
        for name, typ, config in events:
            # perf_event_attr (PERF_ATTR_SIZE_VER5 = 112 bytes): type, size, config, sample_period, sample_type,
            # read_format, flags (disabled | inherit | exclude_kernel | exclude_hv), then zeros.
            flags = (1 << 0) | (1 << 1) | (1 << 5) | (1 << 6)
            attr = struct.pack("<IIQQQQQ", typ, 112, config, 0, 0, 0, flags).ljust(112, b"\0")
            buf = ctypes.create_string_buffer(attr, 112)
            fd = _libc.syscall(nr, buf, 0, -1, -1, 8)  # this thread, any CPU, no group, FD_CLOEXEC
            if fd >= 0:
                self.fds.append((name, fd))

    def enable(self):
        for _, fd in self.fds:
            _libc.ioctl(fd, 0x2400, 0)  # PERF_EVENT_IOC_ENABLE

    def read(self):
        out = {}
        for name, fd in self.fds:
            _libc.ioctl(fd, 0x2401, 0)  # DISABLE
            try:
                value = struct.unpack("<Q", os.read(fd, 8))[0]
                out[name.replace("-", "_")] = float(value) / (1e6 if name == "task-clock" else 1)  # ns -> ms like perf stat
            except OSError:
                pass
            os.close(fd)
        self.fds = []
        return out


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
        for f in ("power1_input", "power1_average"): # (RDNA3 on newer kernels: power1_average missing or unreadable)
            p = os.path.join(hw, f)
            try:
                if int(open(p).read()) > 0:
                    files.append(p); break
            except (OSError, ValueError):
                continue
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
        self.kernel = None
        if platform.system() == "Linux" and not perf_available():
            self.kernel = KernelCounters()
            if not self.kernel.fds:
                self.kernel = None
        self.win_file = os.path.join(str(folder), f"winjob-{safe}.json") if platform.system() == "Windows" else None
        self.uprof_file = None
        if self.win_file and _uprof():
            self.uprof_file = os.path.join(str(folder), f"uprof-{safe}.csv")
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
        if self.win_file:
            wrapped = [sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "winjob.py"), self.win_file, "--", *cmd]
            if self.uprof_file:  # (system-wide: the CI machine is otherwise idle)
                wrapped = [_uprof(), "-m", "ipc", "-a", "-o", self.uprof_file, *wrapped]
            return wrapped
        if perf_available():
            return ["perf", "stat", "-x", ";", "-o", self.perf_file, "-e", ",".join(perf_events()), "--", *cmd]
        if self.kernel:
            self.kernel.enable()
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
        if self.kernel:
            stats.update(self.kernel.read())
        if self.win_file:
            try:
                import json
                stats.update(json.load(open(self.win_file)))
                os.remove(self.win_file)
            except (OSError, ValueError):
                pass
            if self.uprof_file:
                stats.update(_parse_uprof(self.uprof_file))
        if not any(k in stats for k in ("instructions", "cycles", "ipc")) and "counters_missing" not in stats:
            stats["counters_missing"] = why_no_counters()
        if stats.get("cycles") and stats.get("instructions"):
            stats["ipc"] = round(stats["instructions"] / stats["cycles"], 3)
        for a, b, key in (("branch_misses", "branches", "branch_miss_pct"), ("cache_misses", "cache_references", "cache_miss_pct"),
                          ("L1_dcache_load_misses", "L1_dcache_loads", "l1d_miss_pct"),
                          ("l2_cache_misses_from_dc_misses", "l2_cache_accesses_from_dc_misses", "l2_dc_miss_pct")):
            if stats.get(b):
                stats[key] = round(100.0 * stats.get(a, 0) / stats[b], 3)
        if stats.get("instructions"): # per kilo-instruction: comparable across jobs of different lengths
            ki = stats["instructions"] / 1000.0
            for a, key in (("l2_cache_misses_from_dc_misses", "l2_dc_mpki"), ("l1_data_cache_fills_from_memory", "dram_fills_pki"),
                           ("l2_dtlb_misses", "l2_dtlb_mpki")):
                if a in stats:
                    stats[key] = round(stats[a] / ki, 3)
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
            stats["energy_total_j"] = round(sum(v for k, v in energy.items() if k in ("package-0", "package", "gpu0", "gpu1", "combined") or k.startswith("package")) or sum(energy.values()), 3)
        missing = why_no_energy(energy)
        if missing:
            stats["energy_missing"] = missing
        return stats


_uprof_path = False


def _uprof():
    """AMDuProfPcm.exe (AMD uProf's counter tool) if installed, else None."""
    global _uprof_path
    if _uprof_path is False:
        _uprof_path = shutil.which("AMDuProfPcm") or next((p for p in glob.glob(r"C:\Program Files\AMD\AMDuProf*\bin\AMDuProfPcm.exe")), None)
        if _uprof_path: # one trial run first: without its driver / rights it may refuse to start the command at all
            import tempfile
            probe = os.path.join(tempfile.gettempdir(), "macro-uprof-probe.csv")
            try:
                r = subprocess.run([_uprof_path, "-m", "ipc", "-a", "-o", probe, sys.executable, "-c", "pass"], capture_output=True, timeout=60)
                ok = r.returncode == 0 and os.path.exists(probe) and "ipc" in open(probe, errors="replace").read().lower()
            except (OSError, subprocess.TimeoutExpired):
                ok = False
            _uprof_path = _uprof_path if ok else None
    return _uprof_path


def _parse_uprof(path):
    """Instructions / IPC from AMDuProfPcm's CSV (columns found by name; rows averaged / summed)."""
    try:
        lines = open(path, errors="replace").read().splitlines()
    except OSError:
        return {"counters_missing": "AMDuProfPcm wrote no CSV (driver not loaded, or not run as administrator?)"}
    import csv
    for i, line in enumerate(lines):
        cells = [c.strip() for c in line.split(",")]
        ipc_col = next((j for j, c in enumerate(cells) if c.upper().startswith("IPC")), None)
        if ipc_col is None:
            continue
        instr_col = next((j for j, c in enumerate(cells) if "retired instructions" in c.lower()), None)
        ipcs, instr = [], 0.0
        for row in csv.reader(lines[i + 1:]):
            try:
                ipcs.append(float(row[ipc_col]))
                if instr_col is not None:
                    instr += float(row[instr_col])
            except (IndexError, ValueError):
                break
        if ipcs:
            out = {"ipc": round(sum(ipcs) / len(ipcs), 3), "counters_source": "AMDuProfPcm (system-wide)"}
            if instr:
                out["instructions"] = instr
            try:
                os.remove(path)
            except OSError:
                pass
            return out
    return {"counters_missing": "AMDuProfPcm's CSV had no IPC column: " + " | ".join(lines[:3])[:200]}


def why_no_counters():
    system = platform.system()
    if system == "Linux":
        p = _paranoid()
        return f"perf_event_paranoid is {p}: allow user counters with `sudo sysctl kernel.perf_event_paranoid=2`" if p is not None and p > 2 else "the kernel refused the counters"
    if system == "Darwin":
        return "macOS: hardware counters need kperf (root); not read yet"
    if system == "Windows":
        return "Windows: CPU PMU needs a driver - install AMD uProf (AMDuProfPcm) or Intel PCM; job accounting (cpu s, ref cycles, I/O, peak memory) recorded instead"
    return f"{system}: hardware counters not read yet"


def why_no_energy(energy):
    system = platform.system()
    if system == "Linux" and not any(k.startswith(("package", "core", "dram", "psys")) for k in energy):
        if glob.glob("/sys/class/powercap/intel-rapl:*"):
            return "RAPL is root-only here: `sudo chmod a+r /sys/class/powercap/intel-rapl:*/energy_uj` (or a udev rule)"
        return "no RAPL powercap interface"
    if system == "Darwin" and not energy:
        return "powermetrics needs sudo: add `<user> ALL=(root) NOPASSWD: /usr/bin/powermetrics` to sudoers"
    if system == "Windows" and not energy:
        return "Windows: no user-mode energy meter (RAPL / GPU power need a vendor driver)"
    return None


def summary(stats):
    """One line: what changed matters (instructions, IPC, misses, energy)."""
    parts = []
    if "instructions" in stats:
        parts.append(f"{stats['instructions'] / 1e9:.3f} G instr")
    if "ipc" in stats:
        parts.append(f"IPC {stats['ipc']:.2f}")
    # (on AMD Zen "cache miss" is a mixed L2 ratio, kept one more release for comparison as "l2 mixed": read
    # "L2d miss" / "L2d MPKI" / "DRAM fills/ki" there)
    zen = "l2_dc_miss_pct" in stats
    for key, label in (("branch_miss_pct", "branch miss"), ("cache_miss_pct", "l2 mixed" if zen else "cache miss"), ("l1d_miss_pct", "L1d miss"),
                       ("l2_dc_miss_pct", "L2d miss")):
        if key in stats:
            parts.append(f"{label} {stats[key]:.2f}%")
    for key, label in (("l2_dc_mpki", "L2d MPKI"), ("dram_fills_pki", "DRAM fills/ki"), ("l2_dtlb_mpki", "dTLB2 MPKI")):
        if key in stats:
            parts.append(f"{label} {stats[key]:.2f}")
    if "LLC_load_misses" in stats:
        parts.append(f"LLC miss {stats['LLC_load_misses'] / 1e6:.2f} M")
    parts.append(f"cpu {stats['child_user_s'] + stats['child_sys_s']:.2f} s")
    if "ref_cycles" in stats:
        parts.append(f"{stats['ref_cycles'] / 1e9:.2f} G ref cycles")
    if "peak_process_mb" in stats:
        parts.append(f"peak {stats['peak_process_mb']:.0f} MB")
    if "j_per_frame" in stats:
        parts.append(f"{stats['j_per_frame'] * 1000:.2f} mJ/frame")
    for name, j in stats.get("energy_j", {}).items():
        parts.append(f"{name} {j:.2f} J")
    return ", ".join(parts)


def run_record(stats, bench_path=None, frames=None):
    """One run as structured data for the results JSON: counters, energy, frames, joules per frame, frame times and
    the most expensive systems (from the engine's --bench report)."""
    rec = dict(stats)
    bench = None
    if bench_path and os.path.exists(str(bench_path)):
        try:
            import json
            bench = json.load(open(str(bench_path)))
        except (OSError, ValueError):
            bench = None
    if bench:
        frames = bench.get("total_frames") or bench.get("frames") or frames
        rec["frame_ms"] = {k: bench.get(k) for k in ("avg_ms", "p50_ms", "p99_ms", "p999_ms", "max_ms", "cpu_avg_ms") if k in bench}
        rows = sorted(bench.get("rows", []), key=lambda r: -r.get("avg", 0))
        rec["top_systems_ms"] = [{"name": r["name"], "avg": r["avg"], "max": r["max"]} for r in rows[:8]]
    if frames:
        rec["frames"] = int(frames)
        total = rec.get("energy_total_j")
        if total:
            rec["j_per_frame"] = round(total / frames, 6)
        if rec.get("instructions"):
            rec["instructions_per_frame"] = round(rec["instructions"] / frames)
    return rec
