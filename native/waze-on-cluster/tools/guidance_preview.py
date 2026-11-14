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
TURN = (820, 56, 280, 64)      # top centre, single row
ARRIVAL = (820, 370, 280, 64)  # bottom centre, bottom edge y=434 as before


def font(size):
    for p in ("C:/Windows/Fonts/arialbd.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def cnfont(size):
    for p in ("C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simsun.ttc",
              "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc"):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return font(size)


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
    capsule(g, TURN)
    capsule(g, ARRIVAL)
    base = Image.alpha_composite(base, glass)

    d = ImageDraw.Draw(base)
    # speed pod
    sx, sy, sw, sh = SPEED
    d.text((sx + 62, sy + 20), "88", font=font(64), fill=(242, 248, 252, 255))
    d.text((sx + 158, sy + 66), "km/h", font=font(15), fill=(198, 214, 230, 255))

    # Top turn card: one row, arrow + distance + unit. No maneuver is
    # currently reported by PMG, so the arrow slot is left empty rather than
    # faking a straight-ahead instruction.
    tx, ty, tw, th = TURN
    d.text((tx + 0.28 * tw, ty + 0.16 * th), "8.3", font=font(int(th * 0.52)),
           fill=(242, 248, 252, 255))
    d.text((tx + 0.62 * tw, ty + 0.52 * th), "km", font=font(int(th * 0.24)),
           fill=(198, 214, 230, 255))

    # Bottom arrival card: one row, HH:MM + 到达 + NN min.
    ax, ay, aw, ah = ARRIVAL
    d.text((ax + 0.06 * aw, ay + 0.22 * ah), "00:31", font=font(int(ah * 0.40)),
           fill=(242, 248, 252, 255))
    d.text((ax + 0.44 * aw, ay + 0.30 * ah), "到达", font=cnfont(int(ah * 0.30)),
           fill=(242, 248, 252, 255))
    d.text((ax + 0.68 * aw, ay + 0.26 * ah), "24", font=font(int(ah * 0.34)),
           fill=(242, 248, 252, 255))
    d.text((ax + 0.83 * aw, ay + 0.52 * ah), "min", font=font(int(ah * 0.19)),
           fill=(198, 214, 230, 255))

    bottom = sy + sh
    d.line([(sx, bottom + 10), (ARRIVAL[0] + ARRIVAL[2], bottom + 10)],
           fill=(120, 220, 150, 160), width=1)
    d.text((sx, bottom + 16), "bottom edge y=434  |  both cards 280x64, speed 228x116, centred on x=960",
           font=font(14), fill=(120, 220, 150, 255))
    d.text((20, 10), "PMG turn + arrival cards | map shape / falloff bands untouched",
           font=font(18), fill=(230, 236, 244, 255))

    base.convert("RGB").save(out)
    print("wrote", out, base.size)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "guidance_card_preview.png")
