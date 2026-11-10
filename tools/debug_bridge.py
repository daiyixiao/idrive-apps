#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""debug_bridge.py — local bridge for the G08 dashboard debug console.

Serves G08-debug-console.html and, on POST /api/push, merges the tuned
display parameters into the source G08.conf, copies it to the head unit
over SSH and restarts the render so the new geometry/shape takes effect.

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
        "offset_x": num("offset_x"),
        "offset_y": num("offset_y"),
        "keep_aspect": keep_eff,
        "keep_aspect_profile": profile_keep,
        "keep_aspect_global": glob_keep,
        "scale_pct": num("scale_pct", 100),
        "src_crop": kv.get("src_crop", ""),
        "mode": state.get("fullview_mode", "") or "panel-safe",
        "state_scale_pct": state.get("fullview_scale_pct", ""),
    }
    mr, sr = out["map_rect"], out["safe_rect"]
    real = resolve_map_rect(tuple(mr), tuple(sr), bool(keep_eff))
    out["real_rect"] = list(real)
    out["msg"] = (f"已读取车机：{out['mode']} · {mr[2]}x{mr[3]} at {mr[0]},{mr[1]}"
                  f" · 上 {out['shape_top'][0]}x{out['shape_top'][1]}"
                  f" / 下 {out['shape_bottom'][0]}x{out['shape_bottom'][1]}"
                  f" · arch {out['shape_arch']}"
                  f"（安全区 {sr[2]}x{sr[3]}）"
                  f" · {'保持比例' if keep_eff else '拉伸填满'}"
                  f"，实际出图 {real[2]}x{real[3]} at {real[0]},{real[1]}"
                  + ("" if keep_eff == profile_keep else
                     f"（conf 里写的是 {profile_keep}，被全局 fullview_keep_aspect = {glob_keep} 盖住）"))
    return out


def push_to_car(p, args):
    car = car_of(args)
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
    # 3. merge the tuned keys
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
    # 4. backup on the car, then copy the merged file up
    ts = subprocess.run(["date", "+%Y%m%d-%H%M%S"], capture_output=True,
                        text=True).stdout.strip()
    ssh_run(["cp", "-p", args.dst, args.dst + f".bak-{ts}"], car, timeout=30)
    scp = scp_push(local, args.dst, car)
    if scp.returncode != 0:
        return {"ok": False, "msg": "scp 失败：" + (scp.stderr.strip() or "unknown")}
    # 5. the map's mode and zoom are restored from map.state.conf when the
    #    service starts, so write them there *before* the restart: a socket
    #    command sent right after start races that restore and gets dropped
    mode = str(p.get("mode") or "panel-safe")
    state = "/var/opt/waze-on-cluster/map.state.conf"
    state_edits = []
    if mode != "off":
        state_edits.append('fullview_mode = ' + mode)
    if "state_scale_pct" in p:
        state_edits.append('fullview_scale_pct = %d' % int(p["state_scale_pct"]))
    for line in state_edits:
        key = line.split(" = ")[0]
        sed = 'sed -i "s|^%s *=.*|%s|" %s' % (key, line, state)
        ssh_run([sed], car, timeout=20)
    # keep_aspect does not come from the profile as far as the engine is
    # concerned: serve() overwrites it with the global key and falls back to 1
    # (main.cpp). So the console's choice goes into the local config, where the
    # engine really reads it -- otherwise every push drew at the phone's ratio.
    if "keep_aspect" in p:
        kp = 1 if int(p["keep_aspect"]) else 0
        lc_path = "/var/opt/waze-on-cluster/waze-on-cluster.local.conf"
        script = ("f=%s; grep -q '^fullview_keep_aspect' $f && "
                  "sed -i 's|^fullview_keep_aspect *=.*|fullview_keep_aspect = %d|' $f "
                  "|| printf 'fullview_keep_aspect = %d\\n' >> $f" % (lc_path, kp, kp))
        ssh_run(["sh", "-c", '"%s"' % script], car, timeout=20)
    # 6. restart so the profile is read again
    rs = ssh_run(["systemctl", "restart", "waze-on-cluster.service",
                  "cluster-render.service"], car, timeout=90)
    if rs.returncode != 0:
        return {"ok": False, "msg": "重启服务失败：" + (rs.stderr.strip() or "unknown")}
    time.sleep(8)
    # 7. the profile must have loaded, or there is no shape at all
    code = last_car(car)
    if code in ("unknown", "not recognised", "—"):
        return {"ok": False,
                "msg": "conf 已上传但 G08 profile 没有加载（car: %s），"
                       "遮罩不会生效 —— 检查 G08.conf 是否有非法值。" % code}
    detail = f"（car: {code}）" if code else ""
    return {"ok": True,
            "msg": f"已改 {len(changed)} 项（{', '.join(changed)}），"
                   f"重启并切到 {mode}{detail}{real_note}",
            "map_rect": updates.get("map_rect", ""),
            "safe_rect": updates.get("safe_rect", "")}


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
        # 控制台用的图片（仪表底图、实车照片）：只服务它自己所在目录里的图片，
        # 免得把整棵目录树暴露出去。
        image = request_path(self.path.split("?")[0])
        if image.lower().endswith((".png", ".jpg", ".jpeg")):
            full = os.path.join(os.path.dirname(DEFAULT_HTML), os.path.basename(image))
            if os.path.isfile(full):
                with open(full, "rb") as f:
                    body = f.read()
                self.send_response(200)
                self.send_header("Content-Type",
                                 "image/png" if full.lower().endswith(".png") else "image/jpeg")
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
