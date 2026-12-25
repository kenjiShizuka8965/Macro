#!/usr/bin/env python3
"""Line coverage of the core tests: core built by the system g++ with --coverage, the tests run, gcov summarises per
file. Prints the total, per area (core/src/<folder>) and the least covered files with code worth testing.

  python3 tools/ci/line_coverage.py            (objects under build/coverage; re-run is incremental)
Exit 0 unless the build or the tests fail. Skipped (exit 0) without g++ / gcov.
"""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sanitize  # (its build.zig source lists and include paths)

ROOT = sanitize.ROOT
OUT = os.path.join(ROOT, "build", "coverage")
FLAGS = ["-std=c++20", "-O0", "-g", "--coverage", "-DMACRO_GRAPHICS_OPENGL=0", "-DMACRO_GRAPHICS_VULKAN=0", "-DMACRO_GRAPHICS_METAL=0",
         "-DMACRO_GRAPHICS_WEBGPU=0", "-w"]


def obj_of(src):
    return os.path.join(OUT, "obj", src.replace("/", "_") + ".o")


def compile_one(src):
    obj = obj_of(src)
    path = os.path.join(ROOT, src)
    if os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(path):
        return obj, ""
    inc = [f"-I{os.path.join(ROOT, i)}" for i in sanitize.INCLUDES]
    if src.endswith(".c"):
        cmd = ["gcc", "-std=c11", "-O1", "-w", "-DUFBX_NO_STDIO", *inc, "-c", path, "-o", obj] # (vendor C: no coverage)
    else:
        std = ["-std=c++17"] if "vendor/draco" in src else []
        cov = FLAGS if src.startswith(("core/", "tests/")) else [f for f in FLAGS if f != "--coverage"] + ["-O1"]
        cmd = ["g++", *cov, *std, *inc, "-c", path, "-o", obj]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return (obj if r.returncode == 0 else None), r.stderr[-2000:]


def main():
    if not shutil.which("g++") or not shutil.which("gcov"):
        print("line coverage: g++ / gcov missing: skipped")
        return 0
    os.makedirs(os.path.join(OUT, "obj"), exist_ok=True)
    base, _ = sanitize.sources()
    srcs = base + ["tests/core_tests.cpp"]
    objs, errors = [], []
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
        for obj, err in pool.map(compile_one, srcs):
            (errors.append(err) if obj is None else objs.append(obj))
    if errors:
        print("line coverage: build failed\n" + "\n".join(errors[:2]))
        return 1
    exe = os.path.join(OUT, "core_tests")
    r = subprocess.run(["g++", "--coverage", "-o", exe, *objs, "-ldl", "-lpthread"], capture_output=True, text=True)
    if r.returncode != 0:
        print("line coverage: link failed\n" + r.stderr[-2000:])
        return 1
    for f in os.listdir(os.path.join(OUT, "obj")): # (a fresh run: old counters out)
        if f.endswith(".gcda"):
            os.remove(os.path.join(OUT, "obj", f))
    r = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=3600)
    if r.returncode != 0:
        print("line coverage: core tests failed\n" + r.stdout[-2000:])
        return 1
    # gcov per object: "File '...'" then "Lines executed:P% of N" (headers repeat across objects: keep the best)
    files = {}
    def summarise(src):
        out = subprocess.run(["gcov", "-n", "-o", obj_of(src), os.path.join(ROOT, src)], cwd=OUT, capture_output=True, text=True).stdout
        return re.findall(r"File '([^']+)'\nLines executed:([\d.]+)% of (\d+)", out)
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
        for found in pool.map(summarise, [s for s in base if s.startswith("core/")]):
            for name, pct, n in found:
                rel = os.path.relpath(os.path.normpath(os.path.join(OUT, name)) if not os.path.isabs(name) else name, ROOT)
                if not rel.startswith("core/"):
                    continue
                covered = round(float(pct) * int(n) / 100.0)
                if rel not in files or covered > files[rel][0]:
                    files[rel] = (covered, int(n))
    total_c = sum(c for c, n in files.values())
    total_n = sum(n for c, n in files.values())
    print(f"line coverage (core tests): {100.0 * total_c / max(total_n, 1):.1f}% of {total_n} lines in {len(files)} files")
    areas = {}
    for rel, (c, n) in files.items():
        parts = rel.split("/")
        area = "/".join(parts[:3]) if len(parts) > 3 else "/".join(parts[:2])
        a = areas.setdefault(area, [0, 0])
        a[0] += c
        a[1] += n
    for area, (c, n) in sorted(areas.items(), key=lambda kv: kv[1][0] / max(kv[1][1], 1)):
        print(f"line coverage {area}: {100.0 * c / max(n, 1):.0f}% of {n}")
    low = sorted(((c / n, rel, n) for rel, (c, n) in files.items() if n >= 150), key=lambda t: t[0])[:15]
    for frac, rel, n in low:
        print(f"line coverage low: {rel} {100.0 * frac:.0f}% of {n}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
