#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""debug_bridge.py — local bridge for the G08 dashboard debug console.

Serves G08-debug-console.html (and the shape tuner) and, on POST /api/push,
merges the tuned display parameters into the source G08.conf, copies it to
the head unit over SSH and restarts the render so the new geometry/shape
takes effect.

A payload that carries a "shape" object (k_top / k_flank / k_corner /
widest / bottom_out) also makes the bridge rasterise that silhouette here,
at exactly the quad's pixel size, and upload the r8 mask with the profile —
the car then draws the bezier outline instead of the fallback capsule.

Run (from this repo, car reachable over ENET):
    python3 tools/debug_bridge.py
Then open http://127.0.0.1:8765/ in the browser and tune + push.

The car key is the one shipped with the debug image:
    D:/BMWAPPS/【非常重要】自己车的文件/LBV41DU08RSC05132/id_rsa
Override with --key if yours lives elsewhere.
"""
import argparse
import json
import os
import posixpath
import re
import subprocess
import sys
import tempfile
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_SRC = os.path.normpath(os.path.join(
    HERE, "..", "native", "waze-on-cluster", "vehicles", "G08.conf"))
DEFAULT_HTML = os.path.normpath(os.path.join(
    HERE, "..", "docs", "fullview", "G08-debug-console.html"))
KEY_DEFAULT = r"D:\BMWAPPS\【非常重要】自己车的文件\LBV41DU08RSC05132\id_rsa"

W, H, ASPECT = 1920, 720, 1088 / 480.0
W_ASPECT = ASPECT


def request_path(raw):
    """A request path as text. http.server reads the request line as latin-1,
    so a file named in Chinese arrives either percent-escaped (decode it) or
    as raw UTF-8 bytes read as latin-1 (put them back). Both end up naming the
    same file on disk. Without this the console's stock image 404s and the
    stage looks empty, as if the background had been lost."""
    p = unquote(raw)
    try:
        return p.encode("latin-1").decode("utf-8")
    except (UnicodeEncodeError, UnicodeDecodeError):
        return p


def fit(box):
    w, h = box[2], box[3]
    if w / h > ASPECT:
        w = h * ASPECT
    else:
        h = w / ASPECT
    return (box[0] + (box[2] - w) / 2, box[1] + (box[3] - h) / 2, w, h)


def scale_r(r, k):
    return (r[0] + r[2] * (1 - k) / 2, r[1] + r[3] * (1 - k) / 2, r[2] * k, r[3] * k)


def compute_map_rect(side, top, fill):
    safe = (side, top, W - 2 * side, H - 2 * top)
    full = fit(safe)
    m = scale_r(full, fill / 100.0)
    return (round(m[0]), round(m[1]), round(m[2]), round(m[3]))


def parse_rect(text):
    """"x,y,w,h" -> (int, int, int, int), or None when it is not four ints.
    Accepts a dict/list too, so the console may send either form."""
    if isinstance(text, (list, tuple)):
        parts = list(text)
    elif isinstance(text, dict):
        parts = [text.get(k) for k in ("x", "y", "w", "h")]
    else:
        parts = [s for s in str(text or "").replace(" ", "").split(",") if s != ""]
    if len(parts) != 4:
        return None
    try:
        v = [int(float(x)) for x in parts]
    except (TypeError, ValueError):
        return None
    if v[2] <= 0 or v[3] <= 0:
        return None
    return tuple(v)


def target_quad(p):
    """The quad this push will end up with, resolved before the merge so the
    mask can be rasterised at exactly the size the profile will name."""
    if "map_rect" in p:
        return parse_rect(p["map_rect"])
    if all(k in p for k in ("qx", "qy", "qw", "qh")):
        try:
            return (int(p["qx"]), int(p["qy"]), int(p["qw"]), int(p["qh"]))
        except (TypeError, ValueError):
            return None
    return None


def load_silhouette():
    """The tuner's geometry lives in tools/panel_silhouette.py -- import it
    rather than keeping a second copy of the bezier maths in the bridge."""
    import importlib.util

    path = os.path.join(HERE, "panel_silhouette.py")
    spec = importlib.util.spec_from_file_location("panel_silhouette", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def build_mask(shape, qw, qh, tmpdir):
    """Rasterise the silhouette at the quad's real pixel size.

    The mask is only valid at the size it was made for: the car samples it
    over the quad, so a 1440x520 mask on a 1504x520 quad smears the edge.
    Returns the path of the raw 8-bit file."""
    ps = load_silhouette()

    def num(key, default):
        try:
            return float(shape[key])
        except (KeyError, TypeError, ValueError):
            return default

    seg = ps.build(bottom_out=num("bottom_out", ps.X_BOTTOM_OUT),
                   k_top=num("k_top", ps.K_TOP),
                   k_flank=num("k_flank", ps.K_FLANK),
                   k_corner=num("k_corner", ps.K_CORNER),
                   widest=num("widest", ps.Y_WIDEST))
    holes = []
    for h in shape.get("holes") or ():
        parts = [float(v) for v in str(h).replace(" ", "").split(",")]
        parts += [0] * (5 - len(parts))
        holes.append(tuple(parts[:5]))
    im = ps.mask(seg, os.path.join(tmpdir, "mask.png"), qw, qh, holes=holes,
                 feather=num("feather", ps.FEATHER_DEFAULT),
                 bottom_feather=num("bottom_feather", ps.BOTTOM_FEATHER_DEFAULT))
    raw = os.path.join(tmpdir, "mask.r8")
    with open(raw, "wb") as f:
        f.write(im.tobytes())
    return raw


def merge_conf(path, p):
    """Update the keys present in `p` in place, keeping comments and every
    other line. Returns the list of changed keys.

    Keys are only touched when the console sends them, so the shape-only
    console never overwrites the geometry it does not own."""
    # The car parses this file line by line: a CRLF makes every value carry a
    # stray "\r" and the whole profile is rejected (car: unknown, no shape).
    # Read without newline translation, write with LF only.
    with open(path, "r", encoding="utf-8", newline="") as f:
        text = f.read()
    lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    updates = {}
    if "safe_side" in p and "safe_top" in p:
        side = int(p["safe_side"]); top = int(p["safe_top"])
        updates["safe_rect"] = f"{side},{top},{W - 2 * side},{H - 2 * top}"
        if "map_fill" in p:
            m = compute_map_rect(side, top, int(p["map_fill"]))
            updates["map_rect"] = f"{m[0]},{m[1]},{m[2]},{m[3]}"
    # The console can also drive the two rects directly -- the four quad
    # sliders and the safe-area insets. Written verbatim after validation:
    # a malformed rect would make the car reject the whole profile.
    for key in ("safe_rect", "map_rect"):
        if key not in p:
            continue
        rect = parse_rect(p[key])
        if rect is None:
            raise ValueError(f"{key} 需要 x,y,w,h 四个整数，收到 {p[key]!r}")
        updates[key] = "%d,%d,%d,%d" % rect
    if "qx" in p and "qy" in p and "qw" in p and "qh" in p:
        updates["map_rect"] = "%d,%d,%d,%d" % (int(p["qx"]), int(p["qy"]),
                                               int(p["qw"]), int(p["qh"]))
    for key, (kx, ky) in (("shape_top", ("shape_top_rx", "shape_top_ry")),
                          ("shape_bottom", ("shape_bottom_rx", "shape_bottom_ry"))):
        if kx in p and ky in p:
            updates[key] = f"{int(p[kx])}x{int(p[ky])}"
    for key in ("shape_arch", "corner_radius", "scale_pct", "offset_x", "offset_y",
                "keep_aspect"):
        if key in p:
            updates[key] = str(int(p[key]))
    # fit is a word, not a number: cover keeps the phone frame's own aspect and
    # centre-crops the overflow in the renderer; stretch is the old squeeze.
    if "fit" in p:
        fit = str(p["fit"])
        if fit not in ("stretch", "cover"):
            raise ValueError(f"fit 只能是 stretch 或 cover，收到 {fit!r}")
        updates["fit"] = fit
    # The silhouette mask (r8, quad pixels). shape_mask is relative to the
    # profile directory, which is how the engine resolves it (fullview.cpp).
    for key in ("shape_mask", "shape_mask_size"):
        if key in p:
            updates[key] = str(p[key] or "")
    if "src_crop" in p:
        updates["src_crop"] = str(p["src_crop"] or "")
    changed = []
    pat = re.compile(r"^\s*([A-Za-z_]+)\s*=")
    for i, line in enumerate(lines):
        m = pat.match(line)
        if m and m.group(1) in updates:
            key = m.group(1)
            lines[i] = f"{key} = {updates[key]}"
            changed.append(key)
    # append any missing keys (defensive; G08.conf has them all)
    present = {m.group(1) for l in lines if (m := pat.match(l))}
    for k, v in updates.items():
        if k not in present:
            lines.append(f"{k} = {v}")
            changed.append(k)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    return changed, updates


def fit_rect(box):
    """The largest 1088x480-shaped rect inside box, centred -- the same
    fitted() the engine runs before it clips to the safe area."""
    w, h = box[2], box[3]
    if W_ASPECT * h <= w:
        w = h * W_ASPECT
    else:
        h = w / W_ASPECT
    w, h = int(round(w)), int(round(h))
    return ((box[0] + (box[2] - w) // 2), (box[1] + (box[3] - h) // 2), w, h)


def resolve_map_rect(quad, safe, keep_aspect=False):
    """What the engine will actually draw for panel-safe: a rect outside the
    safe area is replaced by the safe area, then -- only when keep_aspect is
    on -- fitted to the phone's ratio and centred. Mirrors fullview.cpp so the
    console can be warned up front instead of finding a smaller picture on the
    cluster. With keep_aspect = 0 (what the console pushes) the picture is
    stretched into the rect, so nothing shrinks: reporting a fitted rect then
    would be a false alarm."""
    base = safe
    inside = (quad[0] >= safe[0] and quad[1] >= safe[1]
              and quad[0] + quad[2] <= safe[0] + safe[2]
              and quad[1] + quad[3] <= safe[1] + safe[3]
              and 0 <= quad[0] and 0 <= quad[1]
              and quad[0] + quad[2] <= W and quad[1] + quad[3] <= H)
    if inside:
        base = quad
    want = fit_rect(base) if keep_aspect else base
    if want[2] > safe[2] or want[3] > safe[3]:
        want = fit_rect(safe) if keep_aspect else safe
    x = max(0, min(safe[0] + (safe[2] - want[2]) // 2, W - want[2]))
    y = max(0, min(safe[1] + (safe[3] - want[3]) // 2, H - want[3]))
    return (x, y, want[2], want[3])


def ssh_run(args, car, timeout=60):
    cmd = [
        "ssh", "-i", car["key"],
        "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
        "-o", f"ConnectTimeout={min(timeout, 20)}",
        "-p", str(car["car_port"]),
        f"{car['user']}@{car['host']}",
    ] + args
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def set_remote_key(car, path, key, value):
    """Set one key in a remote shell-style conf, appending it when absent.

    sed -i alone silently does nothing when the key is missing, which is how
    a state file can keep a stale fullview_offset_x and shift the whole quad
    after a restart. grep + sed || echo covers both cases.
    """
    line = ("%s = %s" % (key, value)).rstrip()
    # No shell variables: ssh hands the args to a login shell, which would
    # expand any $f *before* sh -c runs and leave the inner script with an
    # empty filename. Inline the path so the script has no $ at all.
    pat = "s|^%s[[:space:]]*=.*|%s|" % (key, line)
    script = ("grep -q '^%s[[:space:]]*=' %s 2>/dev/null && "
              "sed -i '%s' %s || echo '%s' >> %s"
              % (key, path, pat, path, line, path))
    return ssh_run(["sh", "-c", '"%s"' % script], car, timeout=20)


def scp_push(src_local, dst_remote, car):
    cmd = [
        "scp", "-i", car["key"],
        "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
        "-o", "ConnectTimeout=20", "-P", str(car["car_port"]),
        src_local, f"{car['user']}@{car['host']}:{dst_remote}",
    ]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60)


def scp_pull(src_remote, dst_local, car):
    cmd = [
        "scp", "-i", car["key"],
        "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
        "-o", "ConnectTimeout=20", "-P", str(car["car_port"]),
        f"{car['user']}@{car['host']}:{src_remote}", dst_local,
    ]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60)


def last_car(car):
    """The car code the engine last reported, '' when the log has none."""
    r = ssh_run(["journalctl -u waze-on-cluster -n 150 --no-pager 2>/dev/null "
                 "| grep fullview_car | tail -1"], car, timeout=30)
    m = re.search(r'"fullview_car":"([^"]*)"', r.stdout)
    return m.group(1) if m else ""


def car_of(args):
    return {"host": args.host, "car_port": args.car_port, "user": args.user,
            "key": args.key}


def read_kv(path):
    """key -> value for a waze-on-cluster .conf, comments stripped."""
    kv = {}
    with open(path, "r", encoding="utf-8", errors="replace", newline="") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$", line)
            if m:
                kv[m.group(1)] = m.group(2).strip()
    return kv


def read_pair(text):
    """"WxH" -> [w, h], or None."""
    m = re.match(r"^\s*(\d+)\s*[xX,]\s*(\d+)\s*$", str(text or ""))
    return [int(m.group(1)), int(m.group(2))] if m else None


def read_to_console(args):
    """Pull the profile the car is actually running and hand its geometry
    back to the console, so tuning resumes from the last pushed state
    instead of the values hard-coded in the page."""
    car = car_of(args)
    r = ssh_run(["echo", "CAR_ONLINE"], car, timeout=15)
    if r.returncode != 0:
        return {"ok": False, "msg": "车机不可达（ENET 未连接？）："
                + (r.stderr.strip() or "ssh 失败")}
    tmpdir = tempfile.mkdtemp(prefix="g08r-")
    local = os.path.join(tmpdir, "G08.conf")
    pull = scp_pull(args.dst, local, car)
    if pull.returncode != 0:
        return {"ok": False, "msg": "读取车机 G08.conf 失败："
                + (pull.stderr.strip() or "scp 失败")}
    kv = read_kv(local)
    st = ssh_run(["cat /var/opt/waze-on-cluster/map.state.conf 2>/dev/null"],
                 car, timeout=20)
    state = {}
    for line in st.stdout.splitlines():
        line = line.split("#", 1)[0].strip()
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$", line)
        if m:
            state[m.group(1)] = m.group(2).strip()
    # The engine does not take keep_aspect from the profile it loads: serve()
    # overwrites it with the global key (main.cpp, cfg.num("fullview_keep_aspect"),
    # default 1). So a profile saying keep_aspect = 0 still drew at the phone's
    # ratio, 87 px narrower each side, and the console blamed the geometry.
    lc = ssh_run(["cat /var/opt/waze-on-cluster/waze-on-cluster.local.conf 2>/dev/null"],
                 car, timeout=20)
    local_conf = {}
    for line in lc.stdout.splitlines():
        line = line.split("#", 1)[0].strip()
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$", line)
        if m:
            local_conf[m.group(1)] = m.group(2).strip()

    def num(key, default=0):
        try:
            return int(float(kv.get(key, default)))
        except (TypeError, ValueError):
            return default

    profile_keep = num("keep_aspect", 1)
    glob_keep = local_conf.get("fullview_keep_aspect", "")
    keep_eff = int(glob_keep) if glob_keep in ("0", "1") else profile_keep

    out = {
        "ok": True,
        "car": last_car(car),
        "safe_rect": list(parse_rect(kv.get("safe_rect")) or (0, 0, W, H)),
        "map_rect": list(parse_rect(kv.get("map_rect")) or (0, 0, 0, 0)),
        "shape_top": read_pair(kv.get("shape_top")) or [0, 0],
        "shape_bottom": read_pair(kv.get("shape_bottom")) or [0, 0],
        "shape_arch": num("shape_arch"),
        "shape_mask": kv.get("shape_mask", ""),
        "shape_mask_size": kv.get("shape_mask_size", ""),
        "offset_x": num("offset_x"),
        "offset_y": num("offset_y"),
        "keep_aspect": keep_eff,
        "keep_aspect_profile": profile_keep,
        "keep_aspect_global": glob_keep,
        "scale_pct": num("scale_pct", 100),
        "src_crop": kv.get("src_crop", ""),
        "fit": kv.get("fit", "stretch"),
        "mode": state.get("fullview_mode", "") or "panel-safe",
        "state_scale_pct": state.get("fullview_scale_pct", ""),
    }
    mr, sr = out["map_rect"], out["safe_rect"]
    real = resolve_map_rect(tuple(mr), tuple(sr), bool(keep_eff))
    out["real_rect"] = list(real)
    # Is the mask the profile names actually on the car? A stale path here is
    # the difference between the bezier outline and the fallback capsule.
    mask_note = ""
    if out["shape_mask"]:
        mpath = out["shape_mask"]
        if not mpath.startswith("/"):
            mpath = posixpath.join(posixpath.dirname(args.dst), mpath)
        chk = ssh_run(["test", "-f", mpath, "&&", "echo", "MASK_OK"], car, timeout=15)
        out["shape_mask_path"] = mpath
        out["shape_mask_present"] = "MASK_OK" in chk.stdout
        mask_note = (f" · 遮罩 {posixpath.basename(mpath)}"
                     f"{'' if out['shape_mask_present'] else '（缺失！会退回胶囊形）'}")
    out["msg"] = (f"已读取车机：{out['mode']} · {mr[2]}x{mr[3]} at {mr[0]},{mr[1]}"
                  f" · 上 {out['shape_top'][0]}x{out['shape_top'][1]}"
                  f" / 下 {out['shape_bottom'][0]}x{out['shape_bottom'][1]}"
                  f" · arch {out['shape_arch']}{mask_note}"
                  f"（安全区 {sr[2]}x{sr[3]}）"
                  f" · 内容 {'居中裁切 cover' if out['fit'] == 'cover' else '拉伸铺满 stretch'}"
                  f" · keep_aspect {'保持手机比例' if keep_eff else '填满 quad'}"
                  f"，实际出图 {real[2]}x{real[3]} at {real[0]},{real[1]}"
                  + ("" if keep_eff == profile_keep else
                     f"（conf 里写的是 {profile_keep}，被全局 fullview_keep_aspect = {glob_keep} 盖住）"))
    return out


def neutral_overrides(car, p):
    """Neutralise every setting that can move or resize the quad behind the
    console's back. main.cpp reads fullview_offset_x/y, scale and keep_aspect
    from the global config, and map.state.conf is loaded into the same Config
    at serve() -- a stale offset there shifts the picture by exactly that
    many pixels even though G08.conf says offset 0. A global `map_rect`
    (waze-on-cluster.conf) also overrides the profile's quad outright in
    make_layer(); an empty value in local.conf clears it.

    Kept as a function so the WYSIWYG verifier can call it with a stub and
    prove the exact set of keys every push will write.
    """
    mode = str(p.get("mode") or "panel-safe")
    state = "/var/opt/waze-on-cluster/map.state.conf"
    lc_path = "/var/opt/waze-on-cluster/waze-on-cluster.local.conf"
    if mode != "off":
        set_remote_key(car, state, "fullview_mode", mode)
    scale = int(p.get("state_scale_pct", 100))
    for key, val in (("fullview_offset_x", 0), ("fullview_offset_y", 0),
                     ("fullview_scale_pct", scale)):
        set_remote_key(car, state, key, val)
        set_remote_key(car, lc_path, key, val)
    set_remote_key(car, lc_path, "map_rect", "")
    if "keep_aspect" in p:
        set_remote_key(car, lc_path, "fullview_keep_aspect",
                       1 if int(p["keep_aspect"]) else 0)


def wysiwyg_report(p):
    """Run tools/verify_wysiwyg.py against this exact payload. Imported
    lazily: the verifier loads this file back in, so a module-level import
    would be circular."""
    import importlib.util

    path = os.path.join(HERE, "verify_wysiwyg.py")
    spec = importlib.util.spec_from_file_location("verify_wysiwyg", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.verify(p)


def push_to_car(p, args):
    car = car_of(args)
    # 0. WYSIWYG gate. A payload with a shape is the tuner's; refuse it rather
    #    than putting a picture on the car that differs from the preview. The
    #    older console sends no shape and keeps its previous behaviour.
    if isinstance(p.get("shape"), dict):
        try:
            rep = wysiwyg_report(p)
        except Exception as e:  # noqa: BLE001
            return {"ok": False, "msg": "所见即所得自检无法运行：%s" % e}
        if not rep["ok"]:
            bad = "、".join(c["name"] for c in rep["checks"] if not c["ok"])
            return {"ok": False,
                    "msg": "所见即所得自检未通过，已拒绝推送：" + bad,
                    "verify": rep}
    # 1. reachable?
    r = ssh_run(["echo", "CAR_ONLINE"], car, timeout=15)
    if r.returncode != 0:
        return {"ok": False, "msg": "车机不可达（ENET 未连接？）："
                + (r.stderr.strip() or "ssh 失败")}
    # 2. pull the conf the car actually runs, so nothing it owns is lost
    tmpdir = tempfile.mkdtemp(prefix="g08-")
    local = os.path.join(tmpdir, "G08.conf")
    pull = scp_pull(args.dst, local, car)
    if pull.returncode != 0:
        return {"ok": False, "msg": "读取车机 G08.conf 失败："
                + (pull.stderr.strip() or "scp 失败")}
    # 3. shape -> rasterise the bezier here, point the profile at the mask.
    #    Done before the merge so the mask is already on the car when the
    #    restart reads a profile that names it: a missing mask silently falls
    #    back to the capsule, which looks like "the shape did not change".
    shape_note = ""
    mask_scp = None
    mask_remote = ""
    shape = p.get("shape")
    quad = target_quad(p)
    if isinstance(shape, dict) and quad:
        qw, qh = quad[2], quad[3]
        if qw * qh > 4 * 1024 * 1024:
            return {"ok": False, "msg": f"遮罩 {qw}x{qh} 超过车机 4 MP 上限"}
        raw = build_mask(shape, qw, qh, tmpdir)
        rel = "masks/G08-mask-%dx%d.r8" % (qw, qh)
        mask_remote = posixpath.join(posixpath.dirname(args.dst), rel)
        ssh_run(["mkdir", "-p", posixpath.join(posixpath.dirname(args.dst), "masks")],
                car, timeout=20)
        mask_scp = scp_push(raw, mask_remote, car)
        if mask_scp.returncode != 0:
            return {"ok": False, "msg": "遮罩上传失败：" +
                    (mask_scp.stderr.strip() or "scp 失败")}
        p["shape_mask"] = rel
        p["shape_mask_size"] = "%dx%d" % (qw, qh)
        # Keep the capsule as a fallback that fits this quad, so a mask the
        # engine cannot read degrades to a sane dome instead of a rectangle.
        arch = max(1, int(round(qh * 40.0 / 520)))
        r = max(1, qh // 2 - arch)
        p.setdefault("shape_top_rx", r)
        p.setdefault("shape_top_ry", r)
        p.setdefault("shape_bottom_rx", r)
        p.setdefault("shape_bottom_ry", r)
        p.setdefault("shape_arch", arch)
        shape_note = f"；遮罩 {qw}x{qh} 已上传（{os.path.getsize(raw)} B）"
    elif quad:
        # The older debug console does not send a shape: it drives the
        # parametric capsule. A mask left over from a tuner push would still
        # win in the renderer, and a mask made for another quad size smears.
        # Drop it only when this push changes the quad's pixel size.
        kv = read_kv(local)
        cur = read_pair(kv.get("shape_mask_size", ""))
        if kv.get("shape_mask") and (not cur or (quad[2], quad[3]) != tuple(cur)):
            p["shape_mask"] = ""
            p["shape_mask_size"] = ""
            shape_note = "；已清除与 quad 尺寸不符的旧遮罩（退回胶囊形）"

    # 4. merge the tuned keys
    changed, updates = merge_conf(local, p)
    # What the engine will really draw, so a "wider" quad that the safe area
    # or the picture's ratio cannot honour is reported now, not discovered on
    # the cluster as "it got shorter".
    real_note = ""
    if "map_rect" in updates:
        quad = parse_rect(updates["map_rect"])
        safe = parse_rect(updates.get("safe_rect")) or parse_rect(args.safe_rect)
        if quad and safe:
            real = resolve_map_rect(quad, safe, bool(int(p.get("keep_aspect", 1))))
            if real != quad:
                real_note = (f"；注意：{quad[2]}x{quad[3]} 超出安全区/手机比例，"
                             f"车机实际出图 {real[2]}x{real[3]} at {real[0]},{real[1]}")
    # 5. backup on the car, then copy the merged file up
    ts = subprocess.run(["date", "+%Y%m%d-%H%M%S"], capture_output=True,
                        text=True).stdout.strip()
    ssh_run(["cp", "-p", args.dst, args.dst + f".bak-{ts}"], car, timeout=30)
    scp = scp_push(local, args.dst, car)
    if scp.returncode != 0:
        return {"ok": False, "msg": "scp 失败：" + (scp.stderr.strip() or "unknown")}
    # 6. Write mode/scale/offset/keep_aspect into the state file and the local
    #    config *before* the restart: a socket command sent right after start
    #    races that restore and gets dropped. See neutral_overrides().
    mode = str(p.get("mode") or "panel-safe")
    neutral_overrides(car, p)
    # 7. restart so the profile is read again
    rs = ssh_run(["systemctl", "restart", "waze-on-cluster.service",
                  "cluster-render.service"], car, timeout=90)
    if rs.returncode != 0:
        return {"ok": False, "msg": "重启服务失败：" + (rs.stderr.strip() or "unknown")}
    time.sleep(8)
    # 8. the profile must have loaded, or there is no shape at all
    code = last_car(car)
    if code in ("unknown", "not recognised", "—"):
        return {"ok": False,
                "msg": "conf 已上传但 G08 profile 没有加载（car: %s），"
                       "遮罩不会生效 —— 检查 G08.conf 是否有非法值。" % code}
    detail = f"（car: {code}）" if code else ""
    return {"ok": True,
            "msg": f"已改 {len(changed)} 项（{', '.join(changed)}），"
                   f"重启并切到 {mode}{detail}{real_note}{shape_note}",
            "map_rect": updates.get("map_rect", ""),
            "safe_rect": updates.get("safe_rect", ""),
            "shape_mask": updates.get("shape_mask", ""),
            "shape_mask_size": updates.get("shape_mask_size", "")}


class Handler(BaseHTTPRequestHandler):
    def _cors(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def do_OPTIONS(self):
        self.send_response(204)
        self._cors()
        self.end_headers()

    def do_GET(self):
        if self.path.split("?")[0] == "/api/read":
            try:
                res = read_to_console(ARGS)
            except Exception as e:  # noqa: BLE001
                res = {"ok": False, "msg": f"bridge 错误：{e}"}
            self._json(res)
            return
        # 控制台/调节台用到的静态文件（底图、实车照片、页面本身）：只服务
        # docs/fullview 里的同名文件，免得把整棵目录树暴露出去。调节台从
        # 同一个 origin 打开，接口就不会是跨域请求。
        asset = request_path(self.path.split("?")[0])
        ext = os.path.splitext(asset)[1].lower()
        types = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg",
                 ".html": "text/html; charset=utf-8"}
        if ext in types and asset.strip("/"):
            full = os.path.join(os.path.dirname(DEFAULT_HTML), os.path.basename(asset))
            if os.path.isfile(full):
                with open(full, "rb") as f:
                    body = f.read()
                self.send_response(200)
                self.send_header("Content-Type", types[ext])
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store, must-revalidate")
                self._cors()
                self.end_headers()
                self.wfile.write(body)
                return
        if self.path in ("/", "/debug-console.html", "/index.html"):
            try:
                with open(DEFAULT_HTML, "r", encoding="utf-8") as f:
                    body = f.read().encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                # Never let the browser keep an old console: a cached copy
                # shows sliders that no longer match the bridge's payload.
                self.send_header("Cache-Control", "no-store, must-revalidate")
                self._cors()
                self.end_headers()
                self.wfile.write(body)
            except OSError as e:
                self.send_response(500)
                self.end_headers()
                self.wfile.write(str(e).encode())
        else:
            self.send_response(404)
            self.end_headers()

    def do_POST(self):
        if self.path == "/api/ping":
            self._json({"ok": True})
            return
        if self.path == "/api/verify":
            try:
                length = int(self.headers.get("Content-Length", 0))
                p = json.loads(self.rfile.read(length).decode("utf-8") or "{}")
                self._json(wysiwyg_report(p))
            except Exception as e:  # noqa: BLE001
                self._json({"ok": False, "msg": "bridge 错误：%s" % e})
            return
        if self.path.split("?")[0] == "/api/read":
            try:
                res = read_to_console(ARGS)
            except Exception as e:  # noqa: BLE001
                res = {"ok": False, "msg": f"bridge 错误：{e}"}
            self._json(res)
            return
        if self.path == "/api/push":
            try:
                length = int(self.headers.get("Content-Length", 0))
                raw = self.rfile.read(length) if length else b"{}"
                p = json.loads(raw.decode("utf-8") or "{}")
                res = push_to_car(p, ARGS)
            except Exception as e:  # noqa: BLE001
                res = {"ok": False, "msg": f"bridge 错误：{e}"}
            self._json(res)
            return
        self.send_response(404)
        self.end_headers()

    def _json(self, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self._cors()
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass  # quiet


def main():
    ap = argparse.ArgumentParser(description="G08 debug console bridge")
    ap.add_argument("--host", default="169.254.45.7")
    ap.add_argument("--car-port", type=int, default=22)
    ap.add_argument("--user", default="root")
    ap.add_argument("--key", default=KEY_DEFAULT)
    ap.add_argument("--src", default=DEFAULT_SRC, help="source G08.conf")
    ap.add_argument("--dst", default="/var/opt/waze-on-cluster/vehicles/G08.conf")
    ap.add_argument("--safe-rect", default="200,64,1520,592",
                    help="safe_rect in use when the console does not send one")
    ap.add_argument("--port", type=int, default=8765)
    global ARGS
    ARGS = ap.parse_args()
    srv = ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler)
    print(f"G08 debug bridge on http://127.0.0.1:{ARGS.port}/  (CTRL+C to stop)")
    print(f"  source conf : {ARGS.src}")
    print(f"  car target  : {ARGS.user}@{ARGS.host}:{ARGS.car_port} -> {ARGS.dst}")
    print(f"  car key     : {ARGS.key}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        srv.shutdown()


if __name__ == "__main__":
    main()
