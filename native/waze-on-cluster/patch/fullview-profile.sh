#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 FullView contributors
# fullview-profile.sh — install, remove or restore a FullView vehicle profile
# on the head unit: copy the profile into the render's profile directory and
# point fullview_profile at it in waze-on-cluster.local.conf. Every overwrite
# keeps a timestamped backup; remove/restore put the previous file back, so
# the stock map is one command away.
#
# The render ships fullview_profile = ID7, the universal iDrive 7 profile, so
# a store install needs none of this. These commands are for the car that
# wants its own numbers (install) or no FullView at all (remove).
#
#   fullview-profile.sh list
#   fullview-profile.sh status
#   fullview-profile.sh install <name>      # vehicles/<name>.conf -> the unit's profile dir
#   fullview-profile.sh remove              # fullview_profile = none, restore the last backup
#   fullview-profile.sh restore [backup]    # put a backup (default: the newest) back
#
# Overrides: WOC_LOCAL_CONF, WOC_PROFILE_DIR, WOC_SOURCE_DIR (where the
# vehicles/*.conf ship; default: vehicles/ beside this script as the kit lays
# it out, or ../vehicles from patch/ in the source tree). Run deliberately,
# with the car parked and on stable power; the render reads the profile at
# its next start, so a restart of the render (or the unit) applies it.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
LOCAL_CONF=${WOC_LOCAL_CONF:-/var/opt/waze-on-cluster/waze-on-cluster.local.conf}
PROFILE_DIR=${WOC_PROFILE_DIR:-/var/opt/waze-on-cluster/vehicles}
# The kit puts this script at the component root with vehicles/ beside it; the
# source tree keeps it in patch/, one level below vehicles/. Picking ../vehicles
# unconditionally made `install G08` on the unit look for a directory that is
# not there.
if [ -n "${WOC_SOURCE_DIR:-}" ]; then
    SOURCE_DIR=$WOC_SOURCE_DIR
elif [ -d "$HERE/vehicles" ]; then
    SOURCE_DIR="$HERE/vehicles"
else
    SOURCE_DIR="$HERE/../vehicles"
fi

now() { date +%Y%m%d-%H%M%S; }

conf_get() {
    # the value of "fullview_profile = ..." in the local conf, or empty
    [ -f "$LOCAL_CONF" ] || return 0
    sed -n 's/^fullview_profile *= *//p' "$LOCAL_CONF" | tail -1
}

profile_base() {
    # the value of "base = ..." in a profile file, or empty: a profile may name
    # another one to inherit every key it does not set
    [ -f "$1" ] || return 0
    sed -n 's/^base *= *//p' "$1" | tail -1
}

conf_set() {
    # set (or, with an empty value, remove) fullview_profile in the local conf,
    # keeping every other line; create the file with a header if absent
    local value=$1 tmp
    tmp="$LOCAL_CONF.tmp-fullview"
    if [ -f "$LOCAL_CONF" ]; then
        grep -v '^fullview_profile *=' "$LOCAL_CONF" > "$tmp" || true
    else
        printf '# waze-on-cluster local configuration\n' > "$tmp"
    fi
    [ -n "$value" ] && printf 'fullview_profile = %s\n' "$value" >> "$tmp"
    mv "$tmp" "$LOCAL_CONF"
}

backups() {
    # The profile file's backups, newest first, ordered by the timestamp in the
    # name: cp -p keeps the source's mtime, so ls -t ordered these by how old
    # the profile was, not by when the backup was taken.
    ls -1 "$PROFILE_DIR"/.*.bak-* 2>/dev/null | sort -r || true
}

backup_path() {
    # A free timestamped name. Two runs in the same second used to share one
    # name, and cp -p then overwrote the only backup with the file being
    # replaced -- `restore` handed back the new profile, not the old one.
    base="$PROFILE_DIR/.$1.conf.bak-$(now)"
    p=$base
    n=1
    while [ -e "$p" ]; do
        p="$base-$n"
        n=$((n + 1))
    done
    printf '%s\n' "$p"
}

