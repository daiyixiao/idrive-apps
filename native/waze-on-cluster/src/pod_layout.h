// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* pod_layout: where the three cards sit, as a named preset plus a fine shift.
 *
 * A KOMBI's bezel is not the same on every car: an M badge sits in the left
 * dial, a driver-attention camera window in the top centre, or neither. The
 * cards themselves are fine where they are on the car they were measured on,
 * so what changes is their place, not their size: six numbers, the speed
 * card's dx,dy, the turn card's and the trip card's, in the target's pixels.
 *
 * Four presets are enough for the variants a cluster comes in (none, m,
 * camera, both). A profile fills their numbers in; the layout file picks one
 * and can nudge any card again on top of it. The file is re-read while the
 * service runs (MapFeed::set_pod_shift), so a card's place is settled on the
 * car in a second rather than in a rebuild and an install. */
#ifndef WOC_POD_LAYOUT_H
#define WOC_POD_LAYOUT_H

#include <string>

namespace woc {

/* A card's move from where its profile puts it, in the target's pixels:
 * positive x right, positive y down. Zero is the profile's own place. */
struct PodShift {
    int speed_dx = 0, speed_dy = 0;
    int turn_dx = 0, turn_dy = 0;
    int trip_dx = 0, trip_dy = 0;

    bool any() const { return speed_dx || speed_dy || turn_dx || turn_dy || trip_dx || trip_dy; }
    bool same(const PodShift &o) const
    {
        return speed_dx == o.speed_dx && speed_dy == o.speed_dy && turn_dx == o.turn_dx &&
               turn_dy == o.turn_dy && trip_dx == o.trip_dx && trip_dy == o.trip_dy;
    }
};

/* Which of the three cards are drawn at all. A profile already has the
 * per-card keys that decide whether a card is built; this is the same
 * decision made while the service runs, so a card can be taken off the
 * glass -- and put back -- without a rebuild or a restart. */
struct PodSwitch {
    bool speed = true, turn = true, trip = true, bc = true;

    bool any_off() const { return !speed || !turn || !trip || !bc; }
    bool same(const PodSwitch &o) const
    {
        return speed == o.speed && turn == o.turn && trip == o.trip && bc == o.bc;
    }
};

/* The four a cluster comes in, in the order a profile writes them. */
const unsigned kLayoutPresets = 4;
extern const char *const kLayoutPresetNames[kLayoutPresets];   /* none, m, camera, both */

struct PodLayout {
    std::string preset = "none";          /* which of presets[] is in force */
    PodShift presets[kLayoutPresets];     /* full-panel presets, in kLayoutPresetNames order */
    PodShift map_presets[kLayoutPresets]; /* small-map presets, in kLayoutPresetNames order */
    PodShift adjust;                      /* on top of the full-panel preset */
    PodShift map_adjust;                  /* on top of the small-map preset */
    PodSwitch cards;                      /* which cards are drawn at all */

    /* The preset in force plus the adjustment: what the cards move by. */
    PodShift shift(bool small_map = false) const
    {
        const unsigned idx = index_of(preset);
        PodShift out = small_map ? map_presets[idx] : presets[idx];
        const PodShift &adj = small_map ? map_adjust : adjust;
        out.speed_dx += adj.speed_dx;
        out.speed_dy += adj.speed_dy;
        out.turn_dx += adj.turn_dx;
        out.turn_dy += adj.turn_dy;
        out.trip_dx += adj.trip_dx;
        out.trip_dy += adj.trip_dy;
        return out;
    }
    /* kLayoutPresets for a name that is not a preset. */
    static unsigned index_of(const std::string &name);
    /* False (and no change) for a name that is not a preset. */
    bool select(const std::string &name);
};

/* "sx,sy, tx,ty, rx,ry" -- the three cards in order, spaces and tabs
 * allowed -- into *out. Null on success, or why the text cannot be used. */
const char *parse_pod_shift(const std::string &text, PodShift *out);

/* A layout file's text over *in: `preset = camera`, `speed_pod_dx = 4`,
 * `layout_camera = 0,60, 0,0, 0,0`, `card_turn = 0`, one key a line,
 * `#` comments. Keys it does not know are ignored, so a file written for a
 * later version still loads. False with *err set on the first line that
 * cannot be used. */
bool apply_pod_layout_text(const std::string &text, PodLayout *in, std::string *err);

}  // namespace woc

#endif
