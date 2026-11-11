// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
#include "map_feed.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "log.h"
#include "map_geometry.h"

namespace woc {

const char *const MapFeed::kWaiting = "Waiting for the phone's map";

namespace {

/* How often the test picture takes its next step (the marching block). */
const int64_t kPatternMs = 250;

/* The band's layer is asked for once with the map's; while it stays missing
 * poll() asks this many more times, this far apart (MapFeed::make_band). */
const unsigned kBandTries = 5;
const int64_t kBandRetryMs = 3000;

/* A test picture, YUV 4:2:0 in the atlas layout this client sends: Y w x h,
 * then U and V side by side at w/2 x h/2 (crk/yuv_atlas.h). BT.601 limited
 * range, eight vertical bars, and a white block a quarter of the width wide
 * marching right along the middle third, one step per kPatternMs.
 *
 * It exists to answer one question on a target that stays empty: does the
 * display draw our content at all? A HUD shows black as nothing, so a map
 * that is merely too dark looks exactly like a target nothing reaches. */
void make_pattern(uint32_t w, uint32_t h, unsigned step, std::vector<uint8_t> *atlas)
{
    if (w < 8 || h < 6 || (w & 1) || (h & 1)) {
        atlas->clear();
        return;
    }
    struct Bar {
        uint8_t y, u, v;
    };
    static const Bar kBars[8] = {
        {235, 128, 128},   /* white */
        {210, 16, 146},    /* yellow */
        {170, 166, 16},    /* cyan */
        {145, 54, 34},     /* green */
        {106, 202, 222},   /* magenta */
        {81, 90, 240},     /* red */
        {41, 240, 110},    /* blue */
        {16, 128, 128},    /* black */
    };
    const uint32_t cw = w / 2, ch = h / 2;
    atlas->assign((size_t)w * h + 2 * (size_t)cw * ch, 128);
    uint8_t *yp = atlas->data();
    uint8_t *up = yp + (size_t)w * h;
    uint8_t *vp = up + (size_t)cw * ch;
    /* the block: white, a quarter wide, the middle third tall, marching */
    const uint32_t bw = w / 4, bh = h / 3;
    const uint32_t bx0 = (uint32_t)((uint64_t)step * (w - bw) / 8) % (w - bw + 1);
    const uint32_t by0 = h / 3;
    for (uint32_t x = 0; x < w; x++) {
        const Bar &b = kBars[(size_t)x * 8 / w];
        const bool in_block = x >= bx0 && x < bx0 + bw;
        for (uint32_t y = 0; y < h; y++) {
            const bool block = in_block && y >= by0 && y < by0 + bh;
            yp[(size_t)y * w + x] = block ? 235 : b.y;
        }
    }
    for (uint32_t y = 0; y < ch; y++)
        for (uint32_t x = 0; x < cw; x++) {
            /* chroma column x covers luma columns 2x and 2x+1: the same bar */
            const Bar &b = kBars[(size_t)x * 16 / w];
            up[(size_t)y * cw + x] = b.u;
            vp[(size_t)y * cw + x] = b.v;
        }
}

/* The size of a target in the renderer's hello ("map:1088x480,panel:..."). */
bool target_size(const std::string &targets, const std::string &name, uint32_t *w, uint32_t *h)
{
    std::stringstream ss(targets);
    std::string t;
    while (std::getline(ss, t, ',')) {
        const size_t colon = t.find(':');
        if (colon == std::string::npos || t.compare(0, colon, name) != 0 || colon != name.size())
            continue;
        return std::sscanf(t.c_str() + colon + 1, "%ux%u", w, h) == 2;
    }
    return false;
}

/* The profile's r8 silhouette is bound as u_mask on the video layer itself.
 * The renderer's shared cluster_mask() uses it as the picture's alpha, so the
 * map is transparent outside the outline and the stock KOMBI scene shows
 * through. Painting that area black with an overlay used to leave a visible
 * rectangle the size of the quad, and could never show anything underneath.
 * A grey ramp in the mask is a real feathered edge here. */

/* The mask's bytes, or empty with *why set. */
std::vector<uint8_t> read_mask(const std::string &path, size_t want, std::string *why)
{
    std::vector<uint8_t> out;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) {
        *why = "cannot open " + path;
        return out;
    }
    out.resize(want);
    const size_t got = fread(out.data(), 1, want, f);
    fclose(f);
    if (got != want) {
        *why = path + " is " + std::to_string(got) + " bytes, expected " + std::to_string(want);
        out.clear();
    }
    return out;
}

/* The NV12 atlas is w x (h + h/2): rows 0..h-1 are Y, rows h..h+h/2-1 hold
 * U in their left half and V in their right half, one row per two source
 * rows. Cut source rows y0..y0+bh-1 into a w x (bh + bh/2) atlas by copying
 * whole rows. y0 and bh must be even, and w a multiple of 4, as a video
 * layer's frame requires. */
bool band_cut(const uint8_t *src, uint32_t w, uint32_t h, uint32_t y0, uint32_t bh,
              std::vector<uint8_t> *out)
{
    if (!src || !out || !w || !h || !bh || (w & 3) || (h & 1) || (y0 & 1) || (bh & 1) ||
        (uint64_t)y0 + bh > h)
        return false;
    const size_t yb = (size_t)w * bh, ub = (size_t)w * (bh / 2);
    /* The source is w x (h + h/2): a band that fits the luma rows always
     * fits its half-height chroma rows, since y0 + bh <= h. */
    out->resize(yb + ub);
    memcpy(out->data(), src + (size_t)y0 * w, yb);
    memcpy(out->data() + yb, src + (size_t)(h + y0 / 2) * w, ub);
    return true;
}

/* The band is refreshed at most fps times a second. */
bool band_due(int64_t now_ms, int64_t last_ms, unsigned fps)
{
    return last_ms == 0 || now_ms - last_ms >= (int64_t)(1000 / (fps ? fps : 1));
}

}  // namespace

