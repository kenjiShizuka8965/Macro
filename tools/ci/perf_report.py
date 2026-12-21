#!/usr/bin/env python3
"""Perf history report: every benchmark number the CI machines have published, as one page.

Reads the history of results/<machine>/latest.json on the ci-results branch (one git commit per run),
pulls every "label: number unit" metric out of the perf/usage/test jobs, and writes a self-contained
HTML page: per machine, a table of metrics with first / best / latest values, the change since the
first run and since the previous one, and a sparkline of the whole history (hover a point for the
commit). Regressions against the median of the previous five runs are flagged.

    python3 tools/ci/perf_report.py [--ref origin/ci-results] [--out perf.html] [--md perf.md]
"""
import argparse
import html
import json
import re
import statistics
import subprocess
import sys

LOWER_BETTER = {"ms", "s", "us", "ns", "W", "J", "mJ", "MB", "GB", "KB", "%cpu"}
HIGHER_BETTER = {"fps", "Gops/s", "GB/s", "MB/s", "GFLOPS", "TFLOPS", "Mrays/s", "/s", "ops/s", "x"}
UNITS = sorted(LOWER_BETTER | HIGHER_BETTER, key=len, reverse=True)
NUM_UNIT = re.compile(r"(-?\d+(?:\.\d+)?(?:e[-+]?\d+)?)\s*(" + "|".join(re.escape(u) for u in UNITS) + r")(?![\w/])")
FIELD = re.compile(r"^\s*([A-Za-z][\w .+/-]*?)\s+(-?\d+(?:\.\d+)?)\s*(" + "|".join(re.escape(u) for u in UNITS) + r")\b")
PERF_GROUPS = {"perf", "usage", "correctness"}
SKIP_WORDS = ("checksum", "exit ", "error", "max ")


def git(*args, inp=None):
    return subprocess.run(["git", *args], input=inp, capture_output=True, check=True).stdout


def history(ref, machine):
    """Each run's JSON for one machine, oldest first (one commit per publish)."""
    path = f"results/{machine}/latest.json"
    revs = git("log", "--reverse", "--format=%H", ref, "--", path).decode().split()
    if not revs:
        return []
    batch = git("cat-file", "--batch", inp="".join(f"{r}:{path}\n" for r in revs).encode())
    out, i = [], 0
    while i < len(batch):
        nl = batch.index(b"\n", i)
        header = batch[i:nl].split()
        if len(header) < 3 or header[1] != b"blob":
            i = nl + 1
            continue
        size = int(header[2])
        body = batch[nl + 1: nl + 1 + size]
        i = nl + 2 + size
        try:
            out.append(json.loads(body))
        except ValueError:
            pass
    return out


def metrics(run):
    """{(job, label): (value, unit)} for one run."""
    found = {}
    for job, j in run.get("jobs", {}).items():
        if j.get("group") not in PERF_GROUPS or j.get("exit", 0) != 0:
            continue
        for line in j.get("metrics", []):
            if ":" not in line:
                continue
            label, rest = line.split(":", 1)
            label = " ".join(label.split())
            if job == "usage" and "|" not in label:  # "p50 0.12 ms, p99 0.41 ms, peak RAM 120 MB": one metric per field
                for part in rest.split(","):
                    m = FIELD.match(part)
                    if m and not any(w in m.group(1) for w in SKIP_WORDS):
                        found[(job, f"{label} {m.group(1).strip()}")] = (float(m.group(2)), m.group(3))
                continue
            if job == "usage":
                continue  # per-system breakdowns: too many and too noisy for a trend page
            m = NUM_UNIT.search(rest.split("(")[0])
            if m:
                found[(job, label)] = (float(m.group(1)), m.group(2))
    return found


def better(unit):
    return -1 if unit in LOWER_BETTER else 1


def pct(a, b):
    return (b - a) / abs(a) * 100 if a else 0.0


