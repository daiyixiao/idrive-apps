#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""build_on_linux.py — remote Linux Docker build & test runner.

The head unit's binaries are amd64, built inside the Ubuntu 18.04 image
declared in native/cluster-render/docker/Dockerfile (gcc 7.5 / glibc 2.27).
This script mirrors the working tree onto the build server, optionally runs
unit tests (--test), runs `release/tool_artifact.js` / `tools/build.js`, and
pulls the .tgz artifacts back into build/artifact/.

    python tools/build_on_linux.py                       # cluster-render + waze-on-cluster
    python tools/build_on_linux.py --all --test          # test + build all 3 packages
"""
import argparse
import io
import json
import os
import posixpath
import sys
import tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, ".."))
COMPONENTS = ("cluster-render", "waze-on-cluster")
APPS = ("robertn_waze_cluster",)
MIRROR = ("native", "apps", "release", "tools")
SKIP_DIRS = {"build", "node_modules", "__pycache__", ".git"}
SKIP_EXT = (".tgz", ".o", ".a", ".so", ".pyc")
IMAGE_TAG = "cluster-render-build:3699913768"
IMAGE_ARCHIVE = os.path.normpath(os.path.join(REPO, "..", "wsl", "cluster-render-build-3699913768.tar.gz"))


def parse_args():
    ap = argparse.ArgumentParser()
    ap.add_argument("components", nargs="*", default=None)
    ap.add_argument("--all", action="store_true", help="also pack the apps")
    ap.add_argument("--test", action="store_true", help="run unit tests before building")
    ap.add_argument("--test-only", action="store_true", help="run unit tests only without packaging")
    ap.add_argument("--host", default=os.environ.get("BUILD_HOST", "192.168.99.171"))
    ap.add_argument("--port", type=int, default=int(os.environ.get("BUILD_PORT", "22")))
    ap.add_argument("--user", default=os.environ.get("BUILD_USER", "root"))
    ap.add_argument("--pass", dest="password",
                    default=os.environ.get("BUILD_PASS", "lhyj2026"))
    ap.add_argument("--dir", default=os.environ.get("BUILD_DIR", "/root/idrive-apps"))
    ap.add_argument("--out", default=os.path.join(REPO, "build", "artifact"))
    ap.add_argument("--no-clean", action="store_true",
                    help="keep the builder's build/ dirs: faster, but a header "
                         "change then links objects of two struct layouts")
    return ap.parse_args()


def ssh(host, port, user, password):
    import paramiko
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    c.connect(host, port, user, password, timeout=15, banner_timeout=20,
              auth_timeout=20)
    return c


def run(c, cmd, timeout=1800, quiet=False):
    chan = c.get_transport().open_session()
    chan.settimeout(timeout)
    chan.set_combine_stderr(True)
    chan.exec_command(cmd)
    out = b""
    for chunk in iter(lambda: chan.recv(65536), b""):
        out += chunk
        if not quiet:
            sys.stdout.write(chunk.decode("utf-8", "replace"))
            sys.stdout.flush()
    rc = chan.recv_exit_status()
    return rc, out.decode("utf-8", "replace")


def add_normalized(tar, full, arcname):
    """A file as the repository holds it: LF, whatever the checkout did.

    This tree is checked out on Windows, where core.autocrlf turns every text
    file's LF into CRLF, and the mirror is what the builder compiles and packs
    from: the shipped .sh, .js, .service and .conf files would carry CRLF onto
    the car, and the host tests that read a shipped file themselves (not
    through cluster-render's config parser, which trims it) would see "1\\r".
    Text is anything without a NUL byte in its first 8 KB; a binary file is
    added as it is."""
    with open(full, "rb") as f:
        data = f.read()
    if b"\r\n" in data and b"\0" not in data[:8192]:
        data = data.replace(b"\r\n", b"\n")
        info = tar.gettarinfo(full, arcname=arcname)
        info.size = len(data)
        tar.addfile(info, io.BytesIO(data))
    else:
        tar.add(full, arcname=arcname)


def mirror_tarball(path):
    """native/, apps/, release/, tools/ without build outputs; one .tgz."""
    if os.path.exists(path):
        os.remove(path)
    with tarfile.open(path, "w:gz") as tar:
        for top in MIRROR:
            base = os.path.join(REPO, top)
            if not os.path.isdir(base):
                continue
            for dirpath, dirnames, filenames in os.walk(base):
                dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
                for name in filenames:
                    if name.endswith(SKIP_EXT):
                        continue
                    full = os.path.join(dirpath, name)
                    add_normalized(tar, full, os.path.relpath(full, REPO))
    return path


def main():
    a = parse_args()
    import paramiko

    want = a.components or list(COMPONENTS)
    if a.all:
        want = want + [x for x in APPS if x not in want]

    local_tgz = os.path.join(REPO, "build", "_mirror.tgz")
    os.makedirs(os.path.dirname(local_tgz), exist_ok=True)
    print("[1/5] packing the working tree")
    mirror_tarball(local_tgz)
    print("      %.1f MB" % (os.path.getsize(local_tgz) / 1e6))

    print("[2/5] uploading to %s:%d:%s" % (a.host, a.port, a.dir))
    c = ssh(a.host, a.port, a.user, a.password)
    sftp = c.open_sftp()
    run(c, "mkdir -p %s" % a.dir, quiet=True)
    sftp.put(local_tgz, posixpath.join(a.dir, "_mirror.tgz"))
    run(c, "cd %s && tar xzf _mirror.tgz && rm -f _mirror.tgz" % a.dir, quiet=True)
    # The app's own source package lands next to it, not in build/artifact.
    os.remove(local_tgz)

    rc_img, _ = run(c, "docker image inspect %s >/dev/null 2>&1" % IMAGE_TAG, quiet=True)
    if rc_img != 0 and os.path.isfile(IMAGE_ARCHIVE):
        print("      loading Docker image %s from %s" % (IMAGE_TAG, IMAGE_ARCHIVE))
        remote_img = posixpath.join(a.dir, os.path.basename(IMAGE_ARCHIVE))
        sftp.put(IMAGE_ARCHIVE, remote_img)
        run(c, "docker load -i %s && rm -f %s" % (remote_img, remote_img))

    # A mirror only overwrites sources: the builder's object files stay. After
    # a header change those objects describe the old struct layout while the
    # new ones describe the new, and the mixed binary fails in ways that look
    # like code bugs -- a free() on a stale pointer, "a frame is taken without
    # a copy". Build from nothing unless the caller says the headers are the
    # same (the Makefile has no -MMD dependency files).
    if not a.no_clean:
        print("[3/5] clearing the builder's object files")
        for name in COMPONENTS:
            run(c, "rm -rf %s" % posixpath.join(a.dir, "native", name, "build"),
                quiet=True)

    if a.test or a.test_only:
        print("[test] running unit tests on %s" % a.host)
        test_cmds = [
            ("cluster-render compositor & video_composite",
             "cd %s/native/cluster-render && docker run --rm --platform linux/amd64 "
             "--user \"$(id -u):$(id -g)\" -v \"$(pwd):/w/cluster-render\" "
             "-w /w/cluster-render %s bash -c "
             "\"make -j2 BUILD=build/x86 CXX=g++ build/x86/host/compositor_test "
             "build/x86/host/video_composite_test && build/x86/host/compositor_test "
             "&& build/x86/host/video_composite_test\"" % (a.dir, IMAGE_TAG)),
            ("waze-on-cluster test-x86", "cd %s && make -C native/waze-on-cluster test-x86" % a.dir),
            ("waze-on-cluster test-node", "cd %s && make -C native/waze-on-cluster test-node" % a.dir),
        ]
        for label, cmd in test_cmds:
            print("  -> %s" % label)
            rc, _ = run(c, cmd)
            if rc != 0:
                print("!! %s failed (rc=%d)" % (label, rc), file=sys.stderr)
                sftp.close()
                c.close()
                return rc
        if a.test_only:
            sftp.close()
            c.close()
            print("tests passed")
            return 0

    print("[4/5] building")
    made = []
    for name in want:
        if name in APPS:
            # tools/build.js prints a JSON summary, not the artifact path; the
            # source package's name is the app id and version in mgu-app.json.
            app_dir = posixpath.join(a.dir, "apps", name)
            with open(os.path.join(REPO, "apps", name, "mgu-app.json"),
                      encoding="utf-8") as f:
                app = json.load(f)
            remote = posixpath.join(app_dir, "%s@%s.src.tgz"
                                    % (app["id"], app["version"]))
            cmd = "cd %s && node tools/build.js" % app_dir
        else:
            remote = None
            cmd = ("cd %s && node release/tool_artifact.js native/%s --out /tmp/kit"
                   % (a.dir, name))
        rc, out = run(c, cmd)
        if rc != 0:
            print("!! %s failed (rc=%d)" % (name, rc), file=sys.stderr)
            sftp.close()
            c.close()
            return rc
        if remote is None:
            tail = [l for l in out.splitlines() if l.endswith(".tgz")]
            if not tail:
                print("!! %s printed no artifact path" % name, file=sys.stderr)
                sftp.close()
                c.close()
                return 1
            remote = tail[-1].strip()
        made.append((name, remote))

    print("[5/5] fetching")
    os.makedirs(a.out, exist_ok=True)
    for name, remote in made:
        local = os.path.join(a.out, posixpath.basename(remote))
        sftp.get(remote, local)
        print("      %-46s %8d B" % (os.path.basename(local),
                                     os.path.getsize(local)))
    sftp.close()
    c.close()
    print("done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
