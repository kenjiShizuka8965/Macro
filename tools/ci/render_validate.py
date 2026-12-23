#!/usr/bin/env python3
"""Cross-backend render validation: the same representative scenes, the same exact frame, on every renderer
this machine has - compared image against image (never against stored reference images; the backends are
compared with each other, so no golden images live in the repo).

    python3 tools/ci/render_validate.py --repo . --logs /tmp/logs
        [--scenes gallery,physics,ui,helmet] [--renderers gl,gfx,software] [--frame 90] [--size 640x360]

How one exact frame is made: the engine's --screenshot-at N FILE writes the rendered frame as PNG at the end
of frame N and quits, and a wait-only TAS script (tools/ci/render_fixed.tas) gives every frame exactly one
fixed step, with --seed 1 --hz 120 --portable --no-vsync: same seed, same steps, so the same pose everywhere.

Compared per pair (renderer vs the software image): per-channel mean absolute difference, max difference, the
share of pixels that differ by more than 8/255, and a structural check - mean and standard deviation of 16x16
blocks. Pass/fail comes from the THRESHOLDS table per scene; the first runs calibrate it, the numbers are
reported either way. A side-by-side and an amplified difference image go into the logs for every pair.
"""
import argparse
import os
import shutil
import subprocess
import sys
import time
import zlib
from pathlib import Path

# The representative scenes: {m} is the glTF samples folder (the CI runner's ensure_assets fetches it).
SCENES = {
    "gallery": ["lab3d", "--scene", "gallery", "--parity"], # (--parity: no VAT crowd / GPU particles - gfx only)
    "physics": ["lab3d", "--scene", "physics"],
    "ui": ["ui_demo", "--page", "tests/ui/coverage/interaction.html"],
    "helmet": ["model_viewer", "{m}/DamagedHelmet/glTF-Binary/DamagedHelmet.glb"],
}
# Scenes the software renderer takes 100+ s for at frame 90 (soft shadows, many lights): base = gl there.
SOFTWARE_TOO_SLOW = {"gallery"}
# Pass/fail per scene, against the software image (0..255 per channel). GL and gfx differ in shading details
# (soft-shadow quality, tone-mapping precision), so thresholds are generous; the structural checks catch
# layout-level drift (a missing mesh shifts a block's mean far more than shading noise does).
THRESHOLDS = {
    "gallery": {"mean": 8.0, "over8": 0.20, "block_mean": 12.0, "block_std": 12.0},
    "physics": {"mean": 8.0, "over8": 0.20, "block_mean": 12.0, "block_std": 12.0},
    "ui": {"mean": 4.0, "over8": 0.08, "block_mean": 8.0, "block_std": 8.0},
    "helmet": {"mean": 8.0, "over8": 0.20, "block_mean": 12.0, "block_std": 12.0},
}


def log(msg):
    print(msg, flush=True)


def run(cmd, cwd=None, timeout=None):
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        return p.returncode, p.stdout.decode("utf-8", "replace"), time.time() - t0, False
    except subprocess.TimeoutExpired:
        return -1, "[timeout]\n", time.time() - t0, True


def pick_display():
    """A windowed app needs a display: the session's, else xvfb-run (OpenGL is software there)."""
    if not sys.platform.startswith("linux"):
        return []
    if os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        return []
    if shutil.which("xvfb-run"):
        return ["xvfb-run", "-a", "-s", "-screen 0 1280x720x24 +extension GLX"]
    return None


# ------------------------------------------------------------------------------------------------- PNG codec (stdlib only)

