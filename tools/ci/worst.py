#!/usr/bin/env python3
"""Priority queue of the worst numbers across every CI machine: what to optimise (or fix) next.

Reads results/<machine>/latest.json (and the previous runs, for regressions) from the ci-results branch and scores
every op_bench result (the "ops" job) and every failing job. Higher score = look at it sooner. Reasons:

  failing     a job that failed (score 100 + jobs first)
  regression  the op got slower than the median of the machine's previous runs (beyond the run's own spread)
  peak        share of the device's published peak (op_bench knows a few devices): 1 - share
  roofline    share of what this machine itself reaches: GB/s ops against its mem.copy, GFLOPS ops against alu.fma
  across      the same op on other machines, normalised by each machine's alu.fma / mem.copy (who is far behind?)
  energy      joules per op, against the most efficient machine for the same op (where energy is measured)

Software-backend results count half (it is the fallback), and so do machines whose latest run is not of the newest
commit (marked stale).

    python3 tools/ci/worst.py                 # top 30, all machines
    python3 tools/ci/worst.py --top 60 --machine xtx-linux --backend gpu
    python3 tools/ci/worst.py --md worst.md   # also as a markdown table
"""
import argparse
import json
import statistics
import subprocess
import sys

REF = "origin/ci-results"


def git(*args, check=True):
    p = subprocess.run(["git", *args], capture_output=True, text=True)
    if check and p.returncode != 0:
        raise RuntimeError(p.stderr.strip())
    return p.stdout


def machines(ref):
    out = git("ls-tree", "--name-only", f"{ref}:results", check=False)
    return [m for m in out.split() if m]


def history(ref, machine, runs):
    """latest.json now and in the previous `runs` commits that changed it (newest first)."""
    path = f"results/{machine}/latest.json"
    shas = git("log", f"-n{runs + 1}", "--format=%H", ref, "--", path, check=False).split()
    out = []
    for sha in shas:
        try:
            out.append(json.loads(git("show", f"{sha}:{path}")))
        except (RuntimeError, ValueError):
            pass
    return out


