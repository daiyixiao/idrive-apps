// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
#include "bc_overlay.h"

#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-value"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"
#pragma GCC diagnostic pop

namespace woc {
namespace {

const int kCnBaselineTop = 25;

void fill_rect_alpha(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                     int x0, int y0, int rw, int rh, uint8_t a)
{
    const int x1 = std::min<int>((int)w, x0 + rw);
    const int y1 = std::min<int>((int)h, y0 + rh);
    const int sx = std::max<int>(0, x0);
    const int sy = std::max<int>(0, y0);
    for (int y = sy; y < y1; y++) {
        for (int x = sx; x < x1; x++) {
            uint8_t &d = (*mask)[(size_t)y * w + (size_t)x];
            if (a > d)
                d = a;
        }
    }
}

void fill_rect_chroma(std::vector<uint8_t> *u, std::vector<uint8_t> *v,
                      uint32_t w, uint32_t h, int x0, int y0, int rw, int rh,
                      uint8_t uv_u, uint8_t uv_v)
{
    const int x1 = std::min<int>((int)w, x0 + rw);
    const int y1 = std::min<int>((int)h, y0 + rh);
    const int sx = std::max<int>(0, x0);
    const int sy = std::max<int>(0, y0);
    for (int y = sy; y < y1; y++) {
        for (int x = sx; x < x1; x++) {
            const size_t idx = (size_t)y * w + (size_t)x;
            (*u)[idx] = uv_u;
            (*v)[idx] = uv_v;
        }
    }
}

void draw_circle(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                 double cx, double cy, double r, uint8_t a)
{
    const int x0 = std::max<int>(0, (int)std::floor(cx - r - 1.0));
    const int x1 = std::min<int>((int)w - 1, (int)std::ceil(cx + r + 1.0));
    const int y0 = std::max<int>(0, (int)std::floor(cy - r - 1.0));
    const int y1 = std::min<int>((int)h - 1, (int)std::ceil(cy + r + 1.0));
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            const double dx = (double)x + 0.5 - cx;
            const double dy = (double)y + 0.5 - cy;
            const double dist = std::sqrt(dx * dx + dy * dy);
            if (dist >= r + 0.6)
                continue;
            const double cov = std::min(1.0, std::max(0.0, r + 0.5 - dist));
            const uint8_t val = (uint8_t)(cov * (double)a + 0.5);
            uint8_t &d = (*mask)[(size_t)y * w + (size_t)x];
            if (val > d)
                d = val;
        }
    }
}

void draw_play_icon(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                    int x0, int y0, int sz, bool playing)
{
    if (playing) {
        for (int y = 0; y < sz; y++) {
            const int yy = y0 + y;
            if (yy < 0 || yy >= (int)h)
                continue;
            const double t = 1.0 - std::abs((double)y - (double)(sz - 1) * 0.5) / ((double)sz * 0.5);
            const int len = std::max(1, (int)(t * (double)sz * 0.9 + 0.5));
            for (int x = 0; x < len; x++) {
                const int xx = x0 + x;
                if (xx >= 0 && xx < (int)w)
                    (*mask)[(size_t)yy * w + (size_t)xx] = 255;
            }
        }
    } else {
        const int bar_w = std::max(3, sz / 3);
        const int gap = std::max(2, sz / 4);
        fill_rect_alpha(mask, w, h, x0, y0, bar_w, sz, 255);
        fill_rect_alpha(mask, w, h, x0 + bar_w + gap, y0, bar_w, sz, 255);
    }
}

void stroke_box(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                int x0, int y0, int rw, int rh, int t, uint8_t a)
{
    fill_rect_alpha(mask, w, h, x0, y0, rw, t, a);
    fill_rect_alpha(mask, w, h, x0, y0 + rh - t, rw, t, a);
    fill_rect_alpha(mask, w, h, x0, y0, t, rh, a);
    fill_rect_alpha(mask, w, h, x0 + rw - t, y0, t, rh, a);
}

void draw_header(std::vector<uint8_t> *fg, std::vector<uint8_t> *fg_u,
                 std::vector<uint8_t> *fg_v, uint32_t w, uint32_t h,
                 const char *title, int active_idx)
{
    const uint32_t pad_x = std::max<uint32_t>(14u, w / 18);
    const uint32_t pad_y = std::max<uint32_t>(8u, h / 22);
    const uint32_t title_cap = std::max<uint32_t>(13u, std::min<uint32_t>(16u, h / 15));
    const uint32_t tw = overlay_text_width(title, title_cap);
    const uint32_t tx = tw < w ? (w - tw) / 2 : pad_x;
    overlay_put_text(fg, w, h, title, tx, pad_y, title_cap);

    /* BMW accent underline centered under the title (cyan-blue U=176, V=98) */
    const uint32_t acc_w = std::max<uint32_t>(tw + 20u, w * 28 / 100);
    const uint32_t acc_x = acc_w < w ? (w - acc_w) / 2 : pad_x;
    const uint32_t acc_y = pad_y + title_cap + 4;
    if (acc_y + 2 < h) {
        fill_rect_alpha(fg, w, h, (int)acc_x, (int)acc_y, (int)acc_w, 2, 235);
        if (fg_u && fg_v)
            fill_rect_chroma(fg_u, fg_v, w, h, (int)acc_x, (int)acc_y, (int)acc_w, 2, 176, 98);
    }

    /* Subtle full-width separator below header */
    const uint32_t div_y = acc_y + 5;
    if (div_y < h)
        fill_rect_alpha(fg, w, h, (int)pad_x, (int)div_y, (int)(w - 2 * pad_x), 1, 64);

    /* Vertical 3-dot BMW right-dial page indicator on the right edge */
    const double r_active = 3.5;
    const double r_idle = 2.2;
    const double vx = (double)(w - std::max<uint32_t>(8u, pad_x / 2)) - r_active;
    const double vy0 = (double)pad_y + 2.0;
    const double step = 11.0;
    for (int i = 0; i < 3; i++) {
        const double cy = vy0 + (double)i * step;
        const bool act = (i == active_idx);
        draw_circle(fg, w, h, vx, cy, act ? r_active : r_idle, act ? 255 : 96);
        if (act && fg_u && fg_v)
            fill_rect_chroma(fg_u, fg_v, w, h, (int)(vx - r_active - 1),
                             (int)(cy - r_active - 1), (int)(r_active * 2 + 2),
                             (int)(r_active * 2 + 2), 176, 98);
    }
}