MapFeed::MapFeed(const FeedConfig &cfg)
    : cfg_(cfg), client_("waze-on-cluster", cfg.socket), placed_x_(cfg.hud_offset_x), placed_y_(cfg.hud_offset_y)
{
    client_.on_ready = [this] {
        connected_ = true;
        /* The layer is made again on this connection (the client replays it
         * whole), so only a refusal on it counts, no status request is
         * outstanding on it, and the band's pictures are gone: it is hidden
         * again and its next repeat sends the client's last strip whole. */
        refused_.clear();
        status_asked_ = false;
        band_last_ms_ = 0;
        band_refused_ = false;
        if (band_layer_) {
            band_lo_.visible = false;
            client_.set(band_layer_, band_lo_);
        } else {
            /* The renderer came back with a band layer never made (given up
             * on, or refused before this connection): poll() asks again. */
            band_try_ms_ = 0;
            band_tries_ = 0;
        }
        log_info("render: connected to the cluster renderer (%s; %s)", client_.backend.c_str(), client_.targets.c_str());
        if (!layer_)
            make_layer();
    };
    client_.on_layer = [this](uint32_t ref, const std::string &state, const std::string &reason) {
        if (ref != layer_)
            return;
        if (state != layer_state_ || reason != layer_reason_)
            log_info("render: map %s%s%s", state.c_str(), reason.empty() ? "" : " - ", reason.c_str());
        layer_state_ = state;
        layer_reason_ = reason;
    };
    client_.on_target = [this](const std::string &t, const std::string &state, const std::string &holder,
                               const std::string &) {
        if (t != cfg_.target)
            return;
        target_state_ = state;
        holder_ = holder;
    };
    client_.on_budget = [this](unsigned cap, unsigned max, const std::string &reason) {
        cap_kb_ = cap;
        max_kb_ = max;
        budget_reason_ = reason;
    };
    client_.on_error = [this](const std::string &op, uint32_t ref, const std::string &reason) {
        /* A band layer given up on was never in the service, so its drop is
         * answered with "no such layer" every reconnect; not news. */
        if (op == "drop" && ref == band_dropped_)
            return;
        log_error("render: %s refused: %s", op.c_str(), reason.c_str());
        if (op != "layer")
            return;
        /* The client hands back a ref as soon as it asks, so a layer the
         * service refuses is only known here. The band's own refusal is not
         * the map's: refused_ is what the app is told about the map layer. */
        if (band_layer_ && ref == band_layer_) {
            band_dropped_ = band_layer_;
            band_layer_ = 0;
            band_want_ = 0;
            band_has_frame_ = false;
            band_refused_ = false;
            client_.drop(band_dropped_);   /* else a reconnect replays it */
            return;
        }
        refused_ = reason;
    };
    client_.on_status = [this](const std::string &text) {
        report_ = text;
        status_asked_ = false;
    };
}

