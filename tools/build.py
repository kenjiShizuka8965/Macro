#!/usr/bin/env python3
"""Builds the engine's desktop libraries, apps and tests with any C/C++ compiler - build.zig's targets (read from it
through tools/dev/build_model.py), no Zig or CMake needed. Incremental (header dependencies), parallel.

  python3 tools/build.py                          # everything, clang/clang++ (or $CC / $CXX), -O3
  python3 tools/build.py core_tests gfx_tests     # just these (and the libraries they need)
  python3 tools/build.py --cxx g++ --cc gcc       # GCC
  python3 tools/build.py --cxx "zig c++" --cc "zig cc"
  python3 tools/build.py --cxx ftlc --cc ftlc     # any GCC/Clang-style driver
  python tools\\build.py --cxx cl --cc cl          # MSVC (or clang-cl), from a Developer prompt; flags translated
  python3 tools/build.py --test                   # build, then run core_tests, module_tests and gfx_tests
  python3 tools/build.py --list                   # what can be built

Output: build-py/<compiler>-<opt>/ (bin/, lib/, obj/). --dry-run prints the commands. --verbose prints each.
"""
import argparse, concurrent.futures, hashlib, os, pathlib, platform, shlex, shutil, subprocess, sys, time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent / "dev"))
import build_model as M  # noqa: E402

ROOT = M.root


def family_of(cmd):
    name = pathlib.Path(cmd[-1] if cmd[0] in ("zig",) else cmd[0]).name.lower()
    return "msvc" if name in ("cl", "cl.exe", "clang-cl", "clang-cl.exe") else "gcc"


def to_msvc(flags):
    """GCC/Clang flags -> cl.exe / clang-cl (what has no equivalent is dropped)."""
    out, i = [], 0
    while i < len(flags):
        f = flags[i]
        if f == "-include":
            out.append("/FI" + flags[i + 1])
            i += 2
            continue
        if f.startswith("-std="):
            std = f[5:]
            out += {"c++20": ["/std:c++20"], "c++17": ["/std:c++17"], "c++23": ["/std:c++latest"], "c17": ["/std:c17"], "c11": ["/std:c11"]}.get(std, [])
        elif f == "-Wall":
            out.append("/W3")
        elif f == "-w":
            out.append("/w")
        elif f in ("-O3", "-O2"):
            out.append("/O2")
        elif f == "-O0":
            out.append("/Od")
        elif f == "-g":
            out.append("/Z7")
        elif f.startswith("-D"):
            out.append("/D" + f[2:])
        elif f.startswith("-I"):
            out.append("/I" + f[2:])
        # -Wextra, -Wno-*, -fno-math-errno ...: no equivalent
        i += 1
    return out