void draw_trip_page(std::vector<uint8_t> *fg, std::vector<uint8_t> *fg_u,
                    std::vector<uint8_t> *fg_v, uint32_t w, uint32_t h, const BcData &d)
{
    draw_header(fg, fg_u, fg_v, w, h, "TRIP", 0);
    const uint32_t pad_x = std::max<uint32_t>(16u, w / 16);
    const uint32_t top_y = std::max<uint32_t>(42u, h * 19 / 100);
    const uint32_t bot_y = h - std::max<uint32_t>(10u, h / 22);
    const uint32_t area_h = bot_y > top_y ? bot_y - top_y : h / 2;
    const uint32_t row_h = area_h / 4;
    const uint32_t lbl_cap = std::max<uint32_t>(12u, std::min<uint32_t>(14u, row_h * 34 / 100));
    const uint32_t val_cap = std::max<uint32_t>(18u, std::min<uint32_t>(26u, row_h * 58 / 100));

    char v_dist[32] = "-- km";
    if (d.trip_km_x10 >= 0)
        std::snprintf(v_dist, sizeof v_dist, "%d.%d km", d.trip_km_x10 / 10, d.trip_km_x10 % 10);

    char v_time[32] = "--:--";
    if (d.drive_min >= 0)
        std::snprintf(v_time, sizeof v_time, "%d:%02d", d.drive_min / 60, d.drive_min % 60);

    char v_cons[40] = "--";
    if (d.fuel_x10 >= 0 && d.elec_x10 >= 0) {
        std::snprintf(v_cons, sizeof v_cons, "%d.%dL / %d.%dkW",
                      d.fuel_x10 / 10, d.fuel_x10 % 10, d.elec_x10 / 10, d.elec_x10 % 10);
    } else if (d.fuel_x10 >= 0) {
        std::snprintf(v_cons, sizeof v_cons, "%d.%d L/100", d.fuel_x10 / 10, d.fuel_x10 % 10);
    } else if (d.elec_x10 >= 0) {
        std::snprintf(v_cons, sizeof v_cons, "%d.%d kWh", d.elec_x10 / 10, d.elec_x10 % 10);
    }

    char v_range[32] = "-- km";
    if (d.range_km >= 0 && d.ev_range_km >= 0)
        std::snprintf(v_range, sizeof v_range, "%d+%d km", d.range_km, d.ev_range_km);
    else if (d.range_km >= 0)
        std::snprintf(v_range, sizeof v_range, "%d km", d.range_km);
    else if (d.ev_range_km >= 0)
        std::snprintf(v_range, sizeof v_range, "%d km", d.ev_range_km);

    const char *labels[4] = {"DIST", "TIME", "AVG", "RANGE"};
    const char *vals[4] = {v_dist, v_time, v_cons, v_range};
    const uint32_t right_margin = pad_x + 10;
    for (int r = 0; r < 4; r++) {
        const uint32_t ry = top_y + (uint32_t)r * row_h;
        const uint32_t ly = ry + (row_h > lbl_cap ? (row_h - lbl_cap) / 2 : 0);
        const uint32_t vy = ry + (row_h > val_cap ? (row_h - val_cap) / 2 : 0);
        overlay_put_text(fg, w, h, labels[r], pad_x, ly, lbl_cap);
        uint32_t vcap = val_cap;
        const uint32_t max_vw = w > pad_x + right_margin + 72 ? w - pad_x - right_margin - 72 : w / 2;
        while (vcap > 13u && overlay_text_width(vals[r], vcap) > max_vw)
            vcap--;
        const uint32_t vw = overlay_text_width(vals[r], vcap);
        const uint32_t vx = w > right_margin + vw ? w - right_margin - vw : pad_x;
        overlay_put_text(fg, w, h, vals[r], vx, vy + (val_cap - vcap) / 2, vcap);
        if (r < 3 && ry + row_h < h)
            fill_rect_alpha(fg, w, h, (int)pad_x, (int)(ry + row_h - 1), (int)(w - pad_x - right_margin), 1, 36);
    }
}

void draw_tpms_page(std::vector<uint8_t> *fg, std::vector<uint8_t> *fg_u,
                    std::vector<uint8_t> *fg_v, uint32_t w, uint32_t h, const BcData &d)
{
    draw_header(fg, fg_u, fg_v, w, h, "TPMS", 1);
    const uint32_t pad_x = std::max<uint32_t>(14u, w / 22);
    const uint32_t top_y = std::max<uint32_t>(44u, h * 20 / 100);
    const uint32_t bot_y = h - std::max<uint32_t>(10u, h / 22);
    const uint32_t area_h = bot_y > top_y ? bot_y - top_y : h / 2;

    /* OEM BMW top-down car silhouette + 4 wheel markers down the middle */
    const int car_w = std::max(44, (int)(w * 14 / 100));
    const int car_h = std::max(90, (int)(area_h * 76 / 100));
    const int car_x = (int)w / 2 - car_w / 2;
    const int car_y = (int)top_y + ((int)area_h - car_h) / 2;
    stroke_box(fg, w, h, car_x, car_y, car_w, car_h, 2, 160);
    /* Front windshield + rear window accent lines */
    fill_rect_alpha(fg, w, h, car_x + 6, car_y + car_h * 24 / 100, car_w - 12, 2, 110);
    fill_rect_alpha(fg, w, h, car_x + 8, car_y + car_h * 74 / 100, car_w - 16, 2, 110);
    if (fg_u && fg_v)
        fill_rect_chroma(fg_u, fg_v, w, h, car_x, car_y, car_w, car_h, 152, 114);

    const int whl_w = 9, whl_h = std::max(18, car_h * 22 / 100);
    const int whl_lx = car_x - whl_w - 4;
    const int whl_rx = car_x + car_w + 4;
    const int whl_fy = car_y + car_h * 14 / 100;
    const int whl_ry = car_y + car_h * 64 / 100;
    const int whl_x[4] = {whl_lx, whl_rx, whl_lx, whl_rx};
    const int whl_y[4] = {whl_fy, whl_fy, whl_ry, whl_ry};

    const uint32_t p_cap = std::max<uint32_t>(20u, std::min<uint32_t>(28u, area_h * 15 / 100));
    const uint32_t sub_cap = std::max<uint32_t>(12u, std::min<uint32_t>(15u, area_h * 8 / 100));
    const uint32_t flank_max = whl_lx > (int)pad_x + 8 ? (uint32_t)(whl_lx - (int)pad_x - 8) : 60u;

    for (int i = 0; i < 4; i++) {
        const bool is_right = (i & 1) != 0;
        const bool is_rear = (i & 2) != 0;
        const bool low = d.warn[i] ||
                         (d.press_kpa[i] > 0 && d.target_kpa[i] > 0 &&
                          (d.target_kpa[i] - d.press_kpa[i] >= 30 || d.press_kpa[i] * 100 < d.target_kpa[i] * 85));

        fill_rect_alpha(fg, w, h, whl_x[i], whl_y[i], whl_w, whl_h, low ? 255 : 210);
        if (low && fg_u && fg_v)
            fill_rect_chroma(fg_u, fg_v, w, h, whl_x[i] - 2, whl_y[i] - 2, whl_w + 4, whl_h + 4, 84, 228);

        char pbuf[24] = "--";
        if (d.press_kpa[i] >= 0) {
            const int tenths = (d.press_kpa[i] + 5) / 10;
            std::snprintf(pbuf, sizeof pbuf, "%d.%d", tenths / 10, tenths % 10);
        }
        char subbuf[32] = "";
        if (d.temp_c[i] > -99 && d.target_kpa[i] > 0) {
            const int tt = (d.target_kpa[i] + 5) / 10;
            std::snprintf(subbuf, sizeof subbuf, "%dC  T%d.%d", d.temp_c[i], tt / 10, tt % 10);
        } else if (d.temp_c[i] > -99) {
            std::snprintf(subbuf, sizeof subbuf, "%d C", d.temp_c[i]);
        } else if (d.target_kpa[i] > 0) {
            const int tt = (d.target_kpa[i] + 5) / 10;
            std::snprintf(subbuf, sizeof subbuf, "T%d.%d", tt / 10, tt % 10);
        } else {
            std::snprintf(subbuf, sizeof subbuf, "bar");
        }

        const uint32_t row_y = is_rear ? (uint32_t)(top_y + area_h / 2 + 8) : (uint32_t)(top_y + 8);
        uint32_t pcap = p_cap;
        while (pcap > 14u && overlay_text_width(pbuf, pcap) > flank_max)
            pcap--;
        uint32_t scap = sub_cap;
        while (scap > 10u && overlay_text_width(subbuf, scap) > flank_max)
            scap--;
        const uint32_t pw = overlay_text_width(pbuf, pcap);
        const uint32_t sw = overlay_text_width(subbuf, scap);
        const uint32_t px = is_right ? (uint32_t)(whl_rx + whl_w + 10)
                                     : ((uint32_t)whl_lx > pw + 10 ? (uint32_t)whl_lx - pw - 10 : pad_x);
        const uint32_t sx = is_right ? (uint32_t)(whl_rx + whl_w + 10)
                                     : ((uint32_t)whl_lx > sw + 10 ? (uint32_t)whl_lx - sw - 10 : pad_x);

        overlay_put_text(fg, w, h, pbuf, px, row_y, pcap);
        overlay_put_text(fg, w, h, subbuf, sx, row_y + pcap + 5, scap);
        if (low && fg_u && fg_v) {
            const uint32_t bx = std::min(px, sx);
            const uint32_t bw = std::max(pw, sw) + 6;
            fill_rect_chroma(fg_u, fg_v, w, h, (int)bx - 3, (int)row_y - 2,
                             (int)bw, (int)(pcap + scap + 10), 84, 228);
        }
    }
}

