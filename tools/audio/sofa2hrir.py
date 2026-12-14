#!/usr/bin/env python3
"""Convert a SOFA HRTF file (AES69, SimpleFreeFieldHRIR convention) to the engine's .hrir format.

The engine reads .hrir (macro::dsp::HrirSet::Parse) so it needs no HDF5 library. Free SOFA sets: the SOFA
conventions site (sofaconventions.org), e.g. MIT KEMAR, CIPIC, SADIE II, ARI.

    pip install h5py numpy
    python3 tools/audio/sofa2hrir.py in.sofa out.hrir [--rate 48000] [--length 256]

--rate resamples (polyphase-free linear-phase FFT resample) when the file's rate differs; --length trims
(with a 16-sample fade-out) to keep convolution cheap: 256 taps at 48 kHz holds the useful part of most HRIRs.
Coordinates: SOFA SourcePosition is spherical (azimuth deg, counter-clockwise from ahead; elevation deg) or
cartesian; the engine wants azimuth radians clockwise (+ = right).
"""
import argparse
import struct
import sys

import numpy as np


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sofa")
    ap.add_argument("out")
    ap.add_argument("--rate", type=int, default=0, help="output sample rate (default: the file's)")
    ap.add_argument("--length", type=int, default=0, help="trim IRs to this many samples (default: keep)")
    a = ap.parse_args()
    import h5py

    with h5py.File(a.sofa, "r") as f:
        conv = f.attrs.get("SOFAConventions", b"")
        conv = conv.decode() if isinstance(conv, bytes) else str(conv)
        if "HRIR" not in conv:
            sys.exit(f"{a.sofa}: convention {conv!r} is not an HRIR set")
        ir = np.asarray(f["Data.IR"], dtype=np.float64)  # M x R(2) x N
        rate = float(np.asarray(f["Data.SamplingRate"]).ravel()[0])
        pos = np.asarray(f["SourcePosition"], dtype=np.float64)
        ptype = f["SourcePosition"].attrs.get("Type", b"spherical")
        ptype = ptype.decode() if isinstance(ptype, bytes) else str(ptype)
    if ir.ndim != 3 or ir.shape[1] != 2:
        sys.exit(f"expected M x 2 x N IRs, got {ir.shape}")
    if pos.shape[0] == 1:
        pos = np.repeat(pos, ir.shape[0], axis=0)
    if ptype.startswith("cartesian"):
        x, y, z = pos[:, 0], pos[:, 1], pos[:, 2]
        az = np.degrees(np.arctan2(y, x))
        el = np.degrees(np.arctan2(z, np.hypot(x, y)))
    else:
        az, el = pos[:, 0], pos[:, 1]
    out_rate = a.rate or int(round(rate))
    if out_rate != int(round(rate)):
        n = ir.shape[2]
        m = int(round(n * out_rate / rate))
        spec = np.fft.rfft(ir, axis=2)
        keep = min(spec.shape[2], m // 2 + 1)
        new = np.zeros(ir.shape[:2] + (m // 2 + 1,), dtype=complex)
        new[:, :, :keep] = spec[:, :, :keep]
        ir = np.fft.irfft(new, n=m, axis=2) * (m / n)
    if a.length and ir.shape[2] > a.length:
        ir = ir[:, :, : a.length].copy()
        fade = min(16, a.length)
        ir[:, :, -fade:] *= np.linspace(1, 0, fade)
    count, length = ir.shape[0], ir.shape[2]
    with open(a.out, "wb") as o:
        o.write(b"MHRIR1\0\0" + struct.pack("<III", out_rate, count, length))
        for i in range(count):
            # SOFA azimuth is counter-clockwise (+ = left); the engine's is clockwise (+ = right)
            azr = -np.radians(((az[i] + 180.0) % 360.0) - 180.0)
            o.write(struct.pack("<ff", azr, np.radians(el[i])))
            o.write(ir[i, 0].astype("<f4").tobytes())
            o.write(ir[i, 1].astype("<f4").tobytes())
    print(f"{a.out}: {count} directions, {length} taps at {out_rate} Hz")


if __name__ == "__main__":
    main()
