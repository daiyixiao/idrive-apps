# -*- coding: utf-8 -*-
"""Bake BMW's HUD-style *bent* maneuver arrows into a C bitmap table.

The MGU's RHMI set (Navigation_DirectionPfeile_Icon_V001_S01..S08.png) is a
compass of eight straight arrows -- that is what 2.0.19 baked, and it is not
the arrow the HUD shows. BMW's HUD/KOMBI maneuver arrow is a bent shape: a
vertical stem out of the bottom, an elbow, then a triangular head pointing
along the turn angle. On this unit the geometry lives in the navcore vector
library (gvStyleDB_MGU_ID7_BMW_ECE_VAR1/vectorgraphic/22_0003_HUDL7.xvp and
21_0002_CID_ALL.xvp), a proprietary PVX path container with no bitmap to
copy. The angles BMW uses -- 0 / 30 / 90 / 135 / 180 degrees, plus a ring for
a roundabout and a flag for the destination -- are also the ones the head
unit's own /var/opt/iteriodev-turnview/versions/0.7.0/card.js draws with.

So the arrows below are traced from those angles at 4x and baked as 4-bit
alpha. Keeping the alpha (not a 1-bit threshold) preserves the antialiased
edge when the icon is scaled into the glass card. Nothing is opened on the
car at run time; the table ships inside the binary.

  python _gen_maneuver_icons.py                    -> src/maneuver_icons.h
  python _gen_maneuver_icons.py --preview x.png   -> a contact sheet instead
"""
import io
import math
import os
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "src", "maneuver_icons.h")
W = H = 84
COUNT = 10
SS = 4                      # supersample factor
S = W * SS

# 96x96 design units -> the output bitmap.
U = float(S) / 96.0


def p(x, y):
    return (x * U, y * U)


def head(dr, x, y, dx, dy, size):
    """A filled triangular arrow head at (x,y), pointing along (dx,dy).

    The disc under the base welds the triangle to the 13-unit stroke: without
    it a sharp turn reads as a diagonal and a detached flag.
    """
    nx, ny = -dy, dx
    tip = (x + dx * size * 0.9, y + dy * size * 0.9)
    l = (x + nx * size * 0.75, y + ny * size * 0.75)
    r = (x - nx * size * 0.75, y - ny * size * 0.75)
    cx, cy = p(x, y)
    rad = 13 * U / 2.0
    dr.ellipse([cx - rad, cy - rad, cx + rad, cy + rad], fill=255)
    dr.polygon([p(*tip), p(*l), p(*r)], fill=255)


def bent(dr, kind, side):
    """Stem -> elbow -> head. side: -1 left, +1 right, 0 straight."""
    width = 13
    ang = {'straight': 0, 'slight': 30, '': 90, 'hard': 135}[kind]
    a = math.radians(ang)
    dx, dy = side * math.sin(a), -math.cos(a)
    # A sharp turn doubles back towards the stem. Give its diagonal enough
    # length and a smaller head so the triangle clears the vertical leg --
    # with the ordinary 22-unit arm the head swallowed the stem and read as
    # a flag instead of a hook.
    hard = (kind == 'hard')
    jy = 40 if hard else (54 if ang else 50)
    jx = 48.0
    length = 34 if hard else 22
    hsize = 18 if hard else 22
    ex, ey = jx + dx * length, jy + dy * length
    pts = [p(48, 88), p(jx, jy), p(ex, ey)]
    dr.line(pts, fill=255, width=int(round(width * U)), joint='curve')
    # A round cap on the stem's foot, BMW's arrow is not cut square.
    r = width * U / 2.0
    cx, cy = p(48, 88)
    dr.ellipse([cx - r, cy - r, cx + r, cy + r], fill=255)
    head(dr, ex, ey, dx, dy, hsize)


def uturn(dr, side):
    width = 13
    x0, x1 = 48 - side * 16, 48 + side * 16
    dr.line([p(x0, 92), p(x0, 40)], fill=255, width=int(round(width * U)))
    cx, cy = p(48, 40)
    rad = 16 * U
    box = [cx - rad, cy - rad, cx + rad, cy + rad]
    # The upper half of the ring (PIL: 180 = 9 o'clock, 270 = 12, 360 = 3),
    # bridging the two legs whatever side the turn comes back on.
    dr.arc(box, 180, 360, fill=255, width=int(round(width * U)))
    dr.line([p(x1, 40), p(x1, 58)], fill=255, width=int(round(width * U)))
    head(dr, x1, 60, 0, 1, 20)


