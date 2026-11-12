#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 FullView contributors
# car_evidence.sh — one shot of everything a FullView diagnosis needs, in one
# tarball under /tmp. Run on the head unit with the car parked, ideally while
# the symptom is on screen; it changes nothing.
#
#   sh car_evidence.sh            # writes /tmp/woc-evidence-<stamp>.tgz
#
# Pull it back with scp and read status.txt first: it carries each target's
# effective slot, scene, size, state and reason, rewritten every second.
set -eu

STAMP=$(date +%Y%m%d-%H%M%S)
OUT=/tmp/woc-evidence-$STAMP
mkdir -p "$OUT"

grab() {
    # grab <file> <name>: copy if readable, note its absence otherwise
    if [ -r "$1" ]; then
        cp "$1" "$OUT/$2"
    else
        echo "missing: $1" >> "$OUT/absent.txt"
    fi
}

{
    date
    uptime
    cat /proc/sys/kernel/random/boot_id 2>/dev/null || true
} > "$OUT/when.txt"

# What is actually installed: the current symlink and the versions beside it.
for c in waze-on-cluster cluster-render; do
    {
        echo "== $c"
        ls -l "/var/opt/$c/current" 2>&1 || true
        ls -l "/var/opt/$c/versions" 2>&1 || true
    } >> "$OUT/installed.txt"
    grab "/var/opt/$c/current/$c.conf" "$c.conf"
done
grab /var/opt/cluster-render/cluster-render.local.conf cluster-render.local.conf
grab /var/opt/waze-on-cluster/waze-on-cluster.local.conf waze-on-cluster.local.conf
grab /var/opt/waze-on-cluster/state/waze-on-cluster.state.conf waze-on-cluster.state.conf

# The live profile: the pointer, then the file it names.
PROFILE=$(sed -n 's/^fullview_profile *= *//p' \
    /var/opt/waze-on-cluster/waze-on-cluster.local.conf 2>/dev/null | tail -1)
echo "fullview_profile = ${PROFILE:-<unset>}" > "$OUT/profile-pointer.txt"
if [ -n "$PROFILE" ] && [ -r "$PROFILE" ]; then
    cp "$PROFILE" "$OUT/live-profile.conf"
    MASK=$(sed -n 's/^shape_mask *= *//p' "$PROFILE" | tail -1)
    case $MASK in
        /*) : ;;
        *) MASK=$(dirname "$PROFILE")/$MASK ;;
    esac
    [ -r "$MASK" ] && sha256sum "$MASK" > "$OUT/live-mask.sha256"
    ls -l "$(dirname "$PROFILE")/masks" > "$OUT/masks.txt" 2>&1 || true
fi

# The renderer's own view, twice three seconds apart: a hold or a yield that
# comes and goes shows in the difference.
grab /run/cluster-render/status.txt status-1.txt
sleep 3
grab /run/cluster-render/status.txt status-2.txt

for u in waze-on-cluster cluster-render; do
    systemctl cat "$u.service" > "$OUT/unit-$u.txt" 2>&1 || true
    systemctl show "$u.service" -p ActiveState -p SubState -p NRestarts \
        > "$OUT/state-$u.txt" 2>&1 || true
done
journalctl -u waze-on-cluster -u cluster-render -n 600 --no-pager \
    > "$OUT/journal.txt" 2>&1 || true

tar czf "$OUT.tgz" -C /tmp "woc-evidence-$STAMP"
rm -rf "$OUT"
echo "$OUT.tgz"