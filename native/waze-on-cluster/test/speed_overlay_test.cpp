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
    check(lalpha[(size_t)(liq.h / 2) * liq.w] > 0 &&
              lalpha[(size_t)(liq.h / 2) * liq.w] < liq.alpha,
          "the glass's left edge is antialiased, not solid");
    check(lalpha[0] == 0 && lalpha[(size_t)liq.h * liq.w - 1] == 0, "the squircle's corners stay clear");
    check(lalpha[(size_t)(liq.h / 2) * liq.w + liq.feather * 3] == liq.alpha,
          "the edge ramp ends within the feather");
    check(lalpha[(size_t)(liq.h / 4) * liq.w + liq.feather] > 0,
          "the squircle's corner is fuller than a capsule's, which would have cut it away");
    std::vector<uint8_t> lwith, lwith_alpha;
    check(speed_overlay_draw(frame.data(), 1088, 480, cover, liq, &lwith, &lwith_alpha),
          "the liquid glass draws over a decoded frame");
    check(differs(latlas, lwith), "the map shows through the liquid glass too");
    /* the streak and the pool are sampled clear of the glyphs, which mix
     * their own white into both glasses */
    const size_t streak_i = (size_t)(liq.h * 9 / 40) * liq.w + 30;
    const size_t pool_i = (size_t)(liq.h * 3 / 4) * liq.w + 30;
    const size_t top_edge = (size_t)2 * liq.w + 20;
    const size_t mid_i = (size_t)(liq.h / 2) * liq.w + 20;
    check(lwith[top_edge] > lwith[mid_i], "the lit edge is brighter than the middle of the pane");
    check(lwith[streak_i] > lwith[pool_i], "the streak's top outruns the shadow inside the bottom rim");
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

    /* A cancelled route still publishes waypoints with a full arrival clock.
     * The feed's nav_active flag is the only thing allowed to bring the
     * cards back, so even complete-looking data must draw nothing without it. */
    GuidanceOverlaySpec cancelled = gp;
    cancelled.data.turn = kTurnRight;
    cancelled.data.distance_m = 300;
    cancelled.data.arrival_hh = 18; cancelled.data.arrival_mm = 42;
    cancelled.data.remain_m = 446800; cancelled.data.eta_min = 325;
    std::vector<uint8_t> off_fg;
    guidance_overlay_content(cancelled, &off_fg);
    size_t off_nz = 0;
    for (size_t i = 0; i < off_fg.size(); i++) if (off_fg[i]) off_nz++;
    check(off_nz == 0 && !cancelled.data.active((int)kCardTurn) &&
              !cancelled.data.active((int)kCardTrip),
          "a cancelled route hides both the arrow and the arrival clock");

    gp.data.nav_active = 1;
    gp.data.turn = kTurnRight;
    gp.data.distance_m = 300;
    gp.data.arrival_hh = 18;
    gp.data.arrival_mm = 42;
    gp.data.eta_min = 18;
    gp.data.remain_m = 128000;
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
    /* Geometry of the 480x116 turn card: an arrow slot, the distance in Arial
     * Bold on a reserved three-digit block, then the unit. With no drawable
     * road name the whole group is centred, so every x below is derived the
     * way the renderer derives it rather than copied out. */
    const uint32_t kdh = (uint32_t)(gp.h * 42 / 100);
    const uint32_t kgap = std::max<uint32_t>(3u, kdh / 10);
    const uint32_t kpad = std::max<uint32_t>(10u, gp.w / 36);
    /* The arrow is drawn 7/5 of the cap tall -- bigger than the reading it
     * introduces, the way the HUD draws it -- and the slot is the right
     * turn's ink box (43x50 of the 84x84 cell), not the square cell: the
     * cells share a canvas, not a silhouette. */
    const uint32_t kicon_h = std::min<uint32_t>(kdh * 7 / 5, gp.h > 4 ? gp.h - 4 : gp.h);
    const uint32_t karrow = (uint32_t)((double)kicon_h * 43 / 50 + 0.5);
    const uint32_t kucap = std::max<uint32_t>(13u, kdh * 4 / 5);
    /* Arial's digits are tabular, so three of them are simply three slots. */
    const uint32_t kdigits = guidance_text_width("000", kdh);
    auto unit_of = [](int m) { return m >= 1000 ? "km" : "m"; };
    auto group_w = [&](int m) {
        return karrow + kgap * 2 + kdigits +
               (m >= 0 ? kgap + guidance_text_width(unit_of(m), kucap) : 0);
    };
    auto group_left = [&](int m) {
        const uint32_t gw = group_w(m);
        return gw < gp.w ? (gp.w - gw) / 2 : kpad;
    };
    auto digits_x = [&](int m) { return group_left(m) + karrow + kgap * 2; };

    const uint32_t la = group_left(300);
    /* The bent HUD arrow is a light outline (a stem and a head), not a
     * filled polygon, so a 200-pixel lower bound is what "an arrow is here"
     * means at this card size. */
    check(region(fg, 480, la, 24, la + karrow, 100) > 200,
          "the head unit's own turn arrow opens the centred group");
    /* The arrow has to be bigger than the type it introduces, not merely
     * beside it: measure the ink's vertical extent in the arrow's own column
     * band and compare it with the reading's cap. */
    {
        uint32_t top = 116, bot = 0;
        for (uint32_t y = 0; y < 116; y++)
            for (uint32_t x = la; x < la + karrow; x++)
                if (fg[(size_t)y * 480 + x]) {
                    if (y < top) top = y;
                    if (y > bot) bot = y;
                }
        check(bot >= top && bot - top + 1 > kdh,
              "the arrow is drawn taller than the reading's cap");
    }
    const uint32_t da = digits_x(300);
    check(region(fg, 480, da, 20, da + kdigits, 96) > 400,
          "the distance digits share the same row");
    const uint32_t end_a = da + kdigits + kgap + guidance_text_width("m", kucap);
    /* The last glyph's ink reaches past its advance, and it does so in
     * proportion to the cap: 'm' at a 38 px cap overshoots by nine pixels.
     * text_width() sums advances, so the tail has to be allowed for. */
    check(region(fg, 480, end_a + kucap / 2, 0, 480, 116) == 0,
          "with no road name the card ends after the unit -- no clock, no tail");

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
    eta_only.nav_active = 1;
    check(eta_only.active(), "an ETA-only PMG reading is a live card");
    check(!GuidanceData().active(), "an all-unknown reading is not a card");
    std::vector<uint8_t> fg_noarrow;
    GuidanceOverlaySpec gna = gp; gna.data = eta_only;
    guidance_overlay_content(gna, &fg_noarrow);
    const uint32_t ln = group_left(8300);
    check(region(fg_noarrow, 480, ln, 24, ln + karrow, 100) == 0,
          "no maneuver leaves the arrow slot empty, never a fake straight arrow");
    const uint32_t dn = digits_x(8300);
    check(region(fg_noarrow, 480, dn, 20, dn + kdigits, 96) > 400,
          "the distance is still drawn without a maneuver");

    /* 8.3 km must read "8.3", not "83". Arial sets its own point, so the
     * reading is one string and the point is the ink that lands in the slot
     * between the two digits, low on the baseline. */
    std::vector<uint8_t> fg_km;
    GuidanceOverlaySpec gkm = gp; gkm.data.distance_m = 8300;
    guidance_overlay_content(gkm, &fg_km);
    const uint32_t ky0 = (gp.h - kdh) / 2;
    const uint32_t kdot_x = group_left(8300) + karrow + kgap * 2 +
                            guidance_text_width("8", kdh);
    const uint32_t kdot_w = std::max<uint32_t>(2u, guidance_text_width(".", kdh));
    check(region(fg_km, gp.w, kdot_x, ky0 + kdh - 12, kdot_x + kdot_w, ky0 + kdh) > 0,
          "a decimal point is set between the km digits");

    /* The trip card is ONE single-line strip, 480x72 on the car. Remaining
     * distance and arrival clock share one baseline; the digit count follows
     * the real route value, with no 1000 km ceiling. */
    GuidanceOverlaySpec strip = gp;
    strip.w = 480; strip.h = 72; strip.kind = kCardTrip;
    std::vector<uint8_t> tfg;
    guidance_overlay_content(strip, &tfg);
    check(tfg.size() == (size_t)480 * 72,
          "the bottom strip is a 480x72 video frame");
    GuidanceOverlaySpec turn_same = strip; turn_same.kind = kCardTurn;
    std::vector<uint8_t> ts_fg;
    guidance_overlay_content(turn_same, &ts_fg);
    check(differs(tfg, ts_fg), "the trip strip is not a copy of the turn card");

    /* Mirror the strip's own sizing pass. The car's rect is 480x72, so the
     * layout is derived at that size rather than at the turn card's 480x116.
     * The readings are Arial Bold at 39 % of the height, the Han labels at
     * their one native step, and the whole strip shares one baseline. */
    const uint32_t sw = 480, sh = 72;
    const uint32_t scn_s = std::max<uint32_t>(1u, sh / 96);
    const uint32_t sink_h = 27 * scn_s;
    const uint32_t slab_w = (2 * 32 + 1 * 2) * scn_s;
    const uint32_t spad = std::max<uint32_t>(10u, sw / 48);
    const uint32_t sgutter = std::max<uint32_t>(18u, sw / 22);
    const uint32_t slab_gap = std::max<uint32_t>(12u, sh / 5);
    const uint32_t sugap = std::max<uint32_t>(7u, sh / 6);
    const uint32_t sclock_gap = slab_gap + sugap;
    uint32_t scap = 0, sucap = 0, snum_w = 0, sunit_w = 0, sclock_w = 0;
    uint32_t sleft_w = 0, scontent = 0, sinset = 0, sx1 = 0, srule = 0, sx2 = 0;
    const int sbase = (int)((sh + sink_h) / 2);
    uint32_t sy_num = 0, sy_ink = 0;
    auto strip_layout = [&](const char *num) {
        scap = std::max<uint32_t>(18u, sh * 39 / 100);
        auto measure = [&]() {
            sucap = std::max<uint32_t>(11u, scap * 4 / 5);
            snum_w = guidance_text_width(num, scap);
            sunit_w = guidance_text_width("km", sucap);
            sclock_w = guidance_text_width("18:42", scap);
            sleft_w = slab_w + slab_gap + snum_w + sugap + sunit_w;
            scontent = sleft_w + sgutter + 3 + sgutter + sclock_w + sclock_gap + slab_w;
        };
        measure();
        while (scontent + 2 * spad > sw && scap > 16) { scap--; measure(); }
        sinset = scontent < sw ? (sw - scontent) / 2 : 0;
        sx1 = sinset;
        srule = sx1 + sleft_w + sgutter;
        sx2 = srule + 3 + sgutter;
        sy_num = (uint32_t)sbase - scap;
        sy_ink = (uint32_t)sbase - sink_h;
    };
    strip_layout("128");            /* strip inherits gp's 128 km route */
    const uint32_t snx = sx1 + slab_w + slab_gap;
    /* The clock leads its group and 到达 follows it: "18:42 到达". */
    const uint32_t scx = sx2;
    const uint32_t sclab = sx2 + sclock_w + sclock_gap;
    check(region(tfg, sw, sx1, sy_ink, sx1 + slab_w, sy_ink + sink_h) > 20,
          "the remaining caption is on the single line");
    check(region(tfg, sw, sclab, sy_ink, sclab + slab_w, sy_ink + sink_h) > 20,
          "the arrival caption follows the clock on the SAME single line");
    check(region(tfg, sw, snx, sy_num, snx + snum_w + sugap + sunit_w, sy_num + scap) > 40,
          "the remaining distance shares that line");
    check(region(tfg, sw, scx, sy_num, scx + sclock_w, sy_num + scap) > 40,
          "the arrival clock shares that line too");
    check(sclab + slab_w + spad <= sw,
          "the caption ends inside the strip's right padding");
    /* 到达 must sit after the clock, not before it: the clock's own group
     * starts at the rule and the label's ink begins past the last digit.
     * Arial's last glyph reaches some ten pixels past its advance, so the
     * check is the middle of the gap, not its first column. */
    check(region(tfg, sw, scx, sy_num, scx + sclock_w, sy_num + scap) > 0 &&
              region(tfg, sw, sx2 + sclock_w + 10, sy_ink, sclab - 2, sy_ink + sink_h) == 0,
          "nothing sits between the clock and its caption");
    check(region(tfg, sw, srule, sy_ink, srule + 3, sy_ink + sink_h) > 10,
          "one thin rule divides the two readings");
    check(region(tfg, sw, 0, (uint32_t)sbase + 6, sw, sh) == 0,
          "nothing is stacked under the one line");

    /* Plate-less. The trip card parks on the strip of map where Waze draws the
     * street the car is on, and a glass there blurs the name away -- the one
     * thing the driver reads at a glance. Without the plate the layer is
     * transparent but for the reading and a narrow halo, so the map's own
     * letters keep reading around the glyphs. */
    {
        GuidanceOverlaySpec plain = strip;
        plain.plate = false;
        std::vector<uint8_t> patlas, palpha;
        check(guidance_overlay_draw(nullptr, 0, 0, SpeedSourceWindow(), plain, &patlas, &palpha),
              "a plate-less card renders without a source frame: it needs no map under it");
        check(palpha.size() == (size_t)sw * sh, "the plate-less mask is the card's own frame");
        size_t ink = 0, halo = 0, clear = 0;
        uint32_t peak_halo = 0;
        size_t first_ink = palpha.size();
        for (size_t i = 0; i < palpha.size(); i++) {
            if (palpha[i] == 255) {
                ink++;
                if (first_ink == palpha.size())
                    first_ink = i;
            } else if (palpha[i]) {
                halo++;
                if (palpha[i] > peak_halo) peak_halo = palpha[i];
            } else {
                clear++;
            }
        }
        check(ink > 200 && halo > 200 && clear > palpha.size() / 2,
              "solid on the strokes, a thin halo around them, transparent everywhere else");
        check(peak_halo <= 110,
              "the halo stays a shadow, never a pane: it is never more than ~40 % black");
        check(palpha[0] == 0 && palpha[(size_t)(sh - 1) * sw + (sw - 1)] == 0,
              "the corners the plate used to fill are left to the map");
        check(first_ink < palpha.size() && patlas[first_ink] >= 245,
              "the strokes are still near-white type");
        check(patlas[0] == 0 && patlas[(size_t)(sw - 1) + (size_t)(sh / 2) * sw] == 0,
              "the picture is black only where the halo goes, never a tinted pane");
        /* The same frame WITH the plate is opaque across the whole squircle:
         * that is the pane this mode drops. */
        std::vector<uint8_t> gatlas, galpha;
        const size_t mid = (size_t)(sh / 2) * sw + sw / 2;
        check(guidance_overlay_draw(nullptr, 0, 0, SpeedSourceWindow(), strip, &gatlas, &galpha) &&
                  galpha[mid] >= 200 && galpha[0] == 0,
              "the glass card is opaque across the middle of its pane and empty in its corner");
        check(patlas.size() == gatlas.size(),
              "both modes send the same NV12 frame size to the layer");
    }

    /* A real long route is NOT pinned to 1000 km any more: the feed now
     * publishes the true metres, and the strip prints its own digits. */
    GuidanceOverlaySpec big = strip;
    /* A real waypoints sample from the car's guidance-raw.log:
     * formattedDistance {"distance":"1,811","unit":"KM","rawDistance":1810700}.
     * The old 999999 m ceiling turned exactly this into a pinned "1000". */
    big.data.remain_m = 1810700;                 /* 1811 km */
    std::vector<uint8_t> big_fg;
    guidance_overlay_content(big, &big_fg);
    GuidanceOverlaySpec pinned = strip;
    pinned.data.remain_m = 999999;               /* 1000 km, the old ceiling */
    std::vector<uint8_t> pin_fg;
    guidance_overlay_content(pinned, &pin_fg);
    check(differs(big_fg, pin_fg),
          "the real 1811 km route prints 1811, not a pinned 1000");
    strip_layout("1811");
    const uint32_t bnx = sx1 + slab_w + slab_gap;
    const uint32_t bcx = sx2;
    check(region(big_fg, sw, bnx, sy_num, bnx + snum_w, sy_num + scap) > 40,
          "four digits fit on the one line");
    check(region(big_fg, sw, bcx, sy_num, bcx + sclock_w, sy_num + scap) > 40,
          "the clock is still beside the long distance");
    /* An antialiased glyph reaches a few pixels past its advance: a real
     * empty gutter is the test, not an exact right edge. */
    size_t longest_gap = 0, run = 0;
    for (uint32_t x = sx1 + sleft_w; x < sx2; x++) {
        bool ink = false;
        for (uint32_t y = sy_num; y < sy_num + scap; y++)
            if (big_fg[(size_t)y * sw + x]) { ink = true; break; }
        if (!ink) { run++; if (run > longest_gap) longest_gap = run; }
        else run = 0;
    }
    check(longest_gap >= 4,
          "a four-digit route leaves a real gutter before the clock");

    /* MAX_DIST_M is 10000000 m = 10000 km: five digits must still fit. */
    GuidanceOverlaySpec huge = strip;
    huge.data.remain_m = 10000000;
    std::vector<uint8_t> huge_fg;
    guidance_overlay_content(huge, &huge_fg);
    strip_layout("10000");
    check(scontent <= sw - 2 * spad,
          "a five-digit route is laid out without shrinking below the floor");
    const uint32_t hnx = sx1 + slab_w + slab_gap;
    check(region(huge_fg, sw, hnx, sy_num, hnx + snum_w, sy_num + scap) > 40,
          "all five digits are printed");

    /* A road name now gets its own line under the reading. It used to hang
     * off a hairline rule on the right, which a 480 px card barely had room
     * for; the card can set Han now, so the name takes the full width and the
     * two lines share one left margin. */
    GuidanceOverlaySpec rp = gp;
    rp.data.road = "RENMIN SOUTH RD";
    std::vector<uint8_t> rfg;
    guidance_overlay_content(rp, &rfg);
    check(differs(rfg, fg), "the road name changes the turn card");
    const uint32_t rlead = 4;
    const uint32_t rroad_h = 32;
    const uint32_t rlcap = std::max<uint32_t>(14u, gp.h / 6);
    const uint32_t rroad_w = guidance_text_width("RENMIN SOUTH RD", rlcap);
    const uint32_t rgroup_left = group_w(300) + 2 * kpad <= gp.w
                               ? (gp.w - group_w(300)) / 2 : kpad;
    const uint32_t rroad_left = rroad_w + 2 * kpad <= gp.w
                              ? (gp.w - rroad_w) / 2 : kpad;
    /* With a name below it the arrow still gets 7/5 of the cap, but it may
     * also never take more than the card has left over -- whichever is
     * smaller wins, and the row grows to the arrow's height. */
    const uint32_t rroom = gp.h > rlead + rroad_h + 4 ? gp.h - rlead - rroad_h - 4 : gp.h;
    const uint32_t ricon_h = std::min<uint32_t>(kdh * 7 / 5, std::max<uint32_t>(kdh, rroom));
    const uint32_t rrow_h = std::max(kdh, ricon_h);
    const uint32_t rblock_h = rrow_h + rlead + rroad_h;
    const uint32_t ry_top = rblock_h < gp.h ? (gp.h - rblock_h) / 2 : 0;
    check(ry_top < (gp.h - kdh) / 2,
          "the reading lifts so the name and the number both fit the glass");
    check(region(rfg, gp.w, rgroup_left, ry_top, rgroup_left + group_w(300), ry_top + rrow_h) > 400,
          "the arrow and the distance stay on the first line, centred on themselves");
    const uint32_t rroad_y = ry_top + rrow_h + rlead;
    check(region(rfg, gp.w, rroad_left, rroad_y, rroad_left + rroad_w, rroad_y + rroad_h) > 60,
          "the road name is drawn on its own line beneath the reading");
    check(region(rfg, gp.w, 0, rroad_y + rroad_h + 1, gp.w, gp.h) == 0,
          "and nothing spills past the name into the card's bottom padding");

    /* Han goes through the same pen: the card must set a Han name, not drop it
     * the way the Latin-only face did, which left the line blank. */
    GuidanceOverlaySpec hp = gp;
    hp.data.road = "\xe4\xb8\x89\xe7\x8e\xaf\xe8\xb7\xaf"      /* san huan lu */
                   "\xe8\xbe\x85\xe9\x81\x93";                     /* fu dao */
    std::vector<uint8_t> hfg;
    guidance_overlay_content(hp, &hfg);
    check(differs(hfg, fg), "a Han name changes the turn card");
    check(region(hfg, gp.w, 0, rroad_y, gp.w, rroad_y + rroad_h) > 200,
          "Han glyphs are drawn, not skipped");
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
          "the squircle is opaque at its centre and clear at its corner");
    check(differs(g_atlas, s_atlas), "only the foreground differs from the speed pod");

    std::vector<uint8_t> g_with_frame, g_frame_alpha;
    check(guidance_overlay_draw(gframe.data(), 1088, 480, under, gp, &g_with_frame, &g_frame_alpha),
          "the card draws over a decoded frame");
    check(differs(g_with_frame, g_atlas), "the map under the glass shows through its blur");

    GuidanceStore::instance().set_test(-1);
    GuidanceData stale;
    stale.turn = kTurnRight; stale.distance_m = 300;
    stale.nav_active = 1;
    GuidanceStore::instance().set(stale, 1000);
    check(GuidanceStore::instance().get(1000 + kGuidanceStaleMs - 1).active(),
          "a fresh PMG reading is a card");
    check(!GuidanceStore::instance().get(1000 + kGuidanceStaleMs + 1).active(),
          "a route that went quiet hides the card");
    GuidanceStore::instance().set_test(kTurnLeft);
    check(GuidanceStore::instance().get(0).turn == kTurnLeft, "the bench can force a turn");
    GuidanceStore::instance().set_test(-1);

    /* ---- the overspeed rim's own curve ---------------------------------
     * What matters is the shape of it: silent at or under the limit, a small
     * mix just over it, a bigger one further over, and a faster breathing
     * that stops accelerating before it becomes a strobe. */
    {
        SpeedAlert a;
        check(!speed_alert(59, 60, 1, &a) && a.strength == 0,
              "at the limit there is nothing to ring");
        check(!speed_alert(-1, 60, 1, &a), "no reading, no rim");
        check(!speed_alert(80, 0, 1, &a), "no limit, no rim");
        check(speed_alert(61, 60, 1, &a) && a.strength > 0 && a.hz_x10 > 0,
              "1 km/h over starts the rim");
        const uint32_t at1 = a.strength, hz1 = a.hz_x10;
        check(speed_alert(75, 60, 1, &a), "15 over rings too");
        check(a.strength > at1 && a.hz_x10 > hz1, "the further over, the stronger and the faster");
        /* The ceiling is reached at 20 km/h over, so the reference has to be
         * taken there: it used to be the 15-over reading, and the pair only
         * matched while the curve was still climbing. */
        check(speed_alert(80, 60, 1, &a), "20 over rings too");
        const uint32_t strong20 = a.strength;
        check(speed_alert(150, 60, 1, &a), "90 over rings too");
        check(a.strength == strong20, "the mix stops growing at 20 km/h over: no solid red frame");
        check(a.hz_x10 <= 32, "the rate is capped at 3.2 Hz");
        check(!speed_alert(64, 60, 6, &a), "the grace period holds it back");
        check(speed_alert(66, 60, 6, &a), "and releases it just past the grace");
    }

    /* ---- BMW OEM turn box (Standard map 360x116 with lanes + next_turn) --- */
    {
        GuidanceOverlaySpec oem;
        oem.w = 360;
        oem.h = 116;
        oem.oem_box = true;
        oem.kind = kCardTurn;
        oem.data.nav_active = 1;
        oem.data.turn = kTurnKeepLeft;
        oem.data.distance_m = 450;
        oem.data.next_turn = kTurnRight;
        oem.data.next_dist_m = 500;
        oem.data.road = "RENMIN RD";
        oem.data.lanes = "S/,R/S,/L";
        std::vector<uint8_t> oem_fg;
        guidance_overlay_content(oem, &oem_fg);
        check(oem_fg.size() == (size_t)360 * 116, "OEM turn box matches requested dimensions");
        check(region(oem_fg, 360, 14, 10, 66, 70) > 100, "OEM turn box draws primary maneuver arrow on left");
        check(region(oem_fg, 360, 80, 10, 310, 70) > 100, "OEM turn box draws distance and road on right");
        check(region(oem_fg, 360, 320, 8, 350, 42) > 40, "OEM turn box draws compact next-turn badge");
        check(region(oem_fg, 360, 60, 84, 300, 114) > 80, "OEM turn box draws bottom multi-branch lane strip");

        /* Fullscreen now uses 360x116 (migrated to top-center) and HUD uses 228x84. */
        GuidanceOverlaySpec fs = oem;
        fs.w = 360; fs.h = 116;
        fs.data.road = "\xe4\xba\xba\xe6\xb0\x91\xe5\x8d\x97\xe8\xb7\xaf RENMIN";
        std::vector<uint8_t> fs_fg;
        guidance_overlay_content(fs, &fs_fg);
        check(region(fs_fg, 360, 10, 6, 76, 78) > 100, "Fullscreen 360x116 OEM box draws enlarged primary arrow");
        check(region(fs_fg, 360, 82, 6, 316, 78) > 120, "Fullscreen 360x116 OEM box draws enlarged distance and CJK+EN road");
        check(region(fs_fg, 360, 50, 80, 310, 114) > 80, "Fullscreen 360x116 OEM box draws bottom lane strip");

        /* Next-turn bottom bar (no lanes) + no road name (extra-large distance). */
        GuidanceOverlaySpec next_only = oem;
        next_only.w = 360; next_only.h = 116;
        next_only.data.lanes.clear();
        next_only.data.road.clear();
        std::vector<uint8_t> no_fg;
        guidance_overlay_content(next_only, &no_fg);
        check(region(no_fg, 360, 82, 8, 340, 82) > 120, "No-road OEM box draws extra-large distance");
        check(region(no_fg, 360, 110, 84, 250, 114) > 40, "Next-only OEM box draws enlarged bottom follow-up row");

        GuidanceOverlaySpec hud = oem;
        hud.w = 228; hud.h = 84;
        hud.data.road = "\xe5\x8c\x97\xe4\xba\xac\xe8\xb7\xaf";
        std::vector<uint8_t> hud_fg;
        guidance_overlay_content(hud, &hud_fg);
        check(region(hud_fg, 228, 6, 4, 58, 55) > 50, "HUD 228x84 OEM box draws enlarged primary arrow");
        check(region(hud_fg, 228, 56, 4, 200, 55) > 50, "HUD 228x84 OEM box draws enlarged distance and CJK road");
        check(region(hud_fg, 228, 30, 56, 198, 83) > 40, "HUD 228x84 OEM box draws bottom lane strip");
        /* Confirm top/bottom edge rows stay clean (no vertical clipping). */
        int top_ink = 0, bot_ink = 0;
        for (uint32_t x = 0; x < 228; x++) {
            if (hud_fg[x] > 32) top_ink++;
            if (hud_fg[(size_t)83 * 228 + x] > 32) bot_ink++;
        }
        check(top_ink == 0 && bot_ink == 0, "HUD 228x84 enlarged layout has zero top/bottom edge clipping");
    }

    /* ---- The panel's own turn card, 332x96 -------------------------------
     * The box above was laid out on the standard map's 360x116. The card the
     * fullscreen profile actually gets is 332x96, and it is the only one where
     * the lane strip's bar leaves too little for the two rows: 38 px of
     * content in the 33 px between the pads and the divider. The name used to
     * print straight over the strip, so it gives way instead. */
    {
        GuidanceOverlaySpec panel;
        panel.w = 332;
        panel.h = 96;
        panel.oem_box = true;
        panel.kind = kCardTurn;
        panel.data.nav_active = 1;
        panel.data.turn = kTurnRight;
        panel.data.distance_m = 450;
        panel.data.road = "\xe4\xba\xba\xe6\xb0\x91\xe5\x8d\x97\xe8\xb7\xaf";

        /* With a lane strip the name has no line of its own. Dropping it has
         * to leave the card reading exactly as it does with no name at all:
         * that is what proves it gave way rather than printed on the strip. */
        GuidanceOverlaySpec strip = panel;
        strip.data.lanes = "S/,R/S,/L";
        GuidanceOverlaySpec strip_bare = strip;
        strip_bare.data.road.clear();
        std::vector<uint8_t> strip_fg, bare_fg;
        guidance_overlay_content(strip, &strip_fg);
        guidance_overlay_content(strip_bare, &bare_fg);
        check(strip_fg.size() == (size_t)332 * 96, "panel turn card matches requested dimensions");
        check(!differs(strip_fg, bare_fg),
              "the 332x96 card drops the name when a lane strip leaves it no line");
        check(region(strip_fg, 332, 60, 70, 280, 96) > 40,
              "and still draws the strip it made room for");

        /* Without one there is room for both rows, and the name keeps its
         * line under the reading. */
        GuidanceOverlaySpec plain = panel;
        GuidanceOverlaySpec plain_bare = plain;
        plain_bare.data.road.clear();
        std::vector<uint8_t> plain_fg, plain_bare_fg;
        guidance_overlay_content(plain, &plain_fg);
        guidance_overlay_content(plain_bare, &plain_bare_fg);
        check(differs(plain_fg, plain_bare_fg),
              "without a strip the 332x96 card keeps the road name under the reading");
        check(region(plain_fg, 332, 40, 48, 292, 80) > 20,
              "the kept name sits under the reading, clear of the card's bottom edge");
    }

    /* ---- Compact HUD turn card (148x112, oem_box off) --------------------
     * The two-row reading of the OEM box, scaled to a narrow card: row 1
     * centres the arrow with the distance and unit, row 2 centres the road
     * name, and the lane strip keeps its own bar under a divider. */
    {
        GuidanceOverlaySpec small;
        small.w = 148;
        small.h = 112;
        small.kind = kCardTurn;
        small.data.nav_active = 1;
        small.data.turn = kTurnRight;
        small.data.distance_m = 450;
        small.data.road = "\xe5\x8c\x97\xe4\xba\xac\xe8\xb7\xaf";
        small.data.lanes = "S/,R/S,/L";
        std::vector<uint8_t> small_fg;
        guidance_overlay_content(small, &small_fg);
        check(small_fg.size() == (size_t)148 * 112, "compact HUD card matches requested dimensions");
        check(region(small_fg, 148, 8, 8, 60, 56) > 30, "compact card draws the maneuver arrow in row 1");
        check(region(small_fg, 148, 56, 8, 140, 56) > 50, "compact card draws the distance beside the arrow");
        check(region(small_fg, 148, 6, 48, 142, 72) > 20, "compact card centres the road name under row 1");
        check(region(small_fg, 148, 8, 78, 140, 112) > 20, "compact card keeps the lane strip on its own bar");

        GuidanceOverlaySpec no_road = small;
        no_road.data.road.clear();
        std::vector<uint8_t> nr_fg;
        guidance_overlay_content(no_road, &nr_fg);
        check(differs(small_fg, nr_fg), "a road name changes the compact card");
    }

    /* ---- Background-free futuristic tech speed digits (speed_pod_plate = 0) ---- */
    {
        SpeedOverlaySpec tech;
        tech.w = 240; tech.h = 96;
        tech.plate = false;
        tech.unit = true;
        tech.kmh = 88;
        std::vector<uint8_t> tatlas, talpha;
        check(speed_overlay_draw(nullptr, 0, 0, SpeedSourceWindow(), tech, &tatlas, &talpha),
              "Tech speed renders without plate or source frame");
        check(talpha.size() == (size_t)240 * 96 && talpha[0] == 0 &&
                  talpha[(size_t)95 * 240 + 239] == 0,
              "Tech speed leaves card background and corners transparent");
        size_t solid = 0;
        for (size_t i = 0; i < talpha.size(); i++)
            if (talpha[i] == 255) solid++;
        uint8_t max_u = 0;
        for (uint32_t y = 0; y < 48; y++)
            for (uint32_t x = 0; x < 120; x++) {
                const uint8_t u = tatlas[(size_t)(96 + y) * 240 + x];
                if (u > max_u) max_u = u;
            }
        check(solid > 300 && max_u > 150,
              "Tech speed renders futuristic digits with cyan km/h chroma");

        std::vector<uint8_t> rgba;
        check(speed_overlay_draw_rgba(tech, &rgba) && rgba.size() == (size_t)240 * 96 * 4,
              "Tech speed RGBA renders expected byte size");
        check(rgba[3] == 0 && rgba[((size_t)95 * 240 + 239) * 4 + 3] == 0,
              "Tech speed RGBA leaves corners transparent");
        size_t white_px = 0, halo_px = 0, blue_unit_px = 0;
        for (size_t i = 0; i < (size_t)240 * 96; i++) {
            const uint8_t *p = &rgba[i * 4];
            if (p[3] == 255 && p[0] == 255 && p[1] == 255 && p[2] == 255)
                white_px++;
            else if (p[3] > 0 && p[3] < 200 && p[2] <= 32)
                halo_px++;
            if (p[3] >= 200 && p[2] > p[0] + 20)
                blue_unit_px++;
        }
        check(white_px > 200 && halo_px > 100 && blue_unit_px > 20,
              "Tech speed RGBA renders crisp white digits, dark halo, and cyan-blue km/h unit");

        GuidanceOverlaySpec hud_trip;
        hud_trip.w = 280;
        hud_trip.h = 44;
        hud_trip.plate = false;
        hud_trip.kind = kCardTrip;
        hud_trip.cap = 18;
        hud_trip.data.nav_active = 1;
        hud_trip.data.remain_m = 8500;
        hud_trip.data.arrival_hh = 14;
        hud_trip.data.arrival_mm = 30;
        std::vector<uint8_t> hud_rgba;
        check(guidance_overlay_draw_rgba(hud_trip, &hud_rgba) && hud_rgba.size() == (size_t)280 * 44 * 4,
              "HUD trip strip RGBA renders expected size");
        size_t hud_lit = 0;
        for (size_t i = 0; i < (size_t)280 * 44; i++)
            if (hud_rgba[i * 4 + 3] == 255 && hud_rgba[i * 4] == 255)
                hud_lit++;
        check(hud_rgba[3] == 0 && hud_lit > 100,
              "HUD trip strip RGBA draws solid white strokes on transparent background");
    }

    printf("speed_overlay_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
