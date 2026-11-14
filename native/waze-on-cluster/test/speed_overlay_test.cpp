// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* The self-drawn speed: seven-segment glyphs, the glass pod's atlas and its
 * alpha, the cover mapping from the pod's rect into the phone's frame, and
 * the shared speed's staleness rules. */
#include "speed_overlay.h"

#include <stdio.h>

#include <cstring>
#include <string>
#include <vector>

using namespace woc;

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL %s\n", what);
    }
}

static bool differs(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    if (a.size() != b.size())
        return true;
    for (size_t i = 0; i < a.size(); i++)
        if (a[i] != b[i])
            return true;
    return false;
}

static SpeedOverlaySpec pod(uint32_t w = 228, uint32_t h = 116, int kmh = 68)
{
    SpeedOverlaySpec s;
    s.w = w;
    s.h = h;
    s.blur = 12;
    s.feather = 14;
    s.alpha = 214;
    s.digits = 3;
    s.unit = true;
    s.kmh = kmh;
    return s;
}

int main()
{
    /* The ten glyphs are solid, distinct, and stay inside their own box. */
    const uint32_t dw = 40, dh = 70, t = 8;
    std::vector<uint8_t> glyphs[10];
    speed_seven_segment(dw, dh, t, glyphs);
    for (uint32_t d = 0; d < 10; d++) {
        check(glyphs[d].size() == (size_t)dw * dh, "a glyph is dw x dh");
        unsigned lit = 0;
        for (uint8_t a : glyphs[d])
            lit += (a > 0);
        check(lit > dh * 2, "a digit lights some pixels");
        check(glyphs[d][0] == 0 && glyphs[d][dw - 1] == 0, "a segment's sharp end leaves the corner clear");
    }
    check(differs(glyphs[8], glyphs[0]) && differs(glyphs[6], glyphs[5]) && differs(glyphs[1], glyphs[7]),
          "different digits have different segments");
    check(glyphs[8].size() == glyphs[1].size(), "all digits share one box");

    /* Only a frame a video layer can take is a usable spec. */
    check(speed_spec_valid(pod()), "228x116 is a usable pod");
    check(!speed_spec_valid(pod(226, 116)), "a width not a multiple of four is refused");
    check(!speed_spec_valid(pod(228, 115)), "an odd height is refused");
    check(!speed_spec_valid(pod(60, 116)), "a pod narrower than 64 is refused");
    SpeedOverlaySpec no_alpha = pod();
    no_alpha.alpha = 0;
    check(!speed_spec_valid(no_alpha), "a fully transparent glass is refused");
    SpeedOverlaySpec wide_feather = pod();
    wide_feather.feather = 200;
    check(!speed_spec_valid(wide_feather), "a feather wider than the pod is refused");

    /* cover centre-crops the 1088x480 frame into the 1504x520 quad; stretch
     * scales each axis and crops nothing, so their source rows differ. */
    const SpeedSourceWindow cover = speed_cover_window(217, 87, 1504, 520, 1088, 480, 376, 318, 228, 116, true);
    const SpeedSourceWindow stretch = speed_cover_window(217, 87, 1504, 520, 1088, 480, 376, 318, 228, 116, false);
    check(cover.w >= 2 && cover.h >= 2 && cover.x + cover.w <= 1088 && cover.y + cover.h <= 480,
          "cover's source window lies inside the frame");
    check(stretch.w >= 2 && stretch.h >= 2 && stretch.x + stretch.w <= 1088 && stretch.y + stretch.h <= 480,
          "stretch's source window lies inside the frame");
    check(cover.y > stretch.y, "cover skips the rows cropped off the top, stretch does not");
    check(!(cover.w & 1u) && !(cover.h & 1u), "the window starts and ends on even rows and columns");
    const SpeedSourceWindow outside = speed_cover_window(0, 0, 1920, 720, 1088, 480, 3000, 3000, 228, 116, true);
    check(outside.w == 0, "a rect outside the frame has no window");

    /* The pod's atlas is w x (h + h/2); the alpha is a fixed rounded glass,
     * opaque in the middle and clear at the corners. */
    SpeedOverlaySpec s = pod();
    std::vector<uint8_t> atlas, alpha;
    const SpeedSourceWindow empty;
    check(speed_overlay_draw(nullptr, 0, 0, empty, s, &atlas, &alpha), "a pod draws without a decoded frame");
    check(atlas.size() == (size_t)s.w * (s.h + s.h / 2), "the atlas is the layer's frame size");
    check(alpha.size() == (size_t)s.w * s.h, "the alpha is one byte a pixel");
    check(alpha[(size_t)(s.h / 2) * s.w + s.w / 2] == s.alpha, "the glass is opaque in the middle");
    check(alpha[0] == 0 && alpha[s.w - 1] == 0 && alpha[(s.h - 1) * s.w] == 0,
          "the glass fades out at all four corners");

    /* The number is in the picture, not in the mask: changing it changes the
     * atlas and leaves the glass shape alone. */
    std::vector<uint8_t> other, other_alpha;
    SpeedOverlaySpec s69 = pod(228, 116, 69);
    check(speed_overlay_draw(nullptr, 0, 0, empty, s69, &other, &other_alpha), "a second reading draws");
    check(differs(atlas, other), "a different speed draws different pixels");
    check(!differs(alpha, other_alpha), "the glass shape does not follow the digits");
    SpeedOverlaySpec unknown = pod(228, 116, -1);
    std::vector<uint8_t> dashes, dash_alpha;
    check(speed_overlay_draw(nullptr, 0, 0, empty, unknown, &dashes, &dash_alpha), "an unknown speed draws");
    check(differs(atlas, dashes), "an unknown speed is not a number");
    check(!differs(alpha, dash_alpha), "an unknown speed keeps the same glass");

    /* A real decoded frame changes the blur behind the glass. */
    std::vector<uint8_t> frame((size_t)1088 * (480 + 240), 100);
    std::vector<uint8_t> with_frame, with_frame_alpha;
    check(speed_overlay_draw(frame.data(), 1088, 480, cover, s, &with_frame, &with_frame_alpha),
          "a pod draws over a decoded frame");
    check(with_frame.size() == atlas.size(), "a decoded frame does not change the atlas size");
    check(differs(atlas, with_frame), "the map under the glass shows through the blur");
    check(!speed_overlay_draw(frame.data(), 1088, 480, cover, pod(226, 116), &with_frame, &with_frame_alpha),
          "an invalid pod draws nothing");

    /* Liquid glass: the alpha is poured into a capsule whose ramp feather
     * sets, and the picture gains a specular streak over the top third and
     * a pooled shadow at the bottom. */
    SpeedOverlaySpec liq = pod();
    liq.liquid = true;
    std::vector<uint8_t> latlas, lalpha;
    check(speed_overlay_draw(nullptr, 0, 0, empty, liq, &latlas, &lalpha),
          "the liquid glass draws without a decoded frame");
    check(lalpha.size() == alpha.size(), "liquid keeps the alpha one byte a pixel");
    check(lalpha[(size_t)(liq.h / 2) * liq.w + liq.w / 2] == liq.alpha, "the capsule is opaque in the middle");
    check(lalpha[(size_t)(liq.h / 2) * liq.w] == 0, "the capsule's left tip stays clear");
    check(lalpha[0] == 0 && lalpha[(size_t)liq.h * liq.w - 1] == 0, "the capsule's corners stay clear");
    check(lalpha[(size_t)(liq.h / 2) * liq.w + liq.feather * 3] == liq.alpha,
          "the edge ramp ends within the feather");
    check(lalpha[(size_t)(liq.h / 4) * liq.w + 4] == 0, "above the caps the capsule is not there");
    std::vector<uint8_t> lwith, lwith_alpha;
    check(speed_overlay_draw(frame.data(), 1088, 480, cover, liq, &lwith, &lwith_alpha),
          "the liquid glass draws over a decoded frame");
    check(differs(latlas, lwith), "the map shows through the liquid glass too");
    /* the streak and the pool are sampled clear of the glyphs, which mix
     * their own white into both glasses */
    const size_t streak_i = (size_t)(liq.h * 9 / 40) * liq.w + 30;
    const size_t pool_i = (size_t)(liq.h * 3 / 4) * liq.w + 30;
    check(lwith[streak_i] > with_frame[streak_i], "the specular streak brightens the top third");
    check(lwith[streak_i] > lwith[pool_i], "the streak's top outruns the pooled shadow");
    SpeedOverlaySpec liq_off = pod();
    std::vector<uint8_t> off_alpha;
    speed_overlay_draw(nullptr, 0, 0, empty, liq_off, &latlas, &off_alpha);
    check(differs(off_alpha, lalpha), "liquid off keeps the old rounded-rect glass");

    /* The shared value: fresh, stale, and the bench override. */
    SpeedStore &store = SpeedStore::instance();
    store.set_test(-1);
    store.set(68, 10000);
    check(store.get(10000) == 68, "a fresh reading is a speed");
    check(store.get(10000 + kSpeedStaleMs - 1) == 68, "a reading inside the stale window is still a speed");
    check(store.get(10000 + kSpeedStaleMs + 1) == -1, "a stale reading is unknown");
    store.set(65535, 20000);
    check(store.get(20000) == -1, "SOME/IP's invalid reading is unknown");
    store.set_test(42);
    check(store.get(999999) == 42, "a bench value overrides the app, stale or not");
    store.set_test(-1);
    check(store.get(20000) == -1, "clearing the bench value restores the app's reading");

    /* ---- The guidance / ETA pods ---------------------------------------
     * Same glass and layer plumbing as the speed pod, but their content is
     * the phone's own card pixels cut out of the decoded frame. Two windows:
     * `under` blurs the map beneath the pod, `card` supplies the card. */
    InfoOverlaySpec ip;
    ip.w = 520; ip.h = 144; ip.blur = 8; ip.feather = 16;
    ip.alpha = 222; ip.inset = 8; ip.smoke = 62; ip.fps = 5;
    check(info_spec_valid(ip), "a 520x144 guidance pod is a usable video frame");
    InfoOverlaySpec odd = ip; odd.w = 522;
    check(!info_spec_valid(odd), "a pod's width must be a multiple of four");
    odd = ip; odd.inset = 7;
    check(!info_spec_valid(odd), "an odd inset breaks NV12 chroma alignment");
    odd = ip; odd.inset = 70;
    check(!info_spec_valid(odd), "an inset that leaves no card is refused");
    odd = ip; odd.smoke = 101;
    check(!info_spec_valid(odd), "smoke is a percentage");

    SpeedSourceWindow under, card, other_card;
    under.x = 370; under.y = 24; under.w = 346; under.h = 96;
    card.x = 286; card.y = 72; card.w = 504; card.h = 128;
    other_card.x = 0; other_card.y = 0; other_card.w = 504; other_card.h = 128;

    std::vector<uint8_t> ia, ib, ialpha;
    check(info_overlay_draw(nullptr, 0, 0, under, card, ip, &ia, &ialpha),
          "an empty glass draws before the first frame");
    check(ia.size() == (size_t)520 * (144 + 72), "the pod's atlas is its own NV12 frame");
    check(ialpha.size() == (size_t)520 * 144, "the pod's glass is one r8 per pixel");
    check(ialpha[(size_t)72 * 520 + 260] > 200 && ialpha[0] == 0,
          "the glass is opaque at its centre and clear at its corner");
    check(!info_overlay_draw(nullptr, 0, 0, under, card, odd, &ib, nullptr),
          "an invalid pod draws nothing");

    /* A decoded frame with a bright maneuver card inside the source rect. */
    std::vector<uint8_t> gframe((size_t)1088 * (480 + 240), 60);
    for (uint32_t y = 80; y < 180; y++)
        for (uint32_t x = 300; x < 700; x++)
            gframe[(size_t)y * 1088 + x] = 230;
    std::vector<uint8_t> icard, icard_alpha;
    check(info_overlay_draw(gframe.data(), 1088, 480, under, card, ip, &icard, &icard_alpha),
          "a pod draws over a decoded frame");
    check(icard.size() == ia.size(), "a decoded frame does not change the atlas size");
    check(icard[(size_t)60 * 520 + 100] > 180,
          "the phone's card pixels are lifted into the glass");
    check(icard[(size_t)2 * 520 + 2] < 90,
          "the inset around the card stays dark smoked glass");
    check(!differs(ialpha, icard_alpha), "the glass shape does not follow the card");

    std::vector<uint8_t> iother;
    check(info_overlay_draw(gframe.data(), 1088, 480, under, other_card, ip, &iother, nullptr),
          "a different source rect draws");
    check(differs(icard, iother), "the card comes from its source rect, not from the map under the pod");
    std::vector<uint8_t> inounder;
    check(info_overlay_draw(gframe.data(), 1088, 480, empty, card, ip, &inounder, nullptr),
          "a pod with no window under it still draws its card");
    check(differs(icard, inounder), "the map under the glass shows through the blur");

    /* ---- PMG guidance card ------------------------------------------------
     * It pours exactly the speed pod's glass and only replaces the foreground
     * with an arrow, the distance and the arrival clock. */
    GuidanceOverlaySpec gp;
    gp.w = 480; gp.h = 116; gp.blur = 12; gp.feather = 14; gp.alpha = 214; gp.liquid = true;
    check(guidance_spec_valid(gp), "a 480x116 card is a usable video frame");
    GuidanceOverlaySpec gbad = gp; gbad.w = 478;
    check(!guidance_spec_valid(gbad), "W must be a multiple of four");
    gbad = gp; gbad.h = 117;
    check(!guidance_spec_valid(gbad), "H must be even");

    std::vector<uint8_t> empty_fg;
    guidance_overlay_content(gp, &empty_fg);
    size_t nz = 0;
    for (size_t i = 0; i < empty_fg.size(); i++) if (empty_fg[i]) nz++;
    check(empty_fg.size() == (size_t)480 * 116 && nz == 0,
          "no PMG guidance means an empty glass, never a stale card");

    gp.data.turn = kTurnRight;
    gp.data.distance_m = 300;
    gp.data.arrival_hh = 18;
    gp.data.arrival_mm = 42;
    gp.data.eta_min = 18;
    std::vector<uint8_t> fg;
    guidance_overlay_content(gp, &fg);
    auto region = [](const std::vector<uint8_t> &m, uint32_t w, uint32_t x0, uint32_t y0,
                     uint32_t x1, uint32_t y1) {
        size_t n = 0;
        for (uint32_t y = y0; y < y1; y++)
            for (uint32_t x = x0; x < x1; x++)
                if (m[(size_t)y * w + x]) n++;
        return n;
    };
    check(region(fg, 480, 120, 20, 195, 100) > 400, "the turn arrow is drawn at the row's left");
    check(region(fg, 480, 205, 20, 330, 100) > 400, "the distance digits share the same row");
    check(region(fg, 480, 370, 10, 470, 100) == 0,
          "the top turn card carries no arrival clock -- that is the bottom card's job");

    std::vector<uint8_t> fg_left;
    GuidanceOverlaySpec gl = gp; gl.data.turn = kTurnLeft;
    guidance_overlay_content(gl, &fg_left);
    check(differs(fg, fg_left), "a left turn is not drawn as a right turn");
    std::vector<uint8_t> fg_far;
    GuidanceOverlaySpec gfar = gp; gfar.data.distance_m = 1250;
    guidance_overlay_content(gfar, &fg_far);
    check(differs(fg, fg_far), "a kilometre reading changes the distance and its unit");

    /* PMG publishes waypoints (arrival clock, travel time, distance) once a
     * second, but the maneuver only travels in method arguments. That is
     * still a live card: show the distance, leave the arrow slot empty
     * rather than inventing a straight-ahead instruction. */
    GuidanceData eta_only;
    eta_only.arrival_hh = 23; eta_only.arrival_mm = 29;
    eta_only.distance_m = 8300; eta_only.eta_min = 13;
    check(eta_only.active(), "an ETA-only PMG reading is a live card");
    check(!GuidanceData().active(), "an all-unknown reading is not a card");
    std::vector<uint8_t> fg_noarrow;
    GuidanceOverlaySpec gna = gp; gna.data = eta_only;
    guidance_overlay_content(gna, &fg_noarrow);
    check(region(fg_noarrow, 480, 120, 20, 195, 100) == 0,
          "no maneuver leaves the arrow slot empty, never a fake straight arrow");
    check(region(fg_noarrow, 480, 205, 20, 330, 100) > 400,
          "the distance is still drawn without a maneuver");

    /* 8.3 km must read "8.3", not "83": a filled dot sits in the gap just
     * before the last digit. All the geometry follows the single-row card. */
    std::vector<uint8_t> fg_km;
    GuidanceOverlaySpec gkm = gp; gkm.data.distance_m = 8300;
    guidance_overlay_content(gkm, &fg_km);
    const uint32_t kdh = (uint32_t)(gp.h * 0.56);
    const uint32_t kdw = (uint32_t)(kdh * 0.56);
    const uint32_t kgap = std::max<uint32_t>(3u, kdw / 6);
    const uint32_t kpad = std::max<uint32_t>(8u, gp.h / 8);
    const uint32_t karrow = (uint32_t)(gp.h * 0.72);
    const uint32_t kdigits = 3 * kdw + 2 * kgap;
    const uint32_t kls = std::max<uint32_t>(2u, gp.h / 42);
    const uint32_t kunit = 3 * 6 * kls;
    const uint32_t kgroup = karrow + kpad + kdigits + kgap + kunit;
    const uint32_t kx0 = (gp.w - kgroup) / 2 + karrow + kpad + (kdw + kgap);
    const uint32_t kt = std::max<uint32_t>(3u, kdh / 9);
    const uint32_t kds = kt < kgap + 2u ? kt : kgap + 2u;
    const uint32_t kdotx = kx0 + (kdw + kgap) - kds - 1u;
    const uint32_t kdoty = (gp.h - kdh) / 2 + kdh - kds;
    check(region(fg_km, gp.w, kdotx, kdoty, kdotx + kds, kdoty + kds) ==
              (size_t)kds * kds,
          "a decimal point is drawn between the km digits");

    /* The bottom card is one line: HH:MM, 到达, NN min. It is a different
     * picture from the top card, and the Han glyphs sit on that one line. */
    GuidanceOverlaySpec ap = gp; ap.kind = kCardArrival;
    std::vector<uint8_t> afg;
    guidance_overlay_content(ap, &afg);
    check(differs(fg, afg), "the arrival card is not a copy of the turn card");
    const uint32_t ash = (uint32_t)(gp.h * 0.44);
    const uint32_t asw = (uint32_t)(ash * 0.56);
    const uint32_t asg = std::max<uint32_t>(2u, asw / 6);
    const uint32_t acolon = std::max<uint32_t>(2u, asw / 4);
    const uint32_t aclock = 4 * asw + 4 * asg + acolon;
    const uint32_t acn_s = std::max<uint32_t>(1u, gp.h / 64);
    const uint32_t acn_w = 32 * acn_s, acn_h = 16 * acn_s;
    const uint32_t agap = std::max<uint32_t>(6u, gp.h / 8);
    const uint32_t amins = 2 * asw + asg + 3 * 6 * kls;
    const uint32_t agroup = aclock + agap + acn_w + agap + amins;
    const uint32_t ax0 = (gp.w - agroup) / 2;
    const uint32_t acnx = ax0 + aclock + agap, acny = (gp.h - acn_h) / 2;
    check(region(afg, gp.w, acnx, acny, acnx + acn_w, acny + acn_h) > 20,
          "the arrival clock is captioned with 到达 on the same line");
    check(region(afg, gp.w, ax0, (gp.h - ash) / 2, ax0 + aclock, (gp.h + ash) / 2) > 100,
          "the HH:MM clock starts the single row");
    std::vector<uint8_t> g_atlas, g_alpha, s_atlas, s_alpha;
    SpeedOverlaySpec same_glass;
    same_glass.w = gp.w; same_glass.h = gp.h; same_glass.blur = gp.blur;
    same_glass.feather = gp.feather; same_glass.alpha = gp.alpha; same_glass.liquid = true;
    check(guidance_overlay_draw(nullptr, 0, 0, empty, gp, &g_atlas, &g_alpha),
          "an empty guidance glass draws before the first frame");
    check(speed_overlay_draw(nullptr, 0, 0, empty, same_glass, &s_atlas, &s_alpha),
          "the speed pod's glass draws too");
    check(g_atlas.size() == (size_t)480 * (116 + 58), "the card's atlas is its own NV12 frame");
    check(g_alpha.size() == (size_t)480 * 116, "the card's glass is one r8 per pixel");
    check(!differs(g_alpha, s_alpha), "the card pours exactly the speed pod's liquid glass");
    check(g_alpha[(size_t)58 * 480 + 240] > 200 && g_alpha[0] == 0,
          "the capsule is opaque at its centre and clear at its corner");
    check(differs(g_atlas, s_atlas), "only the foreground differs from the speed pod");

    std::vector<uint8_t> g_with_frame, g_frame_alpha;
    check(guidance_overlay_draw(gframe.data(), 1088, 480, under, gp, &g_with_frame, &g_frame_alpha),
          "the card draws over a decoded frame");
    check(differs(g_with_frame, g_atlas), "the map under the glass shows through its blur");

    GuidanceStore::instance().set_test(-1);
    GuidanceData stale;
    stale.turn = kTurnRight; stale.distance_m = 300;
    GuidanceStore::instance().set(stale, 1000);
    check(GuidanceStore::instance().get(1000 + kGuidanceStaleMs - 1).active(),
          "a fresh PMG reading is a card");
    check(!GuidanceStore::instance().get(1000 + kGuidanceStaleMs + 1).active(),
          "a route that went quiet hides the card");
    GuidanceStore::instance().set_test(kTurnLeft);
    check(GuidanceStore::instance().get(0).turn == kTurnLeft, "the bench can force a turn");
    GuidanceStore::instance().set_test(-1);

    printf("speed_overlay_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