void MapFeed::make_layer()
{
    /* A re-made map gets a re-made overlay: the asset has to go after the
     * layer that samples it, or the service keeps it. */
    if (mask_layer_) {
        client_.drop(mask_layer_);
        mask_layer_ = 0;
    }
    if (mask_asset_) {
        client_.drop(mask_asset_);
        mask_asset_ = 0;
    }
    if (band_layer_) {
        client_.drop(band_layer_);
        band_layer_ = 0;
    }
    /* A band layer's pictures do not survive it: the next one starts with
     * none, and is shown only once it has one. */
    band_last_ms_ = 0;
    band_want_ = 0;
    band_has_frame_ = false;
    band_refused_ = false;
    band_try_ms_ = 0;
    band_tries_ = 0;
    band_ = RoadBand();
    uint32_t tw = 0, th = 0;
    if (!target_size(client_.targets, cfg_.target, &tw, &th)) {
        refused_ = "the cluster renderer has no target " + cfg_.target;
        log_error("render: %s", refused_.c_str());
        return;
    }
    /* The map area: all of the map slot's scene, the centred 1088x480 of a
     * whole-panel one, a fitted centre on the HUD. */
    crk::QuadRect q = quad(tw, th);
    if (cfg_.rect.set() && cfg_.rect.fits(tw, th))
        q = crk::QuadRect{cfg_.rect.x, cfg_.rect.y, cfg_.rect.w, cfg_.rect.h};
    else if (cfg_.rect.set())
        log_warn("render: map_rect %u,%u,%u,%u is outside %s (%ux%u); the map area instead", cfg_.rect.x,
                 cfg_.rect.y, cfg_.rect.w, cfg_.rect.h, cfg_.target.c_str(), tw, th);
    /* The HUD, shown smaller than the decoded frame: the frame is scaled to
     * the size it is shown at (a multiple of 4 wide and high, as the
     * renderer and packed motion need), drawn 1:1 centred where the quad
     * was. On the cluster the KOMBI scales a map_rect itself. */
    cr::VideoOptions vo = cfg_.video;
    const FullViewPlan fv = cfg_.fullview.plan(tw, th, cfg_.video.w, cfg_.video.h);
    /* The profile decides how the frame covers the quad. cover keeps the
     * frame's own aspect and centre-crops the overflow in the renderer's
     * shader; stretch (the default for every other profile) is the old
     * edge-to-edge fit. Neither changes the quad or the silhouette mask. */
    vo.fit = fv.fit;
    /* The profile's silhouette mask, read before the layer is made: it
     * decides whether the parametric clip is sent at all. A mask that cannot
     * be read leaves the tuned parametric shape in place, so a bad path
     * degrades to today's look instead of a hard rectangle. */
    bool masked = false;
    if (cfg_.target != "hud" && fv.enabled && fv.target == "panel" && !fv.shape_mask.empty()) {
        /* The file and its size are the cache's key: a profile that changes
         * either must not be handed the bytes read for the other one, which
         * the renderer would refuse or read past. */
        const std::string key = fv.shape_mask + "@" + std::to_string(fv.shape_mask_w) + "x" +
                                std::to_string(fv.shape_mask_h);
        if (mask_px_.empty() || key != mask_key_) {
            std::string why;
            mask_px_ = read_mask(fv.shape_mask, (size_t)fv.shape_mask_w * (size_t)fv.shape_mask_h, &why);
            mask_key_ = mask_px_.empty() ? std::string() : key;
            if (mask_px_.empty())
                log_warn("render: silhouette mask unusable (%s); the map keeps the parametric shape",
                         why.c_str());
        }
        masked = !mask_px_.empty();
    }
    if (cfg_.target != "hud") {
        /* Panel modes draw inside the cluster's own silhouette: broad top
         * shoulders, tight bottom corners, flat edges (shape_mask.h). A
         * profile without one falls back to a rounded rectangle. */
        if (fv.enabled && fv.target == "panel") {
            /* Always pass the legacy radii: a profile that configures only
             * one of the two silhouette arcs still gets rounded corners on
             * the other pair instead of a hard square edge. */
            unsigned r = fv.corner_radius;
            /* A silhouette mask is the outline: the parametric clip would
             * only cut inside it, so it stands down. */
            if (masked)
                r = 0;
            if (r > q.w / 2)
                r = q.w / 2;
            if (r > q.h / 2)
                r = q.h / 2;
            vo.corner_rx = vo.corner_ry = r;
            if (fv.shape.set() && !masked) {
                vo.shape_trx = fv.shape.top_rx;
                vo.shape_try = fv.shape.top_ry;
                vo.shape_brx = fv.shape.bottom_rx;
                vo.shape_bry = fv.shape.bottom_ry;
                vo.shape_arch = fv.shape.arch;
            }
        }
    }
    scaling_ = false;
    const uint32_t sw = q.w & ~3u, sh = q.h & ~3u;
    if (cfg_.target == "hud" && cfg_.scale_down && (sw < cfg_.video.w || sh < cfg_.video.h) && sw >= 64 && sh >= 32 &&
        sw <= cfg_.video.w && sh <= cfg_.video.h) {
        q.x += (q.w - sw) / 2;
        q.y += (q.h - sh) / 2;
        q.w = sw;
        q.h = sh;
        vo.w = sw;
        vo.h = sh;
        scaling_ = true;
        shape_ = ScaleShape();
        shape_.w = cfg_.video.w;
        shape_.h = cfg_.video.h;
        shape_.dw = sw;
        shape_.dh = sh;
        shape_.level_bits = cfg_.scaled_level_bits;
        shape_.radius = cfg_.hud_round_corners ? (sh / 12 > 6 ? sh / 12 : 6) : 0;
        shape_.black = cfg_.hud_black_background;
    }
    lo_ = cr::LayerOptions();
    lo_.target = cfg_.target;
    lo_.klass = "content";
    lo_.contend = true;   /* the map takes the slot back from the stock map */
    lo_.guide_hold = cfg_.guide_hold;
    lo_.yield = cfg_.target != "hud" || !cfg_.hud_keep_shown;
    lo_.x = (int)q.x;
    lo_.y = (int)q.y;
    lo_.w = q.w;
    lo_.h = q.h;
    lo_.visible = live_ && !frozen_ && picture_ == Picture::Shown;
    show_due_ = false;
    refused_.clear();
    layer_state_ = "stalled";
    layer_reason_.clear();
    target_state_.clear();
    holder_.clear();
    layer_ = client_.video(lo_, vo);
    log_info("render: map layer on %s (%ux%u), quad %ux%u at %u,%u, fit %s%s", cfg_.target.c_str(), tw, th,
             q.w, q.h, q.x, q.y, vo.fit == 1 ? "cover" : "stretch",
             scaling_ ? ", the frame scaled to it on the head unit" : "");
    /* A layer made while the test picture is on is shown from the start:
     * its pictures do not come from the phone. */
    if (layer_ && test_on_) {
        lo_.visible = true;
        client_.set(layer_, lo_);
        show_due_ = false;
    }
    /* The stock silhouette, when the profile ships one. */
    if (layer_ && masked)
        make_mask(q, fv);

    /* The road band: a strip of the phone's frame on the black bezel below
     * the quad. It shares this connection and gets a cut-down atlas, so it
     * costs no second decode and no second full-frame upload. Its
     * guide_hold is 0: it must never take BMW's turn box away again. */
    band_ = RoadBand();
    const RoadBand &b = fv.band;
    if (layer_ && fv.enabled && fv.target == "panel" && b.enabled && b.src_h && b.w && b.h &&
        !(b.src_y & 1) && !(b.src_h & 1) && !(cfg_.video.w & 3) &&
        (uint64_t)b.src_y + b.src_h <= cfg_.video.h && b.x >= 0 && b.y >= 0 &&
        (uint64_t)b.x + b.w <= tw && (uint64_t)b.y + b.h <= th) {
        band_ = b;
        make_band();
    } else if (b.enabled && fv.enabled && fv.target == "panel") {
        log_warn("render: road band left out: rows %u+%u of a %ux%u frame, rect %d,%d %ux%u in %ux%u",
                 b.src_y, b.src_h, cfg_.video.w, cfg_.video.h, b.x, b.y, b.w, b.h, tw, th);
    }
}

