# -*- coding: utf-8 -*-
"""Bake BMW iDrive 7 OEM-style vector maneuver arrows into a C bitmap table.

Draws 14 distinct maneuvers matching GuidanceTurn (straight, slight/90/hard
left & right, U-turn, Y-fork keep left/right, roundabout, highway exit,
highway merge, and checkered destination flag) at 8x supersampling with
bright active path (alpha 255) and dimmed inactive road context (alpha ~102,
6/15 in 4-bit alpha) so both dark-glass cluster cards and plate-less HUD
overlays render crisp OEM-style depth.

  python3 _gen_maneuver_icons.py                  -> src/maneuver_icons.h
  python3 _gen_maneuver_icons.py --preview x.png  -> a contact sheet instead
"""
import io
import math
import os
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "src", "maneuver_icons.h")
W = H = 84
COUNT = 14
SS = 8
S = W * SS
U = float(S) / 96.0

BRIGHT = 255
DIM = 102

NAMES = [
    'straight', 'slight right', 'right', 'hard right', 'uturn',
    'hard left', 'left', 'slight left', 'keep right', 'keep left',
    'roundabout', 'exit', 'merge', 'destination',
]


def pt(x, y):
    return (x * U, y * U)


def stroke_polyline(dr, pts, width, fill=BRIGHT, cap_start='flat', cap_end='round'):
    if len(pts) < 2:
        return
    r = (width * 0.5) * U
    for i in range(len(pts) - 1):
        x0, y0 = pts[i]
        x1, y1 = pts[i + 1]
        dx, dy = x1 - x0, y1 - y0
        ln = math.hypot(dx, dy)
        if ln < 1e-6:
            continue
        nx, ny = -dy / ln * (width * 0.5), dx / ln * (width * 0.5)
        poly = [
            pt(x0 + nx, y0 + ny),
            pt(x1 + nx, y1 + ny),
            pt(x1 - nx, y1 - ny),
            pt(x0 - nx, y0 - ny),
        ]
        dr.polygon(poly, fill=fill)
        if i > 0:
            cx, cy = pt(x0, y0)
            dr.ellipse([cx - r, cy - r, cx + r, cy + r], fill=fill)
    if cap_start == 'round':
        cx, cy = pt(*pts[0])
        dr.ellipse([cx - r, cy - r, cx + r, cy + r], fill=fill)
    if cap_end == 'round':
        cx, cy = pt(*pts[-1])
        dr.ellipse([cx - r, cy - r, cx + r, cy + r], fill=fill)


def arc_pts(cx, cy, rad, a0_deg, a1_deg, steps=36):
    out = []
    for i in range(steps + 1):
        a = math.radians(a0_deg + (a1_deg - a0_deg) * (i / float(steps)))
        out.append((cx + rad * math.cos(a), cy + rad * math.sin(a)))
    return out


def quad_bezier(p0, p1, p2, steps=28):
    out = []
    for i in range(steps + 1):
        t = i / float(steps)
        mt = 1.0 - t
        x = mt * mt * p0[0] + 2 * mt * t * p1[0] + t * t * p2[0]
        y = mt * mt * p0[1] + 2 * mt * t * p1[1] + t * t * p2[1]
        out.append((x, y))
    return out


def cubic_bezier(p0, p1, p2, p3, steps=32):
    out = []
    for i in range(steps + 1):
        t = i / float(steps)
        mt = 1.0 - t
        x = (mt**3)*p0[0] + 3*(mt**2)*t*p1[0] + 3*mt*(t**2)*p2[0] + (t**3)*p3[0]
        y = (mt**3)*p0[1] + 3*(mt**2)*t*p1[1] + 3*mt*(t**2)*p2[1] + (t**3)*p3[1]
        out.append((x, y))
    return out


