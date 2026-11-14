// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
#include "speed_overlay.h"

#include <sys/stat.h>
#include <ctime>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace woc {
namespace {

const uint32_t kSub = 4;   /* antialias subsamples per axis for the segments */

struct Pt {
    double x, y;
};

bool inside(const Pt *p, size_t n, double x, double y)
{
    bool c = false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        if ((p[i].y > y) != (p[j].y > y) &&
            x < (p[j].x - p[i].x) * (y - p[i].y) / (p[j].y - p[i].y) + p[i].x)
            c = !c;
    }
    return c;
}

void fill_poly(std::vector<uint8_t> *dst, uint32_t w, uint32_t h, const Pt *p, size_t n)
{
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            unsigned hits = 0;
            for (uint32_t sy = 0; sy < kSub; sy++) {
                for (uint32_t sx = 0; sx < kSub; sx++) {
                    const double px = (double)x + ((double)sx + 0.5) / kSub;
                    const double py = (double)y + ((double)sy + 0.5) / kSub;
                    if (inside(p, n, px, py))
                        hits++;
                }
            }
            if (!hits)
                continue;
            const uint8_t a = (uint8_t)(255u * hits / (kSub * kSub));
            uint8_t &d = (*dst)[(size_t)y * w + x];
            if (a > d)
                d = a;
        }
    }
}

void hseg(std::vector<uint8_t> *dst, uint32_t w, uint32_t h, double x0, double y0, double len, double t)
{
    const double b = t / 2;
    const Pt p[6] = {{x0 + b, y0},          {x0 + len - b, y0}, {x0 + len, y0 + b},
                     {x0 + len - b, y0 + t}, {x0 + b, y0 + t},   {x0, y0 + b}};
    fill_poly(dst, w, h, p, 6);
}

void vseg(std::vector<uint8_t> *dst, uint32_t w, uint32_t h, double x0, double y0, double t, double len)
{
    const double b = t / 2;
    const Pt p[6] = {{x0 + b, y0},          {x0 + t, y0 + b}, {x0 + t, y0 + len - b},
                     {x0 + b, y0 + len},     {x0, y0 + len - b}, {x0, y0 + b}};
    fill_poly(dst, w, h, p, 6);
}

/* bits: a=1 b=2 c=4 d=8 e=16 f=32 g=64 */
const uint8_t kSegments[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};

/* 5x5 letters for the unit, bit 4 is the left column. */
const uint8_t kUnit[4][5] = {
    {0x12, 0x14, 0x18, 0x14, 0x12},   /* k */
    {0x00, 0x1a, 0x15, 0x15, 0x15},   /* m */
    {0x01, 0x02, 0x04, 0x08, 0x10},   /* / */
    {0x10, 0x10, 0x16, 0x19, 0x11},   /* h */
};

uint8_t sat(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

void blur_pass(const uint8_t *in, uint8_t *out, uint32_t w, uint32_t h, uint32_t r)
{
    if (!r) {
        std::memcpy(out, in, (size_t)w * h);
        return;
    }
    const int win = (int)(2 * r + 1);
    std::vector<uint8_t> tmp((size_t)w * h);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = in + (size_t)y * w;
        /* the window is x-r .. x+r clamped at the edges: r+1 copies of the
         * first pixel stand in for the negative indices at x = 0 */
        int sum = (int)(r + 1) * row[0];
        for (uint32_t k = 1; k <= r; k++)
            sum += row[std::min<uint32_t>(k, w - 1)];
        for (uint32_t x = 0; x < w; x++) {
            tmp[(size_t)y * w + x] = (uint8_t)(sum / win);
            const int32_t drop = (int32_t)x - (int32_t)r;
            const uint32_t di = drop < 0 ? 0 : std::min<uint32_t>((uint32_t)drop, w - 1);
            const uint32_t ai = std::min<uint32_t>(x + r + 1, w - 1);
            sum += (int)row[ai] - (int)row[di];
        }
    }
    for (uint32_t x = 0; x < w; x++) {
        int sum = (int)(r + 1) * tmp[x];
        for (uint32_t k = 1; k <= r; k++)
            sum += tmp[(size_t)std::min<uint32_t>(k, h - 1) * w + x];
        for (uint32_t y = 0; y < h; y++) {
            out[(size_t)y * w + x] = (uint8_t)(sum / win);
            const int32_t drop = (int32_t)y - (int32_t)r;
            const uint32_t di = drop < 0 ? 0 : std::min<uint32_t>((uint32_t)drop, h - 1);
            const uint32_t ai = std::min<uint32_t>(y + r + 1, h - 1);
            sum += (int)tmp[(size_t)ai * w + x] - (int)tmp[(size_t)di * w + x];
        }
    }
}

uint8_t sample_y(const uint8_t *src, uint32_t sw, uint32_t sh, double x, double y)
{
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > (double)sw - 1) x = (double)sw - 1;
    if (y > (double)sh - 1) y = (double)sh - 1;
    const uint32_t x0 = (uint32_t)x, y0 = (uint32_t)y;
    const uint32_t x1 = std::min<uint32_t>(x0 + 1, sw - 1);
    const uint32_t y1 = std::min<uint32_t>(y0 + 1, sh - 1);
    const double fx = x - x0, fy = y - y0;
    const double a = src[(size_t)y0 * sw + x0] * (1 - fx) + src[(size_t)y0 * sw + x1] * fx;
    const double b = src[(size_t)y1 * sw + x0] * (1 - fx) + src[(size_t)y1 * sw + x1] * fx;
    return (uint8_t)(a * (1 - fy) + b * fy);
}

/* plane 0: U in the row's left half, 1: V in its right half. */
uint8_t sample_chroma(const uint8_t *src, uint32_t sw, uint32_t sh, uint32_t half, double x, double y)
{
    const uint32_t cw = sw / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > (double)cw - 1) x = (double)cw - 1;
    if (y > (double)(sh / 2) - 1) y = (double)(sh / 2) - 1;
    const uint32_t cx = (uint32_t)x, cy = (uint32_t)y;
    const uint8_t *row = src + (size_t)(sh + cy) * sw + (half ? cw : 0);
    return row[std::min<uint32_t>(cx, cw - 1)];
}

void put_glyph(std::vector<uint8_t> *mask, uint32_t w, uint32_t h, const std::vector<uint8_t> &g,
               uint32_t gw, uint32_t gh, uint32_t x0, uint32_t y0)
{
    for (uint32_t y = 0; y < gh; y++) {
        if (y0 + y >= h)
            break;
        for (uint32_t x = 0; x < gw; x++) {
            if (x0 + x >= w)
                break;
            const uint8_t a = g[(size_t)y * gw + x];
            uint8_t &d = (*mask)[(size_t)(y0 + y) * w + x0 + x];
            if (a > d)
                d = a;
        }
    }
}

