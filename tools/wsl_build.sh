#!/usr/bin/env bash
# THE ONLY SUPPORTED RELEASE BUILD PATH - canonical copy, tracked in git.
# Local WSL2 build chain for the three head-unit apps.
#
# The head-unit binary must be built with gcc 7.5 / glibc 2.27, so the real
# compile happens inside the Ubuntu 18.04 image declared in
# native/cluster-render/docker/Dockerfile. WSL only needs docker + make + node;
# the repository is mirrored from /mnt/d into the WSL ext4 filesystem because
# make/docker are far faster and less surprising there than on drvfs.
# The old remote-240 builders (_build_20xx.py, tools/build_on_linux.py) are
# DISABLED; the <workspace>/wsl/wsl_build.sh wrapper only forwards here.
#
# Three apps are produced into the Windows artifact directory:
#   native/cluster-render          tool_artifact.js -> cluster-render@X.tgz
#   native/waze-on-cluster         tool_artifact.js -> waze-on-cluster@X.tgz
#   apps/robertn_waze_cluster      tools/build.js   -> robertn_waze_cluster@X.src.tgz
#
#   bash tools/wsl_build.sh check          # read-only: tools, daemon, source, image
#   bash tools/wsl_build.sh setup          # one time: apt deps, docker, image, all 3
#   bash tools/wsl_build.sh build          # every day: sync -> build all 3 -> publish
#   bash tools/wsl_build.sh build woc      # or just one: all | woc | cr | app
#
# Every path can be overridden with an environment variable. The offline
# Docker image archive (101 MB) is intentionally NOT tracked by git.
set -Eeuo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_DIR=$(cd "$SCRIPT_DIR/.." && pwd)      # .../idrive-apps-git
WIN_SRC=${WIN_SRC:-$REPO_DIR}
ART_WIN=${ART_WIN:-$WIN_SRC/build/artifact}
WSL_SRC=${WSL_SRC:-$HOME/idrive-apps}
OUT_DIR=${OUT_DIR:-$HOME/woc-artifacts}
COMPONENT=native/waze-on-cluster
BUILDER_IMAGE_CKSUM=3699913768   # the LF Dockerfile on 192.168.20.240
# Exported from the build host with `docker save | gzip`; loading it offline
# avoids pulling ubuntu:18.04 through Docker Hub and guarantees the same ABI.
# The 101 MB archive is NOT in git. Search order: explicit env var, beside
# this script, then the workspace's wsl/ directory (where it lives today).
IMAGE_NAME=cluster-render-build-$BUILDER_IMAGE_CKSUM.tar.gz
if [ -z "${IMAGE_ARCHIVE:-}" ]; then
    for _candidate in "$SCRIPT_DIR/$IMAGE_NAME" "$(dirname "$REPO_DIR")/wsl/$IMAGE_NAME"; do
        if [ -s "$_candidate" ]; then IMAGE_ARCHIVE=$_candidate; break; fi
    done
    IMAGE_ARCHIVE=${IMAGE_ARCHIVE:-$SCRIPT_DIR/$IMAGE_NAME}
fi
unset _candidate
SUDO=""

log()  { printf '[%s] %-5s %s\n' "$(date +%H:%M:%S)" "$1" "${*:2}"; }
die()  { log ERROR "${*:2}"; exit 1; }
warn() { log WARN "$*"; }

require_wsl() {
    # A native Linux host gives the same environment the WSL distro does, and
    # the chain (rsync -> LF normalise -> docker -> make) is the same; the
    # marker below only keeps a Windows Git Bash from running it. BUILD_HOST_ANY=1
    # is how a real Linux box says so.
    if [ -n "${BUILD_HOST_ANY:-}" ]; then
        [ "$(uname -m)" = x86_64 ] ||
            die 1 "the build image is linux/amd64; this host is $(uname -m)"
        return 0
    fi
    grep -qiE 'microsoft|wsl' /proc/version 2>/dev/null ||
        die 1 "not running inside WSL2 (/proc/version has no microsoft/WSL marker; BUILD_HOST_ANY=1 for a Linux host)"
    [ "$(uname -m)" = x86_64 ] ||
        die 1 "the build image is linux/amd64; this WSL is $(uname -m)"
}

require_source() {
    [ -f "$WIN_SRC/$COMPONENT/component.json" ] ||
        die 1 "Windows source not visible at $WIN_SRC (is the D: drive mounted?)"
}