void draw_media_page(std::vector<uint8_t> *fg, std::vector<uint8_t> *fg_u,
                     std::vector<uint8_t> *fg_v, uint32_t w, uint32_t h, const BcData &d)
{
    draw_header(fg, fg_u, fg_v, w, h, "MEDIA", 2);
    const uint32_t pad_x = std::max<uint32_t>(16u, w / 16);
    const uint32_t right_pad = pad_x + 8;
    const uint32_t top_y = std::max<uint32_t>(48u, h * 22 / 100);
    const uint32_t avail_w = w > pad_x + right_pad ? w - pad_x - right_pad : w;

    const uint32_t han_title = std::max<uint32_t>(20u, std::min<uint32_t>(26u, h * 11 / 100));
    const uint32_t cap_title = std::max<uint32_t>(16u, han_title * 4 / 5);
    const std::string title_raw = d.title.empty() ? std::string("No Media") : d.title;
    const std::string title = overlay_clip_run_scaled(title_raw, cap_title, han_title, avail_w);
    const uint32_t tw = overlay_run_width_scaled(title.c_str(), cap_title, han_title);
    const uint32_t title_x = tw < avail_w ? pad_x + (avail_w - tw) / 2 : pad_x;
    const int title_base = (int)top_y + 10 + (int)((kCnBaselineTop * han_title + 16) / 32);
    overlay_put_run_scaled(fg, w, h, title_x, title_base, cap_title, han_title, title.c_str());

    const uint32_t han_art = std::max<uint32_t>(16u, std::min<uint32_t>(20u, h * 8 / 100));
    const uint32_t cap_art = std::max<uint32_t>(14u, han_art * 4 / 5);
    if (!d.artist.empty()) {
        const std::string art = overlay_clip_run_scaled(d.artist, cap_art, han_art, avail_w);
        const uint32_t aw = overlay_run_width_scaled(art.c_str(), cap_art, han_art);
        const uint32_t art_x = aw < avail_w ? pad_x + (avail_w - aw) / 2 : pad_x;
        const int art_base = title_base + (int)han_art + 12;
        overlay_put_run_scaled(fg, w, h, art_x, art_base, cap_art, han_art, art.c_str());
    }

    /* Progress bar + play/pause glyph + mm:ss labels at bottom */
    const uint32_t bar_y = h > 44 ? h - 42 : h - 18;
    const uint32_t bar_h = 5;
    fill_rect_alpha(fg, w, h, (int)pad_x, (int)bar_y, (int)avail_w, (int)bar_h, 64);
    if (d.dur_s > 0 && d.pos_s >= 0) {
        const double frac = std::min(1.0, std::max(0.0, (double)d.pos_s / (double)d.dur_s));
        const int fill_w = std::max(2, (int)(frac * (double)avail_w + 0.5));
        fill_rect_alpha(fg, w, h, (int)pad_x, (int)bar_y, fill_w, (int)bar_h, 250);
        if (fg_u && fg_v)
            fill_rect_chroma(fg_u, fg_v, w, h, (int)pad_x, (int)bar_y, fill_w, (int)bar_h, 176, 98);
    }
    const uint32_t tcap = 13;
    const uint32_t ty = bar_y + bar_h + 7;
    if (d.pos_s >= 0 || d.dur_s > 0) {
        char pstr[16] = "--:--", dstr[16] = "--:--";
        if (d.pos_s >= 0)
            std::snprintf(pstr, sizeof pstr, "%d:%02d", d.pos_s / 60, d.pos_s % 60);
        if (d.dur_s > 0)
            std::snprintf(dstr, sizeof dstr, "%d:%02d", d.dur_s / 60, d.dur_s % 60);
        overlay_put_text(fg, w, h, pstr, pad_x, ty, tcap);
        const uint32_t dw = overlay_text_width(dstr, tcap);
        overlay_put_text(fg, w, h, dstr, pad_x + (avail_w > dw ? avail_w - dw : 0), ty, tcap);
    }
    const int icon_sz = 12;
    draw_play_icon(fg, w, h, (int)(pad_x + avail_w / 2 - (uint32_t)icon_sz / 2), (int)ty, icon_sz, d.playing);
}

/* ---- RGBA8888 OEM right-dial rendering (Cluster+ style) ----------------- */

struct RgbaCol {
    uint8_t r, g, b, a;
};

void blend_px(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h, int x, int y,
              uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa)
{
    if (x < 0 || y < 0 || x >= (int)w || y >= (int)h || sa == 0)
        return;
    uint8_t *dst = &(*rgba)[((size_t)y * w + (size_t)x) * 4];
    if (sa == 255 || dst[3] == 0) {
        dst[0] = sr;
        dst[1] = sg;
        dst[2] = sb;
        dst[3] = sa;
        return;
    }
    const double s_a = (double)sa / 255.0;
    const double d_a = (double)dst[3] / 255.0;
    const double o_a = s_a + d_a * (1.0 - s_a);
    if (o_a <= 1e-6) {
        dst[0] = dst[1] = dst[2] = dst[3] = 0;
        return;
    }
    dst[0] = (uint8_t)std::min(255, (int)((sr * s_a + dst[0] * d_a * (1.0 - s_a)) / o_a + 0.5));
    dst[1] = (uint8_t)std::min(255, (int)((sg * s_a + dst[1] * d_a * (1.0 - s_a)) / o_a + 0.5));
    dst[2] = (uint8_t)std::min(255, (int)((sb * s_a + dst[2] * d_a * (1.0 - s_a)) / o_a + 0.5));
    dst[3] = (uint8_t)std::min(255, (int)(o_a * 255.0 + 0.5));
}

void rgba_fill_rect(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
                    int x0, int y0, int rw, int rh, RgbaCol c)
{
    const int x1 = std::min<int>((int)w, x0 + rw);
    const int y1 = std::min<int>((int)h, y0 + rh);
    const int sx = std::max<int>(0, x0);
    const int sy = std::max<int>(0, y0);
    for (int y = sy; y < y1; y++)
        for (int x = sx; x < x1; x++)
            blend_px(rgba, w, h, x, y, c.r, c.g, c.b, c.a);
}

double round_box_sdf(double px, double py, double cx, double cy, double hw, double hh, double r)
{
    const double dx = std::abs(px - cx) - std::max(0.0, hw - r);
    const double dy = std::abs(py - cy) - std::max(0.0, hh - r);
    const double ox = std::max(dx, 0.0), oy = std::max(dy, 0.0);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(dx, dy), 0.0) - r;
}

void rgba_fill_round_rect(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
                          double x0, double y0, double rw, double rh, double r, RgbaCol c)
{
    const double rad = std::min(r, std::min(rw, rh) * 0.5);
    const double hw = rw * 0.5, hh = rh * 0.5, cx = x0 + hw, cy = y0 + hh;
    const int ix0 = std::max<int>(0, (int)std::floor(x0 - 1.0));
    const int iy0 = std::max<int>(0, (int)std::floor(y0 - 1.0));
    const int ix1 = std::min<int>((int)w - 1, (int)std::ceil(x0 + rw + 1.0));
    const int iy1 = std::min<int>((int)h - 1, (int)std::ceil(y0 + rh + 1.0));
    for (int y = iy0; y <= iy1; y++) {
        for (int x = ix0; x <= ix1; x++) {
            const double d = round_box_sdf((double)x + 0.5, (double)y + 0.5, cx, cy, hw, hh, rad);
            if (d >= 0.75)
                continue;
            const double cov = std::min(1.0, std::max(0.0, 0.75 - d));
            blend_px(rgba, w, h, x, y, c.r, c.g, c.b, (uint8_t)(cov * (double)c.a + 0.5));
        }
    }
}

void rgba_stroke_round_rect(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
                            double x0, double y0, double rw, double rh, double r,
                            double stroke_w, RgbaCol c)
{
    const double rad = std::min(r, std::min(rw, rh) * 0.5);
    const double hw = rw * 0.5, hh = rh * 0.5, cx = x0 + hw, cy = y0 + hh;
    const double half_s = stroke_w * 0.5;
    const int ix0 = std::max<int>(0, (int)std::floor(x0 - stroke_w - 1.0));
    const int iy0 = std::max<int>(0, (int)std::floor(y0 - stroke_w - 1.0));
    const int ix1 = std::min<int>((int)w - 1, (int)std::ceil(x0 + rw + stroke_w + 1.0));
    const int iy1 = std::min<int>((int)h - 1, (int)std::ceil(y0 + rh + stroke_w + 1.0));
    for (int y = iy0; y <= iy1; y++) {
        for (int x = ix0; x <= ix1; x++) {
            const double d = std::abs(round_box_sdf((double)x + 0.5, (double)y + 0.5, cx, cy, hw, hh, rad)) - half_s;
            if (d >= 0.75)
                continue;
            const double cov = std::min(1.0, std::max(0.0, 0.75 - d));
            blend_px(rgba, w, h, x, y, c.r, c.g, c.b, (uint8_t)(cov * (double)c.a + 0.5));
        }
    }
}