class Builder:
    def __init__(self, a):
        self.a = a
        self.cc, self.cxx = shlex.split(a.cc), shlex.split(a.cxx)
        self.family = a.family or family_of(self.cxx)
        self.plat = a.platform
        tag = a.tag or "%s-%s" % (pathlib.Path(self.cxx[-1] if self.cxx[0] == "zig" else self.cxx[0]).stem.replace("+", "x"), a.opt)
        self.out = pathlib.Path(a.out).resolve() / tag
        self.ext = {"obj": ".obj" if self.family == "msvc" else ".o", "lib": ".lib" if self.family == "msvc" else ".a",
                    "exe": ".exe" if self.plat == "windows" else ""}
        self.ar = self.find_archiver()
        self.jobs = a.jobs or os.cpu_count() or 2

    def find_archiver(self):
        if self.a.ar:
            return shlex.split(self.a.ar)
        if self.family == "msvc":
            return ["lib", "/nologo"]
        if self.cxx[0] == "zig":
            return ["zig", "ar"]
        for name in ("llvm-ar", "ar"):
            if shutil.which(name):
                return [name]
        return None  # (link the objects directly)

    # ---- compile ------------------------------------------------------------------------------------------------
    def flags_for(self, src, lib):
        cpp = not src.endswith(".c")
        base = list(M.CXX_FLAGS if cpp else M.C_FLAGS)
        extra = M.file_opts.get(src, {"flags": [], "defines": []})
        if any(f.startswith("-std=") for f in extra["flags"]):
            base = [f for f in base if not f.startswith("-std=")]
        defines = list(M.PLATFORMS[self.plat]["defines"]) + lib.defines + extra["defines"]
        if src in M.openxr:
            defines += M.XR_OS_DEFINES[self.plat]
        flags = base + M.OPT_FLAGS[self.a.opt] + lib.flags + extra["flags"] + ["-D" + d for d in defines]
        flags += ["-I" + i for i in lib.includes + M.includes] + shlex.split(self.a.cxxflags if cpp else self.a.cflags)
        if self.family == "msvc":
            return ["/nologo", "/EHsc", "/utf-8", "/Zc:__cplusplus", "/Zc:preprocessor"] + to_msvc(flags)
        return flags

    def compile_cmd(self, src, obj, lib):
        tool = self.cxx if not src.endswith(".c") else self.cc
        if self.family == "msvc":
            return tool + self.flags_for(src, lib) + ["/showIncludes", "/c", src, "/Fo" + str(obj)]
        return tool + self.flags_for(src, lib) + ["-MMD", "-MF", str(obj) + ".d", "-c", src, "-o", str(obj)]

    def stale(self, out, cmd, inputs):
        """True if `out` must be rebuilt: missing, its command changed, or an input (or a recorded header) is newer."""
        stamp = pathlib.Path(str(out) + ".cmd")
        digest = hashlib.sha1("\0".join(cmd).encode()).hexdigest()
        if not out.exists() or not stamp.exists() or stamp.read_text() != digest:
            return True
        t = out.stat().st_mtime
        deps = list(inputs)
        d = pathlib.Path(str(out) + ".d")
        if d.exists():  # make-style: "out: a b \\\n c"
            text = d.read_text(errors="replace").replace("\\\n", " ")
            deps += shlex.split(text.split(":", 1)[1], posix=True) if ":" in text and self.family != "msvc" else text.splitlines()
        for p in deps:
            p = pathlib.Path(p) if os.path.isabs(p) else ROOT / p
            try:
                if p.stat().st_mtime > t:
                    return True
            except OSError:
                return True  # (a header gone: rebuild)
        return False

    def run(self, cmd, out, deps_from_msvc=False):
        if self.a.verbose or self.a.dry_run:
            print(" ".join(shlex.quote(c) for c in cmd))
        if self.a.dry_run:
            return True, ""
        p = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, errors="replace")
        text = p.stdout + p.stderr
        if deps_from_msvc:  # /showIncludes lines -> the .d file (one path a line); the rest is the compiler's output
            notes = [ln for ln in text.splitlines() if ln.startswith("Note: including file:")]
            pathlib.Path(str(out) + ".d").write_text("\n".join(ln.split(":", 2)[2].strip() for ln in notes))
            text = "\n".join(ln for ln in text.splitlines() if not ln.startswith("Note: including file:") and ln.strip() != pathlib.Path(cmd[-2]).name)
        if p.returncode == 0:
            pathlib.Path(str(out) + ".cmd").write_text(hashlib.sha1("\0".join(cmd).encode()).hexdigest())
        return p.returncode == 0, text

    def resolve(self, src):
        return src.replace("${MACRO_DIALOGS}", M.PLATFORMS[self.plat]["dialogs"])

    def obj_path(self, src):
        return self.out / "obj" / (src + self.ext["obj"])

    def build(self, targets):
        exes = {n: M.exes[n] for n in targets}
        libnames = M.lib_closure([l for e in exes.values() for l in e.libs])
        jobs = []  # (src, obj, lib)
        for name in libnames:
            for src in M.libs[name].sources:
                src = self.resolve(src)
                jobs.append((src, self.obj_path(src), M.libs[name]))
        for name, e in exes.items():
            for src in e.sources:
                jobs.append((src, self.obj_path(src), M.Lib([], defines=e.defines)))
        todo = [(s, o, l, self.compile_cmd(s, o, l)) for s, o, l in jobs]
        todo = [j for j in todo if self.a.dry_run or self.stale(j[1], j[3], [j[0]])]
        print("build.py: %s (%s), %d of %d files to compile, %d jobs -> %s" % (" ".join(self.cxx), self.family, len(todo), len(jobs), self.jobs, self.out))
        t0, failed = time.time(), []
        for _s, o, _l, _c in todo:
            o.parent.mkdir(parents=True, exist_ok=True)
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as pool:
            futures = {pool.submit(self.run, c, o, self.family == "msvc"): s for s, o, _l, c in todo}
            done = 0
            for f in concurrent.futures.as_completed(futures):
                ok, text = f.result()
                done += 1
                if text.strip():
                    print(text.rstrip())
                if not ok:
                    failed.append(futures[f])
                    print("build.py: FAILED %s" % futures[f])
                    if not self.a.keep_going:
                        for other in futures:
                            other.cancel()
                        break
                elif not self.a.verbose and sys.stdout.isatty():
                    print("\r[%d/%d] %s" % (done, len(todo), futures[f][-60:]), end="", flush=True)
        if sys.stdout.isatty() and not self.a.verbose:
            print()
        if failed:
            print("build.py: %d file(s) failed" % len(failed))
            return False
        print("build.py: compiled in %.1f s" % (time.time() - t0))
        # archives
        archives = {}
        for name in libnames:
            objs = [str(self.obj_path(self.resolve(s))) for s in M.libs[name].sources]
            if not self.ar:
                archives[name] = objs
                continue
            out = self.out / "lib" / ("macro_%s%s" % (name, self.ext["lib"]))
            out.parent.mkdir(parents=True, exist_ok=True)
            cmd = self.ar + (["/OUT:" + str(out)] if self.family == "msvc" else ["rcs", str(out)]) + objs
            if self.a.dry_run or self.stale(out, cmd, objs):
                if out.exists():
                    out.unlink()  # (ar adds to an archive: start clean so removed files go)
                ok, text = self.run(cmd, out)
                if not ok:
                    print(text)
                    return False
            archives[name] = [str(out)]
        # executables
        for name, e in exes.items():
            out = self.out / "bin" / (name + self.ext["exe"])
            out.parent.mkdir(parents=True, exist_ok=True)
            objs = [str(self.obj_path(s)) for s in e.sources]
            libfiles = [f for l in M.lib_closure(e.libs) for f in archives[l]]
            syslibs = list(M.PLATFORMS[self.plat]["syslibs"]) + [s for l in M.lib_closure(e.libs) for s in M.libs[l].syslibs.get(self.plat, [])]
            if self.family == "msvc":
                cmd = self.cxx + ["/nologo"] + objs + libfiles + [s + ".lib" for s in syslibs] + ["/Fe" + str(out), "/link"] + shlex.split(self.a.ldflags)
            else:
                cmd = self.cxx + objs + libfiles + ["-l" + s for s in syslibs] + ["-o", str(out)] + shlex.split(self.a.ldflags)
            if self.a.dry_run or self.stale(out, cmd, objs + libfiles):
                ok, text = self.run(cmd, out)
                if text.strip():
                    print(text.rstrip())
                if not ok:
                    print("build.py: link FAILED %s" % name)
                    return False
                print("build.py: linked %s" % out.relative_to(self.out.parent.parent) if out.is_relative_to(self.out.parent.parent) else out)
        return True


