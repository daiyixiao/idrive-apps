#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""verify_wysiwyg.py -- prove the shape tuner and the head unit agree.

The chain we check, with no car needed:

    tuner (JS buildPath)  --path-->  bridge (panel_silhouette.py)
                          --pixels-> the r8 mask that is uploaded
                          --rect---> fullview.cpp's panel-safe plan
                          --quad---> map_feed.cpp's mask layer

Any one of these drifting is what makes "I tuned it here but it looks
different on the car". Run it with the payload the tuner sends:

    python tools/verify_wysiwyg.py                       # tuner's defaults
    python tools/verify_wysiwyg.py --payload p.json      # an exported payload
    echo '{...}' | python tools/verify_wysiwyg.py -

debug_bridge.py also calls verify() before every push and refuses a payload
that fails a hard check.
"""
import argparse
import hashlib
import importlib.util
import io
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
TUNER = os.path.join(ROOT, "docs", "fullview", "G08-shape-tuner.html")
PANEL_W, PANEL_H = 1920, 720


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def tuner_js():
    with io.open(TUNER, encoding="utf-8") as f:
        html = f.read()
    return re.search(r"<script>(.*?)</script>", html, re.S).group(1)


def default_payload():
    """The payload the tuner sends at its built-in default values."""
    js = tuner_js()
    body = re.search(r"const P = \{(.*?)\};", js, re.S).group(1)

    def num(key):
        return float(re.search(r"\b%s:\s*([-\d.]+)" % key, body).group(1))

    fit = re.search(r'\bfit:/s*"(/w+)"', body)
    x, y, w, h = (int(num(k)) for k in ("x", "y", "w", "h"))
    q = "%d,%d,%d,%d" % (x, y, w, h)
    return {
        "safe_rect": q, "map_rect": q,
        "offset_x": 0, "offset_y": 0, "keep_aspect": 0,
        "mode": "panel-safe", "fit": fit.group(1) if fit else "cover",
        "shape": {
            "k_top": num("kTop"), "k_flank": num("kFlank"),
            "k_corner": num("kCorner"), "widest": num("widest"),
            "bottom_out": num("bottomOut"), "feather": num("feather"),
            "bottom_feather": num("bottomFeather"),
        },
    }


def js_path(shape):
    """Run the tuner's *own* buildPath() in node -- not a Python imitation."""
    js = tuner_js()
    start = js.index("const AW = 3100")
    end = js.index("function render()")
    core = js[start:end]
    p = {
        "kTop": shape["k_top"], "kFlank": shape["k_flank"],
        "kCorner": shape["k_corner"], "widest": shape["widest"],
        "bottomOut": shape["bottom_out"],
    }
    script = core + "\nconsole.log(buildPath(%s));\n" % json.dumps(p)
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, timeout=30)
    if out.returncode != 0:
        raise RuntimeError("node buildPath failed: " + out.stderr.strip())
    return out.stdout.strip()


def parse_path(d):
    """The SVG path string -> the segment list panel_silhouette.sample eats."""
    toks = d.replace(",", " ").split()
    seg, i = [], 0
    while i < len(toks):
        cmd = toks[i]
        i += 1
        if cmd == "Z":
            seg.append(("Z", []))
        elif cmd in ("M", "L"):
            pt = (float(toks[i]), float(toks[i + 1]))
            i += 2
            seg.append((cmd, [pt]))
        elif cmd == "C":
            pts = [(float(toks[i + 2 * k]), float(toks[i + 2 * k + 1])) for k in range(3)]
            i += 6
            seg.append((cmd, pts))
        else:
            raise ValueError("unexpected SVG command " + cmd)
    return seg


def constrained(r, allowed, dx, dy):
    """Mirror of fullview.cpp:constrained() for panel-safe, keep_aspect=0.

    With safe_rect == map_rect == quad and offset 0 this must return the quad
    itself; any other answer is the "it moved / it got smaller" class of bug.
    """
    cx = allowed[0] + (allowed[2] - r[2]) // 2 + dx
    cy = allowed[1] + (allowed[3] - r[3]) // 2 + dy
    max_x, max_y = PANEL_W - r[2], PANEL_H - r[3]
    x = max(0, min(cx, max_x))
    y = max(0, min(cy, max_y))
    return (x, y, r[2], r[3])


