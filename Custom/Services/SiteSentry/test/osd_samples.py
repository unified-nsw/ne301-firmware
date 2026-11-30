#!/usr/bin/env python3
"""SiteSentry fork: sample photos with the OSD drawn by the camera's own code (osd_sample).

For each resolution the camera uploads at, the sample photo is scaled to that size, turned
into the camera's pixel format (RGB565), given to build/osd_sample, and turned back into a
PNG. A night-like copy (darkened, slightly blue) is made too. Needs Python 3 with Pillow and
numpy. Not part of the firmware.
  python3 osd_samples.py <photo.jpg> <out dir>
"""
import os
import subprocess
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "build", "osd_sample")
# (width, height): 1280x720 is every normal capture and live snapshot; the wake-up captures use
# 1280x720, 1920x1080 or 2688x1520 (Capture settings, fast capture resolution)
SIZES = [(1280, 720), (1920, 1080), (2688, 1520)]
CASES = [
    ("day", 1.0, "Test Yard, Sim Camera", "Mon 30 Nov 2026 10:31:45", ""),
    ("bright", 2.2, "Test Yard, Sim Camera", "Mon 30 Nov 2026 12:00:00", ""),
    ("night", 0.12, "Test Yard, Sim Camera", "Mon 30 Nov 2026 22:31:45", ""),
    ("long", 1.0, "Newcastle Container Terminal North Gate, Loading Dock Camera 3 East...",
     "Sun 05 Apr 2026 02:59:59", ""),
    ("notime", 1.0, "NE301-278C51", "Time not set", ""),
]


def to565(img):
    a = np.asarray(img.convert("RGB"), dtype=np.uint16)
    v = ((a[..., 0] >> 3) << 11) | ((a[..., 1] >> 2) << 5) | (a[..., 2] >> 3)
    return v.astype("<u2")


def from565(v, w, h):
    v = v.reshape(h, w).astype(np.uint32)
    r = ((v >> 11) & 31) * 255 // 31
    g = ((v >> 5) & 63) * 255 // 63
    b = (v & 31) * 255 // 31
    return Image.fromarray(np.stack([r, g, b], axis=-1).astype(np.uint8), "RGB")


def main():
    photo, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    src = Image.open(photo).convert("RGB")
    for w, h in SIZES:
        base = src.resize((w, h), Image.LANCZOS)
        for name, light, middle, when, flag in CASES:
            if name in ("long", "notime", "bright") and w != 1280:
                continue
            img = base
            if light != 1.0:
                a = np.asarray(base, dtype=np.float32) * light   # night: darker; bright: burnt out
                if light < 1.0:
                    a[..., 2] *= 1.3
                img = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8), "RGB")
            raw_in = os.path.join(out, "in.rgb565")
            raw_out = os.path.join(out, "out.rgb565")
            to565(img).tofile(raw_in)
            args = [TOOL, raw_in, raw_out, str(w), str(h), middle, when] + ([flag] if flag else [])
            print(subprocess.run(args, check=True, capture_output=True, text=True).stdout.strip())
            res = from565(np.fromfile(raw_out, dtype="<u2"), w, h)
            res.save(os.path.join(out, "osd-%dx%d-%s.png" % (w, h, name)))
            # what the portal receives: the camera's JPEG (quality 60, 4:2:0)
            res.save(os.path.join(out, "osd-%dx%d-%s.jpg" % (w, h, name)), quality=60, subsampling=2)
            if w == 1280:   # roughly how a phone shows it, full width on a 390 point screen
                res.resize((390, 219), Image.LANCZOS).save(os.path.join(out, "osd-%dx%d-%s-phone.png" % (w, h, name)))
            os.remove(raw_in)
            os.remove(raw_out)


if __name__ == "__main__":
    main()
