#!/usr/bin/env python3
"""Make main/splash.rle: the boot screen (Ferrite lockup + "RM-08 remote head") as 1024x600 RGB565,
run-length coded as (u16 count, u16 colour) pairs, little-endian, in panel orientation (already rotated 180).

    python3 tools/mksplash.py        # needs rsvg-convert and ImageMagick
"""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
W, H, BG = 1024, 600, "#0B0D10"
tmp = Path(tempfile.mkdtemp())
subprocess.run(["rsvg-convert", "-w", "760", str(ROOT / "assets/ferrite-lockup-dark.svg"), "-o", str(tmp / "l.png")],
               check=True)
subprocess.run(["magick", "-size", f"{W}x{H}", f"xc:{BG}", str(tmp / "l.png"), "-gravity", "center",
                "-geometry", "+0-40", "-composite",
                "-font", str(ROOT / "assets/BarlowSemiCondensed-Medium.ttf"), "-pointsize", "40", "-fill", "#9AA3AE",
                "-gravity", "center", "-annotate", "+0+120", "RM-08 remote head",
                "-rotate", "180", "-depth", "8", f"rgb:{tmp / 'raw'}"], check=True)
subprocess.run(["magick", "-size", f"{W}x{H}", "-depth", "8", f"rgb:{tmp / 'raw'}", "-rotate", "180",
                str(ROOT / "assets/splash-preview.png")], check=True)
raw = (tmp / "raw").read_bytes()
px = [((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3) for i in range(0, len(raw), 3)]
out = bytearray()
i = 0
while i < len(px):
    j = i
    while j < len(px) and px[j] == px[i] and j - i < 0xFFFF:
        j += 1
    out += struct.pack("<HH", j - i, px[i])
    i = j
(ROOT / "main/splash.rle").write_bytes(out)
print(f"main/splash.rle: {len(out)} bytes ({len(px)} px)", file=sys.stderr)