void rgba_radial_glow(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
                      double cx, double cy, double radius,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t peak_alpha)
{
    if (radius <= 1.0 || peak_alpha == 0)
        return;
    const int x0 = std::max<int>(0, (int)std::floor(cx - radius));
    const int y0 = std::max<int>(0, (int)std::floor(cy - radius));
    const int x1 = std::min<int>((int)w - 1, (int)std::ceil(cx + radius));
    const int y1 = std::min<int>((int)h - 1, (int)std::ceil(cy + radius));
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            const double dx = ((double)x + 0.5 - cx) / radius;
            const double dy = ((double)y + 0.5 - cy) / radius;
            const double r2 = dx * dx + dy * dy;
            if (r2 >= 1.0)
                continue;
            const double fall = (1.0 - r2);
            const uint8_t a = (uint8_t)(fall * fall * (double)peak_alpha + 0.5);
            blend_px(rgba, w, h, x, y, r, g, b, a);
        }
    }
}

void rgba_fill_slant_bar(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
                         int x0, int y0, int bw, int bh, int fill_w, RgbaCol c)
{
    const int fw = std::min(bw, std::max(0, fill_w));
    const double skew = 0.55;
    for (int row = 0; row < bh; row++) {
        const int yy = y0 + row;
        if (yy < 0 || yy >= (int)h)
            continue;
        const int shift = (int)std::round((double)(bh - 1 - row) * skew);
        const int rx0 = x0 + shift;
        const int rx1 = rx0 + fw;
        for (int xx = std::max(0, rx0); xx < std::min((int)w, rx1); xx++)
            blend_px(rgba, w, h, xx, yy, c.r, c.g, c.b, c.a);
    }
}

enum TextAlign {
    kAlignLeft = 0,
    kAlignCenter = 1,
    kAlignRight = 2
};

void rgba_text(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
               const std::string &text, int x, int baseline_y,
               uint32_t cap, uint32_t han_em, RgbaCol col, TextAlign align)
{
    if (text.empty())
        return;
    const uint32_t tw = han_em ? overlay_run_width_scaled(text.c_str(), cap, han_em)
                               : overlay_text_width(text.c_str(), cap);
    int x0 = x;
    if (align == kAlignCenter)
        x0 = x - (int)tw / 2;
    else if (align == kAlignRight)
        x0 = x - (int)tw;
    if (x0 < 0)
        x0 = 0;

    std::vector<uint8_t> mask((size_t)w * h, 0);
    if (han_em) {
        overlay_put_run_scaled(&mask, w, h, (uint32_t)x0, baseline_y, cap, han_em, text.c_str());
    } else {
        const int y_top = std::max(0, baseline_y - (int)cap);
        overlay_put_text(&mask, w, h, text.c_str(), (uint32_t)x0, (uint32_t)y_top, cap);
    }

    int min_x = (int)w, max_x = -1, min_y = (int)h, max_y = -1;
    for (int y = 0; y < (int)h; y++) {
        for (int x_i = 0; x_i < (int)w; x_i++) {
            if (mask[(size_t)y * w + (size_t)x_i]) {
                min_x = std::min(min_x, x_i);
                max_x = std::max(max_x, x_i);
                min_y = std::min(min_y, y);
                max_y = std::max(max_y, y);
            }
        }
    }
    if (max_x < min_x)
        return;

    const int ox0 = std::max(0, min_x - 2);
    const int ox1 = std::min((int)w - 1, max_x + 2);
    const int oy0 = std::max(0, min_y - 2);
    const int oy1 = std::min((int)h - 1, max_y + 2);

    /* Crisp dark halo first, then colored ink so text always reads cleanly over map tiles. */
    for (int y = oy0; y <= oy1; y++) {
        for (int xi = ox0; xi <= ox1; xi++) {
            uint8_t peak = 0;
            for (int dy = -1; dy <= 1; dy++) {
                const int yy = y + dy;
                if (yy < 0 || yy >= (int)h)
                    continue;
                for (int dx = -1; dx <= 1; dx++) {
                    const int xx = xi + dx;
                    if (xx < 0 || xx >= (int)w)
                        continue;
                    const uint8_t v = mask[(size_t)yy * w + (size_t)xx];
                    if (v > peak)
                        peak = v;
                }
            }
            if (peak > 0) {
                const uint8_t oa = (uint8_t)((int)peak * 175 / 255);
                blend_px(rgba, w, h, xi, y, 8, 14, 24, oa);
            }
        }
    }
    for (int y = min_y; y <= max_y; y++) {
        for (int xi = min_x; xi <= max_x; xi++) {
            const uint8_t f = mask[(size_t)y * w + (size_t)xi];
            if (f > 0) {
                const uint8_t a = (uint8_t)((int)f * (int)col.a / 255);
                blend_px(rgba, w, h, xi, y, col.r, col.g, col.b, a);
            }
        }
    }
}

/* Shared page colors matching Cluster+ (idrive7-cluster-metrics). */
const RgbaCol kColWhite   = {255, 255, 255, 255};
const RgbaCol kColSoftWht = {221, 230, 240, 255};
const RgbaCol kColSubTxt  = {221, 227, 236, 255};
const RgbaCol kColCyan    = {56, 199, 255, 255};
const RgbaCol kColTagBlue = {110, 168, 220, 255};
const RgbaCol kColTagGray = {143, 163, 184, 255};
const RgbaCol kColMuted   = {122, 143, 166, 255};
const RgbaCol kColAmber   = {255, 179, 71, 255};
const RgbaCol kColRed     = {239, 68, 68, 255};
const RgbaCol kColSoftBlu = {154, 184, 217, 255};
const RgbaCol kColDivider = {92, 142, 198, 120};