def main():
    host = "windows" if platform.system() == "Windows" else "linux"
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("targets", nargs="*", help="executables to build (default: all; --list shows them)")
    ap.add_argument("--cc", default=os.environ.get("CC") or ("cl" if host == "windows" and not shutil.which("clang") else "clang" if shutil.which("clang") else "gcc"))
    ap.add_argument("--cxx", default=os.environ.get("CXX") or ("cl" if host == "windows" and not shutil.which("clang++") else "clang++" if shutil.which("clang++") else "g++"))
    ap.add_argument("--family", choices=["gcc", "msvc"], help="flag style (default: from the compiler's name)")
    ap.add_argument("--ar", help="archiver (default: llvm-ar / ar / zig ar / lib; none found: objects linked directly)")
    ap.add_argument("--opt", choices=list(M.OPT_FLAGS), default="fast")
    ap.add_argument("--platform", choices=list(M.PLATFORMS), default=host, help="target OS (for cross compilers)")
    ap.add_argument("--cflags", default=os.environ.get("CFLAGS", ""), help="extra C flags")
    ap.add_argument("--cxxflags", default=os.environ.get("CXXFLAGS", ""), help="extra C++ flags")
    ap.add_argument("--ldflags", default=os.environ.get("LDFLAGS", ""), help="extra link flags")
    ap.add_argument("-j", "--jobs", type=int, default=0)
    ap.add_argument("--out", default=str(ROOT / "build-py"))
    ap.add_argument("--tag", help="output folder name (default: <compiler>-<opt>)")
    ap.add_argument("-k", "--keep-going", action="store_true", help="compile every file even after one fails")
    ap.add_argument("--test", action="store_true", help="run the test executables after building")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    if a.list:
        for n, e in M.exes.items():
            print("%-18s %s" % (n, " ".join(e.libs)))
        return 0
    targets = a.targets or (M.TESTS if a.test else list(M.exes))
    unknown = [t for t in targets if t not in M.exes]
    if unknown:
        print("build.py: unknown target(s) %s (--list shows them)" % " ".join(unknown))
        return 2
    b = Builder(a)
    if not b.build(targets):
        return 1
    if a.test and not a.dry_run:
        for t in [t for t in targets if t in M.TESTS]:
            print("build.py: running %s" % t)
            if subprocess.run([str(b.out / "bin" / (t + b.ext["exe"]))], cwd=ROOT).returncode != 0:
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
