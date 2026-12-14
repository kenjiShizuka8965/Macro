#!/usr/bin/env python3
"""Compares two profiler recordings (Ctrl+Shift+L / --profile) row by row: a regression check between builds.

  compare.py before.json after.json [--threshold 5]

Prints frame / main-thread / per-row averages for both, the change, and flags rows that got worse by more than
--threshold percent (and 0.05 ms, so tiny rows don't flap). Exit code 1 when anything regressed.
"""
import argparse, json, sys


def summary(path):
    rec = json.load(open(path))
    frames, names = rec["frames"], rec["names"]
    n = max(len(frames), 1)
    rows = {"frame (ms)": (sum(f[1] for f in frames) / n, 0), "main thread (ms)": (sum(f[2] for f in frames) / n, 0)}
    sums, counts, kinds = {}, {}, {}
    for f in frames:
        for name, kind, value in f[3]:
            key = names[name]
            sums[key] = sums.get(key, 0) + value
            counts[key] = counts.get(key, 0) + 1
            kinds[key] = kind
    for key, total in sums.items():
        rows[key] = (total / (counts[key] if kinds[key] == 3 else n), kinds[key])
    return rec.get("info", {}), rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("before")
    ap.add_argument("after")
    ap.add_argument("--threshold", type=float, default=5.0, help="percent")
    a = ap.parse_args()
    (info_a, rows_a), (info_b, rows_b) = summary(a.before), summary(a.after)
    for key in sorted(set(info_a) | set(info_b)):
        if info_a.get(key) != info_b.get(key):
            print(f"note: {key} differs: '{info_a.get(key, '-')}' -> '{info_b.get(key, '-')}'")
    regressions = 0
    print(f"{'':4} {'before':>10} {'after':>10} {'change':>8}  row")
    order = sorted(set(rows_a) | set(rows_b), key=lambda k: -max(rows_a.get(k, (0, 0))[0], rows_b.get(k, (0, 0))[0]))
    for key in order:
        va, vb = rows_a.get(key, (None, 0))[0], rows_b.get(key, (None, 0))[0]
        if va is None or vb is None:
            print(f"{'new' if va is None else 'gone':4} {va if va is not None else '-':>10} {vb if vb is not None else '-':>10} {'':>8}  {key}")
            continue
        pct = (vb - va) / va * 100 if va else 0.0
        kind = rows_b.get(key, (0, 0))[1]
        worse = kind != 3 and pct > a.threshold and vb - va > 0.05  # values (counts, MB) are listed, not judged
        regressions += worse
        print(f"{'WORSE' if worse else '':5}{va:10.3f} {vb:10.3f} {pct:+7.1f}%  {key}")
    print(f"{regressions} regression(s)" if regressions else "no regressions")
    sys.exit(1 if regressions else 0)


if __name__ == "__main__":
    main()
