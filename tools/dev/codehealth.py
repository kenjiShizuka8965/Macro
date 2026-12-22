#!/usr/bin/env python3
"""Code health: how big the codebase is and where it grows, plus the rule linter. Prints one line per measurement
(CI keeps them and reports any that moved), optionally JSON.

  python3 tools/dev/codehealth.py [--json FILE] [--build-log FILE]

Counts code lines (not blank, not comment-only) per area: core, lib/gfx, runtime, each module, apps, tests, tools,
and vendor separately (third-party: reported, never counted as ours). Also: the largest files, files over 2,000 code
lines (split candidates), TODO / FIXME / HACK markers, compiler warnings in a build log, and tools/dev/lint.py.
"""
import json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CODE = (".cpp", ".hpp", ".h", ".c", ".mm", ".inl", ".zig", ".py", ".js", ".slang", ".glsl", ".metal", ".wgsl")
SKIP_DIRS = {".git", ".zig-cache", "zig-out", "node_modules", "__pycache__", "docs"}
MARKER = re.compile(r"\b(TODO|FIXME|HACK|XXX)\b")


def area_of(rel):
    parts = rel.split(os.sep)
    if parts[0] == "vendor": return "vendor/" + (parts[1] if len(parts) > 1 else "")
    if parts[0] == "modules" and len(parts) > 1: return "modules/" + parts[1]
    if parts[0] == "lib" and len(parts) > 1: return "lib/" + parts[1]
    return parts[0]


def code_lines(path):
    """(code lines, marker count): skips blank lines and comment-only lines (//, #, /* ... */ blocks, ''' docstrings are counted)."""
    n = markers = 0
    in_block = False
    py = path.endswith(".py")
    with open(path, errors="replace") as f:
        for raw in f:
            line = raw.strip()
            markers += len(MARKER.findall(raw))
            if not line: continue
            if in_block:
                if "*/" in line:
                    in_block = False
                    if line.split("*/", 1)[1].strip(): n += 1
                continue
            if py:
                if line.startswith("#"): continue
            else:
                if line.startswith("//"): continue
                if line.startswith("/*"):
                    if "*/" not in line: in_block = True
                    elif not line.split("*/", 1)[1].strip(): continue
                    else: n += 1
                    continue
            n += 1
    return n, markers


def main():
    args = sys.argv[1:]
    json_out = args[args.index("--json") + 1] if "--json" in args else None
    build_log = args[args.index("--build-log") + 1] if "--build-log" in args else None
    areas, files = {}, []
    markers = 0
    for d, dirs, fs in os.walk(ROOT):
        dirs[:] = [x for x in dirs if x not in SKIP_DIRS]
        for f in fs:
            if not f.endswith(CODE): continue
            path = os.path.join(d, f)
            rel = os.path.relpath(path, ROOT)
            n, m = code_lines(path)
            a = area_of(rel)
            areas.setdefault(a, [0, 0])
            areas[a][0] += n
            areas[a][1] += 1
            if not a.startswith("vendor"):
                files.append((n, rel))
                markers += m
    ours = {a: v for a, v in areas.items() if not a.startswith("vendor")}
    vendor = {a: v for a, v in areas.items() if a.startswith("vendor")}
    total = sum(v[0] for v in ours.values())
    lines = [f"health loc total: {total} code lines in {sum(v[1] for v in ours.values())} files (ours; vendor {sum(v[0] for v in vendor.values())} lines separately)"]
    for a, (n, k) in sorted(ours.items(), key=lambda x: -x[1][0]):
        lines.append(f"health loc {a}: {n} lines in {k} files")
    for a, (n, k) in sorted(vendor.items(), key=lambda x: -x[1][0]):
        lines.append(f"health vendor {a}: {n} lines in {k} files")
    files.sort(reverse=True)
    for n, rel in files[:10]:
        lines.append(f"health largest {rel}: {n} lines")
    big = [rel for n, rel in files if n > 2000]
    lines.append(f"health files over 2000 lines: {len(big)}" + (f" ({', '.join(big[:8])})" if big else ""))
    lines.append(f"health markers TODO/FIXME/HACK: {markers}")
    warnings = None
    if build_log and os.path.exists(build_log):
        text = open(build_log, errors="replace").read()
        warnings = len(set(re.findall(r"^(\S+:\d+:\d+: warning: .*)$", text, re.M)))
        lines.append(f"health compiler warnings: {warnings} distinct")
    lint = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "dev", "lint.py")], capture_output=True, text=True)
    m = re.search(r"lint: (\d+) problem", lint.stdout + lint.stderr)
    lint_problems = int(m.group(1)) if m else -1
    lines.append(f"health lint problems: {lint_problems}")
    for l in lines: print(l)
    if lint_problems > 0:
        print(lint.stdout[-3000:])
    if json_out:
        json.dump({"total": total, "areas": {a: v[0] for a, v in ours.items()}, "vendor": {a: v[0] for a, v in vendor.items()},
                   "largest": files[:10], "over2000": big, "markers": markers, "warnings": warnings, "lint": lint_problems},
                  open(json_out, "w"), indent=1)
    return 1 if lint_problems != 0 else 0


if __name__ == "__main__":
    sys.exit(main())
