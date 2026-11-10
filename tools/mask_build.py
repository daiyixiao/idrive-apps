#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""mask_build.py - build the cluster silhouette mask from a stock-cluster photo.

The renderer's own mask is parametric: a rounded rectangle with two corner
pairs and a symmetrical arch. The stock cluster is close to that family but
not inside it, so the map panel clipped by the parametric mask always shows a
corner of the bezel. Here the outline comes from a straight-on photo:

  1. a quadrilateral is fitted over the visible display (the photo is taken
     slightly off-axis, so its top edge is not level);
  2. the stock outline is fitted as a rounded box *in the quad's own
     coordinates*, so the camera's tilt is removed rather than baked in;
  3. the outline is rasterised in those coordinates straight to the panel's
     1920x720 scene, inset by a margin and feathered, and written as an 8-bit
     alpha mask the renderer samples (one r8 asset bound to the video quad).

  python tools/mask_build.py --photo "C:/.../标准仪表.png" --tune
  python tools/mask_build.py --photo ... --inset 10 --feather 14

--tune refits and writes an overlay PNG so the fit can be checked by eye;
without it the parameters saved next to the mask are reused.
"""
import argparse
import json
import math
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
SW, SH = 1920, 720          # the panel's scene size
SS = 2                      # supersample factor when rasterising

CORNERS = ("tl", "tr", "br", "bl")


class Shape:
    """A rounded box in a quadrilateral's own coordinates.

    c[tl/tr/br/bl] are photo px; rtx/rty/rbx/rby and arch_t/arch_b are
    fractions of the quad's half width / half height, so they survive the
    quad moving. points(local=True) gives the outline in -1..1 coordinates,
    which is exactly the rectified display space the mask wants."""

    KEYS = ("tl.x", "tl.y", "tr.x", "tr.y", "br.x", "br.y", "bl.x", "bl.y",
            "rtx", "rty", "rbx", "rby", "arch_t", "arch_b")
    # The arch IS fitted, top and bottom apart: the G08's bezel is not a
    # straight-edged capsule -- both edges bow, and by different amounts. A
    # quad fitted to four corners cannot express that, so the optimiser walks
    # the two arches too (negative: the edge bulges out at the centre).
    FIT_KEYS = ("tl.x", "tl.y", "tr.x", "tr.y", "br.x", "br.y", "bl.x", "bl.y",
                "rtx", "rty", "rbx", "rby", "arch_t", "arch_b")

    def __init__(self, c=None, r=None, arch=None):
        self.c = {k: list(v) for k, v in (c or {
            "tl": (0, 0), "tr": (10, 0), "br": (10, 10), "bl": (0, 10)}).items()}
        self.r = dict(r or {"rtx": 0.2, "rty": 0.9, "rbx": 0.1, "rby": 0.6})
        self.arch = dict(arch or {"arch_t": 0.0, "arch_b": 0.0})

    # -- flat access, so the optimiser can walk every parameter uniformly
    def get(self, k):
        if "." in k:
            a, b = k.split(".")
            return self.c[a][0 if b == "x" else 1]
        if k in self.r:
            return self.r[k]
        return self.arch[k]

    def set(self, k, v):
        if "." in k:
            a, b = k.split(".")
            self.c[a][0 if b == "x" else 1] = v
        elif k in self.r:
            self.r[k] = v
        else:
            self.arch[k] = v

    def copy(self):
        return Shape(self.c, self.r, self.arch)

    # -- geometry
    def quad(self):
        return [tuple(self.c[k]) for k in CORNERS]

    def warp(self, u, v):
        """Local (-1..1, -1..1) -> photo px, bilinear in the quad."""
        tl, tr, br, bl = (self.c["tl"], self.c["tr"], self.c["br"], self.c["bl"])
        fx, fy = (u + 1) / 2.0, (v + 1) / 2.0
        x = ((1 - fx) * (1 - fy) * tl[0] + fx * (1 - fy) * tr[0] +
             fx * fy * br[0] + (1 - fx) * fy * bl[0])
        y = ((1 - fx) * (1 - fy) * tl[1] + fx * (1 - fy) * tr[1] +
             fx * fy * br[1] + (1 - fx) * fy * bl[1])
        return x, y

    def local_points(self, n_corner=40, n_edge=40):
        rtx, rty = self.r["rtx"], self.r["rty"]
        rbx, rby = self.r["rbx"], self.r["rby"]
        at, ab = self.arch["arch_t"], self.arch["arch_b"]

        def vt(u):
            return -1.0 + at * (1.0 - u * u)

        def vb(u):
            return 1.0 - ab * (1.0 - u * u)

        pts = []
        for i in range(n_edge):
            u = -1 + rtx + (2 - 2 * rtx) * i / (n_edge - 1)
            pts.append((u, vt(u)))
        cu, cv = 1 - rtx, -1 + rty
        for i in range(1, n_corner + 1):
            t = -math.pi / 2 + (math.pi / 2) * i / n_corner
            pts.append((cu + rtx * math.cos(t), cv + rty * math.sin(t)))
        for i in range(1, 12):
            pts.append((1.0, (-1 + rty) + (2 - rty - rby) * i / 12))
        cu, cv = 1 - rbx, 1 - rby
        for i in range(1, n_corner + 1):
            t = (math.pi / 2) * i / n_corner
            pts.append((cu + rbx * math.cos(t), cv + rby * math.sin(t)))
        for i in range(n_edge):
            u = 1 - rbx - (2 - rbx - rbx) * i / (n_edge - 1)
            pts.append((u, vb(u)))
        cu, cv = -1 + rbx, 1 - rby
        for i in range(1, n_corner + 1):
            t = math.pi / 2 + (math.pi / 2) * i / n_corner
            pts.append((cu + rbx * math.cos(t), cv + rby * math.sin(t)))
        for i in range(1, 12):
            pts.append((-1.0, (1 - rby) - (2 - rby - rty) * i / 12))
        cu, cv = -1 + rtx, -1 + rty
        for i in range(1, n_corner + 1):
            t = math.pi + (math.pi / 2) * i / n_corner
            pts.append((cu + rtx * math.cos(t), cv + rty * math.sin(t)))
        return np.array(pts, dtype=np.float64)

    def photo_points(self, **kw):
        lp = self.local_points(**kw)
        return np.array([self.warp(u, v) for u, v in lp])


def normals(pts):
    d = np.roll(pts, -1, axis=0) - np.roll(pts, 1, axis=0)
    ln = np.hypot(d[:, 0], d[:, 1]) + 1e-9
    return np.stack([-d[:, 1] / ln, d[:, 0] / ln], axis=1)


def bilinear(img, xy):
    h, w = img.shape
    x = np.clip(xy[:, 0], 0, w - 1.001)
    y = np.clip(xy[:, 1], 0, h - 1.001)
    x0 = np.floor(x).astype(int)
    y0 = np.floor(y).astype(int)
    fx, fy = x - x0, y - y0
    return (img[y0, x0] * (1 - fx) * (1 - fy) + img[y0, x0 + 1] * fx * (1 - fy) +
            img[y0 + 1, x0] * (1 - fx) * fy + img[y0 + 1, x0 + 1] * fx * fy)


def score(shape, gray, base, lam):
    a = (abs(shape.c["tr"][0] - shape.c["tl"][0]) + abs(shape.c["br"][0] - shape.c["bl"][0])) / 2
    b = (abs(shape.c["bl"][1] - shape.c["tl"][1]) + abs(shape.c["br"][1] - shape.c["tr"][1])) / 2
    if a < 300 or b < 150:
        return False, 0.0
    if not (0.0 <= shape.r["rtx"] <= 1.0 and 0.0 <= shape.r["rbx"] <= 1.0):
        return False, 0.0
    if not (0.0 <= shape.r["rty"] <= 1.0 and 0.0 <= shape.r["rby"] <= 1.0):
        return False, 0.0
    # A bowed edge, either way: a quarter of the half height is already
    # absurd, and letting the optimiser roam further only finds noise.
    if not (-0.25 <= shape.arch["arch_t"] <= 0.25 and -0.25 <= shape.arch["arch_b"] <= 0.25):
        return False, 0.0
    pts = shape.photo_points(n_corner=28, n_edge=28)
    n = normals(pts)
    inside = bilinear(gray, pts - n * 4.0)
    outside = bilinear(gray, pts + n * 4.0)
    # An edge wants a big step across the contour, whichever way it turns:
    # the bezel reads bright from inside, its shadow dark.
    edge = np.abs(outside - inside).mean()
    dev = 0.0
    for k in CORNERS:
        dev += ((shape.c[k][0] - base.c[k][0]) / 400.0) ** 2
        dev += ((shape.c[k][1] - base.c[k][1]) / 400.0) ** 2
    dev += sum((shape.r[k] - base.r[k]) ** 2 * 0.4
               for k in ("rtx", "rty", "rbx", "rby"))
    dev += sum((shape.arch[k] - base.arch[k]) ** 2 * 0.4 for k in ("arch_t", "arch_b"))
    return True, float(edge - lam * dev)


def fit(shape, gray, steps=(10, 6, 4, 2, 1), lam=6.0):
    base = shape.copy()
    best = shape.copy()
    best_score = score(best, gray, base, lam)[1]
    scales = {"rtx": 0.02, "rty": 0.02, "rbx": 0.02, "rby": 0.02,
              "arch_t": 0.01, "arch_b": 0.01}
    for st in steps:
        improved = True
        while improved:
            improved = False
            for k in Shape.FIT_KEYS:
                d = st * scales.get(k, 1.0)
                for s in (+d, -d):
                    trial = best.copy()
                    trial.set(k, trial.get(k) + s)
                    ok, sc = score(trial, gray, base, lam)
                    if ok and sc > best_score + 1e-9:
                        best, best_score = trial, sc
                        improved = True
    return best, best_score


# ------------------------------------------------------- rasterising the mask
def rasterise(shape, w=SW, h=SH, ss=SS):
    """The outline in the quad's own coordinates: straight into the mask."""
    lp = shape.local_points(n_corner=64, n_edge=64)
    xy = [((u + 1) / 2 * w * ss, (v + 1) / 2 * h * ss) for u, v in lp]
    img = Image.new("L", (w * ss, h * ss), 0)
    ImageDraw.Draw(img).polygon(xy, fill=255)
    return np.asarray(img) > 127