void draw_oem_trip_rgba(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h, const BcData &d)
{
    const int mid_x = (int)w / 2;
    const int left_x = std::max(20, (int)w * 10 / 100);
    const int right_x = (int)w - std::max(24, (int)w * 11 / 100);
    const int header_y = std::max(32, (int)h * 13 / 100);
    const uint32_t hdr_cap = std::max<uint32_t>(18u, h / 17u);
    const uint32_t hdr_han = std::max<uint32_t>(22u, h / 14u);
    const uint32_t tag_cap = std::max<uint32_t>(15u, h / 22u);
    const uint32_t tag_han = std::max<uint32_t>(19u, h / 17u);
    const uint32_t num_cap = std::max<uint32_t>(22u, h / 13u);
    const int tag_lift = (int)num_cap + std::max(12, (int)h / 26);

    rgba_radial_glow(rgba, w, h, (double)mid_x, (double)h * 0.52, (double)std::min(w, h) * 0.46,
                     56, 178, 246, 22);
    rgba_text(rgba, w, h, "\xe8\xa1\x8c\xe8\xbd\xa6\xe7\x94\xb5\xe8\x84\x91", mid_x, header_y,
              hdr_cap, hdr_han, kColWhite, kAlignCenter); /* 行车电脑 */
    rgba_fill_rect(rgba, w, h, left_x, header_y + std::max(8, (int)h / 45), right_x - left_x, 2, kColDivider);

    char ev_str[32] = "-- km";
    if (d.ev_range_km >= 0)
        std::snprintf(ev_str, sizeof ev_str, "%d km", d.ev_range_km);

    char fuel_range_str[32] = "-- km";
    if (d.range_km >= 0)
        std::snprintf(fuel_range_str, sizeof fuel_range_str, "%d km", d.range_km);

    char elec_str[32] = "-- kWh";
    if (d.elec_x10 >= 0)
        std::snprintf(elec_str, sizeof elec_str, "%d.%d kWh", d.elec_x10 / 10, d.elec_x10 % 10);

    char fuel_str[32] = "-- L";
    if (d.fuel_x10 >= 0)
        std::snprintf(fuel_str, sizeof fuel_str, "%d.%d L", d.fuel_x10 / 10, d.fuel_x10 % 10);

    char dist_str[32] = "-- km";
    if (d.trip_km_x10 >= 0)
        std::snprintf(dist_str, sizeof dist_str, "%d.%d km", d.trip_km_x10 / 10, d.trip_km_x10 % 10);

    char dur_str[32] = "--";
    if (d.drive_min >= 0)
        std::snprintf(dur_str, sizeof dur_str, "%dh %02dm", d.drive_min / 60, d.drive_min % 60);

    char spd_str[32] = "--";
    if (d.trip_km_x10 > 0 && d.drive_min > 0) {
        const int avg = (d.trip_km_x10 * 6 + d.drive_min / 2) / d.drive_min;
        std::snprintf(spd_str, sizeof spd_str, "%d km/h", avg);
    }

    const bool has_ev = (d.ev_range_km >= 0 || d.elec_x10 >= 0);
    const bool has_ice = (d.fuel_x10 >= 0 || (d.range_km >= 0 && d.range_km != d.ev_range_km));
    const bool is_phev = has_ev && has_ice;
    const bool is_bev = has_ev && !is_phev;

    const int r1 = header_y + std::max(38, (int)h * 11 / 100);
    const int r_step = std::max(76, ((int)h - r1 - 24) / 3);
    const int r2 = r1 + r_step;
    const int r3 = r2 + r_step;

    auto draw_cell = [&](const char *lbl, const char *val, int x, int y, TextAlign align, RgbaCol vc) {
        rgba_text(rgba, w, h, lbl, x, y, tag_cap, tag_han, kColTagBlue, align);
        rgba_text(rgba, w, h, val, x, y + tag_lift, num_cap, 0, vc, align);
    };

    if (is_bev) {
        draw_cell("\xe7\xba\xaf\xe7\x94\xb5\xe7\xbb\xad\xe8\x88\xaa", ev_str, left_x, r1, kAlignLeft, kColCyan);     /* 纯电续航 */
        draw_cell("\xe5\xb9\xb3\xe5\x9d\x87\xe7\x94\xb5\xe8\x80\x97", elec_str, right_x, r1, kAlignRight, kColWhite); /* 平均电耗 */
        draw_cell("\xe8\xa1\x8c\xe9\xa9\xb6\xe9\x87\x8c\xe7\xa8\x8b", dist_str, left_x, r2, kAlignLeft, kColWhite); /* 行驶里程 */
        draw_cell("\xe8\xa1\x8c\xe9\xa9\xb6\xe6\x97\xb6\xe9\x97\xb4", dur_str, right_x, r2, kAlignRight, kColWhite); /* 行驶时间 */
        draw_cell("\xe5\xb9\xb3\xe5\x9d\x87\xe8\xbd\xa6\xe9\x80\x9f", spd_str, left_x, r3, kAlignLeft, kColSoftWht); /* 平均车速 */
    } else if (is_phev) {
        draw_cell("\xe7\xba\xaf\xe7\x94\xb5\xe7\xbb\xad\xe8\x88\xaa", ev_str, left_x, r1, kAlignLeft, kColCyan);          /* 纯电续航 */
        draw_cell("\xe7\x87\x83\xe6\xb2\xb9\xe7\xbb\xad\xe8\x88\xaa", fuel_range_str, right_x, r1, kAlignRight, kColWhite); /* 燃油续航 */
        draw_cell("\xe5\xb9\xb3\xe5\x9d\x87\xe7\x94\xb5\xe8\x80\x97", elec_str, left_x, r2, kAlignLeft, kColWhite);       /* 平均电耗 */
        draw_cell("\xe5\xb9\xb3\xe5\x9d\x87\xe6\xb2\xb9\xe8\x80\x97", fuel_str, right_x, r2, kAlignRight, kColWhite);     /* 平均油耗 */
        draw_cell("\xe8\xa1\x8c\xe9\xa9\xb6\xe9\x87\x8c\xe7\xa8\x8b", dist_str, left_x, r3, kAlignLeft, kColSoftWht);     /* 行驶里程 */
        draw_cell("\xe8\xa1\x8c\xe9\xa9\xb6\xe6\x97\xb6\xe9\x97\xb4", dur_str, right_x, r3, kAlignRight, kColSoftWht);    /* 行驶时间 */
    } else {
        draw_cell("\xe7\x87\x83\xe6\xb2\xb9\xe7\xbb\xad\xe8\x88\xaa", fuel_range_str, left_x, r1, kAlignLeft, kColCyan);  /* 燃油续航 */
        draw_cell("\xe5\xb9\xb3\xe5\x9d\x87\xe6\xb2\xb9\xe8\x80\x97", fuel_str, right_x, r1, kAlignRight, kColWhite);     /* 平均油耗 */
        draw_cell("\xe8\xa1\x8c\xe9\xa9\xb6\xe9\x87\x8c\xe7\xa8\x8b", dist_str, left_x, r2, kAlignLeft, kColWhite);       /* 行驶里程 */
        draw_cell("\xe8\xa1\x8c\xe9\xa9\xb6\xe6\x97\xb6\xe9\x97\xb4", dur_str, right_x, r2, kAlignRight, kColWhite);      /* 行驶时间 */
        draw_cell("\xe5\xb9\xb3\xe5\x9d\x87\xe8\xbd\xa6\xe9\x80\x9f", spd_str, left_x, r3, kAlignLeft, kColSoftWht);      /* 平均车速 */
    }
}

int corner_severity(const BcData &d, int i)
{
    const int p = d.press_kpa[i];
    const int tgt = d.target_kpa[i];
    const int tc = d.temp_c[i];
    if (d.warn[i]) {
        if (p > 0 && (p < 150 || (tgt > 0 && tgt - p >= 45)))
            return 3; /* red */
        return 2; /* amber */
    }
    if (p > 0) {
        const int def = tgt > 0 ? (tgt - p) : 0;
        if (p < 150 || def >= 45)
            return 3;
        if (p < 180 || def >= 25)
            return 2;
    }
    if (tc > -99) {
        if (tc >= 85)
            return 3;
        if (tc >= 70)
            return 2;
    }
    return (p > 0 || tc > -99) ? 1 : 0; /* 1 = ok, 0 = none */
}