/* The band's own layer, asked for with the map's and again on poll() while
 * it is missing: the renderer takes three video layers in all -- the panel
 * map, the same map on the HUD, and this -- so a fourth claimant, or a map
 * layer not yet released, refuses it until a place frees. The answer is
 * asynchronous (on_error), so a refusal leaves band_layer_ at 0 and this
 * can be asked for again. */
void MapFeed::make_band()
{
    if (band_layer_ || !layer_ || !band_.enabled || !band_.src_h || !band_.w || !band_.h)
        return;
    cr::VideoOptions bvo;
    bvo.w = cfg_.video.w;
    bvo.h = band_.src_h;
    bvo.fps = band_.fps;
    bvo.level_bits = cfg_.video.level_bits;
    bvo.dirty_threshold = cfg_.video.dirty_threshold;
    bvo.settle_ms = cfg_.video.settle_ms;
    bvo.pan_blocks = false;   /* no packed fast-motion quad for a strip */
    /* The map's own stall time, not a shorter one: the band carries
     * repeats while the map does, and a band released first on a still
     * map (red lights, traffic) would lose the strip the map keeps. */
    bvo.stall_ms = cfg_.video.stall_ms;
    bvo.fit = 0;              /* the rect is the strip's own shape */
    cr::LayerOptions blo;
    blo.target = cfg_.target;
    blo.klass = "overlay";
    blo.contend = false;
    blo.guide_hold = false;
    blo.yield = 1;
    blo.x = band_.x;
    blo.y = band_.y;
    blo.w = band_.w;
    blo.h = band_.h;
    /* Hidden until its first picture: shown empty it is a black strip
     * that looks like a band that does not work. offer() shows it. */
    blo.visible = false;
    band_lo_ = blo;
    band_want_ = (size_t)bvo.w * (bvo.h + bvo.h / 2);
    band_layer_ = client_.video(blo, bvo);
    log_info("render: road band asked for, source rows %u..%u -> %ux%u at %d,%d on %s, %u fps",
             band_.src_y, band_.src_y + band_.src_h - 1, band_.w, band_.h, band_.x, band_.y,
             cfg_.target.c_str(), band_.fps);
}

void MapFeed::make_mask(const crk::QuadRect &q, const FullViewPlan &fv)
{
    if (mask_px_.empty())
        return;   /* make_layer() reports why */
    cr::AssetOptions ao;
    ao.target = cfg_.target;
    ao.r8 = true;
    ao.w = fv.shape_mask_w;
    ao.h = fv.shape_mask_h;
    ao.bilinear = true;   /* the mask is smaller than the quad: its feathered
        edge is meant to be interpolated, never to show its texels */
    mask_asset_ = client_.asset(ao);
    if (!mask_asset_) {
        log_warn("render: the renderer refused a %ux%u r8 silhouette mask", fv.shape_mask_w, fv.shape_mask_h);
        return;
    }
    if (!client_.pixels(mask_asset_, {}, mask_px_.data(), mask_px_.size())) {
        log_warn("render: the silhouette mask did not fit an upload");
        client_.drop(mask_asset_);
        mask_asset_ = 0;
        return;
    }
    /* The video layer's atlas and packed-block quads both sample u_mask, so
     * the outline survives the renderer's fast-motion path unchanged. */
    client_.bind(layer_, "u_mask", mask_asset_);
    (void)q;
    log_info("render: silhouette mask %s (%ux%u) is the map layer's alpha",
             fv.shape_mask.c_str(), fv.shape_mask_w, fv.shape_mask_h);
}

