// SPDX-License-Identifier: GPL-3.0-or-later
/* Host renderer for the whole G08 panel: the three cards, at their real
 * panel rects, over a synthetic map inside the real inner arc.
 *
 * This is the check that needs neither a car nor a screenshot: it rasterises
 * the very code the cluster runs (speed_overlay.cpp) onto a 1920x720 surface
 * and writes one PPM. The arc, the falloff band and the card rects come from
 * vehicles/G08.conf, so a layout that would sit over the route or under the
 * camera shows up here.
 *
 * Build with build_card_shots.bat, then convert the PPM. */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "speed_overlay.h"

namespace {

const uint32_t kPanelW = 1920, kPanelH = 720;
const uint32_t kFrameW = 1088, kFrameH = 480;

/* The head unit's own arc, from vehicles/G08.conf: the ellipse is centred at
 * (816, 374) of the 1632x720 quad with rx 816, 354 above and 408 below, and
 * eases out over 168 px. */
const double kArcCx = 960.0, kArcCy = 374.0, kArcRx = 816.0;
const double kArcRyTop = 354.0, kArcRyBottom = 408.0, kArcFeather = 168.0;

double arc_coverage(double px, double py)
{
    const double dy = py - kArcCy;
    const double ry = dy < 0 ? kArcRyTop : kArcRyBottom;
    const double q = std::sqrt(std::pow((px - kArcCx) / kArcRx, 2.0) +
                               std::pow(dy / ry, 2.0));
    const double inside = (1.0 - q) * std::min(kArcRx, ry);
    const double t = std::min(std::max(inside / kArcFeather, 0.0), 1.0);
    return t * t * (3.0 - 2.0 * t);
}

/* A stand-in for the phone's map: a dusk gradient, a street grid, and the
 * route, so the glass has real edges to transmit and bend. */
double map_luma(double px, double py)
{
    double v = 78.0 + 26.0 * std::sin(px / 190.0) + 20.0 * std::cos(py / 150.0);
    const double gx = std::fmod(px, 233.0), gy = std::fmod(py, 191.0);
    if (gx < 13.0 || gy < 11.0)
        v += 44.0;
    if (std::fabs(px - (820.0 + py * 0.18)) < 26.0)
        v += 30.0;
    return std::min(196.0, std::max(0.0, v));
}

bool on_route(double px, double py)
{
    const double x = 900.0 + 96.0 * std::sin((720.0 - py) / 210.0);
    return std::fabs(px - x) < 9.0;
}

void make_frame(std::vector<uint8_t> *nv12)
{
    nv12->assign((size_t)kFrameW * kFrameH * 3 / 2, 128);
    uint8_t *y = nv12->data();
    for (uint32_t r = 0; r < kFrameH; r++)
        for (uint32_t c = 0; c < kFrameW; c++) {
            const double px = (double)c * kPanelW / kFrameW;
            const double py = (double)r * kPanelH / kFrameH;
            y[(size_t)r * kFrameW + c] = (uint8_t)map_luma(px, py);
        }
    uint8_t *uv = y + (size_t)kFrameW * kFrameH;
    for (uint32_t r = 0; r < kFrameH / 2; r++)
        for (uint32_t c = 0; c < kFrameW; c++) {
            const double px = (double)c * kPanelW / kFrameW;
            const double py = (double)r * 2 * kPanelH / kFrameH;
            uv[(size_t)r * kFrameW + c] = (uint8_t)(on_route(px, py) ? 132 : 118);
        }
}

woc::SpeedSourceWindow window_for(uint32_t px, uint32_t py, uint32_t pw, uint32_t ph)
{
    woc::SpeedSourceWindow w;
    w.x = (int32_t)((uint64_t)px * kFrameW / kPanelW);
    w.y = (int32_t)((uint64_t)py * kFrameH / kPanelH);
    w.w = (uint32_t)((uint64_t)pw * kFrameW / kPanelW);
    w.h = (uint32_t)((uint64_t)ph * kFrameH / kPanelH);
    if (w.w < 2) w.w = 2;
    if (w.h < 2) w.h = 2;
    if (w.x + (int32_t)w.w > (int32_t)kFrameW) w.x = (int32_t)kFrameW - (int32_t)w.w;
    if (w.y + (int32_t)w.h > (int32_t)kFrameH) w.y = (int32_t)kFrameH - (int32_t)w.h;
    return w;
}

void write_ppm(const std::string &path, const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) {
        fprintf(stderr, "cannot write %s\n", path.c_str());
        return;
    }
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    fwrite(rgb.data(), 1, rgb.size(), f);
    fclose(f);
    printf("wrote %s (%ux%u)\n", path.c_str(), w, h);
}

}  // namespace