void draw_oem_tpms_rgba(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h, const BcData &d)
{
    const int mid_x = (int)w / 2;
    const int left_x = std::max(18, (int)w * 8 / 100);
    const int right_x = (int)w - std::max(22, (int)w * 9 / 100);
    const int header_y = std::max(32, (int)h * 13 / 100);
    const uint32_t hdr_cap = std::max<uint32_t>(18u, h / 17u);
    const uint32_t hdr_han = std::max<uint32_t>(22u, h / 14u);
    const uint32_t tag_cap = std::max<uint32_t>(15u, h / 22u);
    const uint32_t tag_han = std::max<uint32_t>(19u, h / 17u);
    const uint32_t num_cap = std::max<uint32_t>(22u, h / 14u);
    const uint32_t temp_cap = std::max<uint32_t>(16u, h / 20u);

    rgba_radial_glow(rgba, w, h, (double)mid_x, (double)h * 0.54, (double)std::min(w, h) * 0.46,
                     56, 178, 246, 22);
    rgba_text(rgba, w, h, "\xe8\x83\x8e\xe5\x8e\x8b\xe4\xb8\x8e\xe8\x83\x8e\xe6\xb8\xa9", mid_x, header_y,
              hdr_cap, hdr_han, kColWhite, kAlignCenter); /* 胎压与胎温 */
    rgba_fill_rect(rgba, w, h, left_x, header_y + std::max(8, (int)h / 45), right_x - left_x, 2, kColDivider);

    const int car_w = std::max(54, (int)w * 13 / 100);
    const int car_h = std::max(132, (int)h * 42 / 100);
    const int car_x = mid_x - car_w / 2;
    const int car_y = header_y + std::max(38, (int)h * 13 / 100);

    /* Top-down BMW chassis silhouette, inner glasshouse, axles (Cluster+ proportions). */
    rgba_fill_round_rect(rgba, w, h, car_x, car_y, car_w, car_h, 18.0, {16, 28, 46, 225});
    rgba_stroke_round_rect(rgba, w, h, car_x, car_y, car_w, car_h, 18.0, 2.0, {92, 142, 198, 205});
    rgba_fill_round_rect(rgba, w, h, car_x + 9, car_y + car_h * 24 / 100, car_w - 18, car_h * 49 / 100,
                         9.0, {9, 16, 28, 225});
    rgba_stroke_round_rect(rgba, w, h, car_x + 9, car_y + car_h * 24 / 100, car_w - 18, car_h * 49 / 100,
                           9.0, 1.5, {76, 122, 174, 160});
    rgba_fill_rect(rgba, w, h, car_x - 8, car_y + car_h * 18 / 100, 8, 3, {92, 142, 198, 180});
    rgba_fill_rect(rgba, w, h, car_x + car_w, car_y + car_h * 18 / 100, 8, 3, {92, 142, 198, 180});
    rgba_fill_rect(rgba, w, h, car_x - 8, car_y + car_h * 78 / 100, 8, 3, {92, 142, 198, 180});
    rgba_fill_rect(rgba, w, h, car_x + car_w, car_y + car_h * 78 / 100, 8, 3, {92, 142, 198, 180});

    /* 左前, 右前, 左后, 右后 */
    const char *tags[4] = {
        "\xe5\xb7\xa6\xe5\x89\x8d",
        "\xe5\x8f\xb3\xe5\x89\x8d",
        "\xe5\xb7\xa6\xe5\x90\x8e",
        "\xe5\x8f\xb3\xe5\x90\x8e"
    };
    const int whl_h = std::max(24, car_h * 19 / 100);
    const int wx[4] = {car_x - 13, car_x + car_w + 2, car_x - 13, car_x + car_w + 2};
    const int wy[4] = {car_y + car_h * 9 / 100, car_y + car_h * 9 / 100,
                       car_y + car_h * 69 / 100, car_y + car_h * 69 / 100};
    const int tx[4] = {left_x, right_x, left_x, right_x};
    const int ty[4] = {car_y - 4, car_y - 4, car_y + car_h * 60 / 100, car_y + car_h * 60 / 100};

    bool any_live = false;
    for (int i = 0; i < 4; i++) {
        const int sev = corner_severity(d, i);
        if (sev > 0)
            any_live = true;
        const RgbaCol w_col = sev == 3 ? RgbaCol{239, 68, 68, 255}
                            : sev == 2 ? RgbaCol{255, 179, 71, 255}
                            : sev == 1 ? RgbaCol{56, 199, 255, 240}
                                       : RgbaCol{86, 104, 128, 185};
        if (sev >= 2) {
            const RgbaCol glow = sev == 3 ? RgbaCol{239, 68, 68, 95} : RgbaCol{255, 179, 71, 95};
            rgba_fill_round_rect(rgba, w, h, wx[i] - 3, wy[i] - 3, 17.0, (double)whl_h + 6.0, 5.0, glow);
        }
        rgba_fill_round_rect(rgba, w, h, wx[i], wy[i], 11.0, (double)whl_h, 3.0, w_col);

        const TextAlign align = (i & 1) ? kAlignRight : kAlignLeft;
        const RgbaCol p_col = sev == 3 ? kColRed : sev == 2 ? kColAmber : kColWhite;
        const RgbaCol t_col = (sev >= 2 && d.temp_c[i] >= 70) ? (sev == 3 ? kColRed : kColAmber) : kColSoftBlu;
        const RgbaCol l_col = sev >= 2 ? p_col : kColTagBlue;

        char pbuf[24] = "-- bar";
        if (d.press_kpa[i] > 0) {
            const int tenths = (d.press_kpa[i] + 5) / 10;
            std::snprintf(pbuf, sizeof pbuf, "%d.%d bar", tenths / 10, tenths % 10);
        }
        char tbuf[24] = "--C";
        if (d.temp_c[i] > -99 && d.temp_c[i] < 160)
            std::snprintf(tbuf, sizeof tbuf, "%dC", d.temp_c[i]);

        rgba_text(rgba, w, h, tags[i], tx[i], ty[i] + (int)tag_han, tag_cap, tag_han, l_col, align);
        rgba_text(rgba, w, h, pbuf, tx[i], ty[i] + (int)tag_han + (int)num_cap + 10, num_cap, 0, p_col, align);
        rgba_text(rgba, w, h, tbuf, tx[i], ty[i] + (int)tag_han + (int)num_cap + (int)temp_cap + 16,
                  temp_cap, 0, t_col, align);
    }

    if (!any_live && (int)h > car_y + car_h + 24) {
        rgba_text(rgba, w, h, "\xe8\xa1\x8c\xe9\xa9\xb6\xe5\x90\x8e\xe6\x9b\xb4\xe6\x96\xb0",
                  mid_x, (int)h - 20, 15, 17, kColMuted, kAlignCenter); /* 行驶后更新 */
    }
}

struct DecodedCover {
    int rev = 0;
    uint32_t side = 0;
    std::vector<uint8_t> rgba;
    uint8_t glow_r = 56, glow_g = 178, glow_b = 246;
};

const DecodedCover *load_cached_cover(int rev, uint32_t side)
{
    static DecodedCover cache;
    if (rev <= 0 || !side)
        return nullptr;
    if (cache.rev == rev && cache.side == side && cache.rgba.size() == (size_t)side * side * 4)
        return &cache;
    const char *env_path = std::getenv("WOC_BC_COVER");
    const char *path = (env_path && env_path[0]) ? env_path : kBcCoverPath;
    auto fallback_cache = [&]() -> const DecodedCover * {
        return (cache.side == side && cache.rgba.size() == (size_t)side * side * 4) ? &cache : nullptr;
    };
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > 2 * 1024 * 1024)
        return fallback_cache();
    FILE *f = fopen(path, "rb");
    if (!f)
        return fallback_cache();
    std::vector<uint8_t> raw((size_t)st.st_size);
    const size_t got = fread(raw.data(), 1, raw.size(), f);
    fclose(f);
    if (got != raw.size())
        return fallback_cache();

    int iw = 0, ih = 0, ic = 0;
    stbi_uc *px = stbi_load_from_memory(raw.data(), (int)raw.size(), &iw, &ih, &ic, 4);
    if (!px || iw <= 0 || ih <= 0) {
        if (px) stbi_image_free(px);
        return fallback_cache();
    }

    /* Center-crop to square and bilinearly scale to side x side RGBA. */
    const int crop = std::min(iw, ih);
    const double ox = (double)(iw - crop) * 0.5;
    const double oy = (double)(ih - crop) * 0.5;
    cache.rev = rev;
    cache.side = side;
    cache.rgba.assign((size_t)side * side * 4, 255);
    uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
    for (uint32_t y = 0; y < side; y++) {
        const double sy = oy + (((double)y + 0.5) * (double)crop / (double)side) - 0.5;
        const int y0 = std::max(0, std::min(ih - 1, (int)std::floor(sy)));
        const int y1 = std::min(ih - 1, y0 + 1);
        const double fy = std::max(0.0, std::min(1.0, sy - (double)y0));
        for (uint32_t x = 0; x < side; x++) {
            const double sx = ox + (((double)x + 0.5) * (double)crop / (double)side) - 0.5;
            const int x0 = std::max(0, std::min(iw - 1, (int)std::floor(sx)));
            const int x1 = std::min(iw - 1, x0 + 1);
            const double fx = std::max(0.0, std::min(1.0, sx - (double)x0));
            const stbi_uc *p00 = px + ((size_t)y0 * iw + x0) * 4;
            const stbi_uc *p10 = px + ((size_t)y0 * iw + x1) * 4;
            const stbi_uc *p01 = px + ((size_t)y1 * iw + x0) * 4;
            const stbi_uc *p11 = px + ((size_t)y1 * iw + x1) * 4;
            uint8_t *dst = &cache.rgba[((size_t)y * side + x) * 4];
            for (int c = 0; c < 4; c++) {
                const double top = (double)p00[c] * (1.0 - fx) + (double)p10[c] * fx;
                const double bot = (double)p01[c] * (1.0 - fx) + (double)p11[c] * fx;
                dst[c] = (uint8_t)std::min(255, std::max(0, (int)(top * (1.0 - fy) + bot * fy + 0.5)));
            }
            if ((x & 3u) == 0 && (y & 3u) == 0 && dst[3] > 128) {
                sr += dst[0];
                sg += dst[1];
                sb += dst[2];
                cnt++;
            }
        }
    }
    stbi_image_free(px);
    if (cnt > 0) {
        cache.glow_r = (uint8_t)(sr / cnt);
        cache.glow_g = (uint8_t)(sg / cnt);
        cache.glow_b = (uint8_t)(sb / cnt);
    } else {
        cache.glow_r = 56; cache.glow_g = 178; cache.glow_b = 246;
    }
    return &cache;
}

