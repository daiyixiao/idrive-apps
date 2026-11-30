// SPDX-License-Identifier: GPL-3.0-or-later
/* pod_layout: the six numbers a preset holds, which preset is in force, and
 * the layout file over it. Nothing here touches a renderer: the file says
 * where a card goes, MapFeed moves it. */
#include <cstdio>
#include <string>

#include "pod_layout.h"

namespace {

int checks = 0, failed = 0;

void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failed++;
        std::printf("  FAIL %s\n", what);
    }
}

}  // namespace

int main()
{
    using namespace woc;

    /* The text form: three cards, dx then dy each, in the profile's words. */
    PodShift s;
    check(!parse_pod_shift("0,40, 0,0, 0,0", &s), "six numbers parse");
    check(s.speed_dx == 0 && s.speed_dy == 40 && s.turn_dx == 0 && s.turn_dy == 0 && s.trip_dx == 0 &&
              s.trip_dy == 0,
          "the numbers land in the right cards");
    check(!parse_pod_shift("  -12 , 6 ,0,0,0,0  ", &s) && s.speed_dx == -12 && s.speed_dy == 6,
          "spaces around the numbers are fine, and so is a negative");
    check(parse_pod_shift("", &s) != nullptr, "an empty shift is refused");
    check(parse_pod_shift("0,40,0,0,0", &s) != nullptr, "five numbers are refused");
    check(parse_pod_shift("0,40,0,0,0,0,9", &s) != nullptr, "a seventh number is refused");
    check(parse_pod_shift("0,40,0,0,0,x", &s) != nullptr, "a word is refused");
    check(parse_pod_shift("0,5000,0,0,0,0", &s) != nullptr, "a number off the scale is refused");

    /* Presets by name, in the order a profile writes them. */
    PodLayout pl;
    check(pl.preset == "none", "none is in force until one is chosen");
    check(PodLayout::index_of("camera") == 2 && PodLayout::index_of("both") == 3, "the names keep their order");
    check(PodLayout::index_of("nonsense") == kLayoutPresets, "an unknown name has no index");
    check(!pl.select("nonsense") && pl.preset == "none", "an unknown name leaves the preset alone");
    check(pl.select("m") && pl.preset == "m", "a preset is chosen by name");

    /* A preset moves the cards, and the adjustment moves them again. */
    pl.presets[1].speed_dy = 30;    /* m */
    pl.presets[2].turn_dy = 12;     /* camera */
    pl.adjust.speed_dy = 4;
    PodShift sh = pl.shift();
    check(sh.speed_dy == 34 && sh.turn_dy == 0, "m's speed shift plus the adjustment");
    pl.select("camera");
    sh = pl.shift();
    check(sh.speed_dy == 4 && sh.turn_dy == 12, "camera's own shift, and the same adjustment");
    pl.select("none");
    check(pl.shift().any(), "none alone still carries the adjustment");

    /* The layout file: a preset by name, its numbers, and a nudge. */
    PodLayout from_file;
    std::string err;
    const char *text = "# dash with the attention camera\n"
                       "preset = camera\n"
                       "layout_camera = 0,60, 0,0, 0,0\n"
                       "speed_pod_dy = 4\n"
                       "trip_pod_dx = -8\n"
                       "something_new = 1\n"
                       "\n";
    check(apply_pod_layout_text(text, &from_file, &err), "a layout file loads");
    check(from_file.preset == "camera", "the file picks the preset");
    check(from_file.presets[2].speed_dy == 60, "the file gives a preset its numbers");
    sh = from_file.shift();
    check(sh.speed_dy == 64 && sh.trip_dx == -8, "the nudge lands on top of the preset");
    check(from_file.presets[0].speed_dy == 0, "the presets the file does not give stay as they were");
    /* The app and patchd write `layout_preset`, the control socket has always
     * taken `preset`: both pick one. */
    PodLayout alias;
    err.clear();
    check(apply_pod_layout_text("layout_preset = both\n", &alias, &err) && alias.preset == "both",
          "layout_preset picks the preset as preset does");
    err.clear();
    check(!apply_pod_layout_text("layout_preset = nonsense\n", &alias, &err) && alias.preset == "both",
          "and an unknown one is refused the same way");

    /* A bad line is named, and nothing is half-applied: the caller keeps its
     * own copy when the load fails. */
    PodLayout bad;
    err.clear();
    check(!apply_pod_layout_text("preset = nonsense\n", &bad, &err) && err.find("line 1") != std::string::npos,
          "an unknown preset names the line");
    err.clear();
    check(!apply_pod_layout_text("preset = m\nspeed_pod_dy = high\n", &bad, &err) &&
              err.find("line 2") != std::string::npos,
          "a bad number names its line");
    err.clear();
    check(!apply_pod_layout_text("preset camera\n", &bad, &err), "a line without '=' is refused");
    check(apply_pod_layout_text("", &bad, &err), "an empty file loads and changes nothing");
    check(bad.preset == "none", "an empty file leaves the preset alone");

    /* The cards' own switches: off is a card not drawn, and the file can
     * turn any of the three, in either direction, without a rebuild. */
    PodLayout sw;
    check(sw.cards.speed && sw.cards.turn && sw.cards.trip, "every card is on until a file says otherwise");
    check(!sw.cards.any_off(), "and none of them is off");
    err.clear();
    check(apply_pod_layout_text("card_turn = 0\n", &sw, &err), "a card can be switched off");
    check(!sw.cards.turn && sw.cards.speed && sw.cards.trip, "only the card named goes off");
    check(sw.cards.any_off(), "one off is enough to say so");
    /* The switch and the place are separate: a card switched off keeps the
     * shift it would have had, so putting it back needs no second file. */
    sw.presets[1].speed_dy = 30;
    sw.adjust.trip_dx = 6;
    sw.select("m");
    check(sw.shift().speed_dy == 30 && sw.shift().trip_dx == 6,
          "the places are read whether or not a card is drawn");
    err.clear();
    check(apply_pod_layout_text("card_turn = 0\ncard_turn = 1\n", &sw, &err) && sw.cards.turn,
          "a later line turns it back on");
    err.clear();
    check(!apply_pod_layout_text("card_trip = 2\n", &sw, &err) && sw.cards.trip,
          "a switch is 0 or 1, and a bad one changes nothing");
    err.clear();
    check(!apply_pod_layout_text("card_trip = no\n", &sw, &err), "a word is not a switch");
    err.clear();
    check(apply_pod_layout_text("card_speed = 0\ncard_trip = 0\n", &sw, &err) &&
              !sw.cards.speed && !sw.cards.trip,
          "more than one card can go off at once");
    check(apply_pod_layout_text("card_steering = 0\n", &sw, &err), "a card from a later version is ignored");
    {
        const PodSwitch a = sw.cards;
        PodSwitch b = sw.cards;
        b.turn = false;
        check(a.same(sw.cards) && !a.same(b), "a switch compares by all three cards");
    }

    std::printf("pod_layout_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
