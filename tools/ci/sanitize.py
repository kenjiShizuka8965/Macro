#!/usr/bin/env python3
"""Address + undefined-behaviour sanitizer run of the unit tests (Linux, GCC's libasan / libubsan).

Zig's toolchain ships no ASan runtime, so this builds the test binaries a second time with the system g++:
-fsanitize=address,undefined (LeakSanitizer included), -O1 -g. Source lists are read from build.zig so they stay in
step. Objects are cached under build/sanitize (rebuilt when the source or any header is newer).

  python3 tools/ci/sanitize.py              core tests + gfx tests (software backend only) + wasm tests
  python3 tools/ci/sanitize.py core         just the core tests
  python3 tools/ci/sanitize.py wasm         the WebAssembly runtime (spec suite, every engine, differential programs)
Exit 0 = every test passed and no sanitizer report; the reports are printed (and written to build/sanitize/*.log).
"""
import concurrent.futures
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "build", "sanitize")
CXX = os.environ.get("SANITIZE_CXX", "g++")
FLAGS = ["-std=c++20", "-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=address,undefined", "-fno-sanitize=vptr",
         "-DMACRO_GRAPHICS_OPENGL=0", "-DMACRO_GRAPHICS_VULKAN=0", "-DMACRO_GRAPHICS_METAL=0", "-DMACRO_GRAPHICS_WEBGPU=0", "-w"]
INCLUDES = ["lib/wasm/include", "modules/mods/include", "core/include", "lib/gfx/include", "vendor/meshoptimizer", "vendor/ufbx", "vendor/draco/src", "vendor/draco/gen", "vendor/vulkan", "vendor/smaa"]


def zig_list(text, anchor):
    """The string list of the `.files = &.{ ... }` (or `= [_][]const u8{ ... }`) that follows `anchor` in build.zig."""
    at = text.index(anchor)
    m = re.search(r"\{([^{}]*)\}", text[at:])
    return re.findall(r'"([^"]+)"', m.group(1))


def sources():
    text = open(os.path.join(ROOT, "build.zig"), encoding="utf-8").read()
    core = ["core/src/" + f for f in zig_list(text, '.root = b.path("core/src")')]
    meshopt = ["vendor/meshoptimizer/" + f for f in zig_list(text, "const meshopt_sources")]
    draco = ["vendor/draco/src/draco/" + f for f in zig_list(text, "const draco_sources")]
    gfx = ["lib/gfx/src/" + f for f in zig_list(text, "const gfx_sources") if not f.startswith("metal/")]
    gfx += ["lib/gfx/src/vulkan/VulkanUnavailable.cpp", "lib/gfx/src/webgpu/WebGpuUnavailable.cpp", "lib/gfx/src/metal/MetalBackend.cpp"]
    return core + meshopt + draco + ["vendor/ufbx/ufbx.c"], gfx


def wasm_sources():
    text = open(os.path.join(ROOT, "build.zig"), encoding="utf-8").read()
    at = text.index('engineLib(ctx, core, "wasm"')
    wasm = ["lib/wasm/src/" + f for f in re.findall(r'"([^"]+\.cpp)"', re.search(r"&\.\{([^{}]*)\}", text[at:]).group(1))]
    at = text.index('engineModule(ctx, core, "mods"')
    mods = ["modules/mods/src/" + f for f in re.findall(r'"([^"]+\.cpp)"', re.search(r"&\.\{([^{}]*)\}", text[at:]).group(1))]
    return wasm + mods


def newest_header():
    t = 0.0
    for top in ("core/include", "lib/gfx/include", "lib/gfx/src", "lib/wasm/include", "lib/wasm/src", "modules/mods/include"):
        for d, _, files in os.walk(os.path.join(ROOT, top)):
            for f in files:
                if f.endswith((".hpp", ".h", ".inc")):
                    t = max(t, os.path.getmtime(os.path.join(d, f)))
    return t