def arrow_head(dr, bx, by, dx, dy, length=21.0, half_w=14.5, fill=BRIGHT, notch=2.5):
    ln = math.hypot(dx, dy)
    dx, dy = dx / ln, dy / ln
    nx, ny = -dy, dx
    tip = (bx + dx * length, by + dy * length)
    left = (bx - dx * notch + nx * half_w, by - dy * notch + ny * half_w)
    right = (bx - dx * notch - nx * half_w, by - dy * notch - ny * half_w)
    base = (bx + dx * 0.5, by + dy * 0.5)
    dr.polygon([pt(*tip), pt(*left), pt(*base), pt(*right)], fill=fill)


def draw_straight(dr):
    stroke_polyline(dr, [(48, 88), (48, 30)], width=13.0, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, 48, 30, 0, -1, length=23.0, half_w=16.0, fill=BRIGHT, notch=2.0)


def draw_slight(dr, side):
    sx = 48.0 - side * 10.0
    stroke_polyline(dr, [(sx, 62), (sx, 14)], width=9.5, fill=DIM, cap_start='round', cap_end='flat')
    ang = math.radians(32.0)
    dx, dy = side * math.sin(ang), -math.cos(ang)
    p0 = (sx, 64.0)
    p1 = (sx, 48.0)
    p2 = (sx + dx * 20.0, 48.0 + dy * 20.0)
    curve = [(sx, 88.0)] + quad_bezier(p0, p1, p2, 24)
    ex, ey = p2[0] + dx * 8.0, p2[1] + dy * 8.0
    curve.append((ex, ey))
    stroke_polyline(dr, curve, width=12.5, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, ex, ey, dx, dy, length=20.0, half_w=14.0, fill=BRIGHT, notch=2.0)


def draw_turn90(dr, side):
    sx = 48.0 - side * 14.0
    stroke_polyline(dr, [(sx, 54), (sx, 14)], width=9.5, fill=DIM, cap_start='round', cap_end='flat')
    rad = 18.0
    cy = 56.0
    cx = sx + side * rad
    arc = arc_pts(cx, cy, rad, 180, 270, 28) if side > 0 else arc_pts(cx, cy, rad, 0, -90, 28)
    ex = cx + side * 12.0
    ey = cy - rad
    stroke_polyline(dr, [(sx, 88.0)] + arc + [(ex, ey)], width=12.5, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, ex, ey, side, 0, length=21.0, half_w=14.5, fill=BRIGHT, notch=2.0)


def draw_hard(dr, side):
    sx = 48.0 - side * 16.0
    stroke_polyline(dr, [(sx, 44), (sx, 12)], width=9.5, fill=DIM, cap_start='round', cap_end='flat')
    rad = 14.0
    cy = 44.0
    cx = sx + side * rad
    arc = arc_pts(cx, cy, rad, 180, 315, 32) if side > 0 else arc_pts(cx, cy, rad, 0, -135, 32)
    ang = math.radians(135.0)
    dx, dy = side * math.sin(ang), -math.cos(ang)
    lx, ly = arc[-1]
    ex, ey = lx + dx * 20.0, ly + dy * 20.0
    stroke_polyline(dr, [(sx, 88.0)] + arc + [(ex, ey)], width=12.0, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, ex, ey, dx, dy, length=18.5, half_w=13.2, fill=BRIGHT, notch=2.0)


def draw_uturn(dr, side=-1):
    x_in = 48.0 - side * 15.0
    x_out = 48.0 + side * 15.0
    stroke_polyline(dr, [(x_in, 40), (x_in, 12)], width=9.0, fill=DIM, cap_start='round', cap_end='flat')
    cx, cy, rad = 48.0, 40.0, 15.0
    arc = arc_pts(cx, cy, rad, 0, -180, 36) if side < 0 else arc_pts(cx, cy, rad, 180, 360, 36)
    stroke_polyline(dr, [(x_in, 88.0)] + arc + [(x_out, 58.0)], width=12.0, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, x_out, 58.0, 0, 1, length=19.5, half_w=13.8, fill=BRIGHT, notch=2.0)


