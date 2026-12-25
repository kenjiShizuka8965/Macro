#!/usr/bin/env python3
"""A second compiler: the engine built with the system GCC through the generated CMakeLists.txt, then the core and
module tests run (catches what Zig's clang accepts and GCC / MSVC-style compilers don't).

  python3 tools/ci/gcc_build.py [BUILD_DIR]     (default build/gcc)
Exit 0 = configured, built and every test passed; skipped (exit 0) where g++ or cmake is missing.
"""
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def main():
    out = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, "build", "gcc")
    if not shutil.which("g++") or not shutil.which("cmake"):
        print("gcc: g++ or cmake is not installed here: skipped")
        return 0
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ, CC="gcc", CXX="g++")
    gen = ["-G", "Ninja"] if shutil.which("ninja") else []
    t0 = time.time()
    r = subprocess.run(["cmake", *gen, "-DCMAKE_BUILD_TYPE=Release", ROOT], cwd=out, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        print("gcc: cmake failed\n" + r.stdout[-2000:] + r.stderr[-2000:])
        return 1
    jobs = str(max(1, (os.cpu_count() or 2)))
    r = subprocess.run(["cmake", "--build", ".", "--parallel", jobs], cwd=out, env=env, capture_output=True, text=True)
    warnings = sum(1 for l in r.stdout.splitlines() if "warning:" in l)
    if r.returncode != 0:
        errors = [l for l in r.stdout.splitlines() if "error:" in l]
        print(f"gcc: build FAILED ({len(errors)} errors)")
        print("\n".join(errors[:20]) or r.stdout[-3000:])
        return 1
    print(f"gcc: built in {time.time() - t0:.0f} s, {warnings} warnings")
    ok = True
    for test in ("core_tests", "module_tests"):
        exe = os.path.join(out, test)
        if not os.path.exists(exe):
            print(f"gcc: {test} was not built")
            ok = False
            continue
        t1 = time.time()
        r = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=3600)
        fails = [l for l in r.stdout.splitlines() if l.startswith("FAIL")]
        print(f"gcc: {test} exit {r.returncode} in {time.time() - t1:.0f} s" + (f", {len(fails)} FAIL" if fails else ""))
        for l in fails[:20]:
            print("  " + l)
        ok = ok and r.returncode == 0
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
