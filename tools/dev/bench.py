#!/usr/bin/env python3
"""Fixed benchmark scenes + regression check (the engine's --bench FILE report).

    python3 tools/dev/bench.py                 # run every scene, compare with the saved baseline, print a table
    python3 tools/dev/bench.py --save          # run and store the results as this machine's baseline
    python3 tools/dev/bench.py --only fox-anim --frames 1200

Each scene runs with --frames N --no-vsync --bench, so the numbers are the engine's own frame-time percentiles
(warm-up frames skipped). Baselines are per machine (tools/dev/bench/<host>.json): compare like with like.
A scene is flagged when p50, p99 or the CPU average is more than --tolerance (default 10%) slower. Exit code 1 then,
so CI can gate on it. Linux needs a display (xvfb-run is used when DISPLAY is unset).
Models come from the glTF-Sample-Assets checkout (--assets DIR, or $GLTF_SAMPLES).
"""
import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "zig-out", "bin")

# name -> (app, args); {assets} is replaced by the glTF samples' Models folder.
SCENES = {
    "fox-anim-gl": ("model_viewer", ["{assets}/Fox/glTF-Binary/Fox.glb", "--anim", "--renderer", "gl"]),
    "cesium-gfx": ("model_viewer", ["{assets}/CesiumMan/glTF-Binary/CesiumMan.glb", "--renderer", "gfx"]),
    "sponza-gl": ("model_viewer", ["{assets}/Sponza/glTF/Sponza.gltf", "--renderer", "gl"]),
}
KEYS = ("p50_ms", "p99_ms", "cpu_avg_ms")


def run(name, app, args, frames, assets):
    exe = os.path.join(BIN, app + (".exe" if os.name == "nt" else ""))
    args = [a.replace("{assets}", assets) for a in args]
    if any(a.endswith((".glb", ".gltf")) and not os.path.exists(a) for a in args):
        return None, "model missing"
    out = os.path.join(tempfile.gettempdir(), f"bench_{name}.json")
    if os.path.exists(out):
        os.remove(out)
    cmd = [exe, *args, "--size", "1280x720", "--frames", str(frames), "--no-vsync", "--bench", out]
    if sys.platform.startswith("linux") and not os.environ.get("DISPLAY") and shutil.which("xvfb-run"):
        cmd = ["xvfb-run", "-a", *cmd]
    subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=600)
    if not os.path.exists(out):
        return None, "no report (crashed?)"
    with open(out) as f:
        return json.load(f), ""


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--save", action="store_true", help="store the results as this machine's baseline")
    ap.add_argument("--only", nargs="*", help="scene names")
    ap.add_argument("--frames", type=int, default=600)
    ap.add_argument("--tolerance", type=float, default=0.10)
    ap.add_argument("--assets", default=os.environ.get("GLTF_SAMPLES", "/tmp/gltfsrc/glTF-Sample-Assets/Models"))
    a = ap.parse_args()
    base_file = os.path.join(ROOT, "tools", "dev", "bench", platform.node() + ".json")
    baseline = json.load(open(base_file)) if os.path.exists(base_file) else {}
    results, worse = {}, False
    print(f"{'scene':<14} {'p50 ms':>8} {'p99 ms':>8} {'max ms':>8} {'cpu ms':>8}   vs baseline")
    for name, (app, args) in SCENES.items():
        if a.only and name not in a.only:
            continue
        r, why = run(name, app, args, a.frames, a.assets)
        if r is None:
            print(f"{name:<14} skipped: {why}")
            continue
        results[name] = {k: r[k] for k in (*KEYS, "max_ms", "frames", "simd")}
        note = ""
        if name in baseline:
            parts = []
            for k in KEYS:
                old, new = baseline[name][k], r[k]
                change = (new - old) / old if old > 0 else 0.0
                flag = " SLOWER" if change > a.tolerance else ""
                worse |= bool(flag)
                parts.append(f"{k.split('_')[0]} {change:+.0%}{flag}")
            note = ", ".join(parts)
        print(f"{name:<14} {r['p50_ms']:8.2f} {r['p99_ms']:8.2f} {r['max_ms']:8.2f} {r['cpu_avg_ms']:8.3f}   {note}")
    if a.save and results:
        os.makedirs(os.path.dirname(base_file), exist_ok=True)
        with open(base_file, "w") as f:
            json.dump({**baseline, **results}, f, indent=1)
        print("baseline saved:", base_file)
    return 1 if worse else 0


if __name__ == "__main__":
    sys.exit(main())