def draw_keep(dr, side):
    ang_p = math.radians(28.0)
    dxp, dyp = -side * math.sin(ang_p), -math.cos(ang_p)
    p_curve = quad_bezier((48.0, 66.0), (48.0, 50.0), (48.0 + dxp * 22.0, 50.0 + dyp * 22.0), 24)
    p_end = (p_curve[-1][0] + dxp * 12.0, p_curve[-1][1] + dyp * 12.0)
    stroke_polyline(dr, p_curve + [p_end], width=9.5, fill=DIM, cap_start='round', cap_end='flat')

    ang_a = math.radians(28.0)
    dxa, dya = side * math.sin(ang_a), -math.cos(ang_a)
    a_curve = [(48.0, 88.0)] + quad_bezier((48.0, 66.0), (48.0, 50.0), (48.0 + dxa * 20.0, 50.0 + dya * 20.0), 24)
    ex, ey = a_curve[-1][0] + dxa * 7.0, a_curve[-1][1] + dya * 7.0
    a_curve.append((ex, ey))
    stroke_polyline(dr, a_curve, width=12.5, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, ex, ey, dxa, dya, length=20.0, half_w=14.0, fill=BRIGHT, notch=2.0)


def draw_roundabout(dr):
    cx, cy, rad = 44.0, 49.0, 19.0
    stroke_polyline(dr, arc_pts(cx, cy, rad, 0, 360, 72), width=9.2, fill=DIM, cap_start='round', cap_end='round')
    stroke_polyline(dr, [(cx - rad, cy), (cx - rad - 12.0, cy)], width=8.2, fill=DIM, cap_start='round', cap_end='flat')
    stroke_polyline(dr, [(cx, cy - rad), (cx, cy - rad - 12.0)], width=8.2, fill=DIM, cap_start='round', cap_end='flat')

    entry_stem = [(cx, 88.0), (cx, cy + rad)]
    bright_arc = arc_pts(cx, cy, rad, 90, -38, 40)
    exit_ang = math.radians(-38.0)
    dx, dy = math.cos(exit_ang), math.sin(exit_ang)
    ex0, ey0 = cx + rad * dx, cy + rad * dy
    ex1, ey1 = ex0 + dx * 15.0, ey0 + dy * 15.0
    stroke_polyline(dr, entry_stem + bright_arc + [(ex1, ey1)], width=11.8, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, ex1, ey1, dx, dy, length=18.0, half_w=13.0, fill=BRIGHT, notch=2.0)


def draw_exit(dr):
    hx = 29.0
    stroke_polyline(dr, [(hx, 88.0), (hx, 24.0)], width=9.2, fill=DIM, cap_start='flat', cap_end='flat')
    arrow_head(dr, hx, 24.0, 0, -1, length=14.0, half_w=10.0, fill=DIM, notch=1.5)

    ang = math.radians(48.0)
    dx, dy = math.sin(ang), -math.cos(ang)
    curve = [(hx, 88.0)] + quad_bezier((hx, 70.0), (hx, 52.0), (hx + dx * 28.0, 52.0 + dy * 28.0), 28)
    ex, ey = curve[-1][0] + dx * 12.0, curve[-1][1] + dy * 12.0
    curve.append((ex, ey))
    stroke_polyline(dr, curve, width=12.0, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, ex, ey, dx, dy, length=19.5, half_w=13.8, fill=BRIGHT, notch=2.0)


def draw_merge(dr):
    mx = 46.0
    dim_curve = cubic_bezier((mx - 16.0, 88.0), (mx - 16.0, 66.0), (mx, 60.0), (mx, 40.0), 28)
    stroke_polyline(dr, dim_curve, width=9.2, fill=DIM, cap_start='flat', cap_end='round')

    bright_curve = cubic_bezier((mx + 18.0, 88.0), (mx + 18.0, 64.0), (mx, 58.0), (mx, 36.0), 32) + [(mx, 29.0)]
    stroke_polyline(dr, bright_curve, width=12.0, fill=BRIGHT, cap_start='flat', cap_end='flat')
    arrow_head(dr, mx, 29.0, 0, -1, length=21.0, half_w=14.5, fill=BRIGHT, notch=2.0)