int main(int argc, char **argv)
{
    const std::string out = argc > 1 ? argv[1] : "panel";
    /* "solo" draws only the three real cards; the extra long-route strip is
     * an inspection sample and would otherwise look like a fourth card. */
    const bool solo = argc > 2 && !strcmp(argv[2], "solo");
    /* Third argument is the speed pod's font percentage, so the size the car
     * will actually use can be rendered here instead of guessed at. */
    const int speed_font_pct = argc > 3 ? std::atoi(argv[3]) : 84;
    std::vector<uint8_t> frame;
    make_frame(&frame);

    /* The panel as the cluster composites it: black bezel, the map inside the
     * arc, the route on top of the map, then the cards. */
    std::vector<uint8_t> rgb((size_t)kPanelW * kPanelH * 3);
    for (uint32_t r = 0; r < kPanelH; r++)
        for (uint32_t c = 0; c < kPanelW; c++) {
            const double a = arc_coverage((double)c + 0.5, (double)r + 0.5);
            double v = map_luma((double)c, (double)r) * a;
            if (on_route((double)c, (double)r) && a > 0.3)
                v = v * 0.35 + 150.0 * 0.65;
            const size_t i = ((size_t)r * kPanelW + c) * 3;
            rgb[i] = (uint8_t)std::min(255.0, v * 0.92);
            rgb[i + 1] = (uint8_t)std::min(255.0, v * 0.96);
            rgb[i + 2] = (uint8_t)std::min(255.0, v * 1.06);
        }

    /* Real rects from vehicles/G08.conf. */
    struct Card {
        uint32_t x, y, w, h;
        int kind;
        const char *name;
        woc::GuidanceData data;
    };

    woc::GuidanceData turn;
    turn.nav_active = 1;
    turn.turn = woc::kTurnRight;
    turn.distance_m = 300;
    /* A real PMG reading: the map publishes the verb along with the name.
     * Escaped rather than literal so this file stays ASCII for MSVC. */
    turn.road = "\xe8\xbf\x9b\xe5\x85\xa5 \xe4\xb8\x89\xe7\x8e\xaf\xe8\xb7\xaf\xe8\xbe\x85\xe9\x81\x93";

    woc::GuidanceData trip;
    trip.nav_active = 1;
    trip.remain_m = 128000;
    trip.arrival_hh = 14;
    trip.arrival_mm = 35;
    trip.eta_min = 86;

    /* A second strip, above the real one for inspection only: 1810700 m is
     * a REAL waypoints sample from the car's guidance-raw.log, whose own
     * formattedDistance reads "1,811" KM. The feed used to pin it to 999999 m
     * and the card printed a fixed 1000; it must now print 1811. */
    woc::GuidanceData far;
    far.nav_active = 1;
    far.remain_m = 1810700;
    far.arrival_hh = 16;
    far.arrival_mm = 44;
    far.eta_min = 325;

    Card cards[] = {
        {1304, 326, 332, 96, woc::kCardTurn, "turn", turn},
        {720, 514, 480, 72, woc::kCardTrip, "trip", trip},
        {720, 420, 480, 72, woc::kCardTrip, "1811km", far},
        /* The same two cards at the small-map rects (the stock 1088x480
         * central map slot): 320x96 under the driver-attention camera and
         * 440x56 on the map's bottom edge. Those rects are in the small
         * map's space, so on this 1920x720 panel they overlap the full-size
         * cards; what they are here for is the type at those frame sizes. */
        {384, 4, 320, 96, woc::kCardTurn, "small-turn", turn},
        {324, 414, 440, 56, woc::kCardTrip, "small-trip", trip},
    };

    for (const Card &card : cards) {
        if (solo && !strcmp(card.name, "1811km")) continue;
        woc::GuidanceOverlaySpec spec;
        spec.w = card.w;
        spec.h = card.h;
        spec.blur = 20;
        spec.feather = 14;
        spec.alpha = 214;
        spec.liquid = true;
        spec.kind = card.kind;
        spec.data = card.data;

        const woc::SpeedSourceWindow win = window_for(card.x, card.y, card.w, card.h);
        std::vector<uint8_t> atlas, alpha;
        if (!woc::guidance_overlay_draw(frame.data(), kFrameW, kFrameH, win, spec, &atlas, &alpha)) {
            fprintf(stderr, "%s card refused\n", card.name);
            return 1;
        }
        for (uint32_t r = 0; r < card.h; r++)
            for (uint32_t c = 0; c < card.w; c++) {
                const size_t i = (size_t)r * card.w + c;
                const double a = alpha[i] / 255.0;
                const size_t pi = ((size_t)(card.y + r) * kPanelW + card.x + c) * 3;
                for (int ch = 0; ch < 3; ch++)
                    rgb[pi + ch] = (uint8_t)std::lround(rgb[pi + ch] * (1.0 - a) + atlas[i] * a);
            }
    }

    /* The speed pod: the same glass, its own frame. */
    {
        const uint32_t px = 370, py = 326, pw = 240, ph = 96;
        woc::SpeedOverlaySpec spec;
        spec.w = pw;
        spec.h = ph;
        spec.blur = 20;
        spec.feather = 14;
        spec.alpha = 214;
        spec.digits = 3;
        spec.font_pct = speed_font_pct;
        spec.unit = true;
        spec.liquid = true;
        spec.kmh = argc > 4 ? std::atoi(argv[4]) : 86;
        const woc::SpeedSourceWindow win = window_for(px, py, pw, ph);
        std::vector<uint8_t> atlas, alpha;
        if (!woc::speed_overlay_draw(frame.data(), kFrameW, kFrameH, win, spec, &atlas, &alpha)) {
            fprintf(stderr, "speed pod refused\n");
            return 1;
        }
        for (uint32_t r = 0; r < ph; r++)
            for (uint32_t c = 0; c < pw; c++) {
                const size_t i = (size_t)r * pw + c;
                const double a = alpha[i] / 255.0;
                const size_t pi = ((size_t)(py + r) * kPanelW + px + c) * 3;
                for (int ch = 0; ch < 3; ch++)
                    rgb[pi + ch] = (uint8_t)std::lround(rgb[pi + ch] * (1.0 - a) + atlas[i] * a);
            }
    }

    write_ppm(out + ".ppm", rgb, kPanelW, kPanelH);
    return 0;
}
