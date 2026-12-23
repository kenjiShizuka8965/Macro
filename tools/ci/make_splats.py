#!/usr/bin/env python3
"""Writes synthetic Gaussian splat clouds (binary little-endian .ply, the 3DGS layout) for the CI's splat perf runs:
a ring of blobby clusters around the origin plus a ground disc, deterministic (fixed seed), cached on disk.

    python3 tools/ci/make_splats.py OUT.ply COUNT SH_DEGREE

The file stores what training writes: log scales, logit opacity, f_dc = (colour - 0.5) / 0.28209, f_rest (higher SH
bands, small), normalised rotation quaternions.
"""
import array, math, os, random, sys


def write(path, count, degree):
    rest = 3 * ((degree + 1) ** 2 - 1)
    props = ["x", "y", "z", "nx", "ny", "nz", "f_dc_0", "f_dc_1", "f_dc_2"] + [f"f_rest_{i}" for i in range(rest)] + \
            ["opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3"]
    head = "ply\nformat binary_little_endian 1.0\nelement vertex %d\n" % count + "".join(f"property float {p}\n" for p in props) + "end_header\n"
    rnd = random.Random(1234 + count * 7 + degree)
    data = array.array("f")
    clusters = [(math.cos(a) * 3.0, 0.5 + rnd.random(), math.sin(a) * 3.0, rnd.random(), rnd.random(), rnd.random())
                for a in [i * 2 * math.pi / 24 for i in range(24)]]
    for i in range(count):
        if i % 5 == 0:  # ground disc
            r, a = math.sqrt(rnd.random()) * 5.0, rnd.random() * 2 * math.pi
            x, y, z, col = r * math.cos(a), 0.0, r * math.sin(a), (0.35, 0.33, 0.3)
            sc = (0.06, 0.01, 0.06)
        else:
            cx, cy, cz, cr, cg, cb = clusters[i % len(clusters)]
            x, y, z = cx + rnd.gauss(0, 0.35), cy + rnd.gauss(0, 0.35), cz + rnd.gauss(0, 0.35)
            col = (cr, cg, cb)
            sc = (0.03 + rnd.random() * 0.03,) * 3
        q = [rnd.gauss(0, 1) for _ in range(4)]
        n = math.sqrt(sum(v * v for v in q)) or 1.0
        data.extend((x, y, z, 0.0, 0.0, 0.0))
        data.extend(((c - 0.5) / 0.28209479 for c in col))
        data.extend((rnd.uniform(-0.05, 0.05) for _ in range(rest)))
        data.append(2.0)  # logit: ~0.88 opacity
        data.extend(math.log(s) for s in sc)
        data.extend(v / n for v in q)
    if sys.byteorder != "little":
        data.byteswap()
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(head.encode("ascii"))
        data.tofile(f)
    os.replace(tmp, path)


if __name__ == "__main__":
    out, count, degree = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    if not os.path.exists(out):
        write(out, count, degree)
    print(out)