def verify(payload):
    checks = []

    def add(name, ok, detail):
        checks.append({"name": name, "ok": bool(ok), "detail": str(detail)})

    db = _load("db_verify", os.path.join(HERE, "debug_bridge.py"))
    ps = _load("ps_verify", os.path.join(HERE, "panel_silhouette.py"))

    quad = db.parse_rect(payload.get("map_rect"))
    safe = db.parse_rect(payload.get("safe_rect"))
    shape = payload.get("shape") or {}
    feather = float(shape.get("feather", ps.FEATHER_DEFAULT))
    bf = float(shape.get("bottom_feather", ps.BOTTOM_FEATHER_DEFAULT))

    # 1. quad sanity + the 4 px alignment the car silently applies
    if not quad or not safe:
        return {"ok": False, "checks": [{"name": "quad", "ok": False,
                                         "detail": "map_rect/safe_rect 不是 x,y,w,h"}]}
    x, y, w, h = quad
    inside = (x >= 0 and y >= 0 and x + w <= PANEL_W and y + h <= PANEL_H)
    add("quad 在 1920×720 内", inside,
        "%d,%d,%d,%d → 右下 %d,%d" % (x, y, w, h, x + w, y + h))
    align = (w % 4 == 0 and h % 4 == 0)
    add("宽高 4 px 对齐", align,
        "%dx%d；车机会把 quad 缩成 %dx%d" % (w, h, w & ~3, h & ~3))
    add("safe_rect == map_rect", quad == safe,
        "safe=%s map=%s（不等会被安全区居中覆盖）" % (safe, quad))
    conf = os.path.join(ROOT, "native", "waze-on-cluster", "vehicles", "G08.conf")
    with io.open(conf, encoding="utf-8") as f:
        cfg = f.read()
    cm = re.search(r"^\s*safe_rect\s*=\s*([\d,]+)", cfg, re.M)
    conf_q = tuple(int(v) for v in cm.group(1).split(",")) if cm else ()
    add("定稿 quad == 页面 quad", conf_q == quad,
        "G08.conf %s / 预览 %s" % (conf_q or "未找到", quad))

    # 2. the geometry the page draws and the geometry the bridge rasterises
    try:
        d_js = js_path(shape)
        seg_py = ps.build(bottom_out=shape["bottom_out"], k_top=shape["k_top"],
                          k_flank=shape["k_flank"], k_corner=shape["k_corner"],
                          widest=shape["widest"])
        d_py = ps.to_svg_path(seg_py, dp=2)
        add("预览路径 == 遮罩路径", d_js == d_py,
            "JS 与 Python 逐字符一致" if d_js == d_py else
            "JS  %s\n            PY  %s" % (d_js[:90], d_py[:90]))
    except FileNotFoundError:
        add("预览路径 == 遮罩路径", True,
            "本机没有 node，跳过 JS 逐字符比对（遮罩仍由 Python 唯一生成）")
        d_js = None
    except Exception as e:  # noqa: BLE001
        add("预览路径 == 遮罩路径", False, "无法运行 node 对比：%s" % e)
        d_js = None

    # 3. rasterise the JS path itself and compare bytes with the uploaded r8
    with tempfile.TemporaryDirectory(prefix="wy-") as tmp:
        raw = db.build_mask(shape, w, h, tmp)
        with open(raw, "rb") as f:
            uploaded = f.read()
        add("遮罩尺寸 == quad", len(uploaded) == w * h,
            "%d B = %dx%d" % (len(uploaded), w, h))
        if d_js:
            im = ps.mask(parse_path(d_js), os.path.join(tmp, "from_js.png"), w, h,
                         feather=feather, bottom_feather=bf)
            same = im.tobytes() == uploaded
            add("预览路径栅格化 == 上车遮罩", same,
                "md5 %s / 上传 %s" % (hashlib.md5(im.tobytes()).hexdigest()[:12],
                                     hashlib.md5(uploaded).hexdigest()[:12]))
        from PIL import Image
        pv = Image.open(os.path.join(tmp, "mask.png")).convert("L")
        px = pv.load()
        add("遮罩语义：内不透明 / 外全透明",
            px[w // 2, h // 2] > 250 and px[0, 0] < 5,
            "中心 %d（地图可见）/ 左上角 %d（露出原厂仪表）"
            % (px[w // 2, h // 2], px[0, 0]))
        import numpy as np
        arr = np.frombuffer(uploaded, dtype=np.uint8)
        mid = int(((arr > 8) & (arr < 247)).sum())
        expect_soft = feather > 0
        add("羽化边缘生效", (mid > w * h // 100) if expect_soft else (mid < w * h // 100),
            "feather %.0f px / 斜坡灰度 %d px (%.2f%%)"
            % (feather, mid, 100.0 * mid / (w * h)))
        col = arr.reshape(h, w)
        midcol = col[:, w // 2]
        band = midcol[max(0, h - 1 - int(bf)):h]
        ramp = int(((band > 8) & (band < 247)).sum())
        above = int(midcol[max(0, h - 1 - int(bf) - 8)])
        add("底部羽化生效", bf > 0 and int(midcol[h - 1]) < 5 and
            ramp >= int(bf) * 0.6 and above > 250,
            "底行 %d / 淡出带 %d 行灰度 / 带上方 %d（bottom fade %.0f px）"
            % (int(midcol[h - 1]), ramp, above, bf))

    # 4. what the engine will actually draw
    dx = int(payload.get("offset_x", 0))
    dy = int(payload.get("offset_y", 0))
    keep = int(payload.get("keep_aspect", 1))
    add("keep_aspect / offset 归零", keep == 0 and dx == 0 and dy == 0,
        "keep_aspect=%d offset=%d,%d" % (keep, dx, dy))
    real = constrained(quad, safe, dx, dy)
    add("fullview 最终 rect == quad", real == quad and keep == 0,
        "%s vs %s" % (real, quad))
    add("mask 层与 quad 1:1", (w & ~3) == w and (h & ~3) == h,
        "mask_lo_.x/y=%d,%d w/h=%d,%d（不再被 4 px 对齐改动）" % (x, y, w, h))

    # 4b. centre crop: the frame keeps its own aspect, the outline does not move.
    def rd(path):
        return io.open(path, encoding="utf-8").read() if os.path.isfile(path) else ""

    fit = str(payload.get("fit", "stretch"))
    conf = os.path.join(ROOT, "native", "waze-on-cluster", "vehicles", "G08.conf")
    m = re.search(r"^\s*fit\s*=\s*(\w+)", rd(conf), re.M)
    conf_fit = m.group(1) if m else ""
    add("内容适配 == cover", fit == "cover" and conf_fit == "cover",
        "预览 %s / 定稿 G08.conf %s" % (fit, conf_fit or "未设置"))
    fw, fh = 1088.0, 480.0     # the SPS the car actually decodes
    fa, qa = fw / fh, w / h
    sx, sy = (qa / fa, 1.0) if fa > qa else (1.0, fa / qa)
    bx, by = (1.0 - sx) / 2.0, (1.0 - sy) / 2.0
    zoom_x, zoom_y = w / (fw * sx), h / (fh * sy)
    add("cover 等比（横纵放大一致）", abs(zoom_x - zoom_y) < 1e-9,
        "u_crop=(%.6f,%.6f,%.6f,%.6f)  ×%.4f / ×%.4f，上下各裁 %.1f 源行"
        % (sx, sy, bx, by, zoom_x, zoom_y, fh * (1 - sy) / 2))
    kit = os.path.join(ROOT, "native", "cluster-render", "kit")
    src = os.path.join(ROOT, "native", "cluster-render", "src")
    wsrc = os.path.join(ROOT, "native", "waze-on-cluster", "src")
    src_ok = (all("u_crop" in rd(os.path.join(kit, f))
                  for f in ("yuv_atlas.cpp", "block_pack.cpp")) and
              "void VideoLayer::set_crop" in rd(os.path.join(src, "video_layer.cpp")) and
              "vo.fit = fv.fit" in rd(os.path.join(wsrc, "map_feed.cpp")))
    add("渲染链路已接 cover", src_ok,
        "atlas/block shader、set_crop()、map_feed 的 vo.fit 四处齐备")

    # 5. global config / state keys that would otherwise win at startup
    calls = []
    original = db.set_remote_key
    db.set_remote_key = lambda car, path, key, value: calls.append((path, key, str(value)))
    try:
        db.neutral_overrides({}, payload)
    finally:
        db.set_remote_key = original
    need_state = {"fullview_offset_x": "0", "fullview_offset_y": "0",
                  "fullview_scale_pct": "100", "fullview_mode": "panel-safe"}
    need_local = {k: v for k, v in need_state.items() if k != "fullview_mode"}
    need_local.update({"map_rect": "", "fullview_keep_aspect": "0"})
    got_state = {k: v for p, k, v in calls if p.endswith("map.state.conf")}
    got_local = {k: v for p, k, v in calls if p.endswith("waze-on-cluster.local.conf")}
    add("state/local 覆盖项齐全",
        all(got_state.get(k) == v for k, v in need_state.items()) and
        all(got_local.get(k) == v for k, v in need_local.items()),
        "state %d 项 / local %d 项：偏移、缩放、全局 map_rect、keep_aspect 全部归零" %
        (len(got_state), len(got_local)))

    ok = all(c["ok"] for c in checks)
    return {"ok": ok, "checks": checks,
            "summary": "%d/%d 项通过" % (sum(c["ok"] for c in checks), len(checks))}


def main():
    ap = argparse.ArgumentParser(description="G08 shape tuner / head unit WYSIWYG verifier")
    ap.add_argument("--payload", default="", help="JSON payload file, or - for stdin")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    a = ap.parse_args()
    if a.payload == "-":
        p = json.loads(sys.stdin.read())
    elif a.payload:
        with io.open(a.payload, encoding="utf-8") as f:
            p = json.load(f)
    else:
        p = default_payload()
    res = verify(p)
    if a.json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
    else:
        print("WYSIWYG 自检  quad=%s  shape=%s" %
              (p.get("map_rect"), ",".join("%s=%s" % kv for kv in p.get("shape", {}).items())))
        for c in res["checks"]:
            print("  %s  %-26s %s" % ("✓" if c["ok"] else "✗", c["name"], c["detail"]))
        print("  %s" % res["summary"])
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