void put_unit(std::vector<uint8_t> *mask, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t s)
{
    for (uint32_t c = 0; c < 4; c++) {
        for (uint32_t row = 0; row < 5; row++) {
            for (uint32_t col = 0; col < 5; col++) {
                if (!(kUnit[c][row] & (1u << (4 - col))))
                    continue;
                const uint32_t px = x0 + (c * 6 + col) * s;
                const uint32_t py = y0 + row * s;
                for (uint32_t dy = 0; dy < s; dy++)
                    for (uint32_t dx = 0; dx < s; dx++)
                        if (px + dx < w && py + dy < h)
                            (*mask)[(size_t)(py + dy) * w + px + dx] = 255;
            }
        }
    }
}

/* The glyphs depend only on their size, not on the frame or the reading.
 * Rasterising all ten with 4x4 supersampling on every 5 fps tick would cost
 * more than the blur it sits beside, so keep the one set the pod uses. */
const std::vector<uint8_t> *cached_glyphs(uint32_t dw, uint32_t dh, uint32_t t)
{
    static std::vector<uint8_t> cache[10];
    static uint32_t cdw = 0, cdh = 0, ct = 0;
    if (cdw != dw || cdh != dh || ct != t) {
        speed_seven_segment(dw, dh, t, cache);
        cdw = dw;
        cdh = dh;
        ct = t;
    }
    return cache;
}

void draw_digits(std::vector<uint8_t> *mask, const SpeedOverlaySpec &spec)
{
    const uint32_t w = spec.w, h = spec.h;
    mask->assign((size_t)w * h, 0);
    const uint32_t dh = (uint32_t)(h * 0.60);
    const uint32_t dw = (uint32_t)(dh * 0.56);
    const uint32_t t = std::max<uint32_t>(4, dh / 9);
    if (dh < 8 * t || dw < 3 * t)
        return;

    const std::vector<uint8_t> *glyphs = cached_glyphs(dw, dh, t);

    const uint32_t gap = std::max<uint32_t>(3, dw / 6);
    const uint32_t n = std::min<uint32_t>(std::max<uint32_t>(spec.digits, 1u), 3u);
    const uint32_t us = std::max<uint32_t>(2u, h / 44);
    const uint32_t unit_w = spec.unit ? 23 * us : 0;
    const uint32_t total = n * dw + (n - 1) * gap + (spec.unit ? gap * 2 : 0) + unit_w;
    const uint32_t x0 = total < w ? (w - total) / 2 : 0;
    const uint32_t y0 = (h - dh) / 2;

    int value = spec.kmh;
    if (value < 0) {
        /* two dashes: no number is better than a stale or invented one */
        const uint32_t dash_w = dw;
        for (uint32_t i = 0; i < 2; i++)
            hseg(mask, w, h, (double)x0 + i * (dash_w + gap), (double)(y0 + dh / 2 - t / 2),
                 (double)dash_w, (double)t);
        return;
    }
    if (value > 999)
        value = 999;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t place = n - 1 - i;
        const uint32_t digit = (uint32_t)(value / (int)(place ? (place == 2 ? 100 : 10) : 1)) % 10;
        /* no leading zeroes: blank, not 0, to the left of the number */
        if (place && value < (int)(place == 2 ? 100 : 10))
            continue;
        put_glyph(mask, w, h, glyphs[digit], dw, dh, x0 + i * (dw + gap), y0);
    }
    if (spec.unit)
        put_unit(mask, w, h, x0 + n * dw + (n - 1) * gap + gap * 2, y0 + dh - 5 * us - us, us);
}

void make_alpha(const SpeedOverlaySpec &spec, std::vector<uint8_t> *alpha)
{
    const uint32_t w = spec.w, h = spec.h;
    alpha->assign((size_t)w * h, 0);
    /* Liquid glass is poured into a capsule: the corner radius is half the
     * shorter side, and feather only sets how wide the edge ramp is. The
     * smoke glass keeps feather as both the corner radius and the ramp. */
    const uint32_t cap = std::min<uint32_t>(spec.liquid ? std::min(w, h) / 2
                                                        : (spec.feather ? spec.feather : 1),
                                            std::min(w, h) / 2);
    const uint32_t ramp = spec.liquid ? std::min<uint32_t>(spec.feather ? spec.feather : 1, cap) : cap;
    const int32_t cx = (int32_t)w / 2, cy = (int32_t)h / 2;
    const int32_t ex = (int32_t)w / 2 - (int32_t)cap;
    const int32_t ey = (int32_t)h / 2 - (int32_t)cap;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const int32_t qx = std::abs((int32_t)x - cx) - ex;
            const int32_t qy = std::abs((int32_t)y - cy) - ey;
            const double q = std::sqrt((double)std::max(qx, 0) * std::max(qx, 0) +
                                       (double)std::max(qy, 0) * std::max(qy, 0));
            const double d = (double)cap - q - std::min(std::max(qx, qy), 0);
            const double t = std::min(std::max(d, 0.0), (double)ramp) / (double)ramp;
            /* The glass shape is fixed, so this r8 is uploaded once when the
             * layer is made. Bringing the digits up to full alpha here would
             * freeze the last reading into the mask and leave a bright ghost
             * where a digit used to be; the digits read as solid white in the
             * Y plane instead. */
            (*alpha)[(size_t)y * w + x] = (uint8_t)(spec.alpha * t);
        }
    }
}

}  // namespace

SpeedStore &SpeedStore::instance()
{
    static SpeedStore s;
    return s;
}

void SpeedStore::set(int kmh, int64_t now_ms)
{
    std::lock_guard<std::mutex> lock(mu_);
    kmh_ = (kmh < 0 || kmh > 300) ? -1 : kmh;
    at_ms_ = now_ms;
}

int SpeedStore::get(int64_t now_ms) const
{
    std::lock_guard<std::mutex> lock(mu_);
    if (test_ >= 0)
        return test_;
    if (kmh_ < 0 || at_ms_ == 0)
        return -1;
    /* A parked car's speed is 0 and stays 0: when the reading goes stale (the
     * companion app was backgrounded and its poll timer stopped) keep showing
     * 0 rather than flashing dashes -- a stale zero is still a zero. A stale
     * non-zero reading drops to dashes so we never hold a speed the car may
     * have left behind while moving. */
    if (now_ms - at_ms_ > kSpeedStaleMs)
        return kmh_ == 0 ? 0 : -1;
    return kmh_;
}