void MapFeed::sync_mask()
{
    if (!mask_layer_)
        return;
    mask_lo_.x = lo_.x;
    mask_lo_.y = lo_.y;
    mask_lo_.w = lo_.w;
    mask_lo_.h = lo_.h;
    mask_lo_.visible = lo_.visible;
    client_.set(mask_layer_, mask_lo_);
}

void MapFeed::show_band(bool want)
{
    if (!band_layer_)
        return;
    /* No picture yet: the layer would be a black strip on the bezel. */
    const bool visible = want && band_has_frame_;
    if (band_lo_.visible == visible)
        return;
    band_lo_.visible = visible;
    client_.set(band_layer_, band_lo_);
}

/* Where the map goes on a target of tw x th: the kit's fitted rect, or on
 * the HUD with a size set, that width (the picture's shape kept, at most the
 * HUD's height), centred; on the HUD then moved by the offset, held inside
 * the scene. */
crk::QuadRect MapFeed::quad(uint32_t tw, uint32_t th) const
{
    if (cfg_.target != "hud") {
        const FullViewPlan fv = cfg_.fullview.plan(tw, th, cfg_.video.w, cfg_.video.h);
        if (fv.enabled && fv.rect.set())
            return crk::QuadRect{fv.rect.x, fv.rect.y, fv.rect.w, fv.rect.h};
        return crk::map_quad(tw, th, cfg_.video.w, cfg_.video.h);
    }
    if (!cfg_.video.w || !cfg_.video.h)
        return crk::map_quad(tw, th, cfg_.video.w, cfg_.video.h);
    crk::QuadRect q;
    const unsigned pct = cfg_.hud_width_pct;
    if (!pct) {
        q = crk::map_quad(tw, th, cfg_.video.w, cfg_.video.h);
    } else {
        uint64_t w = (uint64_t)tw * (pct > kHudMaxPct ? kHudMaxPct : pct) / 100;
        uint64_t h = (w * cfg_.video.h + cfg_.video.w / 2) / cfg_.video.w;
        if (h > th) {
            h = th;
            w = (h * cfg_.video.w + cfg_.video.h / 2) / cfg_.video.h;
        }
        q = crk::QuadRect{(uint32_t)((tw - w) / 2), (uint32_t)((th - h) / 2), (uint32_t)w, (uint32_t)h};
    }
    const long x = (long)q.x + cfg_.hud_offset_x, y = (long)q.y + cfg_.hud_offset_y;
    const long xmax = (long)tw - (long)q.w, ymax = (long)th - (long)q.h;
    const uint32_t cx = q.x, cy = q.y;
    q.x = (uint32_t)(x < 0 ? 0 : x > xmax ? xmax : x);
    q.y = (uint32_t)(y < 0 ? 0 : y > ymax ? ymax : y);
    placed_x_ = (int)q.x - (int)cx;
    placed_y_ = (int)q.y - (int)cy;
    return q;
}

void MapFeed::set_hud_offset(int dx, int dy)
{
    if (dx == cfg_.hud_offset_x && dy == cfg_.hud_offset_y)
        return;
    cfg_.hud_offset_x = placed_x_ = dx;
    cfg_.hud_offset_y = placed_y_ = dy;
    uint32_t tw, th;
    if (cfg_.target != "hud" || !layer_ || !target_size(client_.targets, "hud", &tw, &th))
        return;
    const crk::QuadRect q = quad(tw, th);
    lo_.x = (int)q.x;
    lo_.y = (int)q.y;
    client_.set(layer_, lo_);
    sync_mask();
    log_info("render: HUD map moved to %u,%u (offset %+d,%+d)", q.x, q.y, placed_x_, placed_y_);
}

void MapFeed::set_hud_keep_shown(bool keep)
{
    cfg_.hud_keep_shown = keep;
    const bool yield = cfg_.target != "hud" || !keep;
    if (layer_ && lo_.yield != yield) {
        lo_.yield = yield;
        client_.set(layer_, lo_);
        log_info("render: HUD map %s", keep ? "kept shown over BMW's pop-ups" : "gives way to BMW's pop-ups");
    }
}

void MapFeed::set_test_pattern(bool on)
{
    if (test_on_ == on)
        return;
    test_on_ = on;
    pattern_ms_ = 0;
    /* A test picture stands in for the whole map, the band included. */
    show_band(!on && live_ && !frozen_ && picture_ == Picture::Shown);
    if (!layer_) {
        log_info("render: %s test picture %s (no layer yet)", cfg_.target.c_str(), on ? "on" : "off");
        return;
    }
    if (on) {
        /* shown whatever the phone sends: the picture is ours, and a HUD
         * that draws nothing has no stream to wait for */
        show_due_ = false;
        if (!lo_.visible) {
            lo_.visible = true;
            client_.set(layer_, lo_);
            sync_mask();
        }
    } else {
        show_due_ = false;
        const bool visible = live_ && !frozen_ && picture_ == Picture::Shown;
        if (lo_.visible != visible) {
            lo_.visible = visible;
            client_.set(layer_, lo_);
            sync_mask();
        }
    }
    log_info("render: %s test picture %s", cfg_.target.c_str(), on ? "on" : "off");
}