def draw_destination(dr):
    px = 26.0
    stroke_polyline(dr, [(px, 86.0), (px, 14.0)], width=7.5, fill=BRIGHT, cap_start='round', cap_end='round')
    stroke_polyline(dr, [(px - 10.0, 86.0), (px + 10.0, 86.0)], width=5.5, fill=DIM, cap_start='round', cap_end='round')
    fx0, fy0 = px + 5.0, 15.0
    sq = 12.5
    for r in range(3):
        for c in range(4):
            x0, y0 = fx0 + c * sq, fy0 + r * sq
            fill = BRIGHT if ((r + c) % 2 == 0) else DIM
            dr.rectangle([pt(x0, y0), pt(x0 + sq, y0 + sq)], fill=fill)


def draw(index):
    im = Image.new('L', (S, S), 0)
    dr = ImageDraw.Draw(im)
    if index == 0:
        draw_straight(dr)
    elif index == 1:
        draw_slight(dr, 1)
    elif index == 2:
        draw_turn90(dr, 1)
    elif index == 3:
        draw_hard(dr, 1)
    elif index == 4:
        draw_uturn(dr, -1)
    elif index == 5:
        draw_hard(dr, -1)
    elif index == 6:
        draw_turn90(dr, -1)
    elif index == 7:
        draw_slight(dr, -1)
    elif index == 8:
        draw_keep(dr, 1)
    elif index == 9:
        draw_keep(dr, -1)
    elif index == 10:
        draw_roundabout(dr)
    elif index == 11:
        draw_exit(dr)
    elif index == 12:
        draw_merge(dr)
    elif index == 13:
        draw_destination(dr)
    im = im.resize((W, H), Image.LANCZOS)
    return list(im.tobytes())


def pack4(px):
    row = []
    for x in range(0, W, 2):
        hi = min(15, (px[x] + 8) // 17)
        lo = min(15, (px[x + 1] + 8) // 17)
        row.append((hi << 4) | lo)
    return row


def emit(icons):
    lines = [
        "// SPDX-License-Identifier: GPL-3.0-or-later",
        "// Generated by _gen_maneuver_icons.py -- BMW iDrive 7 OEM-style vector maneuver arrows.",
        "// Features bright active route (alpha 255) + dimmed inactive road context (alpha ~102)",
        "// with smooth circular/Bezier bends and dedicated keep/exit/merge/roundabout shapes.",
        "// 4 bits per pixel (alpha / 17), two pixels a byte, high nibble left.",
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
        " * 5 hard left, 6 left, 7 slight left, 8 keep right, 9 keep left,",
        " * 10 roundabout, 11 exit, 12 merge, 13 destination. */",
        "static const uint8_t kManeuverIcons[%d][%d] = {" % (COUNT, W // 2 * H),
    ]
    for n, px in enumerate(icons):
        lines.append("  { /* %d %s */" % (n, NAMES[n]))
        for y in range(H):
            row = pack4(px[y * W:(y + 1) * W])
            lines.append("    " + "".join("0x%02x," % b for b in row))
        lines.append("  },")
    lines += ["};", "", "} // namespace woc", "", "#endif // WOC_MANEUVER_ICONS_H", ""]
    io.open(OUT, "w", encoding="ascii", newline="\n").write("\n".join(lines))
    print("wrote %s (%d bytes)" % (OUT, os.path.getsize(OUT)))


def preview(icons, path):
    sheet = Image.new("L", (W * 7, H * 2), 40)
    for n, px in enumerate(icons):
        im = Image.frombytes("L", (W, H), bytes(bytearray(px)))
        sheet.paste(im, ((n % 7) * W, (n // 7) * H))
    sheet.save(path)
    print("wrote", path)


if __name__ == "__main__":
    ic = [draw(i) for i in range(COUNT)]
    if "--preview" in sys.argv:
        preview(ic, sys.argv[sys.argv.index("--preview") + 1])
    else:
        emit(ic)
