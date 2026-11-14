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

bool speed_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h, const SpeedSourceWindow &win,
                        const SpeedOverlaySpec &spec, std::vector<uint8_t> *atlas, std::vector<uint8_t> *alpha)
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

    std::vector<uint8_t> digits;
    draw_digits(&digits, spec);
    std::vector<uint8_t> glow((size_t)w * h);
    blur_pass(digits.data(), glow.data(), w, h, 2);
    for (size_t i = 0; i < yp.size(); i++)
        yp[i] = sat((int)yp[i] + (int)glow[i] * 40 / 255);
    for (size_t i = 0; i < yp.size(); i++) {
        const int a = digits[i];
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
