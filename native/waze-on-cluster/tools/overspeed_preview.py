#!/usr/bin/env python3
"""Preview the overspeed rim (shape_mask.h cluster_alert) before a build.

This is a preview only: it rasterises the very same ellipse-ring formula and
the very same strength/rate curve (speed_overlay.cpp speed_alert) at a few
speeds over the limit and a few points of the breathing cycle, on a stand-in
for the map and the stock gauges. Nothing here is uploaded to a car and no
car screenshot is involved.

Usage:
    python overspeed_preview.py [--over 1 12 30] [--out DIR]
"""
import argparse
import os

import numpy as np
from PIL import Image, ImageDraw

PANEL_W, PANEL_H = 1920, 720
QUAD_X, QUAD_Y, QUAD_W, QUAD_H = 144, 0, 1632, 720
CY, RY_TOP, RY_BOTTOM, FEATHER = 374.0, 354.0, 408.0, 168.0
SHAPE_FADE_BOTTOM, ALERT_BOTTOM, ARC_POWER = 20.0, 170.0, 1.6


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def arc_fields(w, h):
    """Return cluster_arc() alpha, signed distance and ramp alpha.

    The lower contour is the 1.6-power superellipse used by
    cluster_arc_field(); the upper contour remains elliptical.
    """
    ys, xs = np.mgrid[0:h, 0:w].astype(np.float64)
    ys += 0.5
    xs += 0.5
    cx, rx = w / 2.0, w / 2.0
    ry = np.where(ys < CY, RY_TOP, RY_BOTTOM)
    nx, ny = (xs - cx) / rx, (ys - CY) / ry
    ellipse_r = np.sqrt(nx * nx + ny * ny)
    ellipse_slope = np.sqrt((nx / rx) ** 2 + (ny / ry) ** 2) / np.maximum(ellipse_r, 1e-4)

    ax, ay = np.abs(nx), np.abs(ny)
    s = np.power(ax, ARC_POWER) + np.power(ay, ARC_POWER)
    superellipse_r = np.power(s, 1.0 / ARC_POWER)
    gx = np.power(ax, ARC_POWER - 1.0) / rx
    gy = np.power(ay, ARC_POWER - 1.0) / ry
    superellipse_slope = np.sqrt(gx * gx + gy * gy) / np.maximum(
        np.power(s, 1.0 - 1.0 / ARC_POWER), 1e-4)

    lower = ys >= CY
    r = np.where(lower, superellipse_r, ellipse_r)
    slope = np.where(lower, superellipse_slope, ellipse_slope)
    d = (r - 1.0) / np.maximum(slope, 1e-4)
    top = smoothstep(0.044 * h, 0.194 * h, ys)
    bottom = 1.0 - smoothstep(h - SHAPE_FADE_BOTTOM, h, ys)
    ramps = top * bottom
    a = (1.0 - smoothstep(-FEATHER, 0.0, d)) * ramps
    return np.clip(a, 0.0, 1.0), d, ramps


def alert_ring(distance, ramps, band, strength, bottom=ALERT_BOTTOM):
    """Mirror cluster_alert(): contour band, straight fades and bottom guard."""
    band = np.clip(band, 10.0, 300.0)
    din = np.clip(-distance / band, 0.0, 1.0)
    dout = np.clip(distance / (0.5 * band), 0.0, 1.0)
    core = 1.0 - smoothstep(0.55, 1.0, din)
    outer = 1.0 - smoothstep(0.0, 1.0, dout)
    ring = core * outer
    h = distance.shape[0]
    if bottom > 0.5:
        bot = 1.0 - smoothstep(h - bottom, h, np.arange(h) + 0.5)
    else:
        bot = np.ones(h)
    return np.clip(ring * np.sqrt(np.clip(ramps, 0.0, 1.0) * bot[:, None]) * strength, 0.0, 1.0)