def ops_of(result):
    return (result.get("jobs", {}).get("ops") or {}).get("runs", {}) or {}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ref", default=REF)
    ap.add_argument("--top", type=int, default=30)
    ap.add_argument("--machine", help="only this machine")
    ap.add_argument("--backend", choices=["gpu", "software"], help="only this backend")
    ap.add_argument("--history", type=int, default=5, help="previous runs for the regression median")
    ap.add_argument("--md", help="also write a markdown table here")
    ap.add_argument("--no-fetch", action="store_true")
    ap.add_argument("--ignore", action="append", help="leave this machine out (e.g. its latest run is known to be muddied)")
    args = ap.parse_args()
    if not args.no_fetch:
        git("fetch", "-q", "origin", "ci-results", check=False)

    items = []  # (score, machine, what, reason)
    latest, prev = {}, {}
    for m in machines(args.ref):
        if args.machine and m != args.machine:
            continue
        h = history(args.ref, m, args.history)
        if not h:
            continue
        latest[m], prev[m] = h[0], h[1:]
        for name, job in h[0].get("jobs", {}).items():
            if job.get("exit"):
                first = (job.get("failures") or ["(no failure line)"])[0]
                items.append((100.0 + (10 if name in ("build", "test") else 0), m, f"job {name}", f"failing: {first[:120]}"))

    # per machine + backend: the reference throughputs (what the machine reaches at all)
    def ref_of(m, backend, op):
        r = ops_of(latest[m]).get(f"{op}-{backend}")
        return r.get("throughput") if r else None

    # cross-machine normalised efficiency: throughput / (machine reference), compared with the best machine
    norm = {}  # (op, backend) -> {machine: normalised}
    for m, res in latest.items():
        for key, r in ops_of(res).items():
            op, backend = key.rsplit("-", 1)
            if args.backend and backend != args.backend:
                continue
            unit = r.get("unit", "")
            ref = ref_of(m, backend, "mem.copy" if unit in ("GB/s", "Gops/s") else "alu.fma")
            if unit and r.get("throughput") and ref:
                norm.setdefault((op, backend), {})[m] = r["throughput"] / ref
            elif not unit and r.get("median_ms") and ref_of(m, backend, "alu.fma"):  # time-only ops: lower time x FLOPS is better
                norm.setdefault((op, backend), {})[m] = 1.0 / (r["median_ms"] * ref_of(m, backend, "alu.fma"))

    for m, res in latest.items():
        for key, r in ops_of(res).items():
            op, backend = key.rsplit("-", 1)
            if args.backend and backend != args.backend:
                continue
            unit, thr = r.get("unit", ""), r.get("throughput") or 0.0
            what = f"{op} ({backend})"
            detail = f"{r.get('median_ms', 0):.3f} ms" + (f", {thr:.1f} {unit}" if thr else "")
            # regression against the median of earlier runs on the same device and the same work
            old = [ops_of(p).get(key) for p in prev[m]]
            old = [o["median_ms"] for o in old if o and o.get("median_ms") and o.get("device") == r.get("device") and o.get("what", r.get("what")) == r.get("what")]
            if len(old) >= 1:
                base = statistics.median(old)
                change = r["median_ms"] / base - 1.0
                if change > 0.1 and r["median_ms"] - base > 4 * max(r.get("mad_ms", 0.0), 0.002):
                    items.append((50.0 * min(change, 2.0), m, what, f"regression: {base:.3f} -> {r['median_ms']:.3f} ms ({change * 100:+.0f}%)"))
            share = r.get("peak_share") or 0.0
            if share > 0:
                items.append((40.0 * (1.0 - min(share, 1.0)), m, what, f"peak: {share * 100:.0f}% of the device's published peak ({detail})"))
            # roofline against this machine's own copy / ALU result
            if unit in ("GB/s",) and op != "mem.copy":
                ref = ref_of(m, backend, "mem.copy")
                if ref and thr:
                    f = thr / ref
                    if f < 0.5:
                        items.append((30.0 * (1.0 - f / 0.5), m, what, f"roofline: {f * 100:.0f}% of this machine's mem.copy bandwidth ({detail})"))
            if unit == "GFLOPS" and op != "alu.fma":
                ref = ref_of(m, backend, "alu.fma")
                if ref and thr:
                    f = thr / ref
                    items.append((30.0 * (1.0 - min(f, 1.0)), m, what, f"roofline: {f * 100:.0f}% of this machine's alu.fma ({detail})"))
            # across machines (normalised): far behind the best
            n = norm.get((op, backend), {})
            if m in n and len(n) >= 2:
                best_m = max(n, key=n.get)
                f = n[m] / n[best_m]
                if f < 0.5 and best_m != m:
                    items.append((25.0 * (1.0 - f / 0.5), m, what, f"across: {f * 100:.0f}% of {best_m}'s efficiency, scaled by each machine's ALU / bandwidth ({detail})"))
            # energy per op against the most efficient machine
            if r.get("j_per_op"):
                peers = {mm: ops_of(rr).get(key, {}).get("j_per_op") for mm, rr in latest.items()}
                peers = {mm: v for mm, v in peers.items() if v}
                if len(peers) >= 2:
                    best = min(peers.values())
                    if r["j_per_op"] > 2 * best:
                        items.append((15.0 * min(r["j_per_op"] / best / 10, 1.0), m, what, f"energy: {r['j_per_op'] * 1000:.3f} mJ/op, {r['j_per_op'] / best:.1f}x the best machine"))

    # weights: the software backend is the fallback (half weight); a machine whose latest run is older than the
    # newest commit any machine ran is stale (half weight, marked)
    newest = max((r.get("started", ""), r.get("commit", "")) for r in latest.values())[1] if latest else ""
    def weigh(item):
        score, m, what, reason = item
        if "(software)" in what:
            score *= 0.5
        if latest[m].get("commit") != newest:
            score *= 0.5
            reason += f" [stale: {latest[m].get('commit', '?')[:8]}, {latest[m].get('started', '?')[:10]}]"
        return (score, m, what, reason)
    items = [weigh(i) for i in items]
    # a machine that was busy with other work during its ops run (ci_runner's machine_load): results muddied
    def muddied(item):
        score, m, what, reason = item
        load = latest[m].get("jobs", {}).get("ops", {}).get("machine_load") or {}
        if load.get("busy") and not what.startswith("job "):
            return (score * 0.3, m, what, reason + f" [busy machine: {', '.join(load.get('others', [])) or 'load ' + str(load.get('load1'))}]")
        return item
    items = [muddied(i) for i in items]
    for m in args.ignore or []:
        items = [i for i in items if i[1] != m]
    items.sort(key=lambda t: -t[0])
    rows = items[: args.top]
    w = max([len(f"{m}  {what}") for _, m, what, _ in rows] + [10])
    print(f"{'score':>6}  {'machine  op':<{w}}  reason")
    for score, m, what, reason in rows:
        print(f"{score:6.1f}  {(m + '  ' + what):<{w}}  {reason}")
    if args.md:
        with open(args.md, "w", encoding="utf-8") as f:
            f.write("| score | machine | op / job | reason |\n|---:|---|---|---|\n")
            for score, m, what, reason in rows:
                f.write(f"| {score:.1f} | {m} | {what} | {reason} |\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