void SpeedStore::set_test(int kmh)
{
    std::lock_guard<std::mutex> lock(mu_);
    test_ = kmh;
}

int SpeedStore::test() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return test_;
}

bool speed_read_shared(int *kmh)
{
    if (!kmh)
        return false;
    struct stat st;
    if (stat(kSpeedSharedPath, &st) != 0)
        return false;
    /* Read the last written value first: when the reading is stale a parked
     * car's 0 is still a 0, so we keep it instead of flashing dashes. */
    int v = -1;
    FILE *f = fopen(kSpeedSharedPath, "r");
    if (f) {
        if (fscanf(f, "%d", &v) != 1)
            v = -1;
        fclose(f);
    }
    if (v < 0 || v > 300)
        v = -1;
    const int64_t age = (int64_t)(time(nullptr) - st.st_mtime);
    if (age < 0 || age > kSpeedStaleMs / 1000) {
        /* Stale. A confirmed zero (parked) is held as 0; a stale non-zero
         * reading drops to dashes so we never hold a speed the car may have
         * left behind while moving. */
        *kmh = (v == 0) ? 0 : -1;
        return true;
    }
    *kmh = v;
    return true;
}

void speed_seven_segment(uint32_t dw, uint32_t dh, uint32_t thickness, std::vector<uint8_t> glyphs[10])
{
    const double t = (double)std::max<uint32_t>(2u, thickness);
    const double W = (double)dw, H = (double)dh;
    for (uint32_t d = 0; d < 10; d++) {
        std::vector<uint8_t> g((size_t)dw * dh, 0);
        const uint8_t m = kSegments[d];
        if (m & 1)
            hseg(&g, dw, dh, t / 2, 0, W - t, t);
        if (m & 2)
            vseg(&g, dw, dh, W - t, t / 2, t, H / 2 - t);
        if (m & 4)
            vseg(&g, dw, dh, W - t, H / 2, t, H / 2 - t / 2);
        if (m & 8)
            hseg(&g, dw, dh, t / 2, H - t, W - t, t);
        if (m & 16)
            vseg(&g, dw, dh, 0, H / 2, t, H / 2 - t / 2);
        if (m & 32)
            vseg(&g, dw, dh, 0, t / 2, t, H / 2 - t);
        if (m & 64)
            hseg(&g, dw, dh, t / 2, H / 2 - t / 2, W - t, t);
        glyphs[d] = std::move(g);
    }
}

bool speed_spec_valid(const SpeedOverlaySpec &spec)
{
    return spec.w >= 64 && spec.h >= 32 && !(spec.w & 3u) && !(spec.h & 1u) && spec.w <= 1024 &&
           spec.h <= 512 && spec.blur <= 64 && spec.feather <= std::min(spec.w, spec.h) / 2 &&
           spec.digits >= 1 && spec.digits <= 3 && spec.alpha > 0;
}

SpeedSourceWindow speed_cover_window(int32_t quad_x, int32_t quad_y, uint32_t quad_w, uint32_t quad_h,
                                     uint32_t src_w, uint32_t src_h, int32_t rect_x, int32_t rect_y,
                                     uint32_t rect_w, uint32_t rect_h, bool cover)
{
    SpeedSourceWindow r;
    if (!quad_w || !quad_h || !src_w || !src_h || !rect_w || !rect_h || (src_w & 1u) || (src_h & 1u))
        return r;
    const double scale = std::max((double)quad_w / src_w, (double)quad_h / src_h);
    if (scale <= 0)
        return r;
    const double sx = cover ? scale : (double)quad_w / src_w;
    const double sy = cover ? scale : (double)quad_h / src_h;
    const double off_x = cover ? ((double)src_w * scale - quad_w) / 2 : 0;
    const double off_y = cover ? ((double)src_h * scale - quad_h) / 2 : 0;
    double x = ((double)(rect_x - quad_x) + off_x) / sx;
    double y = ((double)(rect_y - quad_y) + off_y) / sy;
    double w = (double)rect_w / sx;
    double hh = (double)rect_h / sy;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { hh += y; y = 0; }
    w = std::min(w, (double)src_w - x);
    hh = std::min(hh, (double)src_h - y);
    if (w < 2 || hh < 2)
        return r;
    r.x = (uint32_t)x & ~1u;
    r.y = (uint32_t)y & ~1u;
    r.w = (uint32_t)w & ~1u;
    r.h = (uint32_t)hh & ~1u;
    if (r.w < 2 || r.h < 2 || r.x + r.w > src_w || r.y + r.h > src_h)
        return SpeedSourceWindow();
    return r;
}