def alert_of(over, grace=1):
    """speed_overlay.cpp speed_alert(), for a preview at peak vs dim."""
    if over < grace:
        return 0.0, 0.0
    span = min(over, 20)
    strength = (115 + (69 * span) // 20)
    hz = min(0.9 + 0.075 * min(over, 40), 3.2)
    return strength / 255.0, hz


def stand_in_map(w, h):
    """A light AMAP-ish map: cream ground, streets, a river, a route line."""
    im = Image.new("RGB", (w, h), (238, 233, 224))
    dr = ImageDraw.Draw(im)
    # blocks
    for i in range(0, w, 120):
        dr.line([(i, 0), (i, h)], fill=(226, 220, 209), width=2)
    for j in range(0, h, 120):
        dr.line([(0, j), (w, j)], fill=(226, 220, 209), width=2)
    # a river
    dr.polygon([(0, 520), (260, 470), (520, 540), (760, 600), (1000, 560),
                (1180, 630), (1400, 600), (1632, 660), (1632, 720), (0, 720)],
               fill=(178, 205, 224))
    # main roads
    for (x0, y0, x1, y1, wd) in [(0, 300, 1632, 210, 16), (300, 0, 420, 720, 14),
                                 (760, 0, 700, 720, 12), (1050, 0, 1120, 720, 12),
                                 (0, 120, 1632, 90, 10)]:
        dr.line([(x0, y0), (x1, y1)], fill=(252, 250, 246), width=wd)
        dr.line([(x0, y0), (x1, y1)], fill=(214, 205, 190), width=2)
    # the route
    dr.line([(200, 700), (320, 420), (620, 330), (980, 300), (1240, 220)],
            fill=(54, 116, 233), width=14)
    # a stand-in for the gauges' rings, drawn above the map like the KOMBI
    dr.ellipse([144 + 60, 0 + 60, 144 + 60 + 300, 60 + 300], outline=(70, 74, 80), width=6)
    dr.ellipse([144 + 1632 - 360, 60, 144 + 1632 - 60, 360], outline=(70, 74, 80), width=6)
    return im


def frame(panel_bg, quad_rgb, alpha, ring):
    """Composite one panel frame, then draw the stock gauge rings above it."""
    src = quad_rgb.astype(np.float64)
    red = np.array([255.0, 41.0, 28.0])
    mixed = src * (1.0 - ring[..., None]) + red * ring[..., None]
    a = np.maximum(alpha, ring)[..., None]
    out = panel_bg.copy()
    q = out[QUAD_Y:QUAD_Y + QUAD_H, QUAD_X:QUAD_X + QUAD_W].astype(np.float64)
    out[QUAD_Y:QUAD_Y + QUAD_H, QUAD_X:QUAD_X + QUAD_W] = np.clip(mixed * a + q * (1.0 - a), 0, 255)
    im = Image.fromarray(out.astype(np.uint8))
    dr = ImageDraw.Draw(im)
    dr.ellipse([144 + 60, 60, 144 + 360, 360], outline=(70, 74, 80), width=6)
    dr.ellipse([144 + 1632 - 360, 60, 144 + 1632 - 60, 360], outline=(70, 74, 80), width=6)
    return im


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--over", type=int, nargs="+", default=[1, 12, 30],
                    help="km/h over the limit, one row each")
    ap.add_argument("--pulse", type=float, nargs="+", default=[0.0, 0.5, 1.0],
                    help="where in the breath, 0 = dimmest, 1 = peak")
    ap.add_argument("--band", type=int, default=80)
    ap.add_argument("--out", default=".")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    background = Image.new("RGB", (PANEL_W, PANEL_H), (8, 11, 16))
    panel_bg = np.asarray(background).astype(np.float64)
    quad = np.asarray(stand_in_map(QUAD_W, QUAD_H)).astype(np.float64)
    alpha, d, ramps = arc_fields(QUAD_W, QUAD_H)

    tiles = []
    labels = []
    for over in args.over:
        strength, hz = alert_of(over)
        row = []
        for pulse in args.pulse:
            s = strength * (0.35 + 0.65 * pulse)
            im = frame(panel_bg, quad, alpha, alert_ring(d, ramps, args.band, s))
            row.append(im.resize((PANEL_W // 2, PANEL_H // 2), Image.LANCZOS))
        tiles.append(row)
        labels.append("+%d km/h  %.1f Hz  strength %.0f/255" %
                      (over, hz, round(strength * 255)))

    tw, th = PANEL_W // 2, PANEL_H // 2
    pad = 10
    sheet = Image.new("RGB", (len(args.pulse) * (tw + pad) + pad,
                              len(args.over) * (th + 26 + pad) + pad), (24, 26, 30))
    dr = ImageDraw.Draw(sheet)
    for r, (row, lab) in enumerate(zip(tiles, labels)):
        y = pad + r * (th + 26 + pad)
        dr.text((pad + 4, y + 4), lab, fill=(220, 224, 230))
        for c, im in enumerate(row):
            sheet.paste(im, (pad + c * (tw + pad), y + 24))

    out = os.path.join(args.out, "overspeed_preview.png")
    sheet.save(out)
    print("wrote", out, sheet.size)


if __name__ == "__main__":
    main()