void MapFeed::pattern(int64_t now_ms)
{
    if (!test_on_ || !layer_ || !client_.connected())
        return;
    if (pattern_ms_ && now_ms - pattern_ms_ < kPatternMs)
        return;
    pattern_ms_ = now_ms;
    make_pattern(cfg_.video.w, cfg_.video.h, (unsigned)(now_ms / kPatternMs), &pattern_atlas_);
    if (pattern_atlas_.empty())
        return;
    /* offer() takes it as it takes a decoded frame: on a layer that scales
     * (the HUD) it goes through the worker at the size the map is shown. */
    offer(&pattern_atlas_, ++pattern_id_, now_ms);
}

void MapFeed::set_hud_width(unsigned pct)
{
    if (pct == cfg_.hud_width_pct)
        return;
    cfg_.hud_width_pct = pct;
    uint32_t tw, th;
    if (cfg_.target != "hud" || !layer_ || !target_size(client_.targets, "hud", &tw, &th))
        return;
    /* the texture's size changes with it: a new layer at the new size */
    log_info("render: HUD map %u%% wide", pct);
    keep_newest();
    client_.drop(layer_);
    layer_ = 0;
    make_layer();
}

bool MapFeed::set_target(const std::string &name)
{
    const std::string t = name == "sail" ? "map" : name;
    uint32_t w, h;
    if (client_.connected() && !target_size(client_.targets, t, &w, &h))
        return false;
    if (t == cfg_.target && layer_)
        return true;
    if (layer_) {
        keep_newest();
        client_.drop(layer_);
    }
    layer_ = 0;
    cfg_.target = t;
    if (client_.connected())
        make_layer();
    return true;
}

void MapFeed::set_guide_hold(bool hold)
{
    cfg_.guide_hold = hold;
    if (layer_ && lo_.guide_hold != hold) {
        lo_.guide_hold = hold;
        client_.set(layer_, lo_);
        sync_mask();
    }
}

void MapFeed::poll(int64_t now_ms)
{
    client_.poll(now_ms);
    /* The band's layer is one of the renderer's three video layers, so a
     * fourth claimant can leave it refused; the place frees when one of them
     * goes away, so ask again -- a few times, this far apart. A car that
     * never has a place free should say so five times, not every three
     * seconds for the rest of the drive. */
    if (layer_ && !band_layer_ && band_.enabled && band_tries_ < kBandTries && client_.connected() &&
        (band_try_ms_ == 0 || now_ms - band_try_ms_ >= kBandRetryMs)) {
        band_try_ms_ = now_ms;
        band_tries_++;
        make_band();
    }
    send_pending(now_ms);
    if (connected_ && !client_.connected()) {
        connected_ = false;
        log_warn("render: the cluster renderer went away; reconnecting");
    }
    if (client_.connected()) {
        down_since_ms_ = -1;
    } else if (down_since_ms_ < 0) {
        down_since_ms_ = now_ms;
    } else if (!down_long_ && now_ms - down_since_ms_ >= kUnreachableMs) {
        down_long_ = true;
    }
    if (client_.connected() && down_long_) {
        down_long_ = false;
    }
    show_when_sent();
    count_second(now_ms);
}

void MapFeed::count_second(int64_t now_ms)
{
    if (now_ms - second_ms_ < 1000)
        return;
    const int rate = second_ms_ ? (int)((int64_t)frames_ * 1000 / (now_ms - second_ms_)) : 0;
    rate_ = rate;
    frames_ = 0;
    second_ms_ = now_ms;
}

bool MapFeed::sending() const
{
    return layer_ && client_.connected() && (lo_.visible || show_due_);
}

/* Counted as the frames the client would send, whether or not they go. */
void MapFeed::offer(std::vector<uint8_t> *atlas, uint64_t id, int64_t now_ms)
{
    if (layer_ && client_.connected())
        frames_++;
    /* The band copies its rows before the map layer swaps the whole atlas
     * away. The map's own scaling path only runs on the HUD, never here.
     * It goes only while the map is on its way to visible: hidden, its
     * pictures would spend the upload budget the map needs and draw
     * nothing. */
    const size_t whole = (size_t)cfg_.video.w * (cfg_.video.h + cfg_.video.h / 2);
    if (band_layer_ && client_.connected() && !scaling_ && !test_on_ && sending() &&
        atlas->size() == whole && band_due(now_ms, band_last_ms_, band_.fps) &&
        band_cut(atlas->data(), cfg_.video.w, cfg_.video.h, band_.src_y, band_.src_h, &band_atlas_)) {
        if (band_atlas_.size() != band_want_) {
            /* A band of the wrong size is refused by the client every time
             * and would stay invisible with nothing in the log. */
            if (!band_refused_) {
                band_refused_ = true;
                log_warn("render: the road band cuts %zu bytes, its layer takes %zu; not sent",
                         band_atlas_.size(), band_want_);
            }
        } else if (client_.frame(band_layer_, band_atlas_.data(), band_atlas_.size(), id)) {
            band_last_ms_ = now_ms;
            band_has_frame_ = true;
            band_refused_ = false;
            show_band(live_ && !frozen_ && picture_ == Picture::Shown);
        } else if (!band_refused_) {
            band_refused_ = true;
            log_warn("render: the road band's frame was refused");
        }
    }
    if (scaling_ || !sending() || !client_.frame(layer_, atlas, id)) {
        hold(atlas, id);
    } else {
        id_ = id;
        held_new_ = elsewhere_ = in_worker_ = false;
    }
    send_pending(now_ms);
    count_second(now_ms);
}