static bool speed_overlay_draw_masked(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                                     const SpeedSourceWindow &win, const SpeedOverlaySpec &spec,
                                     const std::vector<uint8_t> &fg,
                                     std::vector<uint8_t> *atlas, std::vector<uint8_t> *alpha)
{
    if (!atlas || !alpha || !speed_spec_valid(spec))
        return false;
    const uint32_t w = spec.w, h = spec.h;
    const uint32_t cw = w / 2, ch = h / 2;
    const bool have_frame = src && src_w && src_h && !(src_w & 1u) && !(src_h & 1u) && win.w >= 2 &&
                            win.h >= 2 && win.x + win.w <= src_w && win.y + win.h <= src_h;

    std::vector<uint8_t> yp((size_t)w * h, 24);
    std::vector<uint8_t> up((size_t)cw * ch, 128), vp((size_t)cw * ch, 128);
    if (have_frame) {
        const double sx = (double)win.w / w, sy = (double)win.h / h;
        const double lens = spec.liquid ? (double)win.x + (double)win.w / 2.0 : 0.0;
        const double lensy = spec.liquid ? (double)win.y + (double)win.h / 2.0 : 0.0;
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const double fx = (double)win.x + ((double)x + 0.5) * sx - 0.5;
                const double fy = (double)win.y + ((double)y + 0.5) * sy - 0.5;
                double v = sample_y(src, src_w, src_h, fx, fy);
                if (spec.liquid) {
                    /* the lens rim: the map itself zoomed 12%, felt only in
                     * the outer ring and eased in, so the bend hugs the
                     * edge instead of smearing the middle */
                    const double nx = ((double)x + 0.5) / w * 2.0 - 1.0;
                    const double ny = ((double)y + 0.5) / h * 2.0 - 1.0;
                    const double e0 = std::max(std::abs(nx), std::abs(ny));
                    if (e0 > 0.86) {
                        const double e = std::min((e0 - 0.86) / 0.14, 1.0);
                        const double k = e * e * (1.0 - 1.0 / 1.12);
                        v = v * (1.0 - e) +
                            sample_y(src, src_w, src_h, fx + (lens - fx) * k, fy + (lensy - fy) * k) * e;
                    }
                }
                yp[(size_t)y * w + x] = (uint8_t)std::lround(v);
            }
        }
        const double cx = (double)(win.x / 2), cy = (double)(win.y / 2);
        const double csx = (double)(win.w / 2) / cw, csy = (double)(win.h / 2) / ch;
        for (uint32_t y = 0; y < ch; y++)
            for (uint32_t x = 0; x < cw; x++) {
                const double fx = cx + ((double)x + 0.5) * csx;
                const double fy = cy + ((double)y + 0.5) * csy;
                up[(size_t)y * cw + x] = sample_chroma(src, src_w, src_h, 0, fx, fy);
                vp[(size_t)y * cw + x] = sample_chroma(src, src_w, src_h, 1, fx, fy);
            }
        const uint32_t r = std::max<uint32_t>(1, spec.blur / 4);
        std::vector<uint8_t> a((size_t)w * h), b((size_t)w * h);
        blur_pass(yp.data(), a.data(), w, h, r);
        blur_pass(a.data(), b.data(), w, h, r);
        yp.swap(b);
        std::vector<uint8_t> ca((size_t)cw * ch), cb((size_t)cw * ch);
        blur_pass(up.data(), ca.data(), cw, ch, r);
        blur_pass(ca.data(), up.data(), cw, ch, r);
        blur_pass(vp.data(), cb.data(), cw, ch, r);
        blur_pass(cb.data(), vp.data(), cw, ch, r);
    }

    /* glass: a cool white that lets the blurred map through, brighter at the
     * top, with a lit rim. Chroma is pulled towards neutral, not removed. */
    if (spec.liquid) {
        /* liquid glass: a flat bright tint; a specular streak sweeping the
         * top third; an inner shadow pooling at the bottom; a Fresnel rim
         * reading bright above and faint below. The capsule SDF here is the
         * same shape make_alpha pours the alpha into. */
        const uint32_t r = std::min(w, h) / 2;
        const int32_t cx = (int32_t)w / 2, cy = (int32_t)h / 2;
        const int32_t ex = (int32_t)w / 2 - (int32_t)r;
        const int32_t ey = (int32_t)h / 2 - (int32_t)r;
        for (uint32_t y = 0; y < h; y++) {
            const double ny = ((double)y + 0.5) / h * 2.0 - 1.0;
            const double streak = std::pow(std::max(1.0 - std::abs(ny + 0.55) / 0.45, 0.0), 1.6) * 0.30;
            const double pool = std::pow(std::max((ny - 0.35) / 0.65, 0.0), 1.4) * 0.16;
            for (uint32_t x = 0; x < w; x++) {
                const size_t i = (size_t)y * w + x;
                double v = yp[i] * 0.55 + 228.0 * 0.45;
                v += streak * 76.0;
                v -= pool * 46.0;
                const int32_t qx = std::abs((int32_t)x - cx) - ex;
                const int32_t qy = std::abs((int32_t)y - cy) - ey;
                const double q = std::sqrt((double)std::max(qx, 0) * std::max(qx, 0) +
                                           (double)std::max(qy, 0) * std::max(qy, 0));
                const double d = (double)r - q - std::min(std::max(qx, qy), 0);
                if (d < 7.0) {
                    const double rim = (7.0 - std::max(d, 0.0)) / 7.0;
                    const double top = 0.45 + 0.55 * (1.0 - (double)y / (double)(h - 1));
                    v += rim * 56.0 * top;
                }
                yp[i] = sat((int)std::lround(v));
            }
        }
        for (size_t i = 0; i < up.size(); i++) {
            up[i] = sat(128 + ((int)up[i] - 128) / 3 + 2);
            vp[i] = sat(128 + ((int)vp[i] - 128) / 3 - 1);
        }
    } else {
        for (uint32_t y = 0; y < h; y++) {
            const double tint = 0.30 + 0.14 * (1.0 - (double)y / (double)(h - 1));
            for (uint32_t x = 0; x < w; x++) {
                const size_t i = (size_t)y * w + x;
                int v = (int)(yp[i] * (1.0 - tint) + 226.0 * tint);
                if (y < 2)
                    v += (2 - y) * 18;
                yp[i] = sat(v);
            }
        }
        for (size_t i = 0; i < up.size(); i++) {
            up[i] = sat(128 + ((int)up[i] - 128) / 2 + 3);
            vp[i] = sat(128 + ((int)vp[i] - 128) / 2 - 2);
        }
    }

    std::vector<uint8_t> glow((size_t)w * h);
    blur_pass(fg.data(), glow.data(), w, h, 2);
    for (size_t i = 0; i < yp.size(); i++)
        yp[i] = sat((int)yp[i] + (int)glow[i] * 40 / 255);
    for (size_t i = 0; i < yp.size(); i++) {
        const int a = fg[i];
        if (!a)
            continue;
        yp[i] = (uint8_t)(((int)yp[i] * (255 - a) + 245 * a) / 255);
        const size_t ci = (i / w / 2) * cw + (i % w) / 2;
        if (ci < up.size()) {
            up[ci] = (uint8_t)(((int)up[ci] * (255 - a) + 128 * a) / 255);
            vp[ci] = (uint8_t)(((int)vp[ci] * (255 - a) + 128 * a) / 255);
        }
    }

    atlas->assign((size_t)w * h + (size_t)w * ch, 128);
    std::memcpy(atlas->data(), yp.data(), yp.size());
    for (uint32_t y = 0; y < ch; y++) {
        uint8_t *row = atlas->data() + (size_t)(h + y) * w;
        std::memcpy(row, up.data() + (size_t)y * cw, cw);
        std::memcpy(row + cw, vp.data() + (size_t)y * cw, cw);
    }
    make_alpha(spec, alpha);
    return true;
}

/* The speed pod's foreground is its seven-segment number. Everything above
 * -- sampling, blur, tint, specular, Fresnel rim, NV12 packing, glass alpha
 * -- is shared with the guidance card below, so the two cannot drift apart. */
