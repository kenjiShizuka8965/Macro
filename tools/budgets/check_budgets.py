#!/usr/bin/env python3
"""Checks budgets (game://budgets.txt format, see core/Profiler.hpp) against a profiler recording and/or an asset folder.

  check_budgets.py --budgets assets/budgets.txt --profile logs/profile-*.json   # frame/cpu/row budgets
  check_budgets.py --budgets assets/budgets.txt --assets assets                 # "asset .png = 64 MB" lines
  check_budgets.py --assets assets --report 15                                  # size per kind + the largest files

Without --budgets a recording uses the budgets saved inside it. Exit code 1 when any budget is broken, so a build
or CI step can fail on it.
"""
import argparse, json, os, sys

UNITS = {"b": 1, "kb": 1024, "mb": 1024 ** 2, "gb": 1024 ** 3}


def parse(text):
    runtime, assets = [], []
    for n, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        if "=" not in line:
            sys.exit(f"budgets line {n}: expected 'name = number'")
        name, value = (part.strip() for part in line.rsplit("=", 1))
        words = value.split()
        limit = float(words[0])
        if name.startswith("asset "):
            unit = words[1].lower() if len(words) > 1 else "mb"
            assets.append((name[6:].strip().lower(), limit * UNITS[unit], value))
        else:
            peak = name.startswith("peak ")
            runtime.append((name[5:].strip() if peak else name, limit, peak))
    return runtime, assets


def check_profile(path, budgets):
    rec = json.load(open(path))
    if budgets is None:
        budgets = [(b[0], b[1], bool(b[2])) for b in rec.get("budgets", [])]
    frames, names = rec["frames"], rec["names"]
    if not frames:
        print(f"{path}: no frames"); return 0
    sums, peaks, counts = {}, {}, {}
    for _, ms, cpu, samples in frames:
        for name, kind, value in samples:
            key = names[name]
            sums[key] = sums.get(key, 0) + value
            peaks[key] = max(peaks.get(key, 0), value)
            counts[key] = counts.get(key, 0) + 1
    kinds = {names[s[0]]: s[1] for f in frames for s in f[3]}
    n = len(frames)
    broken = 0
    for name, limit, peak in budgets:
        if name == "frame":
            value = max(f[1] for f in frames) if peak else sum(f[1] for f in frames) / n
        elif name == "cpu":
            value = max(f[2] for f in frames) if peak else sum(f[2] for f in frames) / n
        elif name in sums:
            # Times average over all frames; values (kind 3) over the frames that have them (as the engine does).
            value = peaks[name] if peak else sums[name] / (counts[name] if kinds[name] == 3 else n)
        else:
            print(f"  ?    {('peak ' if peak else '') + name}: not in the recording"); continue
        ok = value <= limit
        broken += not ok
        print(f"  {'ok  ' if ok else 'OVER'} {('peak ' if peak else '') + name}: {value:.3f} / {limit:g}")
    return broken


def walk(folder):
    for root, _, files in os.walk(folder):
        for f in files:
            p = os.path.join(root, f)
            yield p, os.path.splitext(f)[1].lower() or "(none)", os.path.getsize(p)


def check_assets(folder, budgets, report):
    per_kind, files = {}, []
    for path, ext, size in walk(folder):
        per_kind[ext] = per_kind.get(ext, 0) + size
        files.append((size, os.path.relpath(path, folder)))
    total = sum(per_kind.values())
    broken = 0
    for kind, limit, text in budgets:
        value = total if kind in ("total", "*") else per_kind.get(kind if kind.startswith(".") else "." + kind, 0)
        ok = value <= limit
        broken += not ok
        print(f"  {'ok  ' if ok else 'OVER'} asset {kind}: {value / 1024 ** 2:.2f} MB / {text}")
    if report:
        print(f"  assets: {total / 1024 ** 2:.2f} MB in {len(files)} files")
        for ext, size in sorted(per_kind.items(), key=lambda kv: -kv[1]):
            print(f"    {ext:10} {size / 1024 ** 2:8.2f} MB")
        print(f"  largest {report}:")
        for size, rel in sorted(files, reverse=True)[:report]:
            print(f"    {size / 1024:10.1f} KB  {rel}")
    return broken


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--budgets")
    ap.add_argument("--profile", nargs="*", default=[])
    ap.add_argument("--assets")
    ap.add_argument("--report", type=int, default=0, help="print sizes per kind and the N largest asset files")
    a = ap.parse_args()
    runtime, assets = parse(open(a.budgets).read()) if a.budgets else (None, [])
    broken = 0
    for path in a.profile:
        print(path)
        broken += check_profile(path, runtime)
    if a.assets:
        print(a.assets)
        broken += check_assets(a.assets, assets, a.report)
    print(f"{broken} budget(s) broken" if broken else "all budgets met")
    sys.exit(1 if broken else 0)


if __name__ == "__main__":
    main()