void MapFeed::repeat(uint64_t id, int64_t now_ms)
{
    id_ = id;
    if (layer_ && client_.connected())
        frames_++;
    /* After a reconnect the layer is new and empty while the client still
     * holds its last picture: a repeat sends that one whole (Client::repeat),
     * which is how the band comes back without waiting for the phone. */
    if (band_layer_ && client_.connected() && band_has_frame_ &&
        band_due(now_ms, band_last_ms_, band_.fps) && client_.repeat(band_layer_, id)) {
        band_last_ms_ = now_ms;
        show_band(live_ && !frozen_ && picture_ == Picture::Shown);
    }
    if (sending())
        send_newest();
    count_second(now_ms);
}

void MapFeed::send_newest()
{
    if (!held_new_)
        client_.repeat(layer_, id_);
    else if (!scaling_ && !elsewhere_)
        held_new_ = !client_.frame(layer_, &held_, id_);
}

void MapFeed::send_pending(int64_t now_ms)
{
    uint64_t sid = 0;
    if (worker_.take(&scaled_, &sid, shape_, in_worker_ ? &held_ : nullptr)) {
        in_worker_ = false;
        if (!scaled_.empty() && layer_)
            client_.frame(layer_, &scaled_, sid);
    }
    if (!scaling_ || !held_new_ || elsewhere_ || in_worker_ || !sending() || now_ms < next_send_ms_ ||
        !worker_.idle())
        return;
    if (worker_.submit(&held_, id_, shape_)) {
        held_new_ = false;
        in_worker_ = true;
        next_send_ms_ = now_ms + (cfg_.video.fps ? 1000 / (int64_t)cfg_.video.fps : 0);
    }
}

void MapFeed::hold(std::vector<uint8_t> *atlas, uint64_t id)
{
    id_ = id;
    held_.swap(*atlas);
    held_new_ = true;
    elsewhere_ = in_worker_ = false;
}

void MapFeed::changed(uint64_t id)
{
    id_ = id;
    held_new_ = elsewhere_ = true;
    in_worker_ = false;
}

bool MapFeed::wants_picture(int64_t now_ms) const
{
    return elsewhere_ && held_new_ && sending() && now_ms >= next_send_ms_ && worker_.idle();
}

bool MapFeed::latest(std::vector<uint8_t> *out) const
{
    if (elsewhere_ || in_worker_)
        return false;
    if (scaling_ ? held_.empty() : !held_new_)
        return layer_ && !scaling_ && client_.latest(layer_, out);
    *out = held_;
    return true;
}

bool MapFeed::disabled() const
{
    auto d = client_.disabled.find(cfg_.target);
    return client_.connected() && d != client_.disabled.end() && d->second;
}

int64_t MapFeed::wake_in_ms(int64_t now_ms) const
{
    /* A test picture steps on the clock; on a connection that is down there
     * is nothing to send, so the retry's own wait decides (a 1 ms wake for a
     * picture that cannot go would spin the loop). */
    if (test_on_ && layer_ && client_.connected())
        return std::max<int64_t>(1, pattern_ms_ ? pattern_ms_ + kPatternMs - now_ms : 0);
    if (!scaling_ || !layer_)
        return -1;
    if (!worker_.idle())
        return kScaleWaitMs;
    return held_new_ && sending() && !disabled() ? std::max<int64_t>(1, next_send_ms_ - now_ms) : -1;
}

void MapFeed::keep_newest()
{
    if (scaling_)
        held_new_ = true;
    else if (!held_new_)
        held_new_ = client_.latest(layer_, &held_);
}

void MapFeed::show_when_sent()
{
    if (!show_due_ || !layer_ || client_.frame_waiting(layer_) || (held_new_ && (scaling_ || elsewhere_)) ||
        in_worker_)
        return;
    show_due_ = false;
    lo_.visible = true;
    client_.set(layer_, lo_);
    sync_mask();
}