def roundabout(dr, side):
    width = 13
    cx, cy = p(48, 44)
    rad = 23 * U
    box = [cx - rad, cy - rad, cx + rad, cy + rad]
    dr.arc(box, 0, 360, fill=255, width=int(round(width * U)))
    dr.line([p(48, 92), p(48, 68)], fill=255, width=int(round(width * U)))
    ex = 48 + side * 23 * 0.7071
    ey = 44 - 23 * 0.7071
    dr.line([p(ex, ey), p(ex + side * 14, ey - 14)], fill=255,
            width=int(round(width * U)))
    head(dr, ex + side * 16, ey - 16, side * 0.7071, -0.7071, 18)


def destination(dr):
    width = 11
    dr.line([p(30, 92), p(30, 14)], fill=255, width=int(round(width * U)))
    # A chequered flag: two rows of four squares, alternating.
    sq = 13
    for row in range(2):
        for col in range(4):
            if (row + col) & 1:
                continue
            x0, y0 = 30 + col * sq, 14 + row * sq
            dr.rectangle([p(x0, y0), p(x0 + sq, y0 + sq)], fill=255)


def draw(index):
    im = Image.new('L', (S, S), 0)
    dr = ImageDraw.Draw(im)
    if index == 0:
        bent(dr, 'straight', 0)
    elif index == 1:
        bent(dr, 'slight', 1)
    elif index == 2:
        bent(dr, '', 1)
    elif index == 3:
        bent(dr, 'hard', 1)
    elif index == 4:
        uturn(dr, 1)
    elif index == 5:
        bent(dr, 'hard', -1)
    elif index == 6:
        bent(dr, '', -1)
    elif index == 7:
        bent(dr, 'slight', -1)
    elif index == 8:
        roundabout(dr, 1)
    elif index == 9:
        destination(dr)
    im = im.resize((W, H), Image.LANCZOS)
    return list(im.tobytes())


NAMES = ['straight', 'slight right', 'right', 'hard right', 'uturn',
         'hard left', 'left', 'slight left', 'roundabout', 'destination']


def pack4(px):
    """84 px -> 42 bytes, high nibble first. 4 bits of alpha, 0..15."""
    row = []
    for x in range(0, W, 2):
        hi = (px[x] + 8) // 17
        lo = (px[x + 1] + 8) // 17
        row.append((hi << 4) | min(15, lo))
    return row


def emit(icons):
    lines = [
        "// SPDX-License-Identifier: GPL-3.0-or-later",
        "// Generated by _gen_maneuver_icons.py -- BMW HUD/KOMBI bent maneuver arrows.",
        "// The MGU keeps these as PVX vector paths in navcore, not as bitmaps;",
        "// see the generator for the source and the angles. 4 bits per pixel",
        "// (alpha / 17), two pixels a byte, high nibble left.",
        "// %d px -> %d bytes a row, %d rows -> %d bytes an icon." % (W, W // 2, H, W // 2 * H),
        "// Index order matches maneuver_icon_index() in speed_overlay.cpp.",
        "#ifndef WOC_MANEUVER_ICONS_H",
        "#define WOC_MANEUVER_ICONS_H",
        "",
        "#include <stdint.h>",
        "",
        "namespace woc {",
        "",
        "const uint32_t kManeuverIconW = %d;" % W,
        "const uint32_t kManeuverIconH = %d;" % H,
        "const uint32_t kManeuverIconRow = %d;" % (W // 2),
        "const uint32_t kManeuverIconCount = %d;" % COUNT,
        "",
        "/* 0 straight, 1 slight right, 2 right, 3 hard right, 4 U-turn,",
        " * 5 hard left, 6 left, 7 slight left, 8 roundabout, 9 destination. */",
        "static const uint8_t kManeuverIcons[%d][%d] = {" % (COUNT, W // 2 * H),
    ]
    for n, px in enumerate(icons):
        lines.append("    {  /* %d %s */" % (n, NAMES[n]))
        for y in range(H):
            row = pack4(px[y * W:(y + 1) * W])
            lines.append("        " + "".join("0x%02x," % b for b in row))
        lines.append("    },")
    lines += ["};", "", "}  // namespace woc", "", "#endif  // WOC_MANEUVER_ICONS_H", ""]
    io.open(OUT, "w", encoding="ascii", newline="\n").write("\n".join(lines))
    print("wrote %s (%d bytes)" % (OUT, os.path.getsize(OUT)))


def preview(icons, path):
    sheet = Image.new("L", (W * 5, H * 2), 40)
    for n, px in enumerate(icons):
        im = Image.frombytes("L", (W, H), bytes(bytearray(px)))
        sheet.paste(im, ((n % 5) * W, (n // 5) * H))
    sheet.save(path)
    print("wrote", path)


if __name__ == "__main__":
    ic = [draw(i) for i in range(COUNT)]
    if "--preview" in sys.argv:
        preview(ic, sys.argv[sys.argv.index("--preview") + 1])
    else:
        emit(ic)
