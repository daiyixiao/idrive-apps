#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""photo_to_scene.py - straighten a cluster photo into the panel's 1920x720 scene.

The mask builder already fits the visible display as a quadrilateral in the
photo (masks/G08.json). This reuses that fit in the other direction: walk the
scene's pixels, warp each back into the photo, and sample bilinearly. What
comes out is the stock cluster as the renderer sees it -- dials, tell-tales,
the gear indicator -- so the panel rectangle can be dragged over the real
thing instead of over a red dashed guess.

  python tools/photo_to_scene.py --photo "docs/fullview/G08-标准仪表照.jpg" \
      --params native/waze-on-cluster/masks/G08.json \
      --out docs/fullview/G08-仪表底图.png --gamma 0.85
"""
import argparse
import json
import os

import numpy as np
from PIL import Image, ImageFilter

SCENE_W, SCENE_H = 1920, 720


def warp(img, corners, w, h):
    """Scene pixel -> photo px, bilinear in the quad; sampled bilinearly."""
    tl, tr, br, bl = (np.array(corners[k], dtype=np.float64)
                      for k in ("tl", "tr", "br", "bl"))
    xs = (np.arange(w, dtype=np.float64) + 0.5) / w
    ys = (np.arange(h, dtype=np.float64) + 0.5) / h
    fx, fy = np.meshgrid(xs, ys)                      # 1..0 across the quad
    px = ((1 - fx) * (1 - fy) * tl[0] + fx * (1 - fy) * tr[0] +
          fx * fy * br[0] + (1 - fx) * fy * bl[0])
    py = ((1 - fx) * (1 - fy) * tl[1] + fx * (1 - fy) * tr[1] +
          fx * fy * br[1] + (1 - fx) * fy * bl[1])

    src = np.asarray(img, dtype=np.float64)
    sh, sw = src.shape[:2]
    px = np.clip(px, 0, sw - 1.001)
    py = np.clip(py, 0, sh - 1.001)
    x0 = np.floor(px).astype(int)
    y0 = np.floor(py).astype(int)
    ax = (px - x0)[..., None]
    ay = (py - y0)[..., None]
    top = src[y0, x0] * (1 - ax) + src[y0, x0 + 1] * ax
    bot = src[y0 + 1, x0] * (1 - ax) + src[y0 + 1, x0 + 1] * ax
    return top * (1 - ay) + bot * ay


def main():
    ap = argparse.ArgumentParser(description="cluster photo -> 1920x720 scene")
    ap.add_argument("--photo", required=True)
    ap.add_argument("--params", required=True, help="the mask builder's JSON (corners)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--gamma", type=float, default=1.0,
                    help="<1 brightens the shadows, so a night photo stays legible")
    ap.add_argument("--sharpen", type=float, default=0.0, help="unsharp amount, 0..2")
    args = ap.parse_args()

    corners = json.load(open(args.params, encoding="utf-8"))["corners"]
    photo = Image.open(args.photo).convert("RGB")
    out = warp(photo, corners, SCENE_W, SCENE_H)

    if args.gamma != 1.0:
        out = 255.0 * np.power(np.clip(out / 255.0, 0, 1), args.gamma)
    img = Image.fromarray(np.clip(out, 0, 255).astype(np.uint8), "RGB")
    if args.sharpen > 0:
        blur = img.filter(ImageFilter.GaussianBlur(1.6))
        a = img.split()
        b = blur.split()
        img = Image.merge("RGB", [Image.blend(bi, ai, 1.0 + args.sharpen)
                                  for ai, bi in zip(a, b)])

    os.makedirs(os.path.dirname(os.path.abspath(args.out)) or ".", exist_ok=True)
    img.save(args.out)
    print("wrote", args.out, img.size)


if __name__ == "__main__":
    main()