bool speed_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h, const SpeedSourceWindow &win,
                        const SpeedOverlaySpec &spec, std::vector<uint8_t> *atlas,
                        std::vector<uint8_t> *alpha)
{
    if (!speed_spec_valid(spec))
        return false;
    std::vector<uint8_t> fg;
    draw_digits(&fg, spec);
    return speed_overlay_draw_masked(src, src_w, src_h, win, spec, fg, atlas, alpha);
}

/* ---- PMG guidance card ------------------------------------------------- */

/* 5x5 column glyphs: five rows, bit 4 is the leftmost pixel. Only the labels
 * the card needs. Chinese road names never reach here -- no font, no boxes. */
struct LabelGlyph {
    char c;
    uint8_t row[5];
};
const LabelGlyph kLabelFont[] = {
    {'m', {0x00, 0x1a, 0x15, 0x15, 0x15}}, {'k', {0x12, 0x14, 0x18, 0x14, 0x12}},
    {'i', {0x04, 0x00, 0x0c, 0x04, 0x0e}}, {'n', {0x00, 0x16, 0x19, 0x11, 0x11}},
    {'E', {0x1f, 0x10, 0x1e, 0x10, 0x1f}}, {'T', {0x1f, 0x04, 0x04, 0x04, 0x04}},
    {'A', {0x0e, 0x11, 0x1f, 0x11, 0x11}}, {'M', {0x11, 0x1b, 0x15, 0x11, 0x11}},
    {'I', {0x0e, 0x04, 0x04, 0x04, 0x0e}}, {'N', {0x11, 0x19, 0x15, 0x13, 0x11}},
    {'-', {0x00, 0x00, 0x0e, 0x00, 0x00}}, {':', {0x00, 0x04, 0x00, 0x04, 0x00}},
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00}}, {'\0', {0, 0, 0, 0, 0}}
};

static void put_label(std::vector<uint8_t> *mask, uint32_t w, uint32_t h, const char *text,
                      uint32_t x0, uint32_t y0, uint32_t s)
{
    for (const char *p = text; *p; p++) {
        const LabelGlyph *g = nullptr;
        for (unsigned i = 0; kLabelFont[i].c; i++)
            if (kLabelFont[i].c == *p) { g = &kLabelFont[i]; break; }
        if (!g)
            g = &kLabelFont[12];          /* space */
        for (uint32_t row = 0; row < 5; row++)
            for (uint32_t col = 0; col < 5; col++) {
                if (!(g->row[row] & (1u << (4 - col))))
                    continue;
                const uint32_t px = x0 + col * s, py = y0 + row * s;
                for (uint32_t dy = 0; dy < s; dy++)
                    for (uint32_t dx = 0; dx < s; dx++)
                        if (px + dx < w && py + dy < h)
                            (*mask)[(size_t)(py + dy) * w + px + dx] = 255;
            }
        x0 += 6 * s;
    }
}

/* "到达" as two 16x16 bitmaps, rasterised from SimSun. The 5x5 Latin label
 * font above cannot draw Han characters, and the card must not depend on a
 * font file at runtime. */
static const uint16_t kCnArrival[2][16] = {
    {0x0004, 0xFF84, 0x0804, 0x1024, 0x2224, 0x4124, 0xFFA4, 0x08A4,
     0x0824, 0x0824, 0x7F24, 0x0824, 0x0804, 0x0F84, 0xF814, 0x4008},
    {0x0040, 0x2040, 0x1040, 0x1040, 0x07FE, 0x0040, 0xF040, 0x10A0,
     0x1090, 0x1108, 0x1204, 0x1404, 0x1000, 0x2800, 0x47FE, 0x0000}
};

static void put_cn_label(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                         uint32_t x0, uint32_t y0, uint32_t s)
{
    if (s == 0) s = 1;
    for (uint32_t g = 0; g < 2; g++)
        for (uint32_t row = 0; row < 16; row++)
            for (uint32_t col = 0; col < 16; col++) {
                if (!(kCnArrival[g][row] & (1u << (15 - col))))
                    continue;
                const uint32_t px = x0 + (g * 16 + col) * s, py = y0 + row * s;
                for (uint32_t dy = 0; dy < s; dy++)
                    for (uint32_t dx = 0; dx < s; dx++)
                        if (px + dx < w && py + dy < h)
                            (*mask)[(size_t)(py + dy) * w + px + dx] = 255;
            }
}

/* One upward arrow, rotated into the maneuver's direction. Screen y grows
 * downwards, so a positive angle turns clockwise (right). */
static double turn_angle(int turn)
{
    switch (turn) {
    case kTurnSlightRight: return 35.0;
    case kTurnRight: return 90.0;
    case kTurnHardRight: return 135.0;
    case kTurnUturn: return 180.0;
    case kTurnHardLeft: return -135.0;
    case kTurnLeft: return -90.0;
    case kTurnSlightLeft: return -35.0;
    case kTurnKeepRight: return 55.0;
    case kTurnKeepLeft: return -55.0;
    case kTurnRoundabout: return 90.0;
    case kTurnExit: return 60.0;
    case kTurnMerge: return 40.0;
    default: return 0.0;
    }
}

static void put_arrow(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                      double cx, double cy, double r, int turn)
{
    const double base[][2] = {{0.0, -1.0}, {0.62, -0.26}, {0.27, -0.26},
                              {0.27, 0.88}, {-0.27, 0.88}, {-0.27, -0.26}, {-0.62, -0.26}};
    const double a = turn_angle(turn) * 3.141592653589793 / 180.0;
    const double cs = std::cos(a), sn = std::sin(a);
    std::vector<Pt> poly;
    for (unsigned i = 0; i < sizeof(base) / sizeof(base[0]); i++) {
        const double x = base[i][0] * r, y = base[i][1] * r;
        Pt p = {cx + x * cs - y * sn, cy + x * sn + y * cs};
        poly.push_back(p);
    }
    fill_poly(mask, w, h, poly.data(), poly.size());
}

/* A plain ring for the destination: a 16-gon with a reversed inner 16-gon
 * makes an even-odd hole in fill_poly's crossing test. */
static void put_destination(std::vector<uint8_t> *mask, uint32_t w, uint32_t h,
                            double cx, double cy, double r)
{
    std::vector<Pt> poly;
    for (unsigned i = 0; i < 16; i++) {
        const double a = 2.0 * 3.141592653589793 * i / 16.0;
        poly.push_back(Pt{cx + std::cos(a) * r, cy + std::sin(a) * r});
    }
    for (unsigned i = 16; i-- > 0;) {
        const double a = 2.0 * 3.141592653589793 * i / 16.0;
        poly.push_back(Pt{cx + std::cos(a) * r * 0.55, cy + std::sin(a) * r * 0.55});
    }
    fill_poly(mask, w, h, poly.data(), poly.size());
}