def compile_one(src, headers):
    obj = os.path.join(OUT, "obj", src.replace("/", "_") + ".o")
    path = os.path.join(ROOT, src)
    if os.path.exists(obj) and os.path.getmtime(obj) > max(os.path.getmtime(path), headers):
        return obj, ""
    std = ["-std=c++17"] if "vendor/draco" in src else []
    if src.endswith(".c"): # (C sources: the C compiler, C flags)
        cc = os.environ.get("SANITIZE_CC", "gcc")
        flags = [f for f in FLAGS if not f.startswith("-std=") and f != "-fno-sanitize=vptr"] + ["-std=c11", "-DUFBX_NO_STDIO", "-DUFBX_UBSAN"] # (ufbx: its UBSan-clean code paths)
        cmd = [cc, *flags, *[f"-I{os.path.join(ROOT, i)}" for i in INCLUDES], "-c", path, "-o", obj]
    else:
        cmd = [CXX, *FLAGS, *std, *[f"-I{os.path.join(ROOT, i)}" for i in INCLUDES], "-c", path, "-o", obj]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return (obj if r.returncode == 0 else None), r.stderr[-3000:]


def build(name, srcs):
    os.makedirs(os.path.join(OUT, "obj"), exist_ok=True)
    headers = newest_header()
    objs, errors = [], []
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
        for obj, err in pool.map(lambda s: compile_one(s, headers), srcs):
            if obj is None:
                errors.append(err)
            objs.append(obj)
    if errors:
        print("\n".join(errors[:3]))
        return None
    exe = os.path.join(OUT, name)
    r = subprocess.run([CXX, "-fsanitize=address,undefined", "-o", exe, *objs, "-ldl", "-lpthread"], capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stderr[-3000:])
        return None
    return exe


def run(name, exe, args):
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0:halt_on_error=1:detect_stack_use_after_return=1",
               UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=0") # (the sanitizers' own options)
    t0 = time.time()
    log = os.path.join(OUT, name + ".log")
    with open(log, "w", encoding="utf-8") as f: # (streamed: a long run shows its reports as it goes)
        r = subprocess.run([exe, *args], cwd=ROOT, stdout=f, stderr=subprocess.STDOUT, text=True, env=env)
    out = open(log, encoding="utf-8", errors="replace").read()
    reports = [l for l in out.splitlines() if "runtime error:" in l or "ERROR: AddressSanitizer" in l or "ERROR: LeakSanitizer" in l]
    print(f"{name}: exit {r.returncode}, {time.time() - t0:.0f} s, {len(reports)} sanitizer report(s)")
    for line in reports[:20]:
        print("  " + line)
    if r.returncode != 0 and not reports:
        print("\n".join(out.splitlines()[-15:]))
    return r.returncode == 0 and not reports


def toolchain_ok():
    """g++ with libasan / libubsan here (a two-line program builds and runs)."""
    import shutil
    import tempfile
    if not shutil.which(CXX):
        return False
    with tempfile.TemporaryDirectory() as d:
        src, exe = os.path.join(d, "a.cpp"), os.path.join(d, "a")
        open(src, "w").write("int main() { return 0; }\n")
        return subprocess.run([CXX, "-fsanitize=address,undefined", src, "-o", exe], capture_output=True).returncode == 0 and subprocess.run([exe]).returncode == 0


def main():
    which = sys.argv[1:] or ["core", "gfx", "wasm"]
    if not toolchain_ok():
        print(f"sanitize: {CXX} with -fsanitize=address,undefined is not available here: skipped")
        return 0
    base, gfx = sources()
    ok = True
    if "core" in which:
        exe = build("core_tests", base + ["tests/core_tests.cpp"])
        ok = bool(exe) and run("core_tests", exe, []) and ok
    if "gfx" in which:
        exe = build("gfx_tests", base + gfx + ["tests/gfx_tests.cpp"])
        ok = bool(exe) and run("gfx_tests", exe, []) and ok
    if "wasm" in which: # (--diff: fewer differential programs, ASan is ~3x slower)
        exe = build("wasm_tests", base + wasm_sources() + ["tests/wasm_tests.cpp"])
        ok = bool(exe) and run("wasm_tests", exe, ["--diff=1000"]) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