def edt(mask):
    """Distance (px) from every inside pixel to the nearest outside pixel."""
    inf = 1e20
    f = np.where(mask, inf, 0.0)

    def d1(vals):
        n = len(vals)
        d = np.empty(n)
        v = np.zeros(n, dtype=int)
        z = np.zeros(n + 1)
        k = 0
        v[0] = 0
        z[0] = -inf
        z[1] = inf
        for q in range(1, n):
            while True:
                s = ((vals[q] + q * q) - (vals[v[k]] + v[k] * v[k])) / (2.0 * q - 2.0 * v[k])
                if s <= z[k]:
                    k -= 1
                else:
                    break
            k += 1
            v[k] = q
            z[k] = s
            z[k + 1] = inf
        k = 0
        for q in range(n):
            while z[k + 1] < q:
                k += 1
            d[q] = (q - v[k]) ** 2 + vals[v[k]]
        return d

    for ax in (0, 1):
        f = np.apply_along_axis(d1, ax, f)
    return np.sqrt(np.maximum(f, 0.0))


def smoothstep(t):
    t = np.clip(t, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def build_mask(shape, inset, feather, w=SW, h=SH, ss=SS):
    inside = rasterise(shape, w, h, ss)
    d = edt(inside) / ss
    alpha = smoothstep((d - inset) / max(feather, 0.01))
    alpha[~inside] = 0.0
    img = Image.fromarray((np.clip(alpha, 0, 1) * 255.0 + 0.5).astype(np.uint8), "L")
    if ss > 1:
        img = img.resize((w, h), Image.LANCZOS)
    return img


def main():
    ap = argparse.ArgumentParser(description="cluster silhouette mask builder")
    ap.add_argument("--photo", required=True)
    ap.add_argument("--quad", default="",
                    help="tl,tr,br,bl as x:y;x:y;x:y;x:y (photo px)")
    ap.add_argument("--out", default=os.path.join(ROOT, "native", "waze-on-cluster",
                                                  "masks", "G08.png"))
    ap.add_argument("--params", default="")
    ap.add_argument("--r8", default="",
                    help="also write a raw 8-bit mask this size (e.g. 960x360), "
                         "the form the head unit reads")
    ap.add_argument("--inset", type=int, default=10)
    ap.add_argument("--feather", type=int, default=14)
    ap.add_argument("--tune", action="store_true")
    ap.add_argument("--overlay", default="")
    args = ap.parse_args()

    photo = Image.open(args.photo).convert("L")
    gray = np.asarray(photo.filter(ImageFilter.GaussianBlur(2))).astype(np.float64)
    W, H = photo.size
    params_path = args.params or (os.path.splitext(args.out)[0] + ".json")

    if not args.tune and os.path.exists(params_path):
        d = json.load(open(params_path, encoding="utf-8"))
        shape = Shape(d["corners"], d["radii"], d["arch"])
    else:
        if args.quad:
            vals = [tuple(float(v) for v in p.split(":")) for p in args.quad.split(";")]
            shape = Shape(dict(zip(CORNERS, vals)))
        else:
            shape = Shape({
                "tl": (W * 0.128, H * 0.287), "tr": (W * 0.883, H * 0.267),
                "br": (W * 0.883, H * 0.694), "bl": (W * 0.128, H * 0.700)},
                {"rtx": 0.20, "rty": 0.92, "rbx": 0.10, "rby": 0.62})
        if args.tune:
            shape, sc = fit(shape, gray)
            print(f"fit score {sc:.2f}")

    if args.tune:
        d = {"corners": {k: list(v) for k, v in shape.c.items()},
             "radii": shape.r, "arch": shape.arch}
        os.makedirs(os.path.dirname(params_path) or ".", exist_ok=True)
        with open(params_path, "w", encoding="utf-8") as f:
            json.dump(d, f, indent=2)
        print(json.dumps(d, indent=2))
        ov = args.overlay or os.path.splitext(args.out)[0] + "-fit.png"
        os.makedirs(os.path.dirname(ov) or ".", exist_ok=True)
        rgb = Image.open(args.photo).convert("RGB")
        dr = ImageDraw.Draw(rgb)
        pts = [tuple(p) for p in shape.photo_points(n_corner=64, n_edge=64)]
        dr.line(pts + [pts[0]], fill=(0, 255, 120), width=6)
        q = shape.quad()
        dr.line(q + [q[0]], fill=(56, 189, 248), width=3)
        rgb.resize((rgb.width // 2, rgb.height // 2)).save(ov)
        print("overlay", ov)

    mask = build_mask(shape, args.inset, args.feather)
    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    mask.save(args.out)
    if args.r8:
        rw, rh = (int(v) for v in args.r8.lower().split("x"))
        small = build_mask(shape, args.inset, args.feather, w=rw, h=rh, ss=3)
        raw = os.path.splitext(args.out)[0] + ".r8"
        with open(raw, "wb") as f:
            f.write(np.asarray(small, dtype=np.uint8).tobytes())
        small.save(os.path.splitext(args.out)[0] + "-%dx%d.png" % (rw, rh))
        print("r8", raw, rw, "x", rh, (rw * rh), "bytes")
    prev = Image.new("RGB", (SW, SH), (5, 7, 10))
    a = np.asarray(mask).astype(np.float64) / 255.0
    rgb = np.stack([np.full_like(a, 56) * a + 5 * (1 - a),
                    np.full_like(a, 189) * a + 7 * (1 - a),
                    np.full_like(a, 248) * a + 10 * (1 - a)], axis=2)
    Image.fromarray(rgb.astype(np.uint8)).save(os.path.splitext(args.out)[0] + "-preview.png")
    print("mask", args.out, mask.size, "inset", args.inset, "feather", args.feather)


if __name__ == "__main__":
    main()