void blit_cover_rounded(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h,
                        int ox, int oy, uint32_t side, double radius,
                        const std::vector<uint8_t> &cover)
{
    const double hw = (double)side * 0.5, hh = (double)side * 0.5;
    for (uint32_t y = 0; y < side; y++) {
        const int yy = oy + (int)y;
        if (yy < 0 || yy >= (int)h)
            continue;
        for (uint32_t x = 0; x < side; x++) {
            const int xx = ox + (int)x;
            if (xx < 0 || xx >= (int)w)
                continue;
            const double d = round_box_sdf((double)x + 0.5, (double)y + 0.5, hw, hh, hw, hh, radius);
            if (d >= 0.75)
                continue;
            const double cov = std::min(1.0, std::max(0.0, 0.75 - d));
            const uint8_t *sp = &cover[((size_t)y * side + x) * 4];
            const uint8_t sa = (uint8_t)((double)sp[3] * cov + 0.5);
            blend_px(rgba, w, h, xx, yy, sp[0], sp[1], sp[2], sa);
        }
    }
}

void draw_oem_media_rgba(std::vector<uint8_t> *rgba, uint32_t w, uint32_t h, const BcData &d)
{
    const int mid_x = (int)w / 2;
    const uint32_t art_sz = std::min<uint32_t>(160u, h * 42u / 100u);
    const int art_x = mid_x - (int)art_sz / 2;
    const int art_y = std::max(18, (int)h * 11 / 100);
    const double glow_cy = (double)art_y + (double)art_sz * 0.5;
    const DecodedCover *cov = (!d.title.empty() && d.cover_rev > 0) ? load_cached_cover(d.cover_rev, art_sz) : nullptr;

    rgba_radial_glow(rgba, w, h, (double)mid_x, glow_cy, (double)std::min(w, h) * 0.38,
                     cov ? cov->glow_r : 56, cov ? cov->glow_g : 178, cov ? cov->glow_b : 246,
                     cov ? 48 : (d.title.empty() ? 24 : 36));

    if (cov) {
        blit_cover_rounded(rgba, w, h, art_x, art_y, art_sz, 8.0, cov->rgba);
        rgba_stroke_round_rect(rgba, w, h, art_x, art_y, art_sz, art_sz, 8.0, 1.5, {180, 210, 240, 90});
    } else {
        /* Centered cover placeholder square with double-eighth music note vector graphic. */
        rgba_fill_round_rect(rgba, w, h, art_x, art_y, art_sz, art_sz, 8.0, {16, 28, 46, 225});
        rgba_stroke_round_rect(rgba, w, h, art_x, art_y, art_sz, art_sz, 8.0, 2.0, {92, 142, 198, 205});
        const double s = (double)art_sz / 176.0;
        const RgbaCol note = {110, 205, 255, 245};
        rgba_fill_round_rect(rgba, w, h, mid_x - 29 * s, art_y + 98 * s, 26 * s, 22 * s, 11 * s, note);
        rgba_fill_round_rect(rgba, w, h, mid_x + 7 * s, art_y + 90 * s, 26 * s, 22 * s, 11 * s, note);
        rgba_fill_rect(rgba, w, h, (int)(mid_x - 8 * s), (int)(art_y + 52 * s),
                       std::max(3, (int)(5 * s)), std::max(10, (int)(56 * s)), note);
        rgba_fill_rect(rgba, w, h, (int)(mid_x + 28 * s), (int)(art_y + 46 * s),
                       std::max(3, (int)(5 * s)), std::max(10, (int)(54 * s)), note);
        rgba_fill_rect(rgba, w, h, (int)(mid_x - 8 * s), (int)(art_y + 46 * s),
                       std::max(10, (int)(41 * s)), std::max(4, (int)(8 * s)), note);
    }

    if (d.title.empty()) {
        const int y1 = art_y + (int)art_sz + 46;
        /* 暂无媒体播放 / 按BC键切换 */
        rgba_text(rgba, w, h, "\xe6\x9a\x82\xe6\x97\xa0\xe5\xaa\x92\xe4\xbd\x93\xe6\x92\xad\xe6\x94\xbe",
                  mid_x, y1, 24, 28, kColSoftBlu, kAlignCenter);
        rgba_text(rgba, w, h, "\xe6\x8c\x89" "BC\xe9\x94\xae\xe5\x88\x87\xe6\x8d\xa2",
                  mid_x, y1 + 34, 17, 19, kColMuted, kAlignCenter);
        return;
    }

    const uint32_t max_tw = w > 40 ? w - 40 : w;
    uint32_t t_cap = 26, t_han = 30;
    while (t_cap > 18 && overlay_run_width_scaled(d.title.c_str(), t_cap, t_han) > max_tw) {
        t_cap -= 2;
        t_han -= 2;
    }
    const std::string t_clipped = overlay_clip_run_scaled(d.title, t_cap, t_han, max_tw);
    const int title_y = art_y + (int)art_sz + 46;
    rgba_text(rgba, w, h, t_clipped, mid_x, title_y, t_cap, t_han, kColWhite, kAlignCenter);

    if (!d.artist.empty()) {
        uint32_t a_cap = 19, a_han = 22;
        while (a_cap > 15 && overlay_run_width_scaled(d.artist.c_str(), a_cap, a_han) > max_tw) {
            a_cap--;
            a_han--;
        }
        const std::string a_clipped = overlay_clip_run_scaled(d.artist, a_cap, a_han, max_tw);
        rgba_text(rgba, w, h, a_clipped, mid_x, title_y + 36, a_cap, a_han, kColSubTxt, kAlignCenter);
    }

    const int bar_w = std::max(120, (int)w - 56);
    const int bar_x0 = mid_x - bar_w / 2;
    const int bar_x1 = bar_x0 + bar_w;
    const int bar_y = std::min((int)h - 24, std::max(title_y + 78, (int)h - 42));
    const int bar_h = 11;

    if (d.dur_s > 0 && d.pos_s >= 0) {
        const int rem = std::max(0, d.dur_s - d.pos_s);
        char rem_buf[40];
        if (!d.playing)
            std::snprintf(rem_buf, sizeof rem_buf, "\xe5\xb7\xb2\xe6\x9a\x82\xe5\x81\x9c  -%d:%02d",
                          rem / 60, rem % 60); /* 已暂停 */
        else
            std::snprintf(rem_buf, sizeof rem_buf, "-%d:%02d", rem / 60, rem % 60);
        const RgbaCol rem_col = d.playing ? RgbaCol{228, 234, 242, 255} : kColAmber;
        rgba_text(rgba, w, h, rem_buf, bar_x1, bar_y - 10, 18, d.playing ? 0 : 20, rem_col, kAlignRight);

        const double frac = std::min(1.0, std::max(0.0, (double)d.pos_s / (double)d.dur_s));
        const int fill_w = std::max(bar_h + 2, (int)(frac * (double)bar_w + 0.5));
        rgba_fill_slant_bar(rgba, w, h, bar_x0, bar_y, bar_w, bar_h, bar_w, {255, 255, 255, 48});
        rgba_fill_slant_bar(rgba, w, h, bar_x0, bar_y, bar_w, bar_h, fill_w,
                            d.playing ? RgbaCol{69, 214, 255, 255} : kColAmber);
    } else {
        /* 直播音频 / 已暂停 */
        const char *live_tag = d.playing ? "\xe7\x9b\xb4\xe6\x92\xad\xe9\x9f\xb3\xe9\xa2\x91"
                                         : "\xe5\xb7\xb2\xe6\x9a\x82\xe5\x81\x9c";
        const RgbaCol live_col = d.playing ? kColCyan : kColAmber;
        rgba_text(rgba, w, h, live_tag, bar_x1, bar_y - 10, 18, 20, live_col, kAlignRight);
    }
}

}  // namespace

const char *bc_page_name(int page)
{
    switch (page) {
    case kBcTrip: return "trip";
    case kBcTpms: return "tpms";
    case kBcMedia: return "media";
    default: return "off";
    }
}

