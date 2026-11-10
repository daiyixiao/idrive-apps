# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure the panel silhouette the shader actually draws.

The three candidates for cluster_mask() are implemented here line for line and
the 0.5 iso-line is bisected per column, exactly like the debug console does.
What comes out is the real boundary: slope and curvature along it, so a crease
(step in slope) or a shelf (step in curvature) is a number, not a feeling.

  A  warp + t^2            crease at the seam, curvature continuous
  B  warp + smoothstep     tangent continuous, curvature flips sign
  C  box + tangent-arc cap curvature jumps only at a tangent point

usage: python tools/shape_probe.py [--png out.png]
"""
import argparse
import math

import numpy as np

HX, HY = 794.0, 312.0          # map_rect 1588x624 / 2
R0 = 272.0                     # end circle radius
ARCH = 40.0
SMIN_K = 10.0


# ---------------------------------------------------------------- mask models
def clamp(v, a, b):
    return min(b, max(a, v))


def rrect(px, py, hx, hy, rx, ry):
    qx = (abs(px) - (hx - rx)) / rx
    qy = (abs(py) - (hy - ry)) / ry
    return (math.hypot(max(qx, 0.0), max(qy, 0.0))
            + min(max(qx, qy), 0.0) - 1.0) * min(rx, ry)


def smin(a, b, k):
    h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0)
    return b + (a - b) * h - k * h * (1.0 - h)


def mask_warp(px, py, ease, arch=ARCH, r0=R0):
    """Current model: pull the long edges in by easing(arch) and scale y."""
    ry = r0 * HY / max(HY - arch, 1.0)          # the old round-compensation
    edge = max(HX - r0, 1.0)
    t = min(abs(px) / edge, 1.0)
    pull = arch * (ease(t))
    sy = py * (HY / max(HY - pull, 1.0))
    d = rrect(px, sy, HX, HY, r0, ry)
    return clamp(0.5 - d, 0.0, 1.0)


def dome(arch=ARCH, r0=R0, hy=HY, hx=HX):
    """The arched long edge: an arc of radius R through the quad's top edge,
    internally tangent to the end circle. Returns (R, xt) or None."""
    hb = hy - arch                              # the box (and the end circle)
    if hy - r0 < 0.5 or abs(hb - r0) > 0.5:
        return None                             # no arch / not a circle end
    cx = hx - r0
    e = hy - hb + r0
    if e - r0 < 1e-6:
        return None
    R = (cx * cx + e * e - r0 * r0) / (2.0 * (e - r0))
    return R, min(cx * R / max(R - r0, 1e-6), hx)


def mask_cap(px, py, hx=HX, hy=HY, c=None, arch=ARCH):
    """Line-for-line mirror of cluster_mask() in kit/shape_mask.h."""
    c = c or {'trx': R0, 'try': R0, 'brx': R0, 'bry': R0}
    arch = clamp(arch, 0.0, hy - 2.0)
    bx, by = hx, max(hy - arch, 1.0)
    top = py < 0.0
    rx = clamp(c['trx'] if top else c['brx'], 0.5, bx)
    ry = clamp(c['try'] if top else c['bry'], 0.5, by)
    qx = (abs(px) - (bx - rx)) / rx
    qy = (abs(py) - (by - ry)) / ry
    d = (math.hypot(max(qx, 0.0), max(qy, 0.0))
         + min(max(qx, qy), 0.0) - 1.0) * min(rx, ry)
    apx, apy = abs(px), abs(py)
    m = clamp(0.5 - d, 0.0, 1.0)
    e = arch + ry
    if e - ry > 0.5 and ry > 0.5:
        cx = bx - rx
        R = (cx * cx + e * e - ry * ry) / (2.0 * (e - ry))
        xt = min(cx * R / max(R - ry, 1e-3), hx)
        if apx <= xt:
            sag = apx * apx / (R + math.sqrt(max(R * R - apx * apx, 0.0)))
            m = max(m, clamp(0.5 - (apy - (hy - sag)), 0.0, 1.0))
    return m



MODELS = {
    'A t2':         lambda x, y: mask_warp(x, y, lambda t: t * t),
    'B smoothstep': lambda x, y: mask_warp(x, y, lambda t: t * t * (3.0 - 2.0 * t)),
    'C arc-cap':    mask_cap,
}


def edge(mask, x, hy=HY, top=True):
    """Outermost |y| where the mask is still 0.5 (the drawn outline)."""
    s = -1.0 if top else 1.0
    f = lambda y: mask(x, s * y) - 0.5
    if f(hy) >= 0.0:
        return hy
    lo, hi = 0.0, hy
    for _ in range(40):
        m = 0.5 * (lo + hi)
        if f(m) >= 0.0:
            lo = m
        else:
            hi = m
    return 0.5 * (lo + hi)


def profile(mask, n=1000, xmax=HX - 70.0):
    """Only the top edge: past xmax the side turns vertical and the per-column
    bisection stops meaning anything."""
    xs = np.linspace(0.0, xmax, n)
    ys = np.array([edge(mask, x) for x in xs])
    return xs, ys


def curvature(x, y):
    """kappa = (x'y''-y'x'')/(x'^2+y'^2)^1.5 on the polyline, non-uniform x."""
    dx = np.gradient(x)
    dy = np.gradient(y)
    ddx = np.gradient(dx)
    ddy = np.gradient(dy)
    den = (dx * dx + dy * dy) ** 1.5
    return np.where(den > 0, (dx * ddy - dy * ddx) / np.maximum(den, 1e-12), 0.0)


def seam_report(mask, name, seam=HX - R0):
    xs, ys = profile(mask)
    k = curvature(xs, ys)
    sl = -np.gradient(ys, xs)          # height slope, y down -> positive = rising
    deg = np.degrees(np.arctan(sl))
    rad = np.where(np.abs(k) > 1e-9, 1.0 / np.abs(k), np.inf)
    # the seam bin itself is singular for every model: report both sides of it
    i = int(np.argmin(np.abs(xs - seam)))
    step = np.abs(np.diff(deg))
    dk = np.abs(np.diff(k))
    n = max(3, len(xs) // 60)
    med_step = np.array([step[max(0, i - n):i + n].max()])
    med_dk = np.array([dk[max(0, i - n):i + n].max()])
    print(f'{name:12s} apex h={ys[0]:7.2f}  h(seam)={ys[i]:7.2f}  '
          f'slope {deg[max(0, i - 8)]:6.2f} -> {deg[min(len(deg) - 1, i + 8)]:6.2f} deg  '
          f'R {rad[max(0, i - 8)]:6.0f} -> {rad[min(len(rad) - 1, i + 8)]:6.0f}')
    print(f'{"":12s} worst slope step {step[max(0, i - n):i + n].max():5.2f} deg   '
          f'worst dkappa {dk.max():9.2e} (global)   '
          f'R range {np.nanmin(rad):6.0f}..{np.nanmax(rad[rad < 1e6]):6.0f}')
    return xs, ys, k, None



def dump():
    """Same grid as tools/mask_dump.js, so the two can be diffed."""
    out = []
    for px in range(-800, 801, 25):
        for py in range(-330, 1, 10):
            out.append(f'{px},{py},{mask_cap(float(px), float(py)):.6f}')
    for px in (0, 100, 260, 400, 480, 520, 530, 545, 560, 563, 564, 600, 700, 794):
        for py in (-312, -300, -280, -272, -270, -260, -200, -100, 0):
            out.append(f'{px},{py},{mask_cap(float(px), float(py)):.6f}')
    print('\n'.join(out))


def shade(out):
    """Filled silhouettes, 1:1, plus a 6x zoom on the seam: what the eye
    actually sees rather than a slope table."""
    from PIL import Image, ImageDraw, ImageFont
    try:
        fnt = ImageFont.truetype('C:/Windows/Fonts/msyh.ttc', 15)
        fnt_s = ImageFont.truetype('C:/Windows/Fonts/msyh.ttc', 13)
    except OSError:
        fnt = fnt_s = None

    def text(d, xy, s, fill, small=False):
        d.text(xy, s, fill=fill, font=(fnt_s if small else fnt))

    X0, W = 24, 1560
    rows = [('B smoothstep', 'B  smoothstep —— 现在车上这份（先压平、再拐下去）', '#e8bd7c'),
            ('C arc-cap', 'C  tangent arc —— 这次改的（一路弧，切点接进端头圆）', '#5fd08a')]
    strip = 74                              # 1:1 strip: height 238..312
    ZX0, ZX1, ex = 440.0, 600.0, 6.0        # zoom: x 440..600 at 6x
    zw, zh = int((ZX1 - ZX0) * ex), int(62 * ex)
    H = 30 + len(rows) * (strip + 44 + zh + 54)
    img = Image.new('RGB', (W, H), '#0b0f14')
    d = ImageDraw.Draw(img)
    seam, R, xt = HX - R0, dome()[0], dome()[1]
    y = 24

    def guide(x, y0, h, lbl):
        d.line([(x, y0), (x, y0 + h)], fill='#33506a')
        text(d, (x + 4, y0 + 2), lbl, '#6d8ba8', True)
    for key, name, col in rows:
        m = MODELS[key]
        text(d, (X0, y), name, '#a9bccd')
        y += 20
        for i in range(int(W - 40)):
            h = edge(m, float(i))
            top = y + min(strip - 1, max(0, int(HY - h)))
            d.line([(X0 + i, top), (X0 + i, y + strip)], fill=col)
        d.line([(X0, y + strip), (X0 + W - 40, y + strip)], fill='#1d2833')
        for xx in (seam, xt):
            guide(X0 + xx, y, strip, '%.0f' % xx)
        y += strip + 10

        text(d, (X0, y), '接缝 6 倍放大（x %d..%d）' % (ZX0, ZX1), '#7f96ab', True)
        y += 18
        for i in range(zw):
            h = edge(m, ZX0 + i / ex)
            top = y + min(zh - 1, max(0, int((HY - h) * ex)))
            d.line([(X0 + i, top), (X0 + i, y + zh)], fill=col)
        d.rectangle([X0, y, X0 + zw, y + zh], outline='#1d2833')
        ring = y + int((HY - R0) * ex)
        d.line([(X0, ring), (X0 + zw, ring)], fill='#3b6ea5')
        text(d, (X0 + zw - 150, ring - 18), '端头圆顶点 272', '#4f86bf', True)
        for xx in (seam, xt):
            guide(X0 + (xx - ZX0) * ex, y, zh, '%.0f' % xx)
        y += zh + 34
    img.save(out)
    print('wrote ' + out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--png', default='build/shape-probe.png')
    ap.add_argument('--shade', default='')
    ap.add_argument('--dump', action='store_true')
    a = ap.parse_args()
    if a.dump:
        dump()
        return
    if a.shade:
        shade(a.shade)
        return

    rows = {}
    for name, m in MODELS.items():
        rows[name] = seam_report(m, name)

    # a few columns across the seam, so the shape of the join is visible
    print('\n x      ' + ''.join(f'{n:>14s}' for n in MODELS))
    for x in (440, 480, 505, 520, 530, 545, 560, 580, 610, 650):
        print(f'{x:4d}   ' + ''.join(
            f'{edge(MODELS[n], x):14.2f}' for n in MODELS))
    print('\n slope (deg, + = rising)')
    print(' x      ' + ''.join(f'{n:>14s}' for n in MODELS))
    for x in (440, 480, 505, 520, 530, 545, 560, 580, 610, 650):
        vals = []
        for n in MODELS:
            m = MODELS[n]
            e = 1.0
            vals.append(math.degrees(math.atan(
                -(edge(m, x + e) - edge(m, x - e)) / (2 * e))))
        print(f'{x:4d}   ' + ''.join(f'{v:14.2f}' for v in vals))

    try:
        from PIL import Image, ImageDraw
    except ImportError:
        print('\n(no Pillow: skipping plot)')
        return

    # ---- plot: top edge, then the curvature radius across the join
    W, H = 1400, 560
    img = Image.new('RGB', (W, H), '#0e1319')
    d = ImageDraw.Draw(img)
    colors = {'A t2': '#e0563f', 'B smoothstep': '#e8bd7c', 'C arc-cap': '#5fd08a'}

    def panel(x0, x1, h0, h1, ex, top, tag):
        d.text((20, top - 20), tag, fill='#8fa6bb')
        d.rectangle([20, top, W - 20, top + h1 * ex], outline='#1b2530')

        def sx(x):
            return 20 + (x - x0) / (x1 - x0) * (W - 40)

        def sy(h):
            return top + (h1 - h) * ex
        for gh in range(int(h0), int(h1) + 1, 10):
            d.line([(20, sy(gh)), (W - 20, sy(gh))], fill='#1b2530')
            d.text((2, sy(gh) - 5), str(gh), fill='#33465a')
        for name in MODELS:
            xs, ys, k, _ = rows[name]
            pts = [(sx(x), sy(h)) for x, h in zip(xs, ys) if x0 <= x <= x1]
            d.line(pts, fill=colors[name], width=2)
        return sx, sy

    # 1) the whole top edge, height x3
    sx, sy = panel(0, 800, 250, 315, 5, 46, 'top edge, full half-width, height x5')
    seam, R, xt = HX - R0, dome()[0], dome()[1]
    for xx, lbl in ((seam, 'ring apex 522'), (xt, 'tangent %.1f' % xt)):
        d.line([(sx(xx), 40), (sx(xx), 46 + 65 * 5)], fill='#3a4f63')
        d.text((sx(xx) + 4, 40), lbl, fill='#5d7b96')
    for i, name in enumerate(MODELS):
        d.text((40 + i * 190, 26), '■ ' + name, fill=colors[name])

    # 2) curvature radius across the join: a shelf is a ramp, a crease a spike
    top2, h2 = 420, 110
    d.text((20, top2 - 20), 'curvature radius along the edge (px, log)  x = 440..700',
           fill='#8fa6bb')
    d.rectangle([20, top2, W - 20, top2 + h2], outline='#1b2530')

    def lx(x):
        return 20 + (x - 440) / (700 - 440) * (W - 40)

    def ly(r):
        r = max(r, 100.0)
        return top2 + h2 - (math.log10(r) - 2.0) / (math.log10(20000) - 2.0) * h2
    for rr in (100, 300, 1000, 3000, 10000):
        d.line([(20, ly(rr)), (W - 20, ly(rr))], fill='#1b2530')
        d.text((2, ly(rr) - 5), str(rr), fill='#33465a')
    for name in MODELS:
        xs, ys, k, _ = rows[name]
        rad = [1.0 / abs(kk) if abs(kk) > 1e-12 else 1e6 for kk in k]
        pts = [(lx(x), ly(r)) for x, r in zip(xs, rad) if 440 <= x <= 700]
        d.line(pts, fill=colors[name], width=2)
    d.line([(lx(xt), top2), (lx(xt), top2 + h2)], fill='#3a4f63')
    d.text((lx(xt) + 4, top2 + 4), 'tangent', fill='#5d7b96')
    img.save(a.png)
    print(f'\nwrote {a.png}')


if __name__ == '__main__':
    main()
