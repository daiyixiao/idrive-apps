// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

#include "bc_overlay.h"

using namespace woc;

static int checks, failures;

static void check(bool cond, const char *name)
{
    checks++;
    if (!cond) {
        failures++;
        std::printf("FAIL %s\n", name);
    } else {
        std::printf("ok   %s\n", name);
    }
}

static uint32_t luma_diff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, uint32_t n)
{
    uint32_t d = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (std::abs((int)a[i] - (int)b[i]) > 8)
            d++;
    }
    return d;
}

int main()
{
    BcOverlaySpec spec;
    spec.w = 372;
    spec.h = 248;
    spec.blur = 20;
    spec.feather = 14;
    spec.alpha = 214;
    spec.liquid = true;
    spec.plate = true;

    check(woc::bc_spec_valid(spec), "372x248 BC overlay spec is valid");

    BcOverlaySpec bad = spec;
    bad.w = 370;
    check(!woc::bc_spec_valid(bad), "width not multiple of 4 is rejected");

    const woc::SpeedSourceWindow win{1284, 240, 372, 248};
    std::vector<uint8_t> atlas, alpha;

    /* 1. Off page returns false and writes nothing. */
    spec.data.page = woc::kBcOff;
    check(!woc::bc_overlay_draw(nullptr, 0, 0, win, spec, &atlas, &alpha),
          "Off page returns false (zero upload)");

    /* 2. Trip page (ICE + EV). */
    spec.data.page = woc::kBcTrip;
    spec.data.trip_km_x10 = 1234;
    spec.data.drive_min = 105;
    spec.data.fuel_x10 = 84;
    spec.data.elec_x10 = 162;
    spec.data.range_km = 420;
    spec.data.ev_range_km = 45;
    check(woc::bc_overlay_draw(nullptr, 0, 0, win, spec, &atlas, &alpha),
          "Trip page renders NV12 atlas + glass alpha");
    const size_t want_bytes = (size_t)372 * (248 + 124);
    check(atlas.size() == want_bytes && alpha.size() == (size_t)372 * 248,
          "Trip atlas and alpha match expected NV12 / R8 sizes");

    /* Baseline empty plate for diffing ink coverage. */
    BcOverlaySpec blank = spec;
    blank.data = woc::BcData();
    blank.data.page = woc::kBcTrip;
    std::vector<uint8_t> blank_atlas;
    check(woc::bc_overlay_draw(nullptr, 0, 0, win, blank, &blank_atlas, nullptr),
          "Trip blank placeholders render");
    check(luma_diff(atlas, blank_atlas, 372 * 248) > 120,
          "Trip values produce visible foreground luma vs blank");

    /* 3. TPMS page with low-pressure warning chroma alert. */
    spec.data = woc::BcData();
    spec.data.page = woc::kBcTpms;
    spec.data.press_kpa[0] = 240;
    spec.data.press_kpa[1] = 240;
    spec.data.press_kpa[2] = 175;
    spec.data.press_kpa[3] = 250;
    spec.data.target_kpa[0] = 240;
    spec.data.target_kpa[1] = 240;
    spec.data.target_kpa[2] = 240;
    spec.data.target_kpa[3] = 240;
    spec.data.temp_c[0] = 28;
    spec.data.temp_c[1] = 29;
    spec.data.temp_c[2] = 35;
    spec.data.temp_c[3] = 27;
    spec.data.warn[2] = true;
    std::vector<uint8_t> tpms_atlas;
    check(woc::bc_overlay_draw(nullptr, 0, 0, win, spec, &tpms_atlas, nullptr) &&
              tpms_atlas.size() == want_bytes,
          "TPMS page renders NV12 atlas");
    /* Verify V chroma channel carries warning tint (> 140) in RL quadrant. */
    uint8_t max_v = 0;
    const uint32_t cw = 372 / 2, ch = 248 / 2;
    for (uint32_t y = ch / 2; y < ch; y++) {
        for (uint32_t x = 0; x < cw / 2; x++) {
            const uint8_t v = tpms_atlas[(size_t)(248 + y) * 372 + cw + x];
            if (v > max_v)
                max_v = v;
        }
    }
    check(max_v > 140, "TPMS low-pressure cell injects warm warning chroma");

    /* 4. Media page with CJK + ASCII track and progress bar. */
    spec.data = woc::BcData();
    spec.data.page = woc::kBcMedia;
    spec.data.playing = true;
    spec.data.title = "\xe6\x99\xb4\xe5\xa4\xa9 Sunny Day";
    spec.data.artist = "\xe5\x91\xa8\xe6\x9d\xb0\xe4\xbc\xa6 Jay";
    spec.data.pos_s = 83;
    spec.data.dur_s = 225;
    std::vector<uint8_t> media_atlas;
    check(woc::bc_overlay_draw(nullptr, 0, 0, win, spec, &media_atlas, nullptr) &&
              media_atlas.size() == want_bytes,
          "Media page with CJK + ASCII renders NV12 atlas");
    uint8_t max_u = 0;
    for (uint32_t y = ch - 30; y < ch; y++) {
        for (uint32_t x = 0; x < cw; x++) {
            const uint8_t u = media_atlas[(size_t)(248 + y) * 372 + x];
            if (u > max_u)
                max_u = u;
        }
    }
    check(max_u > 135, "Media progress bar injects cool accent chroma");

    /* 5. Plate-less OEM style preserves transparent corners and keeps chroma. */
    {
        BcOverlaySpec plain = spec;
        plain.plate = false;
        plain.data.page = woc::kBcTrip;
        plain.data.trip_km_x10 = 160;
        plain.data.drive_min = 90;
        plain.data.elec_x10 = 175;
        plain.data.ev_range_km = 372;
        std::vector<uint8_t> patlas, palpha;
        check(woc::bc_overlay_draw(nullptr, 0, 0, win, plain, &patlas, &palpha) &&
                  patlas.size() == want_bytes && palpha.size() == (size_t)372 * 248 &&
                  palpha[0] == 0,
              "Plate-less OEM BC renders with transparent corners");
        bool has_ink = false, has_blue = false;
        for (size_t i = 0; i < palpha.size(); i++)
            if (palpha[i] == 255) { has_ink = true; break; }
        for (size_t i = (size_t)248 * 372; i < patlas.size(); i++)
            if (patlas[i] > 140) { has_blue = true; break; }
        check(has_ink && has_blue, "Plate-less OEM BC keeps solid strokes and cyan accent chroma");
    }

    /* 6. OEM RGBA right-dial pages (440x380 wing, Chinese + vehicle-type range + cover art). */
    {
        BcOverlaySpec oem;
        oem.w = 440;
        oem.h = 380;
        oem.plate = false;
        oem.data.page = woc::kBcOff;
        std::vector<uint8_t> rgba;
        check(!woc::bc_overlay_draw_rgba(oem, &rgba), "RGBA Off page returns false");

        /* 6a. BEV Trip page (ev_range_km >= 0, no fuel): shows 纯电续航 + 平均电耗, hides fuel. */
        oem.data.page = woc::kBcTrip;
        oem.data.trip_km_x10 = 160;
        oem.data.drive_min = 90;
        oem.data.elec_x10 = 175;
        oem.data.ev_range_km = 372;
        check(woc::bc_overlay_draw_rgba(oem, &rgba) && rgba.size() == (size_t)440 * 380 * 4,
              "RGBA OEM BEV Trip page renders 440x380x4 buffer");
        check(rgba[3] == 0 && rgba[((size_t)379 * 440 + 439) * 4 + 3] == 0,
              "RGBA OEM Trip page keeps outer corners transparent");
        size_t cyan_px = 0, white_px = 0;
        for (size_t i = 0; i < (size_t)440 * 380; i++) {
            const uint8_t *p = &rgba[i * 4];
            if (p[3] == 255 && p[0] > 230 && p[1] > 230 && p[2] > 230)
                white_px++;
            if (p[3] >= 200 && p[2] > 230 && p[0] < 90)
                cyan_px++;
        }
        check(white_px > 250 && cyan_px > 80,
              "RGBA OEM BEV Trip draws crisp white digits and cyan EV range");

        /* Bottom-right quadrant of row 3 is left empty on BEV/ICE (only 5 cells), whereas PHEV fills 6 cells. */
        std::vector<uint8_t> phev_rgba;
        BcOverlaySpec phev = oem;
        phev.data.fuel_x10 = 68;
        phev.data.range_km = 520;
        check(woc::bc_overlay_draw_rgba(phev, &phev_rgba) && phev_rgba != rgba,
              "RGBA OEM PHEV Trip differs cleanly from BEV Trip");

        std::vector<uint8_t> ice_rgba;
        BcOverlaySpec ice;
        ice.w = 440; ice.h = 380; ice.plate = false;
        ice.data.page = woc::kBcTrip;
        ice.data.trip_km_x10 = 220;
        ice.data.drive_min = 40;
        ice.data.fuel_x10 = 78;
        ice.data.range_km = 580;
        check(woc::bc_overlay_draw_rgba(ice, &ice_rgba) && ice_rgba != phev_rgba,
              "RGBA OEM ICE Trip renders fuel-only layout");

        /* 6b. Chinese TPMS page. */
        oem.data = woc::BcData();
        oem.data.page = woc::kBcTpms;
        oem.data.press_kpa[0] = 240;
        oem.data.press_kpa[1] = 240;
        oem.data.press_kpa[2] = 205;
        oem.data.press_kpa[3] = 250;
        oem.data.target_kpa[2] = 240;
        oem.data.temp_c[0] = 24;
        oem.data.warn[2] = true;
        check(woc::bc_overlay_draw_rgba(oem, &rgba) && rgba.size() == (size_t)440 * 380 * 4,
              "RGBA OEM Chinese TPMS page renders 4-wheel diagram");
        size_t warn_amber = 0, ok_cyan = 0;
        for (size_t i = 0; i < (size_t)440 * 380; i++) {
            const uint8_t *p = &rgba[i * 4];
            if (p[3] >= 200 && p[0] > 220 && p[1] > 140 && p[2] < 100)
                warn_amber++;
            if (p[3] >= 200 && p[2] > 230 && p[0] < 90)
                ok_cyan++;
        }
        check(warn_amber > 120 && ok_cyan > 150,
              "RGBA OEM TPMS renders both cyan healthy wheels and amber warning wheel");

        /* 6c. Media page: cover art PNG decode + rounded blit + slant progress bar. */
        static const uint8_t kTinyRedPng[] = {
            0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
            0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
            0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
            0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde,
            0x00, 0x00, 0x00, 0x0c, 0x49, 0x44, 0x41, 0x54,
            0x08, 0xd7, 0x63, 0xf8, 0xcf, 0xc0, 0x00, 0x00,
            0x03, 0x01, 0x01, 0x00, 0x18, 0xdd, 0x8d, 0xb0,
            0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44,
            0xae, 0x42, 0x60, 0x82
        };
        const std::string cov_tmp = "/tmp/bc_overlay_test_cover_" + std::to_string(::getpid()) + ".png";
        if (FILE *cf = std::fopen(cov_tmp.c_str(), "wb")) {
            std::fwrite(kTinyRedPng, 1, sizeof kTinyRedPng, cf);
            std::fclose(cf);
        }
        setenv("WOC_BC_COVER", cov_tmp.c_str(), 1);

        oem.data = woc::BcData();
        oem.data.page = woc::kBcMedia;
        oem.data.playing = true;
        oem.data.title = "\xe6\x99\xb4\xe5\xa4\xa9 Sunny Day";
        oem.data.artist = "\xe5\x91\xa8\xe6\x9d\xb0\xe4\xbc\xa6 Jay";
        oem.data.pos_s = 83;
        oem.data.dur_s = 225;
        oem.data.cover_rev = 7;
        check(woc::bc_overlay_draw_rgba(oem, &rgba) && rgba.size() == (size_t)440 * 380 * 4,
              "RGBA OEM Media page renders decoded cover art & slant progress bar");
        /* Center of art square (x=220, y=121) should hold the decoded bright red pixel. */
        const uint8_t *cp = &rgba[((size_t)121 * 440 + 220) * 4];
        check(cp[3] == 255 && cp[0] > 220 && cp[1] < 30 && cp[2] < 30,
              "RGBA OEM Media blits decoded album cover art at center");
        size_t slant_cyan = 0;
        for (uint32_t y = 320; y < 370; y++) {
            for (uint32_t x = 28; x < 412; x++) {
                const uint8_t *p = &rgba[((size_t)y * 440 + x) * 4];
                if (p[3] >= 240 && p[2] > 230 && p[0] < 100)
                    slant_cyan++;
            }
        }
        check(slant_cyan > 80, "RGBA OEM Media renders cyan slanted progress fill");
        unsetenv("WOC_BC_COVER");
        ::unlink(cov_tmp.c_str());
    }

    /* 7. BcData::same & BcStore check. */
    woc::BcData a = spec.data, b = spec.data;
    check(a.same(b), "BcData::same matches identical data");
    b.pos_s = 84;
    check(!a.same(b), "BcData::same detects changed pos_s");
    woc::BcStore::instance().set(a);
    check(woc::BcStore::instance().get().same(a), "BcStore stores and retrieves BcData");

    std::printf("bc_overlay_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
