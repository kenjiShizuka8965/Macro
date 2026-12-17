#!/usr/bin/env python3
"""Runs the TAS app tests headless: `zig build tas` calls this after the default build (the apps must exist).

Each script in tests/tas/ names its runs in `# ci: APP ARGS...` comment lines; this runs the same matrix as CI's
tas_job (tools/ci/ci_runner.py) - which is where the display detection comes from: the session's display, else the
machine's desktop, else xvfb-run. Without any display the runs are skipped with a message (not a failure), so the
step is safe on headless machines. Runs with {m} need the glTF sample models folder in MACRO_SAMPLE_MODELS (CI
fetches it; locally: point it at a Khronos glTF-Sample-Models checkout).

    python3 tools/tas/run_tas.py            # what `zig build tas` runs
"""
import os
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools" / "ci"))
from ci_runner import pick_display  # the same display detection CI uses


def main() -> int:
    scripts = REPO / "tests" / "tas"
    bin_dir = REPO / "zig-out" / "bin"
    models = os.environ.get("MACRO_SAMPLE_MODELS")
    display = pick_display(REPO)
    if display is None:
        print("tas: skipped (no display; CI runs these in a session or under xvfb-run)")
        return 0
    label, env, prefix = display
    print(f"tas display: {label}")
    failures = []
    for script in sorted(scripts.glob("*.tas")):
        runs = [line[len("# ci:"):].split() for line in script.read_text(encoding="utf-8").splitlines() if line.startswith("# ci:")]
        for run_args in runs:
            if not run_args:
                continue
            app, args = run_args[0], [a.replace("{m}", models or "") for a in run_args[1:]]
            name = f"{script.stem} ({app} {' '.join(a for a in run_args[1:] if not a.startswith('{m}'))})".strip()
            if "{m}" in run_args and not models:
                print(f"tas {name}: skipped (no sample models; set MACRO_SAMPLE_MODELS)")
                continue
            exe = bin_dir / (app + (".exe" if os.name == "nt" else ""))
            if not exe.exists():
                print(f"tas {name}: FAILED missing {exe.name} (build first)")
                failures.append(f"tas {name}: missing {exe.name}")
                continue
            # --portable: saves, settings and screenshots under zig-out/bin/user, not the machine owner's folders
            cmd = prefix + [str(exe), *args, "--tas", str(script), "--no-vsync", "--size", "640x360", "--portable"]
            t0 = time.time()
            try:
                proc = subprocess.run(cmd, cwd=REPO, timeout=600, env=env, capture_output=True, text=True)
                out, code, timed_out = proc.stdout + proc.stderr, proc.returncode, False
            except subprocess.TimeoutExpired:
                out, code, timed_out = "", -1, True
            failed = [line.split("TAS failed: ", 1)[1].strip() for line in out.splitlines() if "TAS failed: " in line]
            if code == 0 and not timed_out:
                print(f"tas {name}: ok in {time.time() - t0:.1f} s")
            else:
                why = failed[0] if failed else ("TIMEOUT" if timed_out else f"exit {code}")
                print(f"tas {name}: FAILED {why}")
                failures.append(f"tas {name}: {why}")
    if failures:
        print(f"{len(failures)} tas run(s) FAILED")
        return 1
    print("all tas runs passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