bool guidance_spec_valid(const GuidanceOverlaySpec &spec)
{
    return spec.w >= 64 && spec.w <= 1024 && !(spec.w & 3u) &&
           spec.h >= 32 && spec.h <= 512 && !(spec.h & 1u);
}

/* A compact single row: [maneuver arrow] [distance] [unit]. The whole group
 * is centred, so a short reading or an empty arrow slot does not leave the
 * card lopsided. Nothing stacks into a second line. */
static void turn_card_content(const GuidanceOverlaySpec &spec, std::vector<uint8_t> *mask)
{
    const uint32_t w = spec.w, h = spec.h;
    const uint32_t pad = std::max<uint32_t>(8u, h / 8);
    const uint32_t arrow_w = (uint32_t)(h * 0.72);
    const uint32_t dh = (uint32_t)(h * 0.56);
    const uint32_t dw = (uint32_t)(dh * 0.56);
    const uint32_t t = std::max<uint32_t>(3u, dh / 9);
    const uint32_t gap = std::max<uint32_t>(3u, dw / 6);
    const uint32_t ls = std::max<uint32_t>(2u, h / 42);
    const uint32_t digits_w = 3 * dw + 2 * gap;
    const uint32_t unit_w = 3 * 6 * ls;
    const uint32_t group_w = arrow_w + pad + digits_w + gap + unit_w;
    const uint32_t x0 = group_w < w ? (w - group_w) / 2 : 0;
    const uint32_t y0 = (h - dh) / 2;

    /* No maneuver in the feed => leave this slot empty. Drawing a straight
     * arrow would invent a driving instruction. */
    if (spec.data.turn > kTurnNone) {
        const double ar = std::min((double)h * 0.30, (double)arrow_w * 0.44);
        const double cx = (double)(x0 + arrow_w / 2), cy = (double)h / 2;
        if (spec.data.turn == kTurnArrive)
            put_destination(mask, w, h, cx, cy, ar);
        else
            put_arrow(mask, w, h, cx, cy, ar, spec.data.turn);
    }

    const uint32_t base_x = x0 + arrow_w + pad;
    int value = spec.data.distance_m;
    const char *unit = "m";
    bool decimal = false;
    if (value >= 1000) {
        value = (value + 50) / 100;      /* tenths of a km */
        unit = "km";
        decimal = (value >= 10);         /* 83 reads as 8.3 */
    }
    if (value >= 0) {
        const uint32_t n = value >= 100 ? 3u : (value >= 10 ? 2u : 1u);
        const uint32_t dx0 = base_x + (3u - n) * (dw + gap);
        const std::vector<uint8_t> *glyphs = cached_glyphs(dw, dh, t);
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t place = n - 1 - i;
            int p = 1;
            for (uint32_t k = 0; k < place; k++) p *= 10;
            put_glyph(mask, w, h, glyphs[(value / p) % 10], dw, dh, dx0 + i * (dw + gap), y0);
        }
        /* The point lives in the gap before the last digit: 83 -> 8.3. */
        if (decimal) {
            const uint32_t ds = std::min(t, gap + 2u);
            const uint32_t dx = dx0 + (n - 1) * (dw + gap) - ds - 1u;
            const uint32_t dy = y0 + dh - ds;
            for (uint32_t yy = 0; yy < ds; yy++)
                for (uint32_t xx = 0; xx < ds; xx++)
                    if (dx + xx < w && dy + yy < h)
                        (*mask)[(size_t)(dy + yy) * w + dx + xx] = 255;
        }
        put_label(mask, w, h, unit, base_x + digits_w + gap, y0 + dh - 5 * ls, ls);
    } else {
        hseg(mask, w, h, (double)base_x, (double)(y0 + dh / 2 - t / 2), (double)(dw * 2), (double)t);
    }
}

/* A compact single row: [HH:MM] [到达] [NN min]. The Han glyphs share the
 * digits' baseline, so "time + 到达" reads as one line, not a stacked label. */
static void arrival_card_content(const GuidanceOverlaySpec &spec, std::vector<uint8_t> *mask)
{
    const uint32_t w = spec.w, h = spec.h;
    const uint32_t sh = (uint32_t)(h * 0.44);
    const uint32_t sw = (uint32_t)(sh * 0.56);
    const uint32_t st = std::max<uint32_t>(2u, sh / 9);
    const uint32_t sgap = std::max<uint32_t>(2u, sw / 6);
    const uint32_t colon = std::max<uint32_t>(2u, sw / 4);
    const uint32_t clock_w = 4 * sw + 4 * sgap + colon;
    const uint32_t cn_s = std::max<uint32_t>(1u, h / 64);   /* 16x16 glyph scale */
    const uint32_t cn_w = 32 * cn_s, cn_h = 16 * cn_s;
    const uint32_t gap = std::max<uint32_t>(6u, h / 8);
    const uint32_t ls = std::max<uint32_t>(2u, h / 42);
    const uint32_t mins_w = 2 * sw + sgap + 3 * 6 * ls;
    const uint32_t group_w = clock_w + gap + cn_w + gap + mins_w;
    const uint32_t x0 = group_w < w ? (w - group_w) / 2 : 0;
    const uint32_t y0 = (h - sh) / 2;

    if (spec.data.arrival_hh >= 0 && spec.data.arrival_mm >= 0) {
        const std::vector<uint8_t> *g = cached_glyphs(sw, sh, st);
        int hh = spec.data.arrival_hh % 24, mm = spec.data.arrival_mm % 60;
        const int d[4] = {hh / 10, hh % 10, mm / 10, mm % 10};
        uint32_t x = x0;
        for (uint32_t i = 0; i < 4; i++) {
            if (i == 2) {
                hseg(mask, w, h, (double)x, (double)(y0 + sh / 3),
                     (double)std::max(2u, st), (double)std::max(2u, st));
                hseg(mask, w, h, (double)x, (double)(y0 + 2 * sh / 3),
                     (double)std::max(2u, st), (double)std::max(2u, st));
                x += colon + sgap;
            }
            put_glyph(mask, w, h, g[d[i]], sw, sh, x, y0);
            x += sw + sgap;
        }
    } else {
        hseg(mask, w, h, (double)x0, (double)(y0 + sh / 2), (double)(sw * 2), (double)st);
    }

    put_cn_label(mask, w, h, x0 + clock_w + gap, (h - cn_h) / 2, cn_s);

    if (spec.data.eta_min >= 0) {
        const uint32_t mx = x0 + clock_w + gap + cn_w + gap;
        const int m = std::min(99, spec.data.eta_min);
        const std::vector<uint8_t> *g = cached_glyphs(sw, sh, st);
        put_glyph(mask, w, h, g[m / 10], sw, sh, mx, y0);
        put_glyph(mask, w, h, g[m % 10], sw, sh, mx + sw + sgap, y0);
        put_label(mask, w, h, "min", mx + 2 * sw + 2 * sgap, y0 + sh - 5 * ls, ls);
    }
}