void MapFeed::set_stream(bool live, bool frozen, Picture picture)
{
    if (live == live_ && frozen == frozen_ && picture == picture_)
        return;
    const char *line = !live                       ? "is not live"
                       : frozen                    ? "froze"
                       : picture == Picture::None  ? "is live, no frame yet"
                       : picture == Picture::Blank ? "is live, its picture blank"
                                                   : "is live, with a picture";
    if (line != stream_line_)   /* frames after the stream ends change only the verdicts */
        log_info("render: CarPlay's cluster stream %s", line);
    stream_line_ = line;
    live_ = live;
    frozen_ = frozen;
    picture_ = picture;
    /* The test picture is the target's whether or not the phone sends one:
     * the layer stays as set_test_pattern left it, and poll() keeps its
     * pictures coming. The band is part of the map, so it goes with it: it
     * is hidden the moment the map is, and shown again by the next picture
     * (offer, repeat) rather than ahead of the map it belongs to. */
    if (!test_on_ && (!live || frozen || picture != Picture::Shown))
        show_band(false);
    if (test_on_)
        return;
    const bool visible = live && !frozen && picture == Picture::Shown;
    if (!layer_ || (lo_.visible || show_due_) == visible)
        return;
    show_due_ = visible;
    if (visible) {
        if (client_.connected())
            send_newest();
        show_when_sent();
    } else if (lo_.visible) {
        lo_.visible = false;
        client_.set(layer_, lo_);
        sync_mask();
    }
}

void MapFeed::request_report()
{
    if (client_.connected() && !status_asked_) {
        client_.request_status();
        status_asked_ = true;
    }
}

bool StatusLog::due(const FeedStatus &s, int64_t now_ms)
{
    const std::string state = s.state + '\n' + s.target;
    if (logged_ && state == state_) {
        if (s.reason == reason_)
            return false;
        if (s.stream_reason || stream_) {
            if (now_ms - stream_ms_ < kStreamMs)
                return false;
            stream_ms_ = now_ms;
        }
    }
    state_ = state;
    reason_ = s.reason;
    stream_ = s.stream_reason;
    logged_ = true;
    return true;
}

FeedStatus MapFeed::status(const std::string &decode, const std::string &stream) const
{
    FeedStatus s;
    s.target = cfg_.target;
    s.fullview_mode = fullview_mode_name(cfg_.fullview.settings().mode);
    s.fullview_car = cfg_.fullview.profile().car_code;
    s.fullview_compatibility = cfg_.fullview.profile().compatibility;
    const FullViewPlan fv = cfg_.fullview.plan(0, 0, cfg_.video.w, cfg_.video.h);
    s.fullview_retain_cluster_elements = !fv.enabled || fv.retain_cluster_elements;
    s.fullview_experimental = fv.enabled && fv.experimental;
    s.fullview_warning = fv.enabled ? fv.warning : std::string();
    s.fullview_scale_pct = (int)cfg_.fullview.settings().scale_pct;
    s.fullview_offset_x = cfg_.fullview.settings().offset_x;
    s.fullview_offset_y = cfg_.fullview.settings().offset_y;
    s.hud_width_pct = cfg_.hud_width_pct;
    s.hud_offset_x = placed_x_;
    s.hud_keep_shown = cfg_.hud_keep_shown;
    s.hud_offset_y = placed_y_;
    s.upload_cap_kb = cap_kb_;
    s.upload_reason = budget_reason_;
    s.guide_hold = cfg_.guide_hold;
    auto g = client_.guide_disabled.find(cfg_.target);
    s.guide_disabled = client_.connected() && g != client_.guide_disabled.end() && g->second;
    s.disabled = disabled();
    char cap[96] = "";
    if (cap_kb_ && cap_kb_ < max_kb_)
        std::snprintf(cap, sizeof cap, ", upload cap %u KB/s", cap_kb_);
    if (!refused_.empty()) {
        s.state = "error";
        s.reason = refused_;
        s.page = decode;
    } else if (!client_.connected()) {
        s.state = down_long_ ? "error" : "starting";
        s.reason = down_long_ ? "cluster renderer not reachable" : "waiting for the cluster renderer";
        s.page = decode;
    } else if (frozen_ && live_) {
        s.state = "frozen";
        s.reason = "the phone's cluster stream froze";
        s.page = decode;
    } else if (!live_) {
        s.state = "idle";
        s.page = decode;
    } else if (picture_ != Picture::Shown) {
        s.state = "idle";   /* the layer hidden: the stock map shows */
        s.page = decode;
        s.reason = stream;
        s.stream_reason = !stream.empty();
        if (stream.empty() && picture_ == Picture::Blank)
            s.reason = kWaiting;
    } else if (layer_state_ == "shown") {
        s.state = "showing";
        char p[400];
        std::snprintf(p, sizeof p, "Waze map — %d frames/s (%s%s)", rate_, decode.c_str(), cap);
        s.page = p;
        s.reason = stream;
        s.stream_reason = !stream.empty();
    } else if (layer_state_ == "waiting" || layer_state_ == "suspended") {
        s.state = "starting";
        s.page = decode;
        if (layer_state_ == "suspended")
            s.reason = "under an alert on the cluster";
        else if (holder_ == "stock")
            s.reason = "the stock map holds the slot";
        else if (holder_ == "foreign")
            s.reason = "another app holds the slot";
        else
            s.reason = layer_reason_;
    } else if (layer_state_ == "error") {
        s.state = "error";
        s.reason = layer_reason_;
        s.page = decode;
    } else {
        s.state = "idle";   /* stalled: no frames yet, or none for idle_ms */
        s.page = decode;
        s.reason = stream;
        s.stream_reason = !stream.empty();
    }
    return s;
}

}  // namespace woc
