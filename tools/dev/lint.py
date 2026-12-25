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
  R9  engine code reports through the logger (Log.hpp), never std::cout / std::cerr / printf to stdout or stderr.
  R10 files open through the UTF-8 path helpers (Utf8Path.hpp: OpenFileUtf8, PathFromUtf8) or the VFS, not std::fopen /
      std::ifstream / std::ofstream (Windows' narrow APIs cannot open non-ASCII paths).
  R11 threads come from the job system; a dedicated std::thread needs an entry in ALLOWED_THREADS with its reason.
  R12 UTF-8 is decoded by macro/core/Utf8.hpp, not by hand.
  R14 a module never keeps a pointer to the EngineContext it is given: Initialize's context is a temporary (keep a copy
      or the members it needs).
  R13 no function body copied into another file (the same 4+ statements twice: move it to one shared place).
"""
import os, re, sys
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ALLOWED_MODULE_DEPS = {
    # module -> {other modules it may include, with the reason}
    "ui": {"render": "draws through IRenderer2D", "input": "reads IInput"},
    "render": {"gfx": "gfx is the GPU library the render module's gfx backend (Vulkan/Metal/WebGPU/software) runs on"},
    "mods": {"wasm": "the mods module runs mod code on the WebAssembly runtime library (lib/wasm)"},
    "steam": {"net": "Steam Networking Messages is offered as an INetTransport"},
}
# R9-R13: where the exceptions are, and why
ALLOWED_PRINT = {"core/src/Log.cpp": "the logger's own console / file sinks", "runtime/src/CommandLine.cpp": "--help and usage errors before the engine (and its logger) exists"}
ALLOWED_FOPEN = {"core/src/Utf8Path.cpp": "the helper itself", "core/src/DirectoryMount.cpp": "the VFS's native folders (wide API on Windows)",
                 "core/src/ThreadBudget.cpp": "/proc/cpuinfo (Linux only)", "core/src/Profiler.cpp": "/proc/self/statm (Linux only)",
                 "runtime/src/PowerSampler.cpp": "/sys power counters (Linux only)", "runtime/src/UserFolders.cpp": "XDG user-dirs (Linux only)",
                 "modules/net/src/udp/PortMapping.cpp": "/proc/net/route (Linux only)"}
ALLOWED_THREADS = {"core/src/JobSystem.cpp": "the job system's workers", "core/include/macro/core/JobSystem.hpp": "(comment)",
                   "core/src/ThreadBudget.cpp": "hardware_concurrency only", "core/src/Assets.cpp": "the asset loader's background thread (blocking file reads)",
                   "modules/render/src/RenderModule.cpp": "the optional render thread and the screenshot PNG encoder",
                   "modules/render/include/macro/render/RenderModule.hpp": "(their members)",
                   "modules/net/src/udp/PortMapping.cpp": "router discovery blocks for seconds", "modules/net/src/Resolver.cpp": "getaddrinfo blocks (seconds on a bad DNS server)", "modules/vr/src/openxr/OpenXrVr.cpp": "the 500 Hz gaze sampler"}
ALLOWED_UTF8 = {"core/include/macro/core/Utf8.hpp": "the decoder", "lib/wasm/src/WasmDecode.cpp": "the wasm spec's strict name validation"}
VENDOR_PREFIXES = ("box2d/", "box3d/", "RGFW", "miniaudio", "vulkan/", "GL/", "stb_", "minigamepad", "XDL", "webgpu", "slang")
INC = re.compile(r'^\s*#\s*include\s*[<"]([^">]+)[">]', re.M)
problems = []

def rel(p): return os.path.relpath(p, ROOT).replace(os.sep, "/")  # (forward slashes everywhere: the allow-lists use them)
def files(base, exts):
    for d, _, fs in os.walk(os.path.join(ROOT, base)):
        dn = d.replace(os.sep, "/")
        if "/vendor" in dn or ".zig-cache" in dn or "zig-out" in dn: continue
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
        if "/include/" in f.replace(os.sep, "/"):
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

def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)
PRINT = re.compile(r"std::(cout|cerr|clog)\b|(?<![\w:])(?:std::)?(printf|puts)\s*\(|fprintf\s*\(\s*(stderr|stdout)")
FOPEN = re.compile(r"(?<![\w:])(?:std::)?fopen\s*\(|std::[io]?fstream\b")
THREAD = re.compile(r"std::thread\b")
UTF8 = re.compile(r"0x[eE]0u?\)\s*==\s*0x[cC]0")
CTXPTR = re.compile(r"EngineContext\s*\*\s*m_\w+|\bm_\w+\s*=\s*&ctx\b")
for base in ("core", "runtime", "modules", "lib", "apps"):
    for f in files(base, (".hpp", ".cpp", ".mm", ".inl", ".inc")):
        r = rel(f)
        text = strip_comments(open(f, errors="replace").read())
        lines = text.split("\n")
        for i, line in enumerate(lines, 1):
            if CTXPTR.search(line): problems.append(f"R14 {r}:{i}: keeps a pointer to a module's EngineContext (a temporary: keep a copy)")
            if base == "apps": continue
            if r not in ALLOWED_PRINT and PRINT.search(line): problems.append(f"R9 {r}:{i}: prints to the console (use the logger)")
            if r not in ALLOWED_FOPEN and FOPEN.search(line): problems.append(f"R10 {r}:{i}: opens a file without the UTF-8 path helpers")
            if r not in ALLOWED_THREADS and THREAD.search(line): problems.append(f"R11 {r}:{i}: std::thread outside the job system (add to ALLOWED_THREADS with a reason)")
            if r not in ALLOWED_UTF8 and UTF8.search(line): problems.append(f"R12 {r}:{i}: hand-written UTF-8 decoding (use macro/core/Utf8.hpp)")
# R13 the same function body in two files
import hashlib
SIG = re.compile(r"\b([A-Za-z_]\w*)\s*\(([^;{}()]*(?:\([^()]*\)[^;{}()]*)*)\)\s*(?:const\s*)?(?:noexcept\s*)?(?:->\s*[\w:<>]+\s*)?\{")
bodies = {}
for base in ("core", "runtime", "modules", "lib", "apps"):
    for f in files(base, (".hpp", ".cpp", ".mm", ".inl")):
        text = strip_comments(open(f, errors="replace").read())
        for m in SIG.finditer(text):
            if m.group(1) in ("if", "for", "while", "switch", "catch", "return", "sizeof"): continue
            i, depth = m.end(), 1
            while i < len(text) and depth:
                depth += (text[i] == "{") - (text[i] == "}"); i += 1
            body = re.sub(r"\s+", " ", text[m.end():i - 1]).strip()
            if body.count(";") < 4 or len(body) < 160: continue
            bodies.setdefault(hashlib.md5(body.encode()).hexdigest(), []).append((rel(f), m.group(1)))
for hits in bodies.values():
    if len({h[0] for h in hits}) > 1:
        problems.append("R13 same function body in " + ", ".join(f"{h[0]} ({h[1]})" for h in hits))

known = set()
kp = os.path.join(ROOT, "tools/dev/lint_known.txt")
if "--allow-known" in sys.argv and os.path.exists(kp):
    known = {l.strip() for l in open(kp) if l.strip() and not l.startswith("#")}
new = [p for p in problems if p not in known]
for p in new: print(p)
print(f"lint: {len(new)} problem(s)" + (f" ({len(problems) - len(new)} known)" if known else ""))
sys.exit(1 if new else 0)