def read_png(path):
    """8-bit RGB / RGBA PNG -> (w, h, channels, bytes). Handles all five row filters; no dependencies."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, w, h, bitd, ctype = 8, b"", 0, 0, 0, 0
    while pos + 8 <= len(data):
        n = int.from_bytes(data[pos:pos + 4], "big")
        typ, chunk = data[pos + 4:pos + 8], data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if typ == b"IHDR":
            w, h, bitd, ctype = int.from_bytes(chunk[0:4], "big"), int.from_bytes(chunk[4:8], "big"), chunk[8], chunk[9]
        elif typ == b"IDAT":
            idat += chunk
        elif typ == b"IEND":
            break
    if bitd != 8 or ctype not in (2, 6):
        raise ValueError(f"unsupported PNG (bit depth {bitd}, colour type {ctype})")
    raw = zlib.decompress(idat)
    ch = 3 if ctype == 2 else 4
    stride = w * ch
    img = bytearray(h * stride)
    prev = bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:  # Sub
            for x in range(ch, stride):
                row[x] = (row[x] + row[x - ch]) & 0xFF
        elif f == 2:  # Up
            for x in range(stride):
                row[x] = (row[x] + prev[x]) & 0xFF
        elif f == 3:  # Average
            for x in range(stride):
                a = row[x - ch] if x >= ch else 0
                row[x] = (row[x] + ((a + prev[x]) >> 1)) & 0xFF
        elif f == 4:  # Paeth
            for x in range(stride):
                a = row[x - ch] if x >= ch else 0
                b = prev[x]
                c = prev[x - ch] if x >= ch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[x] = (row[x] + pr) & 0xFF
        img[y * stride:(y + 1) * stride] = row
        prev = row
    if ch == 3:  # normalise to RGBA
        rgba = bytearray(h * w * 4)
        for i in range(w * h):
            rgba[i * 4:i * 4 + 3] = img[i * 3:i * 3 + 3]
            rgba[i * 4 + 3] = 255
        return w, h, bytes(rgba)
    return w, h, bytes(img)


def write_png(path, w, h, rgba):
    def chunk(typ, payload):
        return len(payload).to_bytes(4, "big") + typ + payload + zlib.crc32(typ + payload).to_bytes(4, "big")
    ihdr = (w).to_bytes(4, "big") + (h).to_bytes(4, "big") + bytes([8, 6, 0, 0, 0])
    raw = b"".join(b"\x00" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


# ------------------------------------------------------------------------------------------------- comparisons

def gray_lut(w, h, px):
    """Per-pixel luma (0..255), for the block checks."""
    return [0.299 * px[i * 4] + 0.587 * px[i * 4 + 1] + 0.114 * px[i * 4 + 2] for i in range(w * h)]


def compare(a, b):
    """a, b: (w, h, rgba bytes). Returns (mean abs diff per channel 0..255, max diff, share of pixels > 8/255)."""
    w, h, pa = a
    _, _, pb = b
    n = w * h
    total = 0
    mx = 0
    over = 0
    for i in range(n * 4):
        d = pa[i] - pb[i]
        if d < 0:
            d = -d
        total += d
        if d > mx:
            mx = d
        if d > 8:
            over += 1
    return total / float(n * 4), mx, over / float(n * 4)


def blocks_stats(w, h, luma, bs=16):
    """Per 16x16 block: (mean, standard deviation) of the luma."""
    out = []
    for y0 in range(0, h, bs):
        for x0 in range(0, w, bs):
            vals = []
            for y in range(y0, min(y0 + bs, h)):
                row = y * w
                for x in range(x0, min(x0 + bs, w)):
                    vals.append(luma[row + x])
            m = sum(vals) / len(vals)
            var = sum((v - m) * (v - m) for v in vals) / len(vals)
            out.append((m, var ** 0.5))
    return out


def structural(a, b):
    """Mean |block mean difference| and mean |block std difference| between two images."""
    w, h, pa = a
    _, _, pb = b
    la, lb = gray_lut(w, h, pa), gray_lut(w, h, pb)
    ba, bb = blocks_stats(w, h, la), blocks_stats(w, h, lb)
    dm = sum(abs(x[0] - y[0]) for x, y in zip(ba, bb)) / len(ba)
    ds = sum(abs(x[1] - y[1]) for x, y in zip(ba, bb)) / len(ba)
    return dm, ds


def side_by_side(a, b, path):
    """Left: the base (software) image, middle: the renderer's, right: the difference amplified 8x (sat white)."""
    w, h, pa = a
    _, _, pb = b
    out = bytearray(w * h * 4)
    for i in range(w * h):
        for c in range(3):
            d = abs(pa[i * 4 + c] - pb[i * 4 + c]) * 8
            out[i * 4 + c] = 255 if d > 255 else int(d)
        out[i * 4 + 3] = 255
    canvas = bytearray(w * 3 * h * 4)
    for y in range(h):
        row = y * w * 4
        canvas[y * w * 12: y * w * 12 + w * 4] = pa[row:row + w * 4]
        canvas[y * w * 12 + w * 4: y * w * 12 + w * 8] = pb[row:row + w * 4]
        canvas[y * w * 12 + w * 8: y * w * 12 + w * 12] = out[row:row + w * 4]
    write_png(path, w * 3, h, bytes(canvas))