init_sudo() {
    [ -n "$SUDO" ] && return 0
    if [ "$(id -u)" -eq 0 ]; then
        SUDO=""
    else
        SUDO=sudo
        if ! sudo -n true 2>/dev/null; then
            die 1 "sudo needs a password: run 'sudo -v' in this WSL terminal first, then re-run"
        fi
    fi
}

# Docker can be reached three ways: already usable, daemon started by this
# script, or via a PATH shim that prefixes sudo. The shim stays inside the
# mirrored tree and is only exported for this process, so it never shadows the
# system docker for anything else.
ensure_docker() {
    if docker info >/dev/null 2>&1; then
        log OK "docker daemon reachable"
        return 0
    fi
    init_sudo
    log INFO "starting docker daemon"
    if command -v systemctl >/dev/null 2>&1 && systemctl is-system-running >/dev/null 2>&1; then
        $SUDO systemctl start docker >/dev/null 2>&1 || true
    fi
    $SUDO service docker start >/dev/null 2>&1 || {
        $SUDO sh -c 'dockerd >/var/log/dockerd.log 2>&1 &' || true
    }
    local i
    for i in $(seq 1 30); do
        docker info >/dev/null 2>&1 && { log OK "docker daemon reachable"; return 0; }
        sleep 1
    done
    if $SUDO docker info >/dev/null 2>&1; then
        mkdir -p "$WSL_SRC/.wsl-bin"
        printf '#!/bin/sh\nexec %s /usr/bin/docker "$@"\n' "$SUDO" > "$WSL_SRC/.wsl-bin/docker"
        chmod +x "$WSL_SRC/.wsl-bin/docker"
        export PATH="$WSL_SRC/.wsl-bin:$PATH"
        log OK "docker reachable through sudo shim"
        return 0
    fi
    tail -20 /var/log/dockerd.log 2>/dev/null || true
    die 1 "docker daemon unavailable inside WSL (see /var/log/dockerd.log)"
}

# Mirror the Windows working tree, then normalise line endings. git stores LF
# but the Windows checkout is mostly CRLF, while the builder's checkout on
# 192.168.20.240 is LF. rsync preserves the bytes, so without this every
# packed .js/.sh/.conf/.service keeps a stray \r: the head unit's busybox sh
# then fails with "set: illegal option -", and systemd drop-ins would carry a
# trailing \r on ExecStart. Normalising also pins the Dockerfile's cksum to
# 3699913768 (CRLF gives 2094467155 and would pull a different image tag).
sync_sources() {
    require_source
    mkdir -p "$WSL_SRC"
    rsync -a --delete \
        --exclude '.git/' --exclude 'build/' --exclude 'node_modules/' \
        --exclude 'car-evidence/' --exclude '*.tgz' \
        --exclude '_*.png' --exclude '_*.jpg' --exclude '_*.pgm' --exclude '_*.ppm' \
        --exclude '_*.log' --exclude '*.exe' \
        "$WIN_SRC/" "$WSL_SRC/"
    # Extension-agnostic on purpose: normalise every text file and skip
    # anything with a NUL (binaries, fonts, images, tarballs). An extension
    # allowlist missed package/LICENSE-qrcodegen.txt in the RHMI app; the
    # publishing guard below would then reject its own package.
    python3 - "$WSL_SRC" <<'PY'
import os, sys
n = 0
for dp, dn, fn in os.walk(sys.argv[1]):
    for f in fn:
        p = os.path.join(dp, f)
        try:
            b = open(p, 'rb').read()
        except OSError:
            continue
        if b'\x00' in b[:4096] or b'\r\n' not in b:
            continue
        open(p, 'wb').write(b.replace(b'\r\n', b'\n'))
        n += 1
print('normalised %d CRLF text files' % n)
PY
    local ck
    ck=$(cksum < "$WSL_SRC/native/cluster-render/docker/Dockerfile" | cut -d' ' -f1)
    log OK "sources mirrored to $WSL_SRC (Dockerfile cksum $ck)"
    [ "$ck" = "$BUILDER_IMAGE_CKSUM" ] ||
        warn "builder used image tag $BUILDER_IMAGE_CKSUM; local tag is $ck (Dockerfile changed?)"
}