void guidance_overlay_content(const GuidanceOverlaySpec &spec, std::vector<uint8_t> *mask)
{
    if (!mask)
        return;
    mask->assign((size_t)spec.w * spec.h, 0);
    if (!guidance_spec_valid(spec) || !spec.data.active())
        return;                       /* an empty glass, not a stale card */
    if (spec.kind == kCardArrival)
        arrival_card_content(spec, mask);
    else
        turn_card_content(spec, mask);
}

bool guidance_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                           const SpeedSourceWindow &win, const GuidanceOverlaySpec &spec,
                           std::vector<uint8_t> *atlas, std::vector<uint8_t> *alpha)
{
    if (!atlas || !alpha || !guidance_spec_valid(spec))
        return false;
    SpeedOverlaySpec shape;
    shape.w = spec.w;
    shape.h = spec.h;
    shape.blur = spec.blur;
    shape.feather = spec.feather;
    shape.alpha = spec.alpha;
    shape.liquid = spec.liquid;
    shape.unit = false;
    shape.kmh = -1;
    std::vector<uint8_t> fg;
    guidance_overlay_content(spec, &fg);
    return speed_overlay_draw_masked(src, src_w, src_h, win, shape, fg, atlas, alpha);
}

GuidanceStore &GuidanceStore::instance()
{
    static GuidanceStore s;
    return s;
}

void GuidanceStore::set(const GuidanceData &d, int64_t now_ms)
{
    std::lock_guard<std::mutex> lock(mu_);
    d_ = d;
    at_ms_ = now_ms;
}

GuidanceData GuidanceStore::get(int64_t now_ms) const
{
    std::lock_guard<std::mutex> lock(mu_);
    GuidanceData d = d_;
    if (test_ > 0) {
        d.turn = test_;
        d.distance_m = 300;
        d.arrival_hh = 18;
        d.arrival_mm = 42;
        d.eta_min = 18;
        return d;
    }
    if (test_ == 0 || !d.active() || at_ms_ == 0 || now_ms - at_ms_ > kGuidanceStaleMs)
        return GuidanceData();
    return d;
}

void GuidanceStore::set_test(int turn)
{
    std::lock_guard<std::mutex> lock(mu_);
    test_ = turn;
}

int GuidanceStore::test() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return test_;
}

bool guidance_read_shared(GuidanceData *out)
{
    if (!out)
        return false;
    struct stat st;
    if (stat(kGuidanceSharedPath, &st) != 0)
        return false;
    GuidanceData d;
    FILE *f = fopen(kGuidanceSharedPath, "r");
    if (!f)
        return false;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        char key[40] = {0}, val[100] = {0};
        if (sscanf(line, "%39[^=]=%99s", key, val) != 2)
            continue;
        if (!strcmp(key, "turn")) d.turn = atoi(val);
        else if (!strcmp(key, "distance_m")) d.distance_m = atoi(val);
        else if (!strcmp(key, "arrival_hh")) d.arrival_hh = atoi(val);
        else if (!strcmp(key, "arrival_mm")) d.arrival_mm = atoi(val);
        else if (!strcmp(key, "eta_min")) d.eta_min = atoi(val);
    }
    fclose(f);
    if (d.turn < 0 || d.turn > kTurnUnknown) d.turn = kTurnUnknown;
    if (d.distance_m < -1) d.distance_m = -1;
    if (d.arrival_hh < 0 || d.arrival_hh > 23 || d.arrival_mm < 0 || d.arrival_mm > 59) {
        d.arrival_hh = d.arrival_mm = -1;
    }
    const int64_t age = (int64_t)(time(nullptr) - st.st_mtime);
    if (age < 0 || age > kGuidanceStaleMs / 1000)
        d = GuidanceData();
    *out = d;
    return true;
}

/* ---- Guidance / ETA pods ------------------------------------------------
 * Same glass, same layer plumbing as the speed pod, but the content is the
 * phone's own pixels rather than rasterised digits. See speed_overlay.h for
 * why there are two source windows and why the card is a picture, not data.
 * These helpers live in this translation unit so they reuse exactly the
 * sampling, blurring and YUV atlas layout the speed pod is signed off on. */
namespace {

/* A bilinear resample of the decoded frame's `win` into w x h Y/U/V planes.
 * The window's even/multiple-of-four rules are NV12's: a chroma sample is
 * one column per two luma columns and one row per two luma rows. */
bool info_sample(const uint8_t *src, uint32_t sw, uint32_t sh, const SpeedSourceWindow &win,
                 uint32_t w, uint32_t h, std::vector<uint8_t> *yp,
                 std::vector<uint8_t> *up, std::vector<uint8_t> *vp)
{
    if (!src || !sw || !sh || (sw & 1u) || (sh & 1u) || !w || !h || (w & 3u) || (h & 1u) ||
        win.w < 2 || win.h < 2 || (win.x & 1u) || (win.y & 1u) ||
        (uint64_t)win.x + win.w > sw || (uint64_t)win.y + win.h > sh)
        return false;
    const uint32_t cw = w / 2, ch = h / 2;
    yp->assign((size_t)w * h, 0);
    up->assign((size_t)cw * ch, 128);
    vp->assign((size_t)cw * ch, 128);
    const double sx = (double)win.w / w, sy = (double)win.h / h;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            (*yp)[(size_t)y * w + x] = sample_y(src, sw, sh,
                (double)win.x + ((double)x + 0.5) * sx - 0.5,
                (double)win.y + ((double)y + 0.5) * sy - 0.5);
    const double cx = (double)(win.x / 2), cy = (double)(win.y / 2);
    const double csx = (double)(win.w / 2) / cw, csy = (double)(win.h / 2) / ch;
    for (uint32_t y = 0; y < ch; y++)
        for (uint32_t x = 0; x < cw; x++) {
            const double fx = cx + ((double)x + 0.5) * csx;
            const double fy = cy + ((double)y + 0.5) * csy;
            (*up)[(size_t)y * cw + x] = sample_chroma(src, sw, sh, 0, fx, fy);
            (*vp)[(size_t)y * cw + x] = sample_chroma(src, sw, sh, 1, fx, fy);
        }
    return true;
}

void info_alpha_shape(uint32_t w, uint32_t h, uint32_t feather, uint8_t opacity,
                      std::vector<uint8_t> *alpha)
{
    alpha->assign((size_t)w * h, 0);
    const uint32_t r = std::min<uint32_t>(feather ? feather : 1, std::min(w, h) / 2);
    const int32_t cx = (int32_t)w / 2, cy = (int32_t)h / 2;
    const int32_t ex = (int32_t)w / 2 - (int32_t)r;
    const int32_t ey = (int32_t)h / 2 - (int32_t)r;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const int32_t qx = std::abs((int32_t)x - cx) - ex;
            const int32_t qy = std::abs((int32_t)y - cy) - ey;
            const double q = std::sqrt((double)std::max(qx, 0) * std::max(qx, 0) +
                                       (double)std::max(qy, 0) * std::max(qy, 0));
            const double d = (double)r - q - std::min(std::max(qx, qy), 0);
            const double t = std::min(std::max(d, 0.0), (double)r) / (double)r;
            (*alpha)[(size_t)y * w + x] = (uint8_t)((unsigned)opacity * t);
        }
}

}  // namespace