def sparkline(points, unit, w=220, h=36, keep=60):
    if len(points) > keep:  # the page stays small: the last `keep` runs
        points = points[-keep:]
    vals = [v for _, v in points]
    lo, hi = min(vals), max(vals)
    span = hi - lo or abs(hi) or 1
    n = len(points)

    def xy(i, v):
        x = 4 + (w - 8) * (i / (n - 1) if n > 1 else 0.5)
        y = h - 4 - (h - 8) * ((v - lo) / span)
        return x, y

    coords = [xy(i, v) for i, (_, v) in enumerate(points)]
    path = " ".join(f"{'M' if i == 0 else 'L'}{x:.1f},{y:.1f}" for i, (x, y) in enumerate(coords))
    dots = "".join(
        f'<circle cx="{x:.1f}" cy="{y:.1f}" r="5" class="hit"><title>{html.escape(meta)}: {v:g} {unit}</title></circle>'
        for (x, y), (meta, v) in zip(coords, points))
    last = coords[-1]
    return (f'<svg width="{w}" height="{h}" viewBox="0 0 {w} {h}" role="img" aria-label="history of {n} runs">'
            f'<path d="{path}" class="line"/><circle cx="{last[0]:.1f}" cy="{last[1]:.1f}" r="3" class="end"/>{dots}</svg>')


def analyse(runs):
    series = {}
    for run in runs:
        meta = f"{run.get('finished', '')[:16].replace('T', ' ')} {run.get('commit', '')[:8]} {run.get('subject', '')[:50]}"
        for key, (v, unit) in metrics(run).items():
            series.setdefault(key, {"unit": unit, "points": []})
            if series[key]["unit"] == unit:
                series[key]["points"].append((meta, v))
    rows = []
    for (job, label), s in sorted(series.items()):
        pts, unit = s["points"], s["unit"]
        if not pts:
            continue
        vals = [v for _, v in pts]
        sign = better(unit)
        best = max(vals) if sign > 0 else min(vals)
        first, last = vals[0], vals[-1]
        prev = vals[-2] if len(vals) > 1 else last
        base = statistics.median(vals[-6:-1]) if len(vals) > 2 else prev
        change = pct(base, last) * sign  # positive = better
        rows.append(dict(job=job, label=label, unit=unit, pts=pts, first=first, best=best, last=last,
                         since_first=pct(first, last) * sign, since_prev=pct(prev, last) * sign,
                         status="regressed" if change < -5 else "improved" if change > 5 else ""))
    return rows


def fmt_pct(p):
    return f"{p:+.1f}%" if abs(p) >= 0.05 else "0%"


CSS = """
:root{--bg:#fff;--ink:#191919;--ink2:#666;--grid:#e6e6e6;--s1:#257de0;--good:#008a17;--bad:#c62828}
@media (prefers-color-scheme:dark){:root{--bg:#191919;--ink:#efefef;--ink2:#9c9c9c;--grid:#333;--s1:#338ced;--good:#0aac23;--bad:#eb6263}}
body{background:var(--bg);color:var(--ink);font:14px/1.45 system-ui,sans-serif;margin:2rem auto;max-width:1100px;padding:0 1rem}
h1{font-size:1.6rem;margin:0 0 .25rem}h2{margin-top:2.5rem;font-size:1.2rem}p.sub{color:var(--ink2);margin:0 0 1.5rem}
.tiles{display:flex;gap:1rem;flex-wrap:wrap;margin:1rem 0}.tile{border:1px solid var(--grid);border-radius:8px;padding:.6rem 1rem;min-width:9rem}
.tile b{display:block;font-size:1.5rem}.tile span{color:var(--ink2);font-size:.85rem}
table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}th,td{padding:.3rem .5rem;border-bottom:1px solid var(--grid);text-align:right;vertical-align:middle}
th{color:var(--ink2);font-weight:600}td.l,th.l{text-align:left}td.job{color:var(--ink2)}
.line{fill:none;stroke:var(--s1);stroke-width:2;stroke-linejoin:round}.end{fill:var(--s1)}.hit{fill:transparent}.hit:hover{fill:var(--s1);opacity:.35}
.improved{color:var(--good)}.regressed{color:var(--bad)}.tag{font-size:.8rem;font-weight:600}
input{font:inherit;padding:.3rem .5rem;margin:.5rem 0;width:20rem;max-width:100%}
"""