build_image() {
    local ck image
    ck=$(cksum < "$WSL_SRC/native/cluster-render/docker/Dockerfile" | cut -d' ' -f1)
    image="cluster-render-build:$ck"
    if docker image inspect "$image" >/dev/null 2>&1; then
        log OK "build image present: $image"
        return 0
    fi
    if [ -s "$IMAGE_ARCHIVE" ]; then
        log INFO "loading prebuilt image offline from $IMAGE_ARCHIVE"
        gunzip -c "$IMAGE_ARCHIVE" | docker load >/dev/null ||
            die 1 "docker load failed for $IMAGE_ARCHIVE"
        # The archive carries the builder's tag; re-tag if the Dockerfile's
        # checksum has since changed, so the Makefile finds this same layer.
        docker tag "cluster-render-build:$BUILDER_IMAGE_CKSUM" "$image" 2>/dev/null || true
        docker image inspect "$image" >/dev/null 2>&1 ||
            die 1 "archive did not contain $image (tag mismatch)"
        log OK "build image ready (offline): $image"
        return 0
    fi
    log INFO "building $image (pulls pinned ubuntu:18.04 once)"
    docker build -q --platform linux/amd64 -t "$image" \
        "$WSL_SRC/native/cluster-render/docker" ||
        die 1 "docker build failed (network / proxy / registry access?)"
    log OK "build image ready: $image"
}

# Guard the exact regression a Windows -> WSL rsync introduces: a CRLF shell
# script or systemd unit packed verbatim. Fail the build instead of publishing
# a package the head unit cannot execute.
assert_lf_package() {
    local pkg=$1 bad
    bad=$(python3 - "$pkg" <<'PY'
import sys, tarfile
t = tarfile.open(sys.argv[1])
bad = []
for m in t.getmembers():
    if not m.isfile():
        continue
    b = t.extractfile(m).read()
    if b'\x00' in b[:4096]:          # compiled binary / font / image
        continue
    if b'\r\n' in b:
        bad.append(m.name)
sys.stdout.write('\n'.join(bad))
PY
    ) || die 1 "cannot inspect $pkg"
    [ -z "$bad" ] || die 1 "CRLF text in $pkg: ${bad//$'\n'/, }"
    log OK "package text is LF: $(basename "$pkg")"
}

publish() {
    local src=$1 name=$2 dst
    assert_lf_package "$src"
    dst="$ART_WIN/$name"
    cp -f "$src" "$dst"
    cmp -s "$src" "$dst" || die 1 "artifact copy to $dst does not match"
    log OK "artifact published: $dst"
    printf '  size   %s B\n' "$(stat -c %s "$dst")"
    printf '  sha256 %s\n' "$(sha256sum "$dst" | cut -d' ' -f1)"
}

# tool_artifact.js reads component.json's "build": ["make","target"], so the
# compile, the ABI import check and the tgz packing are one command. Both
# native tools (cluster-render and waze-on-cluster) use this path.
pack_tool() {
    local dir=$1 meta ver id pkg
    meta="$WSL_SRC/$dir/component.json"
    ver=$(sed -n 's/^ *"version": *"\([^"]*\)".*/\1/p' "$meta" | head -1)
    id=$(sed -n 's/^ *"id": *"\([^"]*\)".*/\1/p' "$meta" | head -1)
    [ -n "$ver" ] && [ -n "$id" ] || die 1 "cannot read id/version from $dir/component.json"
    mkdir -p "$OUT_DIR" "$ART_WIN"
    log INFO "building $id $ver ($dir)"
    ( cd "$WSL_SRC" && node release/tool_artifact.js "$dir" --out "$OUT_DIR" ) ||
        die 1 "$id: make target / packing failed"
    pkg="$OUT_DIR/$id@$ver.tgz"
    [ -s "$pkg" ] || die 1 "$id: expected artifact missing: $pkg"
    publish "$pkg" "$id@$ver.tgz"
}

# The RHMI app is not a "tool": tools/build.js writes its .src.tgz beside
# mgu-app.json, and the head unit links it against its own oap-sdk at install.
pack_app() {
    local dir=apps/robertn_waze_cluster meta ver id pkg
    meta="$WSL_SRC/$dir/mgu-app.json"
    ver=$(sed -n 's/^ *"version": *"\([^"]*\)".*/\1/p' "$meta" | head -1)
    id=$(sed -n 's/^ *"id": *"\([^"]*\)".*/\1/p' "$meta" | head -1)
    [ -n "$ver" ] && [ -n "$id" ] || die 1 "cannot read id/version from $dir/mgu-app.json"
    mkdir -p "$ART_WIN"
    log INFO "building $id $ver (RHMI source package)"
    ( cd "$WSL_SRC/$dir" && node tools/build.js ) ||
        die 1 "$id: node tools/build.js failed"
    pkg="$WSL_SRC/$dir/$id@$ver.src.tgz"
    [ -s "$pkg" ] || die 1 "$id: expected artifact missing: $pkg"
    publish "$pkg" "$id@$ver.src.tgz"
}

