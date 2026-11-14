# SPDX-License-Identifier: GPL-3.0-or-later
"""A panel preview of the PMG guidance card beside the speed pod.

The C++ rasteriser is the real thing; this draws the same rects, the same
capsule glass and the same three content blocks with PIL so the layout can
be checked without a car. Run from anywhere:
    python tools/guidance_preview.py [out.png]
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from contour_preview import (PANEL_W, PANEL_H, QUAD_X, QUAD_Y, QUAD_W, QUAD_H,
                             arc_alpha, dials)

SPEED = (376, 318, 228, 116)
CARD = (1040, 282, 560, 152)   # bottom edge y=434 matches the speed pod


def font(size):
    for p in ("C:/Windows/Fonts/arialbd.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def plain_map(w, h):
    """Grid only. The contour preview's route arrow is deliberately NOT drawn:
    it is a map decoration, not the guidance card, and reads as one here."""
    im = Image.new("RGB", (w, h), (23, 45, 62))
    d = ImageDraw.Draw(im)
    for x in range(-h, w + h, 118):
        d.line([(x, 0), (x + h, h)], fill=(37, 68, 90), width=2)
    for x in range(0, w + h, 118):
        d.line([(x, 0), (x - h, h)], fill=(37, 68, 90), width=2)
    for y in range(0, h, 96):
        d.line([(0, y), (w, y)], fill=(31, 58, 78), width=2)
    return im


def capsule(draw, box, fill=(130, 150, 170, 214), rim=(238, 248, 255, 170)):
    x, y, w, h = box
    draw.rounded_rectangle([x, y, x + w, y + h], radius=h // 2, fill=fill,
                           outline=rim, width=2)


def arrow(draw, cx, cy, r, angle_deg, colour=(242, 248, 252, 255)):
    base = [(0, -1), (0.62, -0.26), (0.27, -0.26), (0.27, 0.88),
            (-0.27, 0.88), (-0.27, -0.26), (-0.62, -0.26)]
    a = np.deg2rad(angle_deg)
    pts = []
    for bx, by in base:
        x, y = bx * r, by * r
        pts.append((cx + x * np.cos(a) - y * np.sin(a),
                    cy + x * np.sin(a) + y * np.cos(a)))
    draw.polygon(pts, fill=colour)


def main(out):
    # The shipped 59e57d2 silhouette, untouched.
    a = arc_alpha(QUAD_W, QUAD_H, 374, 354, 408, 168)
    mask = Image.frombytes("L", (QUAD_W, QUAD_H), (a * 255).astype(np.uint8).tobytes())
    base = dials().convert("RGBA")
    base.paste(plain_map(QUAD_W, QUAD_H), (QUAD_X, QUAD_Y), mask)

    glass = Image.new("RGBA", (PANEL_W, PANEL_H), (0, 0, 0, 0))
    g = ImageDraw.Draw(glass)
    capsule(g, SPEED)
    capsule(g, CARD)
    base = Image.alpha_composite(base, glass)

    d = ImageDraw.Draw(base)
    # speed pod
    sx, sy, sw, sh = SPEED
    d.text((sx + 62, sy + 20), "88", font=font(64), fill=(242, 248, 252, 255))
    d.text((sx + 158, sy + 66), "km/h", font=font(15), fill=(198, 214, 230, 255))
    # guidance card: the same three blocks as guidance_overlay_content(),
    # positioned by fractions of the rect so a bigger card stays balanced.
    cx, cy, cw, ch = CARD
    pad = max(10, ch // 7)
    arrow(d, cx + pad + ch * 0.40, cy + ch / 2, ch * 0.36, 90)
    d.text((cx + 0.29 * cw, cy + 0.10 * ch), "300", font=font(int(ch * 0.42)),
           fill=(242, 248, 252, 255))
    d.text((cx + 0.55 * cw, cy + 0.52 * ch), "m", font=font(int(ch * 0.15)),
           fill=(198, 214, 230, 255))
    d.line([(cx + 0.64 * cw, cy + 0.16 * ch), (cx + 0.64 * cw, cy + 0.84 * ch)],
           fill=(220, 232, 242, 90), width=1)
    d.text((cx + 0.77 * cw, cy + 0.09 * ch), "18:42", font=font(int(ch * 0.24)),
           fill=(242, 248, 252, 255))
    d.text((cx + 0.77 * cw + 4, cy + 0.62 * ch), "ETA", font=font(int(ch * 0.11)),
           fill=(198, 214, 230, 255))

    # a ruler showing the two pods share a bottom edge
    bottom = sy + sh
    d.line([(sx, bottom + 10), (CARD[0] + CARD[2], bottom + 10)],
           fill=(120, 220, 150, 160), width=1)
    d.text((sx, bottom + 16), "shared bottom edge y=434  |  card 560x152, speed 228x116",
           font=font(14), fill=(120, 220, 150, 255))
    d.text((20, 10), "PMG guidance card | map shape / falloff bands untouched",
           font=font(18), fill=(230, 236, 244, 255))

    base.convert("RGB").save(out)
    print("wrote", out, base.size)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "guidance_card_preview.png")