bool info_spec_valid(const InfoOverlaySpec &spec)
{
    /* 1792 wide: the phone's full-width ETA bar is 1088 source px, shown at
     * the fullscreen quad's 1.5x (1632 px), plus a possible glass rim. */
    return spec.w >= 64 && spec.h >= 32 && !(spec.w & 3u) && !(spec.h & 1u) && spec.w <= 1792 &&
           spec.h <= 512 && spec.blur <= 64 && spec.feather <= std::min(spec.w, spec.h) / 2 &&
           spec.alpha > 0 && spec.smoke <= 100 && !(spec.inset & 1u) &&
           spec.inset * 2 + 16 < std::min(spec.w, spec.h) && spec.fps >= 1 && spec.fps <= 30;
}

void info_overlay_alpha(const InfoOverlaySpec &spec, std::vector<uint8_t> *alpha)
{
    if (!alpha)
        return;
    if (!info_spec_valid(spec))
        return;
    info_alpha_shape(spec.w, spec.h, spec.feather, spec.alpha, alpha);
}

bool info_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                       const SpeedSourceWindow &under, const SpeedSourceWindow &card,
                       const InfoOverlaySpec &spec, std::vector<uint8_t> *atlas,
                       std::vector<uint8_t> *alpha)
{
    if (!atlas || !info_spec_valid(spec))
        return false;
    const uint32_t w = spec.w, h = spec.h, cw = w / 2, ch = h / 2;
    std::vector<uint8_t> yp((size_t)w * h, 20);
    std::vector<uint8_t> up((size_t)cw * ch, 128), vp((size_t)cw * ch, 128);

    /* Smoke: the map the pod covers, blurred and darkened, with a lit top
     * rim. Unlike the speed pod's cool white glass this one stays dark, so a
     * white-on-dark maneuver card (or a light day-mode one) keeps its own
     * contrast instead of being washed out. */
    std::vector<uint8_t> by, bu, bv;
    if (info_sample(src, src_w, src_h, under, w, h, &by, &bu, &bv)) {
        const uint32_t r = std::max<uint32_t>(1, spec.blur / 4);
        std::vector<uint8_t> tmp((size_t)w * h);
        blur_pass(by.data(), tmp.data(), w, h, r);
        blur_pass(tmp.data(), by.data(), w, h, r);
        std::vector<uint8_t> ctmp((size_t)cw * ch);
        blur_pass(bu.data(), ctmp.data(), cw, ch, r);
        blur_pass(ctmp.data(), bu.data(), cw, ch, r);
        blur_pass(bv.data(), ctmp.data(), cw, ch, r);
        blur_pass(ctmp.data(), bv.data(), cw, ch, r);
        const double keep = (100.0 - (double)spec.smoke) / 100.0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                int v = (int)((double)by[(size_t)y * w + x] * keep + 18.0 * (1.0 - keep));
                if (y < 2)
                    v += (2 - y) * 16;
                yp[(size_t)y * w + x] = sat(v);
            }
        for (size_t i = 0; i < up.size(); i++) {
            up[i] = sat(128 + (int)(((int)bu[i] - 128) * keep));
            vp[i] = sat(128 + (int)(((int)bv[i] - 128) * keep));
        }
    }

    /* The phone's card, lifted out of the frame and laid inside the glass.
     * Inset is even, so the inner rect keeps the NV12 alignment and both
     * planes land on whole chroma samples. */
    const uint32_t iw = w - 2 * spec.inset, ih = h - 2 * spec.inset;
    const uint32_t icw = iw / 2, ich = ih / 2;
    std::vector<uint8_t> cy, cu, cv;
    if (info_sample(src, src_w, src_h, card, iw, ih, &cy, &cu, &cv)) {
        for (uint32_t y = 0; y < ih; y++)
            std::memcpy(yp.data() + (size_t)(spec.inset + y) * w + spec.inset,
                        cy.data() + (size_t)y * iw, iw);
        for (uint32_t y = 0; y < ich; y++) {
            uint8_t *u = up.data() + (size_t)(spec.inset / 2 + y) * cw + spec.inset / 2;
            uint8_t *v = vp.data() + (size_t)(spec.inset / 2 + y) * cw + spec.inset / 2;
            std::memcpy(u, cu.data() + (size_t)y * icw, icw);
            std::memcpy(v, cv.data() + (size_t)y * icw, icw);
        }
        /* A one-pixel lit rim above the card separates it from the smoke. */
        if (spec.inset) {
            const uint32_t ry = spec.inset - 1;
            for (uint32_t x = spec.inset; x < spec.inset + iw; x++) {
                uint8_t &p = yp[(size_t)ry * w + x];
                p = sat((int)p + 22);
            }
        }
    }

    atlas->assign((size_t)w * h + (size_t)w * ch, 128);
    std::memcpy(atlas->data(), yp.data(), yp.size());
    for (uint32_t y = 0; y < ch; y++) {
        uint8_t *row = atlas->data() + (size_t)(h + y) * w;
        std::memcpy(row, up.data() + (size_t)y * cw, cw);
        std::memcpy(row + cw, vp.data() + (size_t)y * cw, cw);
    }
    if (alpha)
        info_overlay_alpha(spec, alpha);
    return true;
}

}  // namespace woc
