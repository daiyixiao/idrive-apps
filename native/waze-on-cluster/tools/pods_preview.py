#!/usr/bin/env python3
"""Preview the guidance / ETA glass pods over the ID7 inner-arc fullscreen map.

This is the local, no-car companion to contour_preview.py. It reads a shipped
vehicle profile (G08.conf by default), rasterises the same parametric arc,
stands in a decoded CarPlay frame with a maneuver card and an arrival-time bar
in the safe area, and composites the speed pod plus the two guidance pods on
top of the map exactly where the profile places them.

It answers one question before a build or an install: do the three glass cards
sit on the fullscreen centred map without covering each other or the dials?
Nothing here is uploaded to the car and no r8 mask is produced.

Usage:
    python pods_preview.py [--profile ../vehicles/G08.conf] [--out DIR]
"""
import argparse
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

from contour_preview import arc_alpha, dials, oem_overlay

PANEL_W, PANEL_H = 1920, 720
FRAME_W, FRAME_H = 1088, 480
SAFE = (286, 72, 504, 368)   # ICSafeAreaProvider, patch/carplay_patch.js


def keys(path):
    out = {}
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if "=" in line:
                k, v = line.split("=", 1)
                out[k.strip()] = v.strip()
    return out


def rect(text):
    return tuple(int(v) for v in text.split(","))