case "${1:-}" in
    list)
        echo "source profiles in $SOURCE_DIR:"
        ls -1 "$SOURCE_DIR"/*.conf 2>/dev/null | grep -v template.conf | xargs -n1 basename 2>/dev/null | sed 's/\.conf$//' | sed 's/^/  /' || true
        echo "installed in $PROFILE_DIR:"
        ls -1 "$PROFILE_DIR"/*.conf 2>/dev/null | xargs -n1 basename 2>/dev/null | sed 's/^/  /' || echo "  (none)"
        ;;
    status)
        echo "local conf:      $LOCAL_CONF"
        echo "profile dir:     $PROFILE_DIR"
        ptr=$(conf_get)
        if [ -z "$ptr" ]; then
            echo "fullview_profile=(unset; the render's shipped default applies)"
        else
            echo "fullview_profile=$ptr"
        fi
        backups | head -3 | sed 's/^/backup:          /' || true
        ;;
    install)
        name=${2:?usage: fullview-profile.sh install <name>}
        src="$SOURCE_DIR/$name.conf"
        [ -f "$src" ] || { echo "error: no profile '$name' in $SOURCE_DIR" >&2; exit 2; }
        mkdir -p "$PROFILE_DIR"
        dst="$PROFILE_DIR/$name.conf"
        if [ -f "$dst" ]; then
            bak=$(backup_path "$name")
            cp -p "$dst" "$bak"
            echo "backup: $bak"
        fi
        cp -p "$src" "$dst"
        # A profile may inherit from another one ("base = ID7"). The render
        # resolves that name beside the profile it reads, so the base has to be
        # in this directory too: copy the chain, deepest last, or the profile
        # fails to load and FullView stays off on the stock map.
        b=$(profile_base "$src")
        depth=0
        while [ -n "$b" ]; do
            if [ "$depth" -ge 4 ]; then
                echo "warning: base chain longer than 4, stopped at '$b'" >&2
                break
            fi
            bsrc="$SOURCE_DIR/$b.conf"
            if [ ! -f "$bsrc" ]; then
                echo "warning: base profile '$b' not found in $SOURCE_DIR" >&2
                break
            fi
            cp -p "$bsrc" "$PROFILE_DIR/$b.conf"
            [ "$b" = "$name" ] && break
            echo "base:      $PROFILE_DIR/$b.conf"
            b=$(profile_base "$bsrc")
            depth=$((depth + 1))
        done
        # A profile may ship a silhouette mask beside the conf (shape_mask,
        # resolved relative to the profile's directory).
        if [ -d "$SOURCE_DIR/masks" ]; then
            mkdir -p "$PROFILE_DIR/masks"
            cp -p "$SOURCE_DIR"/masks/* "$PROFILE_DIR/masks"/ 2>/dev/null || true
            echo "masks:     $PROFILE_DIR/masks"
        fi
        conf_set "$name"
        echo "installed: $dst"
        echo "fullview_profile = $name"
        echo "takes effect at the render's next start (restart the render or the unit)."
        ;;
    remove)
        name=$(conf_get)
        if [ -z "$name" ] || [ "$name" = "none" ]; then
            echo "no profile installed; already on the stock map"
            exit 0
        fi
        dst="$PROFILE_DIR/$name.conf"
        newest=$(backups | head -1 || true)
        if [ -n "$newest" ]; then
            mv "$newest" "$dst"
            echo "restored: $dst (from the newest backup)"
        else
            rm -f "$dst"
            echo "removed: $dst (no backup to restore)"
        fi
        # "none", not an empty value: clearing the line would hand the render
        # back to the shipped ID7 default and the panel would stay on.
        conf_set "none"
        echo "fullview_profile = none; the stock map at the render's next start."
        ;;
    restore)
        name=$(conf_get)
        [ "$name" != "none" ] || name=
        [ -n "$name" ] || name=${2:-}
        [ -n "$name" ] || { echo "error: no profile installed and none named; usage: fullview-profile.sh restore [name]" >&2; exit 2; }
        pick=${2:-}
        [ -n "$pick" ] || pick=$(backups | head -1 || true)
        [ -n "$pick" ] || { echo "error: no backup of '$name' found in $PROFILE_DIR" >&2; exit 1; }
        [ -f "$pick" ] || { echo "error: backup '$pick' not found" >&2; exit 2; }
        cp -p "$PROFILE_DIR/$name.conf" "$(backup_path "$name")" 2>/dev/null || true
        mv "$pick" "$PROFILE_DIR/$name.conf"
        echo "restored: $PROFILE_DIR/$name.conf (from $pick)"
        ;;
    *)
        echo "usage: fullview-profile.sh list|status|install <name>|remove|restore [backup]" >&2
        exit 2
        ;;
esac
