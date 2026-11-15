// SPDX-License-Identifier: GPL-3.0-or-later
/* Timing harness for the three PMG guidance cards.
 *
 * The cards are drawn in the same thread that pumps the map, so their cost
 * comes straight out of the cluster's frame budget. Three cards at five a
 * second is a burst every 200 ms; this measures what that burst costs, first
 * call (which bakes the glass table) and afterwards. Build with
 * build_card_bench.bat. */
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "speed_overlay.h"

namespace {

const uint32_t kFrameW = 1088, kFrameH = 480;

void make_frame(std::vector<uint8_t> *nv12)
{
    nv12->assign((size_t)kFrameW * kFrameH * 3 / 2, 128);
    uint8_t *y = nv12->data();
    for (uint32_t r = 0; r < kFrameH; r++)
        for (uint32_t c = 0; c < kFrameW; c++)
            y[(size_t)r * kFrameW + c] =
                (uint8_t)(84.0 + 70.0 * (double)r / kFrameH + 26.0 * std::sin((double)c / 71.0));
    uint8_t *uv = y + (size_t)kFrameW * kFrameH;
    for (uint32_t r = 0; r < kFrameH / 2; r++)
        for (uint32_t c = 0; c < kFrameW; c++)
            uv[(size_t)r * kFrameW + c] = (uint8_t)(c >= kFrameW / 2 ? 132 : 120);
}

woc::SpeedSourceWindow window_for(uint32_t px, uint32_t py, uint32_t pw, uint32_t ph)
{
    woc::SpeedSourceWindow w;
    w.x = (int32_t)((uint64_t)px * kFrameW / 1920);
    w.y = (int32_t)((uint64_t)py * kFrameH / 720);
    w.w = (uint32_t)((uint64_t)pw * kFrameW / 1920);
    w.h = (uint32_t)((uint64_t)ph * kFrameH / 720);
    if (w.w < 2) w.w = 2;
    if (w.h < 2) w.h = 2;
    if (w.x + (int32_t)w.w > (int32_t)kFrameW) w.x = (int32_t)kFrameW - (int32_t)w.w;
    if (w.y + (int32_t)w.h > (int32_t)kFrameH) w.y = (int32_t)kFrameH - (int32_t)w.h;
    return w;
}

struct Card {
    const char *name;
    int kind;
    uint32_t x, y, w, h;
};

}  // namespace

int main()
{
    std::vector<uint8_t> frame;
    make_frame(&frame);

    /* the two rects G08.conf actually places, so the numbers are the ones
     * the car will see and not a 280x64 stand-in */
    const Card cards[] = {
        {"turn", woc::kCardTurn, 380, 40, 500, 120},
        {"trip", woc::kCardTrip, 1520, 60, 340, 132},
    };
    const int kRuns = 300;

    woc::GuidanceData d;
    d.turn = woc::kTurnRight;
    d.distance_m = 380;
    d.remain_m = 11400;
    d.arrival_hh = 1;
    d.arrival_mm = 31;
    d.eta_min = 21;
    d.road = "RENMIN SOUTH RD";

    std::vector<uint8_t> atlas, alpha;
    double total = 0.0;
    for (const Card &c : cards) {
        woc::GuidanceOverlaySpec spec;
        spec.w = c.w;
        spec.h = c.h;
        spec.blur = 20;
        spec.feather = 14;
        spec.alpha = 214;
        spec.liquid = true;
        spec.kind = c.kind;
        spec.data = d;
        const woc::SpeedSourceWindow win = window_for(c.x, c.y, spec.w, spec.h);

        const auto t0 = std::chrono::steady_clock::now();
        woc::guidance_overlay_draw(frame.data(), kFrameW, kFrameH, win, spec, &atlas, nullptr);
        const auto t1 = std::chrono::steady_clock::now();
        const double first = std::chrono::duration<double, std::milli>(t1 - t0).count();

        double acc = 0.0;
        for (int i = 0; i < kRuns; i++) {
            const auto a = std::chrono::steady_clock::now();
            woc::guidance_overlay_draw(frame.data(), kFrameW, kFrameH, win, spec, &atlas, nullptr);
            const auto b = std::chrono::steady_clock::now();
            acc += std::chrono::duration<double, std::milli>(b - a).count();
        }
        const double each = acc / kRuns;
        total += each;
        std::printf("%-8s first %6.2f ms   then %5.2f ms  (%d runs)\n", c.name, first, each, kRuns);
    }
    std::printf("one burst, two cards: %.2f ms   at 5 fps: %.0f%% of one core\n",
                total, total * 5.0 / 10.0);
    return 0;
}