int bc_page_parse(const std::string &name)
{
    if (name == "trip" || name == "1") return kBcTrip;
    if (name == "tpms" || name == "2") return kBcTpms;
    if (name == "media" || name == "3") return kBcMedia;
    return kBcOff;
}

bool BcData::same(const BcData &o) const
{
    if (page != o.page || trip_km_x10 != o.trip_km_x10 || drive_min != o.drive_min ||
        fuel_x10 != o.fuel_x10 || elec_x10 != o.elec_x10 || range_km != o.range_km ||
        ev_range_km != o.ev_range_km || title != o.title || artist != o.artist ||
        playing != o.playing || pos_s != o.pos_s || dur_s != o.dur_s ||
        cover_rev != o.cover_rev)
        return false;
    for (int i = 0; i < 4; i++) {
        if (press_kpa[i] != o.press_kpa[i] || target_kpa[i] != o.target_kpa[i] ||
            temp_c[i] != o.temp_c[i] || warn[i] != o.warn[i])
            return false;
    }
    return true;
}

BcStore &BcStore::instance()
{
    static BcStore s;
    return s;
}

void BcStore::set(const BcData &d)
{
    std::lock_guard<std::mutex> lock(mu_);
    d_ = d;
}

BcData BcStore::get() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return d_;
}

bool bc_read_shared(BcData *out)
{
    if (!out)
        return false;
    struct stat st;
    if (stat(kBcSharedPath, &st) != 0)
        return false;
    FILE *f = fopen(kBcSharedPath, "r");
    if (!f)
        return false;
    BcData d;
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        char *eq = std::strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        const char *key = line;
        char *val = eq + 1;
        size_t len = std::strlen(val);
        while (len && (val[len - 1] == '\n' || val[len - 1] == '\r' || val[len - 1] == ' '))
            val[--len] = 0;
        if (!std::strcmp(key, "page")) d.page = bc_page_parse(val);
        else if (!std::strcmp(key, "trip_km_x10")) d.trip_km_x10 = std::atoi(val);
        else if (!std::strcmp(key, "drive_min")) d.drive_min = std::atoi(val);
        else if (!std::strcmp(key, "fuel_x10")) d.fuel_x10 = std::atoi(val);
        else if (!std::strcmp(key, "elec_x10")) d.elec_x10 = std::atoi(val);
        else if (!std::strcmp(key, "range_km")) d.range_km = std::atoi(val);
        else if (!std::strcmp(key, "ev_range_km")) d.ev_range_km = std::atoi(val);
        else if (!std::strcmp(key, "playing")) d.playing = (std::atoi(val) != 0);
        else if (!std::strcmp(key, "pos_s")) d.pos_s = std::atoi(val);
        else if (!std::strcmp(key, "dur_s")) d.dur_s = std::atoi(val);
        else if (!std::strcmp(key, "cover_rev")) d.cover_rev = std::atoi(val);
        else if (!std::strcmp(key, "title")) d.title.assign(val);
        else if (!std::strcmp(key, "artist")) d.artist.assign(val);
        else if (!std::strncmp(key, "tpms_p", 6) && key[6] >= '0' && key[6] <= '3')
            d.press_kpa[key[6] - '0'] = std::atoi(val);
        else if (!std::strncmp(key, "tpms_target", 11) && key[11] >= '0' && key[11] <= '3')
            d.target_kpa[key[11] - '0'] = std::atoi(val);
        else if (!std::strncmp(key, "tpms_t", 6) && key[6] >= '0' && key[6] <= '3')
            d.temp_c[key[6] - '0'] = std::atoi(val);
        else if (!std::strncmp(key, "tpms_w", 6) && key[6] >= '0' && key[6] <= '3')
            d.warn[key[6] - '0'] = (std::atoi(val) != 0);
    }
    fclose(f);
    *out = d;
    return true;
}

bool bc_spec_valid(const BcOverlaySpec &spec)
{
    SpeedOverlaySpec s;
    s.w = spec.w;
    s.h = spec.h;
    s.blur = spec.blur;
    s.feather = spec.feather;
    s.alpha = spec.alpha;
    s.liquid = spec.liquid;
    s.plate = spec.plate;
    return speed_spec_valid(s);
}

bool bc_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                     const SpeedSourceWindow &win, const BcOverlaySpec &spec,
                     std::vector<uint8_t> *atlas, std::vector<uint8_t> *alpha)
{
    if (!atlas || !bc_spec_valid(spec) || spec.data.page == kBcOff)
        return false;
    const size_t n = (size_t)spec.w * spec.h;
    std::vector<uint8_t> fg(n, 0);
    std::vector<uint8_t> fg_u(n, 128);
    std::vector<uint8_t> fg_v(n, 128);
    switch (spec.data.page) {
    case kBcTrip:
        draw_trip_page(&fg, &fg_u, &fg_v, spec.w, spec.h, spec.data);
        break;
    case kBcTpms:
        draw_tpms_page(&fg, &fg_u, &fg_v, spec.w, spec.h, spec.data);
        break;
    case kBcMedia:
        draw_media_page(&fg, &fg_u, &fg_v, spec.w, spec.h, spec.data);
        break;
    default:
        return false;
    }
    SpeedOverlaySpec shape;
    shape.w = spec.w;
    shape.h = spec.h;
    shape.blur = spec.blur;
    shape.feather = spec.feather;
    shape.alpha = spec.alpha;
    shape.liquid = spec.liquid;
    shape.plate = spec.plate;
    shape.unit = false;
    shape.kmh = -1;
    return overlay_draw_glass_masked(src, src_w, src_h, win, shape, fg, &fg_u, &fg_v, atlas, alpha);
}

bool bc_overlay_draw_rgba(const BcOverlaySpec &spec, std::vector<uint8_t> *rgba)
{
    if (!rgba || !bc_spec_valid(spec) || spec.data.page == kBcOff)
        return false;
    rgba->assign((size_t)spec.w * spec.h * 4, 0);
    /* Match the trip/turn card's feathered liquid-glass plate style in RGBA:
     * smooth feathered rounded edge (spec.feather), deep translucent glass fill
     * (spec.alpha), and subtle top rim sheen while keeping full-color content. */
    const double f_rad = std::max(10.0, (double)spec.feather);
    const double hw = (double)spec.w * 0.5;
    const double hh = (double)spec.h * 0.5;
    const double bx = hw - f_rad;
    const double by = hh - f_rad;
    const double max_a = (double)(spec.alpha ? spec.alpha : 214u);
    for (uint32_t py = 0; py < spec.h; py++) {
        const double dy = std::abs(((double)py + 0.5) - hh) - by;
        const double v_frac = (double)py / (double)spec.h;
        /* Subtle vertical glass gradient: slightly brighter sheen near top */
        const uint8_t gr = (uint8_t)(12.0 + (1.0 - v_frac) * 14.0);
        const uint8_t gg = (uint8_t)(18.0 + (1.0 - v_frac) * 18.0);
        const uint8_t gb = (uint8_t)(30.0 + (1.0 - v_frac) * 24.0);
        for (uint32_t px = 0; px < spec.w; px++) {
            const double dx = std::abs(((double)px + 0.5) - hw) - bx;
            const double qx = std::max(dx, 0.0), qy = std::max(dy, 0.0);
            const double sdf = std::sqrt(qx * qx + qy * qy) + std::min(std::max(dx, dy), 0.0) - f_rad;
            if (sdf >= 0.0)
                continue;
            double t = std::min(1.0, (-sdf) / f_rad);
            t = t * t * (3.0 - 2.0 * t);
            uint8_t *dst = &(*rgba)[((size_t)py * spec.w + px) * 4];
            dst[0] = gr;
            dst[1] = gg;
            dst[2] = gb;
            dst[3] = (uint8_t)(max_a * t + 0.5);
        }
    }
    switch (spec.data.page) {
    case kBcTrip:
        draw_oem_trip_rgba(rgba, spec.w, spec.h, spec.data);
        return true;
    case kBcTpms:
        draw_oem_tpms_rgba(rgba, spec.w, spec.h, spec.data);
        return true;
    case kBcMedia:
        draw_oem_media_rgba(rgba, spec.w, spec.h, spec.data);
        return true;
    default:
        rgba->clear();
        return false;
    }
}

}  // namespace woc