pack_all() {
    pack_tool native/cluster-render
    pack_tool native/waze-on-cluster
    pack_app
}

install_deps() {
    init_sudo
    local pkgs=(docker.io make python3 rsync nodejs ca-certificates curl)
    log INFO "apt: ${pkgs[*]}"
    $SUDO apt-get update -qq || die 1 "apt-get update failed"
    $SUDO DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
        --no-install-recommends "${pkgs[@]}" >/dev/null || die 1 "apt install failed"
    local major mkfull mkver
    major=$(node --version 2>/dev/null | sed 's/^v//' | cut -d. -f1)
    [ -n "$major" ] && [ "$major" -ge 12 ] ||
        die 1 "node >= 12 required (got $(node --version 2>/dev/null || echo none))"
    mkfull=$(make --version 2>/dev/null)
    mkver=${mkfull%%$'\n'*}
    log OK "node $(node --version), $mkver"
}

cmd_check() {
    local distro=unknown
    [ -r /etc/os-release ] && distro=$(. /etc/os-release && echo "$PRETTY_NAME")
    log INFO "kernel   $(uname -sr)"
    log INFO "distro   $distro"
    log INFO "user     $(id -un) uid=$(id -u)"
    for t in bash make node python3 rsync docker cksum; do
        if command -v "$t" >/dev/null 2>&1; then
            printf '  %-9s %s\n' "$t" "$(command -v "$t")"
        else
            printf '  %-9s MISSING\n' "$t"
        fi
    done
    command -v node >/dev/null 2>&1 && log INFO "node     $(node --version)"
    command -v docker >/dev/null 2>&1 && log INFO "docker   $(docker --version 2>/dev/null)"
    if docker info >/dev/null 2>&1; then
        log OK "docker daemon reachable"
        docker images --format '  image    {{.Repository}}:{{.Tag}} {{.Size}}' | grep cluster-render-build || true
    else
        warn "docker daemon not reachable yet (run: bash $0 setup)"
    fi
    if [ -s "$IMAGE_ARCHIVE" ]; then
        log OK "offline image archive: $IMAGE_ARCHIVE ($(stat -c %s "$IMAGE_ARCHIVE") B)"
    else
        warn "no offline image archive: setup will pull ubuntu:18.04 over the network"
    fi
    if [ -f "$WIN_SRC/$COMPONENT/component.json" ]; then
        log OK "Windows source visible at $WIN_SRC"
    else
        warn "Windows source NOT visible at $WIN_SRC"
    fi
    [ -d "$WSL_SRC/$COMPONENT" ] && log OK "WSL mirror present at $WSL_SRC" ||
        warn "WSL mirror not created yet (run: bash $0 setup)"
}

cmd_setup() {
    require_wsl
    require_source
    install_deps
    ensure_docker
    sync_sources
    build_image
    log OK "environment ready; building all three apps as a smoke test"
    pack_all
    log OK "done. Daily command: bash $0 build [all|woc|cr|app]"
}

cmd_build() {
    local what=${1:-all}
    require_wsl
    ensure_docker
    sync_sources
    build_image
    case "$what" in
        all)                       pack_all ;;
        woc|waze-on-cluster)       pack_tool "$COMPONENT" ;;
        cr|cluster-render)         pack_tool native/cluster-render ;;
        app|robertn|robertn_waze_cluster) pack_app ;;
        *) die 1 "unknown component '$what' (use all | woc | cr | app)" ;;
    esac
}

usage() {
    awk 'NR==1 {next} /^#/ {sub(/^# ?/, ""); print; next} \
         /^[[:space:]]*$/ {print ""; next} {exit}' "$0"
}

case "${1:-build}" in
    check) cmd_check ;;
    setup) cmd_setup ;;
    build) cmd_build "${2:-all}" ;;
    -h|--help|help) usage ;;
    *) usage >&2; exit 2 ;;
esac
