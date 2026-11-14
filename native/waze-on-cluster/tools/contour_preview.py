#!/usr/bin/env python3
"""Preview the parametric inner-arc contour used by shape_mask.h's arc mode.

This draws exactly what the fragment shader will draw, on a 1920x720 panel:
the map quad at (144,0,1632,720) with the ID7 asymmetric inner-arc alpha,
over a dark stand-in for the stock KOMBI scene. It is a preview only -- no r8
mask is produced and nothing here is uploaded to the car.

The parameters are the profile's shape_top / shape_bottom / shape_arch:
    shape_top    = cy x ry_top          (quad-local px)
    shape_bottom = ry_bottom x feather  (quad-local px)
    shape_arch   = 400                 (the arc-mode sentinel)

Usage:
    python contour_preview.py [--cy 374] [--ry-top 354] [--ry-bottom 408]
                              [--feather 168] [--out DIR]
"""
import argparse
import os

import numpy as np
from PIL import Image, ImageDraw

PANEL_W, PANEL_H = 1920, 720
QUAD_X, QUAD_Y, QUAD_W, QUAD_H = 144, 0, 1632, 720


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def arc_alpha(w, h, cy, ry_top, ry_bottom, feather, fade_top=0.0, fade_bottom=0.0, feather_top=0.0):
    """The shader's signed-distance ellipse, in quad-local pixels. fade_top /
    fade_bottom mirror shape_mask.h's u_fade: 0 keeps the shipped bands, a
    small top value ends the top ramp early so the phone's own cards at the
    frame's top stay visible."""
    ys, xs = np.mgrid[0:h, 0:w].astype(np.float64)
    cx, rx = w / 2.0, w / 2.0
    ry = np.where(ys < cy, ry_top, ry_bottom)
    fe = np.where(ys < cy, (feather_top if feather_top > 0.5 else feather), feather)
    nx, ny = (xs - cx) / rx, (ys - cy) / ry
    r = np.sqrt(nx * nx + ny * ny)
    slope = np.sqrt((nx / rx) ** 2 + (ny / ry) ** 2) / np.maximum(r, 1e-4)
    d = (r - 1.0) / np.maximum(slope, 1e-4)
    a = 1.0 - smoothstep(-fe, 0.0, d)
    if fade_top > 0.5:
        a *= smoothstep(0.0, fade_top, ys)
    else:
        a *= smoothstep(0.044 * h, 0.194 * h, ys)
    if fade_bottom > 0.5:
        a *= 1.0 - smoothstep(h - fade_bottom, h, ys)
    else:
        a *= 1.0 - smoothstep(0.667 * h, 0.889 * h, ys)
    return np.clip(a, 0.0, 1.0)


def dials():
    """A stand-in for the stock gauges: rings, ticks and a tell-tale row."""
    im = Image.new("RGB", (PANEL_W, PANEL_H), (8, 11, 16))
    d = ImageDraw.Draw(im)
    for cx in (300, 1620):
        r = 252
        d.ellipse([cx - r, 360 - r, cx + r, 360 + r], outline=(74, 84, 98), width=2)
        for deg in range(-120, 121, 12):
            a = np.deg2rad(deg - 90)
            x0, y0 = cx + (r - 16) * np.cos(a), 360 + (r - 16) * np.sin(a)
            x1, y1 = cx + (r - 2) * np.cos(a), 360 + (r - 2) * np.sin(a)
            d.line([x0, y0, x1, y1], fill=(96, 108, 124), width=3)
    d.line([(0, 60), (PANEL_W, 60)], fill=(24, 29, 37), width=1)
    return im


def map_picture(w, h):
    """A stand-in for the decoded phone map."""
    im = Image.new("RGB", (w, h), (23, 45, 62))
    d = ImageDraw.Draw(im)
    for x in range(-h, w + h, 118):
        d.line([(x, 0), (x + h, h)], fill=(37, 68, 90), width=2)
    for x in range(0, w + h, 118):
        d.line([(x, 0), (x - h, h)], fill=(37, 68, 90), width=2)
    for y in range(0, h, 96):
        d.line([(0, y), (w, y)], fill=(31, 58, 78), width=2)
    d.line([(w * 0.50, 0), (w * 0.50, h * 0.36), (w * 0.62, h * 0.52), (w * 0.62, h)],
           fill=(86, 226, 190), width=12, joint="curve")
    d.polygon([(w * 0.50 - 22, h * 0.36), (w * 0.50 + 22, h * 0.36), (w * 0.50, h * 0.30)],
              fill=(235, 245, 250))
    return im


def oem_overlay(im):
    """The stock HMI's own content stays above the map."""
    d = ImageDraw.Draw(im)
    d.text((1780, 646), "+22.0 C", fill=(188, 198, 212))
    d.text((150, 646), "14:54     103.2 km", fill=(188, 198, 212))
    d.text((948, 330), "0", fill=(225, 232, 242))
    d.text((1290, 330), "P", fill=(225, 232, 242))
    d.text((880, 86), "280 m", fill=(214, 226, 238))
    return im


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cy", type=float, default=374.0)
    ap.add_argument("--ry-top", type=float, default=354.0)
    ap.add_argument("--ry-bottom", type=float, default=408.0)
    ap.add_argument("--feather", type=float, default=168.0)
    ap.add_argument("--fade-top", type=float, default=0.0)
    ap.add_argument("--fade-bottom", type=float, default=0.0)
    ap.add_argument("--feather-top", type=float, default=0.0)
    ap.add_argument("--quad", default="144,0,1632,720")
    ap.add_argument("--out", default=".")
    a = ap.parse_args()
    qx, qy, qw, qh = (int(v) for v in a.quad.split(","))

    alpha = arc_alpha(qw, qh, a.cy, a.ry_top, a.ry_bottom, a.feather, a.fade_top, a.fade_bottom, a.feather_top)
    grey = (alpha * 255).astype(np.uint8)
    mask = Image.frombytes("L", (qw, qh), grey.tobytes())
    mask.save(os.path.join(a.out, "contour-preview-alpha.png"))

    base = dials()
    layer = map_picture(qw, qh)
    base.paste(layer, (qx, qy), mask)
    oem_overlay(base)
    base.save(os.path.join(a.out, "contour-preview-arc.png"))

    opaque = float((alpha > 0.99).mean())
    soft = float(((alpha > 0.01) & (alpha < 0.99)).mean())
    print("quad           %ux%u at %u,%u" % (qw, qh, qx, qy))
    print("cy/ry_top/ry_bottom/feather  %g / %g / %g / %g" % (a.cy, a.ry_top, a.ry_bottom, a.feather))
    print("opaque %.1f%%   feathered %.1f%%   clear %.1f%%" %
          (opaque * 100, soft * 100, (1 - opaque - soft) * 100))
    print("wrote contour-preview-arc.png and contour-preview-alpha.png")


if __name__ == "__main__":
    main()
