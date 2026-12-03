// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
#include "pod_layout.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

namespace woc {

const char *const kLayoutPresetNames[kLayoutPresets] = {"none", "m", "camera", "both"};

unsigned PodLayout::index_of(const std::string &name)
{
    for (unsigned i = 0; i < kLayoutPresets; i++)
        if (name == kLayoutPresetNames[i])
            return i;
    return kLayoutPresets;
}

bool PodLayout::select(const std::string &name)
{
    const unsigned i = index_of(name);
    if (i >= kLayoutPresets)
        return false;
    preset = kLayoutPresetNames[i];
    return true;
}

namespace {

std::string trimmed(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a]))
        a++;
    while (b > a && isspace((unsigned char)s[b - 1]))
        b--;
    return s.substr(a, b - a);
}

/* A whole number, and nothing else, so "40x" is refused rather than read
 * as 40. */
bool whole(const std::string &text, int *out)
{
    const std::string t = trimmed(text);
    if (t.empty())
        return false;
    char *end = nullptr;
    const long v = strtol(t.c_str(), &end, 10);
    if (!end || *end != '\0' || v < -4096 || v > 4096)
        return false;
    *out = (int)v;
    return true;
}

}  // namespace

const char *parse_pod_shift(const std::string &text, PodShift *out)
{
    int v[6];
    /* sscanf's %d skips leading white space, so "0, 40" reads as two; the
     * tail character catches a seventh number and a stray word. */
    char tail = 0;
    const std::string t = trimmed(text);
    if (sscanf(t.c_str(), "%d , %d , %d , %d , %d , %d %c", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &tail) != 6)
        return "must be speed dx,dy, turn dx,dy, trip dx,dy";
    for (unsigned i = 0; i < 6; i++)
        if (v[i] < -4096 || v[i] > 4096)
            return "a shift must be within -4096..4096";
    out->speed_dx = v[0];
    out->speed_dy = v[1];
    out->turn_dx = v[2];
    out->turn_dy = v[3];
    out->trip_dx = v[4];
    out->trip_dy = v[5];
    return nullptr;
}

bool apply_pod_layout_text(const std::string &text, PodLayout *in, std::string *err)
{
    /* Worked on a copy: a file with a bad line changes nothing, so the cards
     * keep the places that were known good. */
    PodLayout work = *in;
    size_t pos = 0;
    unsigned line_no = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        const std::string raw = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() + 1 : nl + 1;
        line_no++;
        std::string line = raw;
        const size_t hash = line.find('#');
        if (hash != std::string::npos)
            line = line.substr(0, hash);
        line = trimmed(line);
        if (line.empty())
            continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            if (err)
                *err = "line " + std::to_string(line_no) + ": no '='";
            return false;
        }
        const std::string key = trimmed(line.substr(0, eq));
        const std::string value = trimmed(line.substr(eq + 1));
        /* Both spellings: `preset` is what the control socket has always
         * taken, `layout_preset` is what the app and patchd write in the
         * file, matching their other layout_ keys. */
        if (key == "preset" || key == "layout_preset") {
            if (!work.select(value)) {
                if (err)
                    *err = "line " + std::to_string(line_no) + ": '" + value +
                           "' is not a preset (none, m, camera, both)";
                return false;
            }
            continue;
        }
        if (key.compare(0, 11, "map_layout_") == 0) {
            const unsigned idx = PodLayout::index_of(key.substr(11));
            if (idx >= kLayoutPresets)
                continue;
            const char *e = parse_pod_shift(value, &work.map_presets[idx]);
            if (e) {
                if (err)
                    *err = "line " + std::to_string(line_no) + ": " + key + " " + e;
                return false;
            }
            continue;
        }
        if (key.compare(0, 7, "layout_") == 0) {
            const unsigned idx = PodLayout::index_of(key.substr(7));
            if (idx >= kLayoutPresets)
                continue;   /* a preset from a later version: not ours to judge */
            const char *e = parse_pod_shift(value, &work.presets[idx]);
            if (e) {
                if (err)
                    *err = "line " + std::to_string(line_no) + ": " + key + " " + e;
                return false;
            }
            continue;
        }
        if (key.compare(0, 5, "card_") == 0) {
            const std::string name = key.substr(5);
            bool *flag = name == "speed" ? &work.cards.speed : name == "turn" ? &work.cards.turn
                         : name == "trip" ? &work.cards.trip : name == "bc" ? &work.cards.bc : nullptr;
            if (!flag)
                continue;   /* a card from a later version: not ours to judge */
            int v = 0;
            if (!whole(value, &v) || (v != 0 && v != 1)) {
                if (err)
                    *err = "line " + std::to_string(line_no) + ": " + key + " must be 0 or 1";
                return false;
            }
            *flag = (v == 1);
            continue;
        }
        int *slot = nullptr;
        if (key == "speed_pod_dx")
            slot = &work.adjust.speed_dx;
        else if (key == "speed_pod_dy")
            slot = &work.adjust.speed_dy;
        else if (key == "turn_pod_dx")
            slot = &work.adjust.turn_dx;
        else if (key == "turn_pod_dy")
            slot = &work.adjust.turn_dy;
        else if (key == "trip_pod_dx")
            slot = &work.adjust.trip_dx;
        else if (key == "trip_pod_dy")
            slot = &work.adjust.trip_dy;
        else if (key == "map_turn_pod_dx")
            slot = &work.map_adjust.turn_dx;
        else if (key == "map_turn_pod_dy")
            slot = &work.map_adjust.turn_dy;
        else if (key == "map_trip_pod_dx")
            slot = &work.map_adjust.trip_dx;
        else if (key == "map_trip_pod_dy")
            slot = &work.map_adjust.trip_dy;
        if (!slot)
            continue;   /* a key we do not know: left for a later version */
        if (!whole(value, slot)) {
            if (err)
                *err = "line " + std::to_string(line_no) + ": " + key + " must be a whole number";
            return false;
        }
    }
    *in = work;
    return true;
}

}  // namespace woc
