#!/usr/bin/env python3
"""Checks the codebase rules in RULES.md that a script can check. Exit 1 on violations.
  tools/dev/lint.py [--allow-known]   (--allow-known: only report violations not in tools/dev/lint_known.txt)
Rules checked:
  R1  modules depend only on core: modules/X may include macro/core/*, its own macro/X/*, vendor and std headers
      (exceptions must be listed in ALLOWED_MODULE_DEPS with a reason).
  R2  core includes no module, runtime or vendor header.
  R3  public headers (include/) never include vendor/backend headers (box2d/, box3d/, RGFW, miniaudio, vulkan, GL...).
  R4  every header starts with #pragma once.
  R5  no `using namespace` at file scope in headers.
  R6  backends live in src/ only (no *Backend*/Box2D*/Rgfw*/GL* classes declared in include/).
  R7  C++20: no C++23-only library calls (std::print, std::expected, std::ranges::to, std::flat_map) outside tests/tools.
  R8  no include cycles among core headers.
"""
import os, re, sys
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ALLOWED_MODULE_DEPS = {
    # module -> {other modules it may include, with the reason}
    "ui": {"render": "draws through IRenderer2D", "input": "reads IInput"},
    "render": {"gfx": "gfx is the GPU library the render module's gfx backend (Vulkan/Metal/WebGPU/software) runs on"},
}
VENDOR_PREFIXES = ("box2d/", "box3d/", "RGFW", "miniaudio", "vulkan/", "GL/", "stb_", "minigamepad", "XDL", "webgpu", "slang")
INC = re.compile(r'^\s*#\s*include\s*[<"]([^">]+)[">]', re.M)
problems = []

def rel(p): return os.path.relpath(p, ROOT)
def files(base, exts):
    for d, _, fs in os.walk(os.path.join(ROOT, base)):
        if "/vendor" in d or ".zig-cache" in d or "zig-out" in d: continue
        for f in fs:
            if f.endswith(exts): yield os.path.join(d, f)

modules = sorted(os.listdir(os.path.join(ROOT, "modules")))
for m in modules:
    for f in files(f"modules/{m}", (".hpp", ".cpp", ".h", ".mm", ".c", ".inl")):
        text = open(f, errors="replace").read()
        for inc in INC.findall(text):
            mm = re.match(r"macro/([a-z0-9_]+)/", inc)
            if mm and mm.group(1) not in ("core", m):
                other = mm.group(1)
                if other not in ALLOWED_MODULE_DEPS.get(m, {}):
                    problems.append(f"R1 {rel(f)}: module '{m}' includes '{inc}' (module '{other}')")
        if "/include/" in f:
            for inc in INC.findall(text):
                if inc.startswith(VENDOR_PREFIXES):
                    problems.append(f"R3 {rel(f)}: public header includes vendor header '{inc}'")
            for cls in re.findall(r"^\s*class\s+((?!I[A-Z]|Null)\w*(?:Backend|Box2D|Box3D|Rgfw|GL[A-Z]\w*|Vulkan|Metal|WebGpu|Miniaudio)\w*)\b[^;]*\{", text, re.M):
                problems.append(f"R6 {rel(f)}: backend class '{cls}' declared in a public header")
for f in files("core", (".hpp", ".cpp")):
    for inc in INC.findall(open(f).read()):
        mm = re.match(r"macro/([a-z0-9_]+)/", inc)
        if (mm and mm.group(1) != "core") or inc.startswith(VENDOR_PREFIXES):
            problems.append(f"R2 {rel(f)}: core includes '{inc}'")
for base in ("core", "runtime", "modules"):
    for f in files(base, (".hpp", ".h")):
        text = open(f, errors="replace").read()
        first = next((l for l in text.splitlines() if l.strip() and not l.lstrip().startswith("//")), "")
        if first.strip() != "#pragma once":
            problems.append(f"R4 {rel(f)}: first line is not #pragma once")
        if re.search(r"^using namespace", text, re.M):
            problems.append(f"R5 {rel(f)}: `using namespace` in a header")
CPP23 = re.compile(r"std::(print|println|expected|flat_map|flat_set|mdspan|generator)\b|std::ranges::to\b")
for base in ("core", "runtime", "modules", "apps"):
    for f in files(base, (".hpp", ".cpp")):
        for m in CPP23.finditer(open(f, errors="replace").read()):
            problems.append(f"R7 {rel(f)}: C++23 library feature '{m.group(0)}'")
# R8 cycles among core headers
graph = {}
for f in files("core/include", (".hpp",)):
    key = rel(f).replace("core/include/", "")
    graph[key] = [i for i in INC.findall(open(f).read()) if i.startswith("macro/core/")]
state = {}
def visit(n, stack):
    state[n] = 1
    for d in graph.get(n, []):
        if state.get(d) == 1: problems.append("R8 include cycle: " + " -> ".join(stack[stack.index(d):] + [d]) if d in stack else f"R8 cycle at {d}")
        elif not state.get(d): visit(d, stack + [d])
    state[n] = 2
for n in graph:
    if not state.get(n): visit(n, [n])

known = set()
kp = os.path.join(ROOT, "tools/dev/lint_known.txt")
if "--allow-known" in sys.argv and os.path.exists(kp):
    known = {l.strip() for l in open(kp) if l.strip() and not l.startswith("#")}
new = [p for p in problems if p not in known]
for p in new: print(p)
print(f"lint: {len(new)} problem(s)" + (f" ({len(problems) - len(new)} known)" if known else ""))
sys.exit(1 if new else 0)