def render(machines, ref):
    out = ['<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">',
           f"<title>Macro engine performance history</title>"
           '<meta name="claude:search" content="A performance history report for a game engine: every benchmark the CI machines run, per machine, '
           'with first, best and latest values, signed changes and a sparkline per metric. A filterable table, like a benchmark dashboard or regression tracker.">'
           f"<style>{CSS}</style></head><body>",
           "<h1>Macro engine performance history</h1>",
           f'<p class="sub">Every benchmark the CI machines publish, from the history of <code>{html.escape(ref)}</code>. '
           "Changes are signed so that <span class=improved>positive is better</span> (faster, less power, more throughput). "
           "A metric is flagged when the latest run differs by more than 5% from the median of the five runs before it. "
           "Hover a sparkline point for its run.</p>",
           '<input id="q" placeholder="Filter metrics, e.g. raster, fps, W" oninput="f(this.value)">']
    md = ["# Perf summary", ""]
    for name, host, runs, rows in machines:
        if not rows:
            continue
        reg = [r for r in rows if r["status"] == "regressed"]
        imp = [r for r in rows if r["status"] == "improved"]
        out.append(f"<h2>{html.escape(name)}</h2><p class=sub>{html.escape(host)} · {len(runs)} runs · "
                   f"{html.escape(runs[0].get('finished', '')[:10])} to {html.escape(runs[-1].get('finished', '')[:10])}</p>")
        out.append('<div class="tiles">'
                   f'<div class="tile"><b>{len(rows)}</b><span>metrics tracked</span></div>'
                   f'<div class="tile"><b class="improved">{len(imp)}</b><span>improved in the latest run</span></div>'
                   f'<div class="tile"><b class="regressed">{len(reg)}</b><span>regressed in the latest run</span></div>'
                   f'<div class="tile"><b>{statistics.median([r["since_first"] for r in rows]):+.1f}%</b><span>median change since first run</span></div></div>')
        out.append("<table><thead><tr><th class=l>Job</th><th class=l>Metric</th><th>First</th><th>Best</th><th>Latest</th>"
                   "<th>Since first</th><th>Since previous</th><th class=l>History</th><th class=l></th></tr></thead><tbody>")
        for r in rows:
            cls = lambda p: "improved" if p > 5 else "regressed" if p < -5 else ""
            out.append(f'<tr><td class="l job">{html.escape(r["job"])}</td><td class=l>{html.escape(r["label"])}</td>'
                       f'<td>{r["first"]:g}</td><td>{r["best"]:g}</td><td><b>{r["last"]:g}</b> {html.escape(r["unit"])}</td>'
                       f'<td class="{cls(r["since_first"])}">{fmt_pct(r["since_first"])}</td>'
                       f'<td class="{cls(r["since_prev"])}">{fmt_pct(r["since_prev"])}</td>'
                       f'<td class=l>{sparkline(r["pts"], r["unit"])}</td><td class="l tag {r["status"]}">{r["status"]}</td></tr>')
        out.append("</tbody></table>")
        md.append(f"## {name}: {len(rows)} metrics, {len(runs)} runs, {len(imp)} improved, {len(reg)} regressed")
        for r in reg + imp:
            md.append(f"- {r['status']}: {r['job']} / {r['label']}: {r['last']:g} {r['unit']} ({fmt_pct(r['since_prev'])} vs previous, {fmt_pct(r['since_first'])} since first)")
        md.append("")
    out.append("<script>function f(q){q=q.toLowerCase();for(const tr of document.querySelectorAll('tbody tr'))"
               "tr.style.display=tr.textContent.toLowerCase().includes(q)?'':'none'}</script></body></html>")
    return "\n".join(out), "\n".join(md)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--ref", default="origin/ci-results")
    ap.add_argument("--out", default="perf.html")
    ap.add_argument("--md", default="")
    ap.add_argument("--machines", default="", help="comma list; default: every results/<machine>")
    a = ap.parse_args()
    names = a.machines.split(",") if a.machines else sorted(
        {p.split("/")[1] for p in git("ls-tree", "-r", "--name-only", a.ref, "results").decode().split() if p.endswith("/latest.json")})
    machines = []
    for name in names:
        runs = history(a.ref, name)
        if not runs:
            continue
        h = runs[-1].get("host", {})
        host = " · ".join(x for x in [h.get("cpu", ""), (h.get("gpus") or [""])[0]] if x)
        machines.append((name, host, runs, analyse(runs)))
    page, md = render(machines, a.ref)
    with open(a.out, "w", encoding="utf-8") as fh:
        fh.write(page)
    if a.md:
        with open(a.md, "w", encoding="utf-8") as fh:
            fh.write(md + "\n")
    print(f"perf report: {sum(len(m[3]) for m in machines)} metrics over {len(machines)} machines -> {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
