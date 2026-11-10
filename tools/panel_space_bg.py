#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rebuild the preview background in *panel* space, so 1 px = 1 panel pixel.

The cluster photo we have (docs/fullview/G08-stock.jpg) is a hand-warped real
photo: the 1920x720 frame still contains the instrument's housing -- a black
band along the top and down both sides -- and the lit display only occupies
part of the frame:

    x  58 .. 1806   (1748 px)
    y 110 ..  707   ( 597 px)

Drawing a profile quad straight onto that frame therefore lands the outline on
the housing, which is exactly what the "you brought the shell in" complaint
was about. This tool measures the lit area (high-pass energy: the housing has
no edges, the display has text, arcs and lamps everywhere), crops it, and
resamples it to 1920x720. After that a quad built from the profile's
safe_rect/map_rect lines up with the picture instead of with the bezel.

The bottom edge is clipped by the source photo itself (the status row's
descenders are cut), so the vertical mapping is right to within a few pixels.
That is fine for eyeballing the silhouette; the car remains the judge.

    python tools/panel_space_bg.py                 # rebuild + report
    python tools/panel_space_bg.py --box 58,110,1806,707
"""

import argparse
import os

from PIL import Image, ImageFilter
import numpy as np

SRC = "docs/fullview/G08-stock.jpg"
OUT = "docs/fullview/G08-panel-1920x720.jpg"


def measure(path, edge=22.0, floor=0.02, margin=4):
    """Bounding box of the lit display inside the frame, in frame pixels."""
    im = Image.open(path).convert("L")
    a = np.asarray(im.filter(ImageFilter.FIND_EDGES), dtype=np.float32)
    a = a[margin:-margin, margin:-margin]
    e = (a > edge).astype(np.float32)
    col = e.mean(axis=0)
    row = e.mean(axis=1)
    xs = np.where(col > floor)[0]
    ys = np.where(row > floor)[0]
    return (int(xs.min()) + margin, int(ys.min()) + margin,
            int(xs.max()) + margin, int(ys.max()) + margin)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=SRC)
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--box", default="", help="x0,y0,x1,y1 in frame pixels; measured when empty")
    ap.add_argument("--report", action="store_true")
    a = ap.parse_args()

    if a.box:
        x0, y0, x1, y1 = [int(v) for v in a.box.split(",")]
    else:
        x0, y0, x1, y1 = measure(a.src)

    src = Image.open(a.src).convert("RGB")
    fw, fh = src.size
    w, h = x1 - x0, y1 - y0
    print("frame         %dx%d" % (fw, fh))
    print("lit display   x %d..%d (%d)   y %d..%d (%d)" % (x0, x1, w, y0, y1, h))
    print("housing       left %d  right %d  top %d  bottom %d px" % (x0, fw - x1, y0, fh - y1))
    print("display share %.1f%% of the frame width, %.1f%% of its height"
          % (100.0 * w / fw, 100.0 * h / fh))
    print("resample      x%.3f across, x%.3f down  (photo glass is curved: not 1:1)"
          % (1920.0 / w, 720.0 / h))

    if a.report:
        return

    out = src.crop((x0, y0, x1, y1)).resize((1920, 720), Image.LANCZOS)
    os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
    out.save(a.out, quality=95)
    print("wrote         %s" % a.out)


if __name__ == "__main__":
    main()