def font(size):
    for p in (r"C:\Windows\Fonts\msyh.ttc", r"C:\Windows\Fonts\arial.ttf",
              "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(p, size)
        except OSError:
            continue
    return ImageFont.load_default()


def phone_frame():
    """A stand-in for the decoded alternate-screen H.264 frame.

    The phone keeps its guidance UI inside the safe area: a maneuver card at
    its top, and an arrival-time / remaining bar along the bottom of the
    frame. Those are the two rects the profile's *_src keys cut back out.
    """
    im = Image.new("RGB", (FRAME_W, FRAME_H), (24, 46, 63))
    d = ImageDraw.Draw(im)
    for x in range(-FRAME_H, FRAME_W + FRAME_H, 96):
        d.line([(x, 0), (x + FRAME_H, FRAME_H)], fill=(35, 65, 87), width=2)
    for y in range(0, FRAME_H, 80):
        d.line([(0, y), (FRAME_W, y)], fill=(31, 58, 78), width=2)
    d.line([(520, 0), (520, 170), (672, 268), (672, FRAME_H)],
           fill=(86, 226, 190), width=10, joint="curve")
    d.polygon([(498, 170), (542, 170), (520, 132)], fill=(235, 245, 250))

    # The maneuver card, drawn by the phone at the top of the safe area.
    sx, sy, sw, sh = SAFE
    card = (sx, sy, sw, 128)
    d.rounded_rectangle([card[0], card[1], card[0] + card[2], card[1] + card[3]],
                        radius=18, fill=(28, 34, 44), outline=(92, 106, 124), width=2)
    d.polygon([(sx + 46, sy + 92), (sx + 46, sy + 54), (sx + 26, sy + 54),
               (sx + 70, sy + 16), (sx + 114, sy + 54), (sx + 94, sy + 54),
               (sx + 94, sy + 92)], fill=(126, 226, 255))
    f_big, f_small = font(46), font(26)
    d.text((sx + 138, sy + 24), "300 m", font=f_big, fill=(244, 249, 255))
    d.text((sx + 140, sy + 80), "Turn right · Renmin South Rd", font=f_small, fill=(186, 203, 220))

    # The bottom information bar: arrival time, remaining time, distance.
    d.rounded_rectangle([0, 400, FRAME_W - 1, FRAME_H - 1], radius=14, fill=(26, 33, 43))
    d.text((36, 418), "10:42", font=f_big, fill=(246, 250, 255))
    d.text((280, 418), "12 min", font=f_big, fill=(126, 226, 255))
    d.text((540, 418), "8.4 km", font=f_big, fill=(246, 250, 255))
    d.text((860, 424), "Waze", font=f_small, fill=(150, 168, 188))
    return im


def rounded_alpha(w, h, feather, opacity):
    """The pod's fixed r8 glass shape, as info_overlay_alpha() draws it."""
    ys, xs = np.mgrid[0:h, 0:w].astype(np.float64)
    r = max(1, min(feather, min(w, h) // 2))
    cx, cy = w / 2.0, h / 2.0
    ex, ey = w / 2.0 - r, h / 2.0 - r
    qx = np.abs(xs - cx) - ex
    qy = np.abs(ys - cy) - ey
    q = np.sqrt(np.maximum(qx, 0) ** 2 + np.maximum(qy, 0) ** 2)
    dd = r - q - np.minimum(np.maximum(qx, qy), 0)
    t = np.clip(dd, 0, r) / float(r)
    return (t * opacity).astype(np.uint8)


def smoke_tile(size, smoke):
    """Dark glass over a blurred sample of the map under the pod."""
    return Image.new("RGB", size, (int(18 + 42 * (100 - smoke) / 100.0),) * 3)


def draw_pod(panel, frame, pr, src, cfg, label):
    """One glass pod: smoke, then the phone's own card pixels at 1:1."""
    x, y, w, h = pr
    inset = cfg.get("inset", 8)
    alpha = rounded_alpha(w, h, cfg.get("feather", 16), cfg.get("alpha", 222))

    glass = smoke_tile((w, h), cfg.get("smoke", 62)).convert("RGBA")
    # The map the pod covers, blurred and darkened, stands in for speed_cover_window().
    under = panel.crop((x, y, x + w, y + h)).convert("RGB")
    under = under.filter(ImageFilter.GaussianBlur(cfg.get("blur", 8) / 3.0))
    keep = (100 - cfg.get("smoke", 62)) / 100.0
    under = under.point(lambda v, k=keep: int(v * k + 18 * (1 - k)))
    glass = Image.blend(glass.convert("RGB"), under, 0.55).convert("RGBA")

    sx, sy, sw, sh = src
    card = frame.crop((sx, sy, sx + sw, sy + sh)).resize((w - 2 * inset, h - 2 * inset),
                                                        Image.LANCZOS)
    glass.paste(card, (inset, inset))
    gd = ImageDraw.Draw(glass)
    if inset:   # inset 0 is edge to edge: no rim and no label over the card
        gd.rounded_rectangle([inset - 1, inset - 1, w - inset, h - inset], radius=10,
                             outline=(214, 230, 244, 160), width=1)
        gd.text((inset + 4, h - inset - 18), label, font=font(14), fill=(150, 174, 196, 190))

    glass.putalpha(Image.frombytes("L", (w, h), alpha.tobytes()))
    panel.paste(glass, (x, y), glass)


def draw_speed(panel, pr, cfg):
    x, y, w, h = pr
    alpha = rounded_alpha(w, h, cfg.get("feather", 14), cfg.get("alpha", 214))
    glass = Image.new("RGBA", (w, h), (206, 216, 230, 255))
    d = ImageDraw.Draw(glass)
    d.text((34, 12), "68", font=font(76), fill=(24, 32, 44, 255))
    d.text((150, 72), "km/h", font=font(18), fill=(60, 74, 92, 255))
    d.line([(14, 4), (w - 14, 4)], fill=(248, 252, 255, 230), width=2)
    glass.putalpha(Image.frombytes("L", (w, h), alpha.tobytes()))
    panel.paste(glass, (x, y), glass)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", default=os.path.join(here, "..", "vehicles", "G08.conf"))
    ap.add_argument("--out", default=".")
    a = ap.parse_args()
    k = keys(os.path.abspath(a.profile))
    qx, qy, qw, qh = rect(k["map_rect"])

    frame = phone_frame()
    alpha = arc_alpha(qw, qh, 374, 354, 408, 168)
    grey = Image.frombytes("L", (qw, qh), (alpha * 255).astype(np.uint8).tobytes())

    panel = dials().convert("RGBA")
    scaled = frame.resize((qw, qh), Image.LANCZOS).convert("RGBA")
    panel.paste(scaled, (qx, qy), grey)
    oem_overlay(panel)

    # The pods are independent overlay layers: they are NOT multiplied by the
    # arc's alpha, which is why the card at the top stays legible.
    for name, label in (("maneuver", "maneuver card"), ("eta", "arrival time")):
        if k.get(name + "_pod", "0") not in ("1", "true", "yes", "on"):
            continue
        cfg = {f: int(k.get("%s_pod_%s" % (name, f), d))
               for f, d in (("blur", 8), ("feather", 16), ("alpha", 222),
                            ("inset", 8), ("smoke", 62), ("fps", 5))}
        draw_pod(panel, frame, rect(k[name + "_pod_rect"]), rect(k[name + "_pod_src"]), cfg, label)
        print("%-9s pod  rect %-22s src %-20s inner %ux%u" %
              (name, k[name + "_pod_rect"], k[name + "_pod_src"],
               rect(k[name + "_pod_rect"])[2] - 2 * cfg["inset"],
               rect(k[name + "_pod_rect"])[3] - 2 * cfg["inset"]))

    if k.get("speed_pod", "0") == "1":
        draw_speed(panel, rect(k["speed_pod_rect"]),
                   {"feather": int(k.get("speed_pod_feather", 14)),
                    "alpha": int(k.get("speed_pod_alpha", 214))})
        print("speed     rect %s" % k["speed_pod_rect"])

    out = os.path.join(a.out, "pods-preview.png")
    panel.convert("RGB").save(out)
    print("quad      %ux%u at %u,%u, safe area %s" % (qw, qh, qx, qy, SAFE))
    print("wrote " + out)


if __name__ == "__main__":
    main()
