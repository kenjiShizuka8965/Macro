#!/usr/bin/env python3
"""Reads the CI results (tools/ci/ci_runner.py) from the `ci-results` branch: the latest run per machine, its
failures, and the numbers that changed since that machine's previous run.

    python3 tools/ci/ci_report.py                 # every machine, latest run
    python3 tools/ci/ci_report.py --machine m5-air --all-metrics
    python3 tools/ci/ci_report.py --commit 1a2b3c4d5e6f   # that commit on every machine

Runs inside any clone of the repo (fetches origin/ci-results; your checkout is not changed).
"""
import argparse
import json
import re
import subprocess
import sys

BRANCH = "origin/ci-results"
NUMBER = re.compile(r"-?\d+(?:\.\d+)?(?:e[-+]?\d+)?", re.I)


def git(*args):
    p = subprocess.run(["git", *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.stdout.decode("utf-8", "replace") if p.returncode == 0 else None


def load(path):
    text = git("show", f"{BRANCH}:{path}")
    return json.loads(text) if text else None


def shape(line):
    """A metric line with its numbers blanked: lines with the same shape are the same measurement."""
    return NUMBER.sub("#", line)


# Lines that vary for reasons that are not results (driver bookkeeping, run durations).
IGNORE = re.compile(r"GPU timestamps: on|frame skipped: '(leak|bad|fixed)'")


def changes(old, new, tolerance):
    """Lines whose numbers moved by more than `tolerance` (relative). Lines are matched by shape (numbers blanked); lines
    of the same shape pair up in order (fft 4 with fft 4, not with fft 1024)."""
    queue = {}
    for l in old:
        queue.setdefault(shape(l), []).append(l)
    out = []
    for l in new:
        if IGNORE.search(l):
            continue
        same = queue.get(shape(l))
        o = same.pop(0) if same else None
        if o is None or o == l:
            continue
        # durations of the run itself ("in 1.4 s") are not results
        a = [float(x) for x in NUMBER.findall(re.sub(r" in \d+(\.\d+)? s", "", o))]
        b = [float(x) for x in NUMBER.findall(re.sub(r" in \d+(\.\d+)? s", "", l))]
        if any(abs(y - x) > tolerance * max(abs(x), abs(y), 1e-9) for x, y in zip(a, b)):
            out.append((o, l))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--machine")
    ap.add_argument("--commit", help="a commit (12+ hex digits) instead of the latest")
    ap.add_argument("--all-metrics", action="store_true", help="print every metric line, not only changes")
    ap.add_argument("--tolerance", type=float, default=0.10, help="relative change reported (default 10%%)")
    ap.add_argument("--no-fetch", action="store_true")
    args = ap.parse_args()
    if not args.no_fetch:
        git("fetch", "-q", "origin", "ci-results")
    files = (git("ls-tree", "-r", "--name-only", BRANCH, "results/") or "").split()
    if not files:
        sys.exit("no results yet (is a runner going? branch ci-results)")
    machines = sorted({f.split("/")[1] for f in files if f.count("/") == 2})
    for m in machines:
        if args.machine and m != args.machine:
            continue
        runs = [f for f in files if f.startswith(f"results/{m}/") and not f.endswith("latest.json")]
        if args.commit:
            pick = [f for f in runs if f.split("/")[-1].startswith(args.commit[:12])]
            if not pick:
                continue
            cur = load(pick[0])
        else:
            cur = load(f"results/{m}/latest.json")
        if not cur:
            continue
        # the previous run of this machine (by finish time)
        others = [load(f) for f in runs]
        others = sorted((r for r in others if r and r.get("commit") != cur.get("commit") and r.get("finished", "") < cur.get("finished", "")),
                        key=lambda r: r.get("finished", ""))
        prev = others[-1] if others else None
        host = cur.get("host", {})
        print(f"== {m}: {cur['commit'][:12]} {'OK' if cur.get('ok') else 'FAILED'}  ({cur.get('finished', '?')})  {cur.get('subject', '')}")
        if host:
            print(f"   {host.get('cpu', '?')} | {host.get('ram_gb', '?')} GB | {', '.join(host.get('gpus', []) or ['?'])} | {host.get('os', '?')} | zig {host.get('zig', '?')}")
            if host.get("cpu_flags"):
                print(f"   cpu: {' '.join(host['cpu_flags'])}")
            for l in host.get("vulkan_summary", [])[:6]:
                print(f"   vk: {l}")
            if host.get("vulkan_extensions"):
                vids = [e for e in host["vulkan_extensions"] if "video" in e.lower()]
                print(f"   vk ext ({len(host['vulkan_extensions'])} relevant, {len(host.get('vulkan_extensions_all', []))} in all): video {' '.join(vids) or 'none'}")
                order = [e for e in host.get("vulkan_extensions_all", host["vulkan_extensions"]) if re.search(r"interlock|tile_image|local_read|rasterization_order", e, re.I)]
                print(f"   vk ext, pixel order / tile memory (transparency): {' '.join(order) or 'none'}")
        for name, job in cur.get("jobs", {}).items():
            if "skipped" in job:
                print(f"   {name}: skipped ({job['skipped']})")
                continue
            print(f"   {name}: exit {job['exit']} in {job['seconds']} s" + (" TIMEOUT" if job.get("timed_out") else ""))
            for f in job.get("failures", [])[:20]:
                print(f"      ! {f}")
            if args.all_metrics:
                for l in job.get("metrics", []):
                    print(f"      {l}")
            elif prev and name in prev.get("jobs", {}):
                for o, n in changes(prev["jobs"][name].get("metrics", []), job.get("metrics", []), args.tolerance)[:40]:
                    print(f"      ~ {n}\n        was {o}  ({prev['commit'][:12]})")


if __name__ == "__main__":
    main()
