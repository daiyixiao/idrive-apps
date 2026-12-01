#!/usr/bin/env python3
"""A one-off mockup: the speed pod's background as liquid glass.

Renders the current smoke-glass speed pod and a liquid-glass variant over the
same fullscreen arc map, stacks both, and writes one comparison PNG. Nothing
touches the car; the engine change (speed_overlay.cpp) comes only after the
look is chosen.
"""
import os
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

from pods_preview import keys, rect, phone_frame, rounded_alpha, draw_speed, font
from contour_preview import arc_alpha, dials, oem_overlay

HERE = os.path.dirname(os.path.abspath(__file__))
PROFILE = os.path.join(HERE, "..", "vehicles", "G08.conf")
OUT = r"D:\BMWAPPDEV\FullMapOnClusterNew\_liquid_speed_preview.png"


def base_panel():
    """The fullscreen centred map on the dials, exactly as pods_preview builds it."""
    k = keys(PROFILE)
    qx, qy, qw, qh = rect(k["map_rect"])
    frame = phone_frame()
    alpha = arc_alpha(qw, qh, 374, 354, 408, 168)
    grey = Image.frombytes("L", (qw, qh), (alpha * 255).astype(np.uint8).tobytes())
    panel = dials().convert("RGBA")
    scaled = frame.resize((qw, qh), Image.LANCZOS).convert("RGBA")
    panel.paste(scaled, (qx, qy), grey)
    oem_overlay(panel)
    return panel, rect(k["speed_pod_rect"])


def capsule_mask(w, h, radius):
    """An anti-aliased capsule: the shape liquid glass is poured into."""
    big = (w * 4, h * 4)
    im = Image.new("L", big, 0)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([0, 0, big[0] - 1, big[1] - 1], radius=radius * 4, fill=255)
    return im.resize((w, h), Image.LANCZOS)


def liquid_glass(under_rgb, w, h):
    """Liquid glass over the map region `under_rgb` (a PIL RGB crop).

    The material: a frosted, brightened body; the map's edge colours bend
    inward like a lens rim (a zoomed ring blend); a specular streak across
    the top; a Fresnel rim, bright above and faint below; a soft inner
    shadow pooling at the bottom.
    """
    under = np.asarray(under_rgb, dtype=np.float64)

    # body: the map frosted and lifted toward glass white
    frosted = under_img = under_rgb.filter(ImageFilter.GaussianBlur(6))
    body = np.asarray(frosted, dtype=np.float64) * 0.55 + np.array([228, 236, 246]) * 0.45

    # the lens rim: the map itself, zoomed 12%, only in the outer 14% ring
    zoom = under_rgb.resize((int(w * 1.12), int(h * 1.12)), Image.LANCZOS)
    zx, zy = (zoom.width - w) // 2, (zoom.height - h) // 2
    ring = np.asarray(zoom.crop((zx, zy, zx + w, zy + h)), dtype=np.float64)
    ys, xs = np.mgrid[0:h, 0:w].astype(np.float64)
    nx, ny = (xs - w / 2) / (w / 2), (ys - h / 2) / (h / 2)
    edge = np.clip((np.maximum(np.abs(nx), np.abs(ny)) - 0.86) / 0.14, 0, 1)
    edge = edge * edge  # ease in, so the bend hugs the rim
    out = body * (1 - edge[..., None]) + ring * edge[..., None]

    # the specular streak: a white band sweeping the top third
    streak = np.clip(1 - np.abs(ny + 0.55) / 0.45, 0, 1) ** 1.6 * 0.30
    out += np.array([255, 255, 255]) * streak[..., None]

    # inner shadow pooling at the bottom
    pool = np.clip((ny - 0.35) / 0.65, 0, 1) ** 1.4 * 0.16
    out -= np.array([10, 14, 20]) * pool[..., None]

    out = np.clip(out, 0, 255).astype(np.uint8)
    im = Image.fromarray(out, "RGB").convert("RGBA")

    d = ImageDraw.Draw(im)
    # Fresnel rim: bright over the top half, faint under the bottom half
    r = h // 2
    d.arc([1, 1, w - 2, h - 2], start=170, end=370, fill=(255, 255, 255, 235), width=3)
    d.arc([1, 1, w - 2, h - 2], start=10, end=170, fill=(214, 226, 240, 120), width=2)
    # a small hot spot where the streak bends around the top-left curve
    spot = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(spot)
    sd.ellipse([r * 0.25, -h * 0.35, r * 1.4, h * 0.30], fill=(255, 255, 255, 90))
    spot = spot.filter(ImageFilter.GaussianBlur(10))
    im.alpha_composite(spot)

    im.putalpha(capsule_mask(w, h, r))
    return im


def liquid_speed(panel, pr, under_panel):
    x, y, w, h = pr
    under = under_panel.crop((x, y, x + w, y + h)).convert("RGB")
    glass = liquid_glass(under, w, h)
    d = ImageDraw.Draw(glass)
    d.text((36, 8), "68", font=font(76), fill=(26, 34, 46, 255))
    d.text((152, 70), "km/h", font=font(18), fill=(52, 66, 86, 255))
    panel.alpha_composite(glass, (x, y))


def labelled(panel, text):
    d = ImageDraw.Draw(panel)
    d.text((24, 14), text, font=font(30), fill=(255, 255, 255, 255))
    d.text((26, 16), text, font=font(30), fill=(10, 16, 24, 255))
    return panel


def main():
    k = keys(PROFILE)
    panel_now, pr = base_panel()
    draw_speed(panel_now, pr, {"feather": int(k.get("speed_pod_feather", 14)),
                               "alpha": int(k.get("speed_pod_alpha", 214))})
    labelled(panel_now, "Now: smoke glass  (r8 blur + smoke)")

    panel_liq, _ = base_panel()
    # the lens rim must bend the map itself, so glass over a clean panel copy
    liquid_speed(panel_liq, pr, panel_liq)
    labelled(panel_liq, "Liquid glass  (frosted body + lens rim + specular)")

    gap = 18
    out = Image.new("RGB", (panel_now.width, panel_now.height * 2 + gap), (12, 14, 18))
    out.paste(panel_now.convert("RGB"), (0, 0))
    out.paste(panel_liq.convert("RGB"), (0, panel_now.height + gap))
    out.save(OUT)
    print("speed rect %s" % (pr,))
    print("wrote " + OUT)


if __name__ == "__main__":
    main()
