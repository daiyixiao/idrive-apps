// SPDX-License-Identifier: GPL-3.0-or-later
// Render the turn card for several road names side by side, at the real
// 332x112 rect from vehicles/G08.conf, and write one PGM to inspect.
//
//   build\host\turn_sheet.exe build\host\turn_sheet.pgm
#include "speed_overlay.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char **argv)
{
    const char *out = argc > 1 ? argv[1] : "turn_sheet.pgm";
    const uint32_t cw = 332, chh = 112, pad = 8;
    struct Case { const char *name; const char *road; int turn; int dist; };
    const Case cases[] = {
        {"entering sanhuan", "\xe8\xbf\x9b\xe5\x85\xa5\x20\xe4\xb8\x89\xe7\x8e\xaf\xe8\xb7\xaf\xe8\xbe\x85\xe9\x81\x93", woc::kTurnRight, 300},
        {"long name", "\xe8\xbf\x9b\xe5\x85\xa5\x20\xe6\x88\x90\xe9\x83\xbd\xe5\xb8\x82\xe6\xad\xa6\xe4\xbe\xaf\xe5\x8c\xba\xe4\xba\xba\xe6\xb0\x91\xe5\x8d\x97\xe8\xb7\xaf\xe5\x9b\x9b\xe6\xae\xb5", woc::kTurnRight, 300},
        {"mixed latin", "\x47\x34\x32\x30\x31\x20\xe6\x88\x90\xe9\x83\xbd\xe7\xbb\x95\xe5\x9f\x8e\xe9\xab\x98\xe9\x80\x9f", woc::kTurnRight, 300},
        {"no name", "", woc::kTurnRight, 300},
    };
    const size_t n = sizeof(cases) / sizeof(cases[0]);

    const uint32_t W = cw + pad * 2, H = (chh + pad) * (uint32_t)n + pad;
    std::vector<uint8_t> sheet((size_t)W * H, 26);

    for (size_t i = 0; i < n; i++) {
        woc::GuidanceOverlaySpec spec;
        spec.w = cw;
        spec.h = chh;
        spec.kind = woc::kCardTurn;
        spec.data.nav_active = 1;
        spec.data.turn = cases[i].turn;
        spec.data.distance_m = cases[i].dist;
        spec.data.road = cases[i].road;
        std::vector<uint8_t> fg;
        woc::guidance_overlay_content(spec, &fg);
        const uint32_t y0 = pad + (uint32_t)i * (chh + pad);
        for (uint32_t r = 0; r < chh; r++)
            for (uint32_t c = 0; c < cw; c++) {
                const uint8_t v = fg[(size_t)r * cw + c];
                if (v) sheet[(size_t)(y0 + r) * W + pad + c] = v;
            }
        fprintf(stderr, "%-20s %s\n", cases[i].name, cases[i].road);
    }

    FILE *f = fopen(out, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", out); return 1; }
    fprintf(f, "P5\n%u %u\n255\n", W, H);
    fwrite(sheet.data(), 1, sheet.size(), f);
    fclose(f);
    printf("wrote %s (%ux%u)\n", out, W, H);
    return 0;
}