# ------------------------------------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", default=".", help="the engine checkout (zig-out/bin must be built)")
    ap.add_argument("--logs", required=True, help="folder for the PNGs, comparison images and metrics")
    ap.add_argument("--scenes", default=",".join(SCENES))
    ap.add_argument("--renderers", default="gl,gfx,software")
    ap.add_argument("--frame", type=int, default=90, help="the frame --screenshot-at saves (1-based)")
    ap.add_argument("--size", default="640x360")
    ap.add_argument("--models", default=str(Path.home() / ".macro-ci" / "assets" / "Models"))
    ap.add_argument("--timeout", type=int, default=240, help="per run")
    args = ap.parse_args()
    repo = Path(args.repo)
    logs = Path(args.logs)
    logs.mkdir(parents=True, exist_ok=True)
    exe = ".exe" if os.name == "nt" else ""
    bin = repo / "zig-out" / "bin"
    renderers = [r.strip() for r in args.renderers.split(",") if r.strip()]
    scenes = [s.strip() for s in args.scenes.split(",") if s.strip() and s.strip() in SCENES]
    prefix = pick_display()
    if prefix is None:
        log("render-validate: no display (DISPLAY empty, no xvfb-run): the scenes need a window")
        return 1
    log(f"render-validate: scenes {', '.join(scenes)}; renderers {', '.join(renderers)}; frame {args.frame}; size {args.size}")
    worst = 0
    for scene in scenes:
        argv = SCENES[scene]
        if any("{m}" in a for a in argv):
            if not Path(args.models).exists():
                log(f"scene {scene}: skipped (no glTF samples at {args.models})")
                continue
            argv = [a.replace("{m}", args.models) for a in argv]
        app = bin / (argv[0] + exe)
        if not app.exists():
            log(f"scene {scene}: skipped ({app} is not built)")
            continue
        images = {}
        for r in renderers:
            if r == "software" and scene in SOFTWARE_TOO_SLOW:
                log(f"scene {scene} renderer software: skipped (over a second a frame; gfx is compared with gl instead)")
                continue
            png = logs / f"{scene}-{r}.png"
            png.unlink(missing_ok=True)
            cmd = [str(app), *argv[1:], "--renderer", r, "--seed", "1", "--hz", "120", "--no-vsync", "--size", args.size,
                   "--portable", "--frames", str(args.frame + 40), "--tas", str(repo / "tools" / "ci" / "render_fixed.tas"),
                   "--screenshot-at", str(args.frame), str(png)]
            code, out, secs, timed_out = run(prefix + cmd, cwd=repo, timeout=args.timeout)
            errors = [l.strip() for l in out.splitlines() if "[ERROR]" in l][:3]
            if not png.exists(): # (why: the run's warnings and its last lines)
                errors += [l.strip() for l in out.splitlines() if ("[WARN]" in l and "Audio" not in l and "still waiting" not in l) or "Capture:" in l or "skipped" in l or "[gfx]" in l][:12]
                errors += ["last line: " + l.strip() for l in out.splitlines()[-2:]]
            fell_back = "using the software backend" in out or "falling back to gl" in out.lower() or "fallback to OpenGL" in out
            took = png.exists() and png.stat().st_size > 0
            note = ""
            if took:
                try:
                    images[r] = read_png(png)
                except ValueError as e:
                    note = f", png unreadable ({e})"
            elif code == 0:
                note = ", exited 0 but saved no PNG"
            log(f"scene {scene} renderer {r}: exit {code}{' TIMEOUT' if timed_out else ''} in {secs:.1f} s, "
                f"png {'saved' if took else 'missing'}{note}" + (f" (fell back: {errors[0] if errors else 'renderer fallback logged'})" if fell_back else ""))
            for e in errors:
                log(f"  scene {scene} renderer {r}: {e}")
            if code != 0:
                worst = worst or code
        base_name = "software" if "software" in images else ("gl" if "gl" in images else "")
        base = images.get(base_name) if base_name else None
        if base is None:
            log(f"scene {scene}: no image to compare against (no renderer produced a frame)")
            worst = worst or -1
            continue
        for r, img in images.items():
            if r == base_name:
                continue
            if img[0] != base[0] or img[1] != base[1]:
                log(f"compare {scene} {r} vs {base_name}: images differ in size ({img[0]}x{img[1]} vs {base[0]}x{base[1]}) -> FAIL")
                worst = worst or 1
                continue
            mean, mx, over = compare(base, img)
            dm, ds = structural(base, img)
            t = THRESHOLDS.get(scene, THRESHOLDS["gallery"])
            ok = mean <= t["mean"] and over <= t["over8"] and dm <= t["block_mean"] and ds <= t["block_std"]
            verdict = "PASS" if ok else "FAIL"
            log(f"compare {scene} {r} vs {base_name}: mean {mean:.2f}/255, max {mx}, over8 {over * 100:.2f}%, "
                f"block-mean {dm:.2f}, block-std {ds:.2f} -> {verdict} (limits mean {t['mean']}, over8 {t['over8'] * 100:.0f}%, "
                f"block {t['block_mean']}/{t['block_std']})")
            side_by_side(base, img, logs / f"{scene}-{r}-side.png")
            if not ok:
                worst = worst or 1
        n = len(images)
        log(f"scene {scene}: {n} image(s) from {', '.join(images) if images else 'no renderer'}; "
            f"{max(0, n - 1)} pair(s) compared against {base_name}")
    log(f"render-validate: {'every comparison passed' if worst == 0 else 'FAILURES above'}")
    return worst


if __name__ == "__main__":
    sys.exit(main())
