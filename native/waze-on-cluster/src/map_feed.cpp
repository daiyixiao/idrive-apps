// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
#include "map_feed.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <utility>

#include <sys/stat.h>
#include <unistd.h>

#include "log.h"
#include "map_geometry.h"

namespace woc {

const char *const MapFeed::kWaiting = "Waiting for the phone's map";
const char *const MapFeed::kHostHidden = "hidden by the app it is shown in";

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
 * rows. Cut source rows y0..y0+bh-1 and columns x0..x0+bw-1 into a
 * bw x (bh + bh/2) atlas. bw 0 means the whole width. y0 and bh must be even,
 * x0 even and bw a multiple of 4, as a video layer's frame requires. */
bool band_cut(const uint8_t *src, uint32_t w, uint32_t h, uint32_t y0, uint32_t bh,
              uint32_t x0, uint32_t bw, std::vector<uint8_t> *out)
{
    if (!bw) {
        x0 = 0;
        bw = w;
    }
    if (!src || !out || !w || !h || !bh || (w & 3) || (h & 1) || (y0 & 1) || (bh & 1) ||
        (x0 & 1) || (bw & 3) || (uint64_t)y0 + bh > h || (uint64_t)x0 + bw > w)
        return false;
    const size_t yb = (size_t)bw * bh, ub = (size_t)bw * (bh / 2);
    const uint32_t cw = bw / 2, cx = x0 / 2;
    out->resize(yb + ub);
    for (uint32_t r = 0; r < bh; r++)
        memcpy(out->data() + (size_t)r * bw, src + (size_t)(y0 + r) * w + x0, bw);
    /* The source is w x (h + h/2): a band that fits the luma rows always
     * fits its half-height chroma rows, since y0 + bh <= h. Each chroma row
     * holds U then V, so the cut takes cw columns from each half. */
    for (uint32_t c = 0; c < bh / 2; c++) {
        const uint8_t *s = src + (size_t)(h + y0 / 2 + c) * w;
        uint8_t *d = out->data() + yb + (size_t)c * bw;
        memcpy(d, s + cx, cw);
        memcpy(d + cw, s + w / 2 + cx, cw);
    }
    return true;
}

/* The band is refreshed at most fps times a second. */
bool band_due(int64_t now_ms, int64_t last_ms, unsigned fps)
{
    return last_ms == 0 || now_ms - last_ms >= (int64_t)(1000 / (fps ? fps : 1));
}

/* A strip's own feathered rectangle: opaque in the middle, ramping to 0 over
 * `feather` px at its rounded edge, so the pod blends into the map and the
 * bezel instead of reading as a punched box. Bound as the band layer's u_mask
 * (video_layer.cpp turns u_mask_on on once a mask is bound). */
void band_edge_mask(std::vector<uint8_t> *px, uint32_t w, uint32_t h, uint32_t feather)
{
    px->assign((size_t)w * h, 0);
    if (!feather)
        return;
    const uint32_t r = std::min(feather, std::min(w, h) / 2);
    const int32_t cx = (int32_t)w / 2, cy = (int32_t)h / 2;
    const int32_t ex = (int32_t)w / 2 - (int32_t)r;
    const int32_t ey = (int32_t)h / 2 - (int32_t)r;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const int32_t qx = std::abs((int32_t)x - cx) - ex;
            const int32_t qy = std::abs((int32_t)y - cy) - ey;
            const double len = std::sqrt((double)std::max(qx, 0) * std::max(qx, 0) +
                                         (double)std::max(qy, 0) * std::max(qy, 0));
            const double d = (double)r - len - std::min(std::max(qx, qy), 0);
            const double t = std::min(std::max(d, 0.0), (double)feather) / feather;
            (*px)[(size_t)y * w + x] = (uint8_t)(255.0 * t);
        }
    }
}

}  // namespace

void mask_speed_window(std::vector<uint8_t> *px, uint32_t w, uint32_t h, const MapRect &win, int32_t skew,
                       uint32_t feather)
{
    if (!win.set() || px->size() != (size_t)w * h)
        return;
    /* A rounded box, not a square hole: on the car a square edge against the
     * map reads as a punched rectangle. The corner radius and the feather are
     * the same `feather` px, so the clear core is the window shrunk by that on
     * every side -- size the window around the digits plus that margin. A
     * wider feather softens the edge and pulls the clear core in tighter. */
    const uint32_t r = std::min(feather, std::min(win.w, win.h) / 2);
    const int32_t cx = (int32_t)win.x + (int32_t)win.w / 2;
    const int32_t cy = (int32_t)win.y + (int32_t)win.h / 2;
    const int32_t ex = (int32_t)win.w / 2 - (int32_t)r;
    const int32_t ey = (int32_t)win.h / 2 - (int32_t)r;
    /* A horizontal shear turns the box into the parallelogram the factory
     * speed backdrop uses: the top edge sits `skew` px right of the bottom
     * edge (negative: left). Shearing the sampled x keeps the corner rounds
     * and the feather intact along the slanted sides. */
    const int32_t span = (int32_t)win.h > 1 ? (int32_t)win.h - 1 : 1;
    const int32_t ax = std::abs(skew);
    const uint32_t x0 = (uint32_t)std::max(0, (int32_t)win.x - ax);
    const uint32_t x1 = std::min(w, win.x + win.w + (uint32_t)ax);
    const uint32_t y0 = win.y;
    const uint32_t y1 = std::min(h, win.y + win.h);
    for (uint32_t y = y0; y < y1; y++) {
        const int32_t shift = (int32_t)((int64_t)skew * ((int32_t)win.y + (int32_t)win.h - 1 - (int32_t)y) / span);
        for (uint32_t x = x0; x < x1; x++) {
            const int32_t sx = (int32_t)x - shift;
            const int32_t qx = std::abs(sx - cx) - ex;
            const int32_t qy = std::abs((int32_t)y - cy) - ey;
            const double len = std::sqrt((double)std::max(qx, 0) * std::max(qx, 0) +
                                         (double)std::max(qy, 0) * std::max(qy, 0));
            const double d = (double)r - len - std::min(std::max(qx, qy), 0);
            /* 0 in the window's interior, back to the mask's own alpha at its
             * edge: the hole blends into the outline instead of cutting it. */
            const uint8_t a = d >= feather ? 0
                              : (uint8_t)(255 - (255.0 * std::max(d, 0.0)) / feather);
            uint8_t &p = (*px)[(size_t)y * w + x];
            if (p > a)
                p = a;
        }
    }
}

MapFeed::MapFeed(const FeedConfig &cfg)
    : cfg_(cfg), target_(cfg.target), client_("waze-on-cluster", cfg.socket), placed_x_(cfg.hud_offset_x),
      placed_y_(cfg.hud_offset_y)
{
    client_.on_ready = [this] {
        connected_ = true;
        /* The layer is made again on this connection (the client replays it
         * whole), so only a refusal on it counts, no status request is
         * outstanding on it, and the band's pictures are gone: it is hidden
         * again and its next repeat sends the client's last strip whole. */
        refused_.clear();
        status_asked_ = false;
        for (unsigned i = 0; i < kMaxRoadBands; i++) {
            BandSlot &bs = bands_[i];
            bs.last_ms = 0;
            bs.refused = false;
            if (bs.layer) {
                bs.lo.visible = false;
                client_.set(bs.layer, bs.lo);
            } else {
                /* The renderer came back with a strip whose layer was never
                 * made (given up on, or refused before this connection):
                 * poll() asks for it again. */
                bs.try_ms = 0;
                bs.tries = 0;
            }
        }
        if (pod_.layer) {
            pod_.rgba_up.clear();
            pod_.last_ms = 0;
            pod_.has_frame = false;
            pod_.lo.visible = false;
            client_.set(pod_.layer, pod_.lo);
        }
        for (unsigned c = 0; c < kGuidanceCards; c++) {
            GuidancePodSlot &gs = guidance_[c];
            if (gs.layer) {
                gs.rgba_up.clear();
                gs.last_ms = 0;
                gs.has_frame = false;
                gs.lo.visible = false;
                client_.set(gs.layer, gs.lo);
            }
        }
        if (bc_.layer) {
            bc_.rgba_up.clear();
            bc_.last_ms = 0;
            bc_.has_frame = false;
            bc_.lo.visible = false;
            client_.set(bc_.layer, bc_.lo);
        }
        log_info("render: connected to the cluster renderer (%s; %s)", client_.backend.c_str(), client_.targets.c_str());
        /* always_packed is the renderer's to give: a cluster-render updated
         * or rolled back under the feed says so in its hello, and the layer
         * is made again for what it says now. */
        if (layer_ && cfg_.always_packed && cfg_.target != "hud" && client_.takes_always_packed() != layer_packed_) {
            keep_newest();
            client_.drop(layer_);
            layer_ = 0;
        }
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
        if (t != drawn_target())
            return;
        target_state_ = state;
        holder_ = holder;
    };
    client_.on_host = [this](const cr::Host &h) {
        if (h.target == cfg_.target)
            set_host(h);
    };
    client_.on_budget = [this](unsigned cap, unsigned max, const std::string &reason) {
        cap_kb_ = cap;
        max_kb_ = max;
        budget_reason_ = reason;
    };
    client_.on_error = [this](const std::string &op, uint32_t ref, const std::string &reason) {
        /* A strip given up on was never in the service, so its drop is
         * answered with "no such layer" every reconnect; not news. */
        for (unsigned i = 0; i < kMaxRoadBands; i++)
            if (op == "drop" && bands_[i].dropped && ref == bands_[i].dropped)
                return;
        if (op == "drop" && pod_.dropped && ref == pod_.dropped)
            return;
        for (unsigned c = 0; c < kGuidanceCards; c++)
            if (op == "drop" && guidance_[c].dropped && ref == guidance_[c].dropped)
                return;
        if (op == "drop" && bc_.dropped && ref == bc_.dropped)
            return;
        for (unsigned i = 0; i < kMaxInfoPods; i++)
            if (op == "drop" && info_[i].dropped && ref == info_[i].dropped)
                return;
        log_error("render: %s refused: %s", op.c_str(), reason.c_str());
        if (op != "layer")
            return;
        /* The client hands back a ref as soon as it asks, so a layer the
         * service refuses is only known here. A band's own refusal is not
         * the map's: refused_ is what the app is told about the map layer. */
        for (unsigned i = 0; i < kMaxRoadBands; i++) {
            BandSlot &bs = bands_[i];
            if (!bs.layer || ref != bs.layer)
                continue;
            bs.dropped = bs.layer;
            client_.drop(bs.layer);   /* else a reconnect replays it */
            bs.layer = 0;
            bs.want = 0;
            bs.has_frame = false;
            bs.refused = false;
            return;
        }
        /* The pod's refusal is not the map's, and must not become the app's
         * error state for the layer underneath it. */
        if (pod_.layer && ref == pod_.layer) {
            pod_.dropped = pod_.layer;
            client_.drop(pod_.layer);
            pod_.layer = 0;
            pod_.want = 0;
            pod_.has_frame = false;
            pod_.refused = false;
            return;
        }
        for (unsigned c = 0; c < kGuidanceCards; c++) {
            GuidancePodSlot &gs = guidance_[c];
            if (gs.layer && ref == gs.layer) {
                gs.dropped = gs.layer;
                client_.drop(gs.layer);
                gs.layer = 0;
                gs.want = 0;
                gs.has_frame = false;
                gs.refused = false;
                return;
            }
        }
        if (bc_.layer && ref == bc_.layer) {
            bc_.dropped = bc_.layer;
            client_.drop(bc_.layer);
            bc_.layer = 0;
            bc_.want = 0;
            bc_.has_frame = false;
            bc_.refused = false;
            return;
        }
        /* A guidance pod's refusal is not the map's either: five video
         * places are shared with the HUD map and the road bands, so one of
         * these is the most likely to lose the race. ask_info_pods() asks
         * again a few times, exactly as a road band does. */
        for (unsigned i = 0; i < kMaxInfoPods; i++) {
            InfoPodSlot &ps = info_[i];
            if (!ps.layer || ref != ps.layer)
                continue;
            ps.dropped = ps.layer;
            client_.drop(ps.layer);
            ps.layer = 0;
            ps.want = 0;
            ps.has_frame = false;
            ps.refused = false;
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
    /* A band layer's pictures do not survive it: each strip starts again with
     * none and is shown only once it has one. */
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        if (bands_[i].layer)
            client_.drop(bands_[i].layer);
        if (bands_[i].mask_asset)
            client_.drop(bands_[i].mask_asset);
        bands_[i].reset();
    }
    /* The pod's glass and its layer belong to the map layer they were made
     * beside: a re-made map gets a re-made pod. */
    if (pod_.layer)
        client_.drop(pod_.layer);
    if (pod_.mask_asset)
        client_.drop(pod_.mask_asset);
    pod_.reset();
    for (unsigned c = 0; c < kGuidanceCards; c++) {
        GuidancePodSlot &gs = guidance_[c];
        if (gs.layer)
            client_.drop(gs.layer);
        if (gs.mask_asset)
            client_.drop(gs.mask_asset);
        gs.reset();
    }
    if (bc_.layer)
        client_.drop(bc_.layer);
    if (bc_.mask_asset)
        client_.drop(bc_.mask_asset);
    bc_.reset();
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        if (info_[i].layer)
            client_.drop(info_[i].layer);
        if (info_[i].mask_asset)
            client_.drop(info_[i].mask_asset);
        info_[i].reset();
    }
    uint32_t tw = 0, th = 0;
    if (!target_size(client_.targets, cfg_.target, &tw, &th)) {
        refused_ = "the cluster renderer has no target " + cfg_.target;
        log_error("render: %s", refused_.c_str());
        return;
    }
    /* The stock slot is drawn on the panel. A map-target layer's scene is
     * 1088x480 and stops at the slot's last row, while the slot's rect is in
     * panel pixels (416,120 1088x600): sent to the map it was cut off at the
     * 1088-wide edge and the picture showed as a square in the corner.
     * probe is only asked which target the plan wants -- it decides from the
     * profile's slot rect and the mode, and the numbers it returns are the
     * profile's, not the probe scene's. */
    const FullViewPlan probe = cfg_.fullview.plan(tw, th, cfg_.video.w, cfg_.video.h);
    const bool slot = cfg_.target == "map" && probe.enabled && probe.slot_mode && probe.target == "panel";
    target_ = slot ? std::string("panel") : cfg_.target;
    if (slot && !target_size(client_.targets, target_, &tw, &th)) {
        refused_ = "the cluster renderer has no target " + target_;
        log_error("render: %s", refused_.c_str());
        return;
    }
    show_due_ = false;
    refused_.clear();
    layer_state_ = "stalled";
    layer_reason_.clear();
    target_state_.clear();
    holder_.clear();
    /* Hidden by its host: no layer anywhere, nothing sent. */
    if (hosted() && !host_.shown)
        return;
    /* The map area: all of the map slot's scene, the centred 1088x480 of a
     * whole-panel one, a fitted centre on the HUD. */
    crk::QuadRect q = quad(tw, th);
    if (!slot && cfg_.rect.set() && cfg_.rect.fits(tw, th))
        q = crk::QuadRect{cfg_.rect.x, cfg_.rect.y, cfg_.rect.w, cfg_.rect.h};
    else if (!slot && cfg_.rect.set())
        log_warn("render: map_rect %u,%u,%u,%u is outside %s (%ux%u); the map area instead", cfg_.rect.x,
                 cfg_.rect.y, cfg_.rect.w, cfg_.rect.h, target_.c_str(), tw, th);
    /* The HUD, shown smaller than the decoded frame: the frame is scaled to
     * the size it is shown at (a multiple of 4 wide and high, as the
     * renderer and packed motion need), drawn 1:1 centred where the quad
     * was. On the cluster the KOMBI scales a map_rect itself. */
    cr::VideoOptions vo = cfg_.video;
    vo.corner_rx = vo.corner_ry = 0;
    vo.shape_arch = 0;
    vo.shape_trx = vo.shape_try = vo.shape_brx = vo.shape_bry = 0;
    vo.shape_fade_top = vo.shape_fade_bottom = vo.shape_feather_top = 0;
    vo.shape_fade_black = false;
    const FullViewPlan fv = cfg_.fullview.plan(tw, th, cfg_.video.w, cfg_.video.h);
    /* The profile decides how the frame covers the quad. cover keeps the
     * frame's own aspect and centre-crops the overflow in the renderer's
     * shader; stretch (the default for every other profile) is the old
     * edge-to-edge fit. Neither changes the quad or the silhouette mask. */
    vo.fit = fv.fit;
    compat_applied_old_ios_ = old_ios_fallback();
    if (compat_applied_old_ios_) {
        vo.fit = 0;   /* stretch: the whole frame, no centre crop */
        log_warn("render: old-iOS fallback (phone ignored our %ux%u size, rendering %ux%u) on target '%s'; "
                 "keeping the whole frame, no crop",
                 cfg_.res_compat ? cfg_.res_compat->declared_w() : 0,
                 cfg_.res_compat ? cfg_.res_compat->declared_h() : 0,
                 cfg_.res_compat ? cfg_.res_compat->sps_w() : 0,
                 cfg_.res_compat ? cfg_.res_compat->sps_h() : 0,
                 target_.c_str());
    }
    /* The profile's silhouette mask, read before the layer is made: it
     * decides whether the parametric clip is sent at all. A mask that cannot
     * be read leaves the tuned parametric shape in place, so a bad path
     * degrades to today's look instead of a hard rectangle. */
    bool masked = false;
    if (cfg_.target != "hud" && fv.enabled && fv.target == "panel" && !fv.shape_mask.empty()) {
        /* The file, its size and the speed window are the cache's key: a
         * profile that changes any of them must not be handed the bytes read
         * for the other one, which the renderer would refuse or read past. */
        std::string key = fv.shape_mask + "@" + std::to_string(fv.shape_mask_w) + "x" +
                          std::to_string(fv.shape_mask_h);
        if (fv.speed_window.set())
            key += "#" + std::to_string(fv.speed_window.x) + "," + std::to_string(fv.speed_window.y) + "," +
                   std::to_string(fv.speed_window.w) + "," + std::to_string(fv.speed_window.h) +
                   "," + std::to_string(fv.speed_window_skew) + "," + std::to_string(fv.speed_window_feather);
        if (mask_px_.empty() || key != mask_key_) {
            std::string why;
            mask_px_ = read_mask(fv.shape_mask, (size_t)fv.shape_mask_w * (size_t)fv.shape_mask_h, &why);
            mask_key_ = mask_px_.empty() ? std::string() : key;
            if (mask_px_.empty())
                log_warn("render: silhouette mask unusable (%s); the map keeps the parametric shape",
                         why.c_str());
            else
                mask_speed_window(&mask_px_, fv.shape_mask_w, fv.shape_mask_h, fv.speed_window, fv.speed_window_skew,
                                  fv.speed_window_feather);
        }
        masked = !mask_px_.empty();
    }
    if (cfg_.target != "hud") {
        /* Panel modes draw inside the cluster's own silhouette: broad top
         * shoulders, tight bottom corners, flat edges (shape_mask.h). A
         * profile without one falls back to a rounded rectangle. */
        if (fv.enabled && fv.target == "panel" && cfg_.target != "hud") {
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
            /* The stock slot filled on the panel (arch 402, shape_mask.h's
             * cluster_slot): the slot whole, its top and side edges
             * dissolved, and the bottom one continuous ramp over the extend
             * rows the layer reaches below the slot. It is the one shape
             * whose numbers live in map_shape rather than shape, because the
             * profile writes them for the small map and plan() only moves
             * the layer's target. u_shape.y is unused since the tongue went
             * away -- it was the tongue's half width, and the tongue is what
             * cut the map in two. */
            if (fv.map_shape.slot() && !masked) {
                vo.shape_arch = 402;
                vo.shape_trx = fv.map_shape.slot_h;
                vo.shape_try = fv.map_shape.tab_half;
                vo.shape_brx = fv.map_shape.slot_feather;
                vo.shape_bry = 0;
                vo.shape_fade_top = vo.shape_fade_bottom = 0;
                vo.shape_fade_black = 0;
                vo.shape_feather_top = 0;
            } else if (fv.shape.set() && !masked) {
                vo.shape_trx = fv.shape.top_rx;
                vo.shape_try = fv.shape.top_ry;
                vo.shape_brx = fv.shape.bottom_rx;
                vo.shape_bry = fv.shape.bottom_ry;
                vo.shape_arch = fv.shape.arch;
                vo.shape_fade_top = fv.shape.fade_top;
                vo.shape_fade_bottom = fv.shape.fade_bottom;
                vo.shape_fade_black = fv.shape.fade_black != 0;
                vo.shape_feather_top = fv.shape.feather_top;
            }
            /* The overspeed rim rings the contour the inner arc fades out on,
             * so only that mode has one, and the numbers sent are a strength
             * and a rate -- the renderer owns the breathing (video_layer.h
             * set_alert). Nothing over the limit, no reading or no limit
             * leaves all three at zero and the shader's cluster_alert() at
             * once returns 0, so the picture goes out untouched. */
            alert_capable_ = !masked && !fv.map_shape.slot() && fv.shape.alert && fv.shape.arch > 399;
            if (alert_capable_) {
                int limit = SpeedStore::instance().limit();
                if (limit <= 0)
                    limit = (int)fv.shape.alert_limit;
                SpeedAlert a;
                if (speed_alert(SpeedStore::instance().get(cld::now_ms()), limit, fv.shape.alert_grace, &a)) {
                    vo.alert_strength = a.strength;
                    vo.alert_band = fv.shape.alert_band;
                    vo.alert_hz_x10 = a.hz_x10;
                    vo.alert_bottom = fv.shape.alert_bottom;
                }
            }
            /* These values go out with client_.video() below; remember them
             * so refresh_alert() does not resend the same numbers. */
            alert_sent_[0] = vo.alert_strength;
            alert_sent_[1] = vo.alert_band;
            alert_sent_[2] = vo.alert_hz_x10;
            alert_sent_[3] = vo.alert_bottom;
        } else if (fv.enabled && fv.target == "map" && fv.map_shape.set()) {
            /* The small map's contour. With a pair of arc radii in the profile
             * it takes the panel's inner arc (arch 400) -- the same
             * construction, scaled to the stock navigation area, so the middle
             * of both long edges runs to the quad's own rows and the sides
             * fall away. Without them it keeps its straight sides, which is
             * the stock shape, and only dissolves the long edges (arch 401,
             * shape_mask.h's "rectangle with soft edges"). */
            vo.corner_rx = vo.corner_ry = 0;
            vo.shape_fade_black = 0;
            vo.shape_feather_top = 0;
            if (fv.map_shape.arc()) {
                vo.shape_arch = 400;
                vo.shape_trx = fv.map_shape.cy;
                vo.shape_try = fv.map_shape.ry_top;
                vo.shape_brx = fv.map_shape.ry_bottom;
                vo.shape_bry = fv.map_shape.feather;
                vo.shape_fade_top = fv.map_shape.fade_top;
                vo.shape_fade_bottom = fv.map_shape.fade_bottom;
            } else {
                vo.shape_arch = 401;
                vo.shape_trx = vo.shape_try = vo.shape_brx = vo.shape_bry = 0;
                vo.shape_fade_top = fv.map_shape.fade_top;
                vo.shape_fade_bottom = fv.map_shape.fade_bottom;
            }
        }
    }
    scaling_ = false;
    const uint32_t sw = q.w & ~3u, sh = q.h & ~3u;
    if (hosted()) {
        /* Hosted: the part of the picture the host's src covers where the
         * map would be (q), where that part lands in the host's rect,
         * scaled on the head unit to at most that size. */
        MapRect crop, place;
        if (!host_crop(MapRect{q.x, q.y, q.w, q.h}, cfg_.video.w, cfg_.video.h,
                       MapRect{(uint32_t)host_.src_x, (uint32_t)host_.src_y, host_.src_w, host_.src_h},
                       MapRect{(uint32_t)host_.x, (uint32_t)host_.y, host_.w, host_.h}, &crop, &place)) {
            refused_ = "the host's part of " + target_ + " misses the map";
            log_error("render: %s", refused_.c_str());
            return;
        }
        const uint32_t dw = (crop.w < place.w ? crop.w : place.w) & ~3u, dh = (crop.h < place.h ? crop.h : place.h) & ~1u;
        if (dw < 64 || dh < 32) {
            refused_ = "the map's part in the host's rect is smaller than 64x32";
            log_error("render: %s", refused_.c_str());
            return;
        }
        q = crk::QuadRect{place.x, place.y, place.w, place.h};
        vo.w = dw;
        vo.h = dh;
        scaling_ = true;
        shape_ = ScaleShape();
        shape_.w = cfg_.video.w;
        shape_.h = cfg_.video.h;
        shape_.dw = dw;
        shape_.dh = dh;
        shape_.crop_x = crop.x;
        shape_.crop_y = crop.y;
        shape_.crop_w = crop.w;
        shape_.crop_h = crop.h;
        shape_.level_bits = cfg_.video.level_bits;
        log_info("render: hosted by a scene on %s: the map's %ux%u at %u,%u, as %ux%u", host_.into.c_str(), crop.w,
                 crop.h, crop.x, crop.y, dw, dh);
    } else if (cfg_.target == "hud" && cfg_.scale_down && (sw < cfg_.video.w || sh < cfg_.video.h) && sw >= 64 &&
               sh >= 32 && sw <= cfg_.video.w && sh <= cfg_.video.h) {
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
    } else if (drawn_target() == "map" && !cfg_.rect.set() && cfg_.video.w > sw && cfg_.video.h > sh &&
               sw >= 64 && sh >= 32) {
        /* Crop ~75% width, bottom-aligned of the 1632x720 frame and scale to
         * 1088x480 (~1.33x zoom) so roads stay crisp while keeping the vehicle
         * arrow above the bottom trip strip. */
        const uint32_t cw = std::min(cfg_.video.w, std::max(sw, (cfg_.video.w * 75u / 100u) & ~3u));
        const uint32_t ch = std::min(cfg_.video.h, std::max(sh, (uint32_t)(((uint64_t)cw * sh) / sw) & ~1u));
        const uint32_t cx = ((cfg_.video.w - cw) / 2u) & ~1u;
        const uint32_t cy = (cfg_.video.h - ch) & ~1u;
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
        shape_.crop_x = cx;
        shape_.crop_y = cy;
        shape_.crop_w = cw;
        shape_.crop_h = ch;
        shape_.level_bits = cfg_.scaled_level_bits;
    }
    /* always_packed: the renderer's hello must say it takes the field, and the
     * frame must be a multiple of 4 both ways -- the packed buffer holds a
     * 4x4 block as 2x1 texels, so a size off that grid would lose its last
     * rows or columns. Anything else, the map goes as pan_blocks decides,
     * with one line per reason (not one per re-made layer). pan_blocks is
     * what the packed path rides on, so the two can never disagree. The HUD
     * map stays exact whatever the setting says: it shares the renderer's
     * thread with the cluster's map. */
    if (cfg_.always_packed && cfg_.target != "hud") {
        const char *why = !client_.takes_always_packed() ? "the cluster renderer does not take it"
                          : vo.w % 4 || vo.h % 4         ? "its size is not a multiple of 4"
                                                         : nullptr;
        if (why && why != unpacked_why_)
            log_warn("render: always_packed: the map's %ux%u not packed, %s: its updates as pan_blocks decides", vo.w,
                     vo.h, why);
        unpacked_why_ = why;
        vo.always_packed = !why;
        vo.pan_blocks = vo.pan_blocks || vo.always_packed;
    } else if (cfg_.always_packed) {
        vo.always_packed = false;   /* the HUD map's updates stay exact */
    }
    const bool hud_cards = cfg_.target == "hud" && cfg_.hud_cards_only;
    lo_ = cr::LayerOptions();
    lo_.target = drawn_target();
    lo_.klass = "content";
    /* the map takes the slot back from the stock map; in a host's scene
     * the scene's owner decides that */
    lo_.contend = !hosted() && !hud_cards;
    lo_.guide_hold = cfg_.guide_hold;
    lo_.yield = hosted() || cfg_.target != "hud" || !cfg_.hud_keep_shown;
    lo_.x = (int)q.x;
    lo_.y = (int)q.y;
    lo_.w = q.w;
    lo_.h = q.h;
    lo_.visible = !hud_cards && (live_ && !frozen_ && picture_ == Picture::Shown);
    layer_ = client_.video(lo_, vo);
    layer_packed_ = vo.always_packed;
    if (hosted())
        target_size(client_.targets, host_.into, &tw, &th);
    log_info("render: map layer on %s (%ux%u), quad %ux%u at %u,%u, fit %s%s%s%s", lo_.target.c_str(), tw, th,
             q.w, q.h, q.x, q.y, vo.fit == 1 ? "cover" : "stretch",
             scaling_ ? ", the frame scaled to it on the head unit" : "",
             compat_applied_old_ios_ ? ", old-iOS compat (whole frame)" : "",
             vo.always_packed ? ", every update packed (always_packed)" : "");
    /* An arc-mode profile (shape_arch == 400, the sentinel in shape_mask.h)
     * sends no r8 silhouette: the four shape_* radii are cy, ry_top,
     * ry_bottom and the feather, in this quad's own pixels. Say so on the
     * car, so a hard rectangle can be told from an arc the renderer refused
     * without pulling the package apart. */
    if (layer_ && cfg_.target != "hud" && fv.enabled && fv.target == "panel" && !masked && fv.shape.arch == 400)
        log_info("render: ID7 inner-arc contour is the map layer's alpha "
                 "(cy %u, ry %u/%u, feather %u, quad %ux%u)",
                 fv.shape.top_rx, fv.shape.top_ry, fv.shape.bottom_rx, fv.shape.bottom_ry, q.w, q.h);
    /* The small map's own arc, said out loud for the same reason: a profile
     * that asked for one and got a rectangle has to be tellable from the car. */
    if (layer_ && fv.enabled && fv.target == "map" && !masked && fv.map_shape.arc())
        log_info("render: small map contour is the inner arc "
                 "(cy %u, ry %u/%u, feather %u, quad %ux%u)",
                 fv.map_shape.cy, fv.map_shape.ry_top, fv.map_shape.ry_bottom, fv.map_shape.feather, q.w, q.h);
    /* The slot on the panel: the layer's own size, the slot's height inside
     * it, and how wide the tongue is that reaches the cluster's bottom. Only
     * the panel's feed takes this shape -- plan() moves the target of every
     * feed in slot mode, so without the check the HUD's own 440x192 picture
     * would be cut with a 480-row slot and a 560 px tongue. */
    if (layer_ && fv.enabled && fv.slot_mode && !masked && cfg_.target != "hud")
        log_info("render: stock slot on the panel (quad %ux%u at %u,%u, slot %u rows, tongue %u wide, feather %u)",
                 q.w, q.h, q.x, q.y, fv.map_shape.slot_h, fv.map_shape.tab_half * 2, fv.map_shape.slot_feather);
    /* A layer made while the test picture is on is shown from the start:
     * its pictures do not come from the phone. */
    if (layer_ && test_on_) {
        lo_.visible = true;
        client_.set(layer_, lo_);
        show_due_ = false;
    } else if (layer_ && !hud_cards && live_ && !frozen_ && picture_ == Picture::Shown &&
               held_new_ && !scaling_ && !elsewhere_) {
        send_newest();
    }
    /* The stock silhouette, when the profile ships one. */
    if (layer_ && masked)
        make_mask(q, fv);

    /* The road bands: strips of the phone's frame on the black bezel beside
     * the quad. They share this connection and get cut-down atlases, so they
     * cost no second decode and no second full-frame upload. Their guide_hold
     * is the map's own: see make_band(). */
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        const RoadBand &b = fv.bands.v[i];
        if (!b.enabled)
            continue;
        /* The rows must be even for the chroma plane, the frame a multiple of
         * four wide for the renderer, and the rect inside this target. */
        const uint32_t bw = b.src_w ? b.src_w : cfg_.video.w;
        const bool fits = b.src_h && b.w && b.h && !(b.src_y & 1) && !(b.src_h & 1) && !(cfg_.video.w & 3) &&
                          !(b.src_x & 1) && !(bw & 3) && (uint64_t)b.src_x + bw <= cfg_.video.w &&
                          (uint64_t)b.src_y + b.src_h <= cfg_.video.h && b.x >= 0 && b.y >= 0 &&
                          (uint64_t)b.x + b.w <= tw && (uint64_t)b.y + b.h <= th;
        if (fits && layer_ && fv.target == "panel") {
            bands_[i].band = b;
            make_band(i);
            continue;
        }
        /* Only a panel profile can show one: elsewhere the frame's rows go
         * to the map itself, and a map layer the renderer refused is no
         * place to hang a strip either. */
        if (fv.target == "panel")
            log_warn("render: road band %u left out: rows %u+%u of a %ux%u frame, rect %d,%d %ux%u in %ux%u",
                     i + 1, b.src_y, b.src_h, cfg_.video.w, cfg_.video.h, b.x, b.y, b.w, b.h, tw, th);
    }
    /* The speed needs the map's quad: its glass blurs the part of the phone's
     * frame the layer under it is showing, which cover scales and crops. */
    if (layer_ && fv.enabled && fv.target == "panel" && fv.speed_pod.enabled)
        make_speed_pod(fv, q, tw, th);
    /* The PMG guidance card is a third, independent overlay: its own alpha
     * puts it above the map's inner-arc falloff without changing the map.
     * The small-map target takes them too, each on its own map_rect -- the
     * full-panel profile's rects are in a different pixel space. */
    if (layer_ && fv.enabled && (fv.target == "panel" || fv.target == "map") &&
        (fv.guidance_pod.enabled || fv.trip_pod.enabled))
        make_guidance_pod(fv, q, tw, th);
    if (layer_ && !scaling_ && cfg_.target != "hud" && fv.enabled && !fv.slot_mode &&
        fv.target == "panel" && fv.bc_pod.enabled)
        make_bc_pod(fv, q, tw, th);
    /* The maneuver card and the arrival time are lifted from the same frame
     * the map is showing. They are independent overlay layers, so the inner
     * arc's alpha ramp cannot fade the card at the top of the picture. Their
     * order is the profile's: 0 maneuver, 1 ETA. */
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        if (!fv.info_pods.v[i].enabled)
            continue;
        if (layer_ && fv.enabled && fv.target == "panel")
            make_info_pod(i, fv, q, tw, th);
        else
            log_warn("render: %s pod left out: it needs a panel map layer", info_pod_key(i));
    }
}

/* One strip's own layer, asked for with the map's and again on poll() while
 * it is missing: the renderer takes five video layers in all -- the panel
 * map, the same map on the HUD, and kMaxRoadBands strips -- so a sixth
 * claimant, or a map layer not yet released, refuses it until a place frees.
 * The answer is asynchronous (on_error), so a refusal leaves the slot's layer
 * at 0 and this can be asked for again. */
void MapFeed::make_band(unsigned i)
{
    BandSlot &bs = bands_[i];
    const RoadBand &band = bs.band;
    if (bs.layer || !layer_ || !band.enabled || !band.src_h || !band.w || !band.h)
        return;
    cr::VideoOptions bvo;
    bvo.w = band.src_w ? band.src_w : cfg_.video.w;
    bvo.h = band.src_h;
    bvo.fps = band.fps;
    bvo.level_bits = cfg_.video.level_bits;
    bvo.dirty_threshold = cfg_.video.dirty_threshold;
    bvo.settle_ms = cfg_.video.settle_ms;
    bvo.pan_blocks = false;   /* no packed fast-motion quad for a strip */
    /* The map's own stall time, not a shorter one: the strip carries repeats
     * while the map does, and a band released first on a still map (red
     * lights, traffic) would lose what the map keeps. */
    bvo.stall_ms = cfg_.video.stall_ms;
    bvo.fit = 0;              /* the rect is the strip's own shape */
    cr::LayerOptions blo;
    blo.target = target_;
    blo.klass = "overlay";
    blo.contend = false;
    /* The map's own setting, not a veto: a layer with guide_hold 0 keeps the
     * hold off for the whole target (stack.cpp), so a strip saying 0 here
     * would release BMW's turn box over the map that asked for it held. */
    blo.guide_hold = cfg_.guide_hold;
    blo.yield = 1;
    blo.x = band.x;
    blo.y = band.y;
    blo.w = band.w;
    blo.h = band.h;
    /* Hidden until its first picture: shown empty it is a black strip
     * that looks like a band that does not work. offer() shows it. */
    blo.visible = false;
    bs.lo = blo;
    bs.want = (size_t)bvo.w * (bvo.h + bvo.h / 2);
    bs.layer = client_.video(blo, bvo);
    if (bs.layer && band.feather) {
        std::vector<uint8_t> edge;
        band_edge_mask(&edge, band.w, band.h, band.feather);
        cr::AssetOptions ao;
        ao.target = target_;
        ao.r8 = true;
        ao.w = band.w;
        ao.h = band.h;
        ao.bilinear = true;
        bs.mask_asset = client_.asset(ao);
        if (bs.mask_asset && client_.pixels(bs.mask_asset, {}, edge.data(), edge.size()))
            client_.bind(bs.layer, "u_mask", bs.mask_asset);
        else {
            /* No edge of its own: the strip keeps its hard rectangle rather
             * than losing its picture over a mask the renderer refused. */
            if (bs.mask_asset)
                client_.drop(bs.mask_asset);
            bs.mask_asset = 0;
            log_warn("render: road band %u keeps a hard edge: its %ux%u feather mask was refused",
                     i + 1, band.w, band.h);
        }
    }
    log_info("render: road band %u asked for, source rows %u..%u cols %u..%u -> %ux%u at %d,%d on %s, %u fps", i + 1,
             band.src_y, band.src_y + band.src_h - 1, band.src_x,
             band.src_x + (band.src_w ? band.src_w : cfg_.video.w) - 1, band.w, band.h, band.x, band.y,
             target_.c_str(), band.fps);
}

void MapFeed::make_mask(const crk::QuadRect &q, const FullViewPlan &fv)
{
    if (mask_px_.empty())
        return;   /* make_layer() reports why */
    cr::AssetOptions ao;
    ao.target = target_;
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
    if (fv.speed_window.set())
        log_info("render: silhouette mask %s (%ux%u) is the map layer's alpha, speed window %u,%u %ux%u",
                 fv.shape_mask.c_str(), fv.shape_mask_w, fv.shape_mask_h, fv.speed_window.x, fv.speed_window.y,
                 fv.speed_window.w, fv.speed_window.h);
    else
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

void MapFeed::show_band(unsigned i, bool want)
{
    BandSlot &bs = bands_[i];
    if (!bs.layer)
        return;
    /* No picture yet: the layer would be a black strip on the bezel. */
    const bool visible = want && bs.has_frame;
    if (bs.lo.visible == visible)
        return;
    bs.lo.visible = visible;
    client_.set(bs.layer, bs.lo);
}

/* One more overlay layer for the self-drawn speed. The frame is 228x116 or
 * thereabouts, so it costs a fraction of the map's upload; its r8 glass is
 * a fixed shape uploaded once, and only the small NV12 picture changes. */
namespace {

/* Write an RGBA card to its layer as the bands that changed, not the whole
 * frame. A 520x520 right-dial page is a megabyte a write, and the display
 * writes what it is given tile by tile: one second of small changes was one
 * second of a half-written picture, which the driver saw as tearing while a
 * card redrew. Bands are 32 rows tall and as wide as the frame -- the rows a
 * text line touches -- and neighbouring changed bands merge into one
 * rectangle. Past 75 % of the frame the whole picture goes in a single write,
 * which costs less than the many small ones.
 * On the first write (no previous copy) or when nothing changed it does the
 * obvious thing; false only when the client refused the pixels. */
bool rgba_write_changed(cr::Client &client, uint32_t layer, const std::vector<uint8_t> &cur,
                        std::vector<uint8_t> *sent, uint32_t w, uint32_t h)
{
    const size_t frame = (size_t)w * h * 4;
    if (!w || !h || cur.size() != frame)
        return false;
    if (sent->size() != frame) {
        if (!client.pixels(layer, {}, cur.data(), cur.size()))
            return false;
        *sent = cur;
        return true;
    }
    const uint32_t band = 32;
    std::vector<std::pair<uint32_t, uint32_t>> bands;
    for (uint32_t y0 = 0; y0 < h; y0 += band) {
        const uint32_t y1 = std::min(h, y0 + band);
        const uint8_t *a = cur.data() + (size_t)y0 * w * 4;
        const uint8_t *b = sent->data() + (size_t)y0 * w * 4;
        if (std::memcmp(a, b, (size_t)(y1 - y0) * w * 4) == 0)
            continue;
        if (!bands.empty() && bands.back().second == y0)
            bands.back().second = y1;
        else
            bands.push_back(std::make_pair(y0, y1));
    }
    if (bands.empty())
        return true;
    size_t bytes = 0;
    for (const auto &b : bands)
        bytes += (size_t)w * (b.second - b.first) * 4;
    if (bytes * 4 > frame * 3) {
        if (!client.pixels(layer, {}, cur.data(), cur.size()))
            return false;
        *sent = cur;
        return true;
    }
    std::vector<cr::FrameRect> rects;
    std::vector<uint8_t> px;
    px.reserve(bytes);
    for (const auto &b : bands) {
        cr::FrameRect r;
        r.x = 0;
        r.y = (uint16_t)b.first;
        r.w = (uint16_t)w;
        r.h = (uint16_t)(b.second - b.first);
        rects.push_back(r);
        const uint8_t *p = cur.data() + (size_t)b.first * w * 4;
        px.insert(px.end(), p, p + (size_t)w * (b.second - b.first) * 4);
    }
    if (!client.pixels(layer, rects, px.data(), px.size()))
        return false;
    *sent = cur;
    return true;
}

/* A card moved by the layout's shift (pod_layout.h), held inside the target:
 * a shift that would take it off the edge stops at the edge, so a typo in a
 * layout file cannot put a card where the renderer drops it. */
MapRect shifted_rect(const MapRect &r, int dx, int dy, uint32_t tw, uint32_t th)
{
    long x = (long)r.x + dx, y = (long)r.y + dy;
    const long max_x = (long)tw - (long)r.w, max_y = (long)th - (long)r.h;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (max_x > 0 && x > max_x)
        x = max_x;
    if (max_y > 0 && y > max_y)
        y = max_y;
    /* The display places a quad on whole pixels: an odd x or y puts a card
     * half a pixel off and its texture samples the wrong texels, which reads
     * as a torn/shifted picture the moment the card moves. Keep every moved
     * card even -- cluster-render's composite path makes the same request. */
    x &= ~1L;
    y &= ~1L;
    return MapRect{(uint32_t)x, (uint32_t)y, r.w, r.h};
}

/* A card's place on the HUD. Its size is the card's own (hud_w x hud_h) and
 * does not follow the map's quad, so the app's HUD width setting slides the
 * picture under a card that keeps its size. The anchor picks one of the four
 * corners that matter there -- the map's top or bottom right inside the
 * picture, or just below its bottom right, outside it -- hud_gap inside or
 * under it, and dx/dy nudge from there; that is how the arrival card rides
 * with the map's own right edge without ever covering its pixels. Held
 * inside the HUD, and never against the map's own size. */
MapRect hud_card_rect(const GuidancePod &pod, uint32_t tw, uint32_t th, const crk::QuadRect &q)
{
    uint32_t w = pod.hud_w, h = pod.hud_h;
    if (w > tw)
        w = tw & ~3u;
    if (h > th)
        h = th & ~1u;
    const long gap = (long)pod.hud_gap;
    long x = 0, y = 0;
    switch (pod.hud_anchor) {
    case 0:  /* the map's top right, inside it */
        x = (long)q.x + (long)q.w - (long)w - gap;
        y = (long)q.y + gap;
        break;
    case 1:  /* the map's bottom right, inside it */
        x = (long)q.x + (long)q.w - (long)w - gap;
        y = (long)q.y + (long)q.h - (long)h - gap;
        break;
    case 2:  /* the HUD's own top right */
        x = (long)tw - (long)w - gap;
        y = gap;
        break;
    default:  /* just below the map, right-aligned with its right edge:
                 outside the picture, but in the band the map's own layer
                 already composites over. The HUD frame's own bottom right
                 (where this anchor used to land) is where BMW draws its own
                 speed readout, and an overlay yields to it -- the car took
                 the card in 2.0.57 and never showed it. */
        x = (long)q.x + (long)q.w - (long)w;
        y = (long)q.y + (long)q.h + gap;
        break;
    }
    x += pod.hud_dx;
    y += pod.hud_dy;
    const long max_x = (long)tw - (long)w, max_y = (long)th - (long)h;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (max_x > 0 && x > max_x)
        x = max_x;
    if (max_y > 0 && y > max_y)
        y = max_y;
    x &= ~1L;
    y &= ~1L;
    return MapRect{(uint32_t)x, (uint32_t)y, w, h};
}

}  // namespace

void MapFeed::make_speed_pod(const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th)
{
    SpeedPodSlot &ps = pod_;
    const SpeedPod &pod = fv.speed_pod;
    if (!layer_ || !pod.enabled || cfg_.target == "hud")
        return;
    /* The small map is a 1088x480 space of its own: a panel rect would land
     * somewhere else entirely, so a pod without a map_rect stays off it. */
    const bool small_map = cfg_.target == "map" || fv.slot_mode;
    MapRect rect = pod.rect;
    if (small_map) {
        rect = pod.map_rect;
        if (!rect.set())
            return;
        if (fv.slot_mode) {
            rect.x += fv.rect.x;
            rect.y += fv.rect.y;
        }
    }
    ps.base = rect;
    ps.q = q;
    ps.cover = (fv.fit == 1);
    ps.tw = tw;
    ps.th = th;
    small_map_ = small_map;
    const PodShift &sh = active_shift();
    rect = shifted_rect(rect, sh.speed_dx, sh.speed_dy, tw, th);
    ps.pod = pod;
    ps.pod.rect = rect;
    if (!rect.fits(tw, th)) {
        log_warn("render: speed pod rect %u,%u %ux%u is outside %s (%ux%u); left out", rect.x, rect.y,
                 rect.w, rect.h, target_.c_str(), tw, th);
        return;
    }
    SpeedOverlaySpec spec;
    spec.w = rect.w;
    spec.h = rect.h;
    spec.blur = pod.blur;
    spec.feather = pod.feather;
    spec.alpha = (uint8_t)pod.alpha;
    spec.digits = pod.digits;
    spec.font_pct = pod.font_pct;
    spec.unit = pod.unit;
    spec.liquid = pod.liquid;
    spec.plate = pod.plate;
    spec.kmh = -1;
    if (!speed_spec_valid(spec)) {
        log_warn("render: speed pod %ux%u is not a usable video frame; left out", spec.w, spec.h);
        return;
    }
    ps.window = speed_cover_window((int32_t)q.x, (int32_t)q.y, q.w, q.h, cfg_.video.w, cfg_.video.h,
                                   (int32_t)rect.x, (int32_t)rect.y, rect.w, rect.h,
                                   fv.fit == 1);
    cr::LayerOptions plo;
    plo.target = target_;
    plo.klass = "overlay";
    plo.contend = false;
    plo.guide_hold = cfg_.guide_hold;
    plo.yield = 1;
    plo.x = (int)rect.x;
    plo.y = (int)rect.y;
    plo.w = rect.w;
    plo.h = rect.h;
    plo.visible = false;
    ps.lo = plo;
    if (!pod.plate) {
        cr::ImageOptions pio;
        pio.w = rect.w;
        pio.h = rect.h;
        pio.fps = pod.fps;
        pio.bilinear = true;
        ps.is_image = true;
        ps.want = (size_t)rect.w * rect.h * 4;
        ps.layer = client_.image(plo, pio);
        if (!ps.layer)
            return;
        ps.rgba_up.assign(ps.want, 0);
        client_.pixels(ps.layer, {}, ps.rgba_up.data(), ps.rgba_up.size());
        log_info("render: speed pod %ux%u at %u,%u on %s (RGBA image, %u fps)", rect.w, rect.h, rect.x,
                 rect.y, target_.c_str(), pod.fps);
        return;
    }
    cr::VideoOptions pvo;
    pvo.w = rect.w;
    pvo.h = rect.h;
    pvo.fps = pod.fps;
    pvo.level_bits = cfg_.video.level_bits;
    pvo.dirty_threshold = cfg_.video.dirty_threshold;
    pvo.settle_ms = cfg_.video.settle_ms;
    pvo.pan_blocks = false;
    pvo.stall_ms = cfg_.video.stall_ms;
    pvo.fit = 0;
    ps.is_image = false;
    ps.want = (size_t)rect.w * (rect.h + rect.h / 2);
    ps.layer = client_.video(plo, pvo);
    if (!ps.layer)
        return;

    /* The glass never changes shape, so its alpha goes up once. Digits are
     * in the Y plane instead: an alpha that followed them would leave the
     * last reading's silhouette behind when the number changed. */
    if (speed_overlay_draw(nullptr, 0, 0, ps.window, spec, &ps.atlas, &ps.alpha)) {
        cr::AssetOptions ao;
        ao.target = target_;
        ao.r8 = true;
        ao.w = rect.w;
        ao.h = rect.h;
        ao.bilinear = true;
        ps.mask_asset = client_.asset(ao);
        if (ps.mask_asset && client_.pixels(ps.mask_asset, {}, ps.alpha.data(), ps.alpha.size())) {
            ps.alpha_up = ps.alpha;
            client_.bind(ps.layer, "u_mask", ps.mask_asset);
        } else {
            if (ps.mask_asset)
                client_.drop(ps.mask_asset);
            ps.mask_asset = 0;
            log_warn("render: speed pod keeps a hard edge: its %ux%u glass mask was refused", rect.w,
                     rect.h);
        }
    }
    log_info("render: speed pod %ux%u at %u,%u on %s, %u fps, map rows %u..%u cols %u..%u", rect.w,
             rect.h, rect.x, rect.y, target_.c_str(), pod.fps, ps.window.y,
             ps.window.y + ps.window.h, ps.window.x, ps.window.x + ps.window.w);
}

void MapFeed::show_pod(bool want)
{
    if (!pod_.layer)
        return;
    const bool visible = want && sw_.speed && pod_.has_frame;
    if (pod_.lo.visible == visible)
        return;
    pod_.lo.visible = visible;
    client_.set(pod_.layer, pod_.lo);
}

/* The cards move, they are not made again: a card's layer keeps its size and
 * its glass, only its place changes, and the map under the glass is sampled
 * again at the new place by the next frame it draws. That is why a layout
 * change costs one frame a card instead of a rebuild and an install. */
void MapFeed::apply_pod_shift()
{
    const PodShift &sh = active_shift();
    if (pod_.layer && pod_.base.set()) {
        const MapRect r = shifted_rect(pod_.base, sh.speed_dx, sh.speed_dy, pod_.tw, pod_.th);
        pod_.pod.rect = r;
        pod_.window = speed_cover_window((int32_t)pod_.q.x, (int32_t)pod_.q.y, pod_.q.w, pod_.q.h,
                                         cfg_.video.w, cfg_.video.h, (int32_t)r.x, (int32_t)r.y, r.w, r.h,
                                         pod_.cover);
        pod_.lo.x = (int)r.x;
        pod_.lo.y = (int)r.y;
        client_.set(pod_.layer, pod_.lo);
        /* A card moved to a new place must repaint there at once. Its pixels
         * do not change with the place, so the "same as what is on the layer
         * already" check would leave the renderer showing the old picture --
         * and an image layer whose buffer was re-placed is a torn frame until
         * a full write lands. Drop the cached copy: the next pass writes the
         * whole card again, once. */
        pod_.rgba_up.clear();
        pod_.last_ms = 0;   /* draw it at its new place now */
    }
    for (unsigned c = 0; c < kGuidanceCards; c++) {
        GuidancePodSlot &gs = guidance_[c];
        /* The HUD card hangs off the map's quad, not off a rect, so a layout
         * shift has nothing to move: it stays above the arrow. */
        if (cfg_.target == "hud")
            break;
        if (!gs.layer || !gs.base.set())
            continue;
        const int dx = c == 0 ? sh.turn_dx : sh.trip_dx;
        const int dy = c == 0 ? sh.turn_dy : sh.trip_dy;
        const MapRect r = shifted_rect(gs.base, dx, dy, gs.tw, gs.th);
        gs.pod.rect = r;
        gs.window = speed_cover_window((int32_t)gs.q.x, (int32_t)gs.q.y, gs.q.w, gs.q.h, cfg_.video.w,
                                       cfg_.video.h, (int32_t)r.x, (int32_t)r.y, r.w, r.h, gs.cover);
        gs.lo.x = (int)r.x;
        gs.lo.y = (int)r.y;
        client_.set(gs.layer, gs.lo);
        gs.rgba_up.clear();
        gs.last_ms = 0;
    }
}

void MapFeed::set_pod_shift(const PodShift &shift, const PodShift &map_shift)
{
    if (shift_.same(shift) && map_shift_.same(map_shift))
        return;
    const bool moved = shift_.any() || shift.any() || map_shift_.any() || map_shift.any();
    shift_ = shift;
    map_shift_ = map_shift;
    apply_pod_shift();
    if (moved) {
        const PodShift &sh = active_shift();
        log_info("render: cards shifted (%s) speed %+d,%+d turn %+d,%+d trip %+d,%+d",
                 small_map_ ? "map" : "panel", sh.speed_dx, sh.speed_dy, sh.turn_dx, sh.turn_dy,
                 sh.trip_dx, sh.trip_dy);
    }
}

void MapFeed::set_pod_switch(const PodSwitch &sw)
{
    if (sw_.same(sw))
        return;
    sw_ = sw;
    /* Asked again with the map's own visibility, because a card that has
     * just been put back must appear now rather than at the next frame the
     * map happens to show; a card taken off goes at once. */
    const bool want = map_shown();
    show_pod(want);
    show_guidance_pod(want);
    show_bc_pod(want);
    log_info("render: cards speed %s, turn %s, trip %s, bc %s", sw.speed ? "on" : "off", sw.turn ? "on" : "off",
             sw.trip ? "on" : "off", sw.bc ? "on" : "off");
}

/* The two PMG guidance cards each get their own overlay layer. This is the
 * speed pod's plumbing -- one small NV12 frame, one fixed r8 glass, its own
 * fps -- with carplay's route guidance in place of the seven-segment
 * digits. Both layers sit above the map's inner-arc falloff, so the map's
 * shape, vignette and falloff bands are left exactly as they were. */
void MapFeed::make_guidance_pod(const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th)
{
    const GuidancePod *pods[kGuidanceCards] = {&fv.guidance_pod, &fv.trip_pod};
    /* The small map is either the map target's own 1088x480 scene, or -- when
     * the profile names the stock slot -- the slot drawn on the panel, where
     * the cards keep their map_rects and pick up the slot's origin. */
    const bool small_map = cfg_.target == "map" || fv.slot_mode;
    const bool on_hud = cfg_.target == "hud";
    if (!on_hud)
        small_map_ = small_map;
    const PodShift &sh = active_shift();
    for (unsigned c = 0; c < kGuidanceCards; c++) {
        GuidancePodSlot &ps = guidance_[c];
        const GuidancePod &pod = *pods[c];
        const char *name = c == 0 ? "turn" : "trip";
        ps.pod = pod;
        /* On the HUD, cards anchored outside the map (hud_anchor >= 2, e.g.
         * the bottom arrival strip) stay plate-less on the HUD's black canvas;
         * cards anchored inside the map (hud_anchor <= 1, the turn card) keep
         * a soft dark translucent rounded pill so they read cleanly over busy
         * map tiles without sampling the scaled video frame. */
        if (on_hud) {
            const bool on_map = !cfg_.hud_cards_only && pod.hud_anchor <= 1;
            ps.pod.plate = on_map ? pod.plate : false;
            if (on_map && ps.pod.plate) {
                ps.pod.blur = 0;
                ps.pod.liquid = false;
                if (ps.pod.alpha > 192)
                    ps.pod.alpha = 185;
                if (ps.pod.feather > 12)
                    ps.pod.feather = 12;
            }
        }
        if (ps.layer || !layer_ || !pod.enabled)
            continue;
        /* On the HUD a card is drawn only if the profile put it there: the
         * phone's own picture already carries the arrow, and a card nobody
         * asked for would be a second, competing reading. */
        if (on_hud && !pod.hud)
            continue;
        /* The small map is a 1088x480 space of its own: a panel rect would
         * land outside it, so a card without a map_rect stays off. */
        std::string card_target = target_;
        uint32_t ctw = tw, cth = th;
        MapRect rect;
        if (on_hud)
            rect = hud_card_rect(pod, tw, th, q);
        else if (small_map) {
            if (fv.map_cards_on_panel && pod.rect.set() && target_size(client_.targets, "panel", &ctw, &cth)) {
                card_target = "panel";
                rect = pod.rect;
                ps.pod.blur = 0;
                ps.pod.liquid = false;
            } else {
                rect = pod.map_rect;
                if (!rect.set())
                    continue;
                /* On the panel the slot's rects are still the ones measured in
                 * the slot's own pixels, so the plan's origin is all that has to
                 * be added -- moving the slot moves its cards with it. */
                if (fv.slot_mode) {
                    rect.x += fv.rect.x;
                    rect.y += fv.rect.y;
                }
            }
        } else {
            rect = pod.rect;
        }
        ps.base = rect;
        ps.q = q;
        ps.cover = (fv.fit == 1);
        ps.tw = ctw;
        ps.th = cth;        /* c 0 is the turn card, 1 the trip card: their own numbers. The HUD
         * card has no rect of its own to shift -- it is placed from the map's
         * quad -- so the layout's pixel offsets, which belong to the panel's
         * measured rects, do not apply to it. */
        if (!on_hud)
            rect = shifted_rect(rect, c == 0 ? sh.turn_dx : sh.trip_dx,
                                c == 0 ? sh.turn_dy : sh.trip_dy, ctw, cth);
        ps.pod.rect = rect;
        if (!rect.fits(ctw, cth)) {
            log_warn("render: %s card rect %u,%u %ux%u is outside %s (%ux%u); left out", name,
                     rect.x, rect.y, rect.w, rect.h, card_target.c_str(), ctw, cth);
            continue;
        }
        GuidanceOverlaySpec spec;
        spec.w = rect.w;
        spec.h = rect.h;
        spec.blur = ps.pod.blur;
        spec.feather = ps.pod.feather;
        spec.alpha = (uint8_t)ps.pod.alpha;
        spec.liquid = ps.pod.liquid;
        spec.plate = ps.pod.plate;
        spec.kind = pod.kind;
        /* The head-up card's reading is its own size, a step or two under
         * what the same card gets on the panel. */
        if (on_hud)
            spec.cap = pod.hud_cap;
        spec.oem_box = true;
        if (!guidance_spec_valid(spec)) {
            log_warn("render: %s card %ux%u is not a usable video frame; left out", name, spec.w, spec.h);
            continue;
        }
        if (scaling_ && !on_hud && shape_.crop_w && shape_.crop_h) {
            ps.window = speed_cover_window((int32_t)q.x, (int32_t)q.y, q.w, q.h, shape_.crop_w, shape_.crop_h,
                                           (int32_t)rect.x, (int32_t)rect.y, rect.w, rect.h,
                                           fv.fit == 1);
            ps.window.x += shape_.crop_x;
            ps.window.y += shape_.crop_y;
        } else {
            ps.window = speed_cover_window((int32_t)q.x, (int32_t)q.y, q.w, q.h, cfg_.video.w, cfg_.video.h,
                                           (int32_t)rect.x, (int32_t)rect.y, rect.w, rect.h,
                                           fv.fit == 1);
        }
        cr::LayerOptions plo;
        plo.target = card_target;
        plo.klass = "overlay";
        plo.contend = false;
        plo.guide_hold = cfg_.guide_hold;
        plo.yield = 1;
        plo.x = (int)rect.x;
        plo.y = (int)rect.y;
        plo.w = rect.w;
        plo.h = rect.h;
        plo.visible = false;
        ps.lo = plo;
        if (!ps.pod.plate) {
            cr::ImageOptions pio;
            pio.w = rect.w;
            pio.h = rect.h;
            pio.fps = pod.fps;
            pio.bilinear = true;
            ps.is_image = true;
            ps.want = (size_t)rect.w * rect.h * 4;
            ps.layer = client_.image(plo, pio);
            if (!ps.layer)
                continue;
            ps.rgba_up.assign(ps.want, 0);
            client_.pixels(ps.layer, {}, ps.rgba_up.data(), ps.rgba_up.size());
            log_info("render: PMG %s card %ux%u at %u,%u on %s (RGBA image, %u fps)",
                     name, rect.w, rect.h, rect.x, rect.y, card_target.c_str(), pod.fps);
            continue;
        }
        cr::VideoOptions pvo;
        pvo.w = rect.w;
        pvo.h = rect.h;
        pvo.fps = pod.fps;
        pvo.level_bits = cfg_.video.level_bits;
        pvo.dirty_threshold = cfg_.video.dirty_threshold;
        pvo.settle_ms = cfg_.video.settle_ms;
        pvo.pan_blocks = false;
        pvo.stall_ms = cfg_.video.stall_ms;
        pvo.fit = 0;
        ps.is_image = false;
        ps.want = (size_t)rect.w * (rect.h + rect.h / 2);
        ps.layer = client_.video(plo, pvo);
        if (!ps.layer)
            continue;

        /* An empty glass first, so the layer has a picture before it is
         * shown. The arrow and the clock are in the Y plane, never in the r8
         * mask: a mask that followed them would freeze the last reading. */
        if (guidance_overlay_draw(nullptr, 0, 0, ps.window, spec, &ps.atlas, &ps.alpha)) {
            cr::AssetOptions ao;
            ao.target = card_target;
            ao.r8 = true;
            ao.w = rect.w;
            ao.h = rect.h;
            ao.bilinear = true;
            ps.mask_asset = client_.asset(ao);
            if (ps.mask_asset && client_.pixels(ps.mask_asset, {}, ps.alpha.data(), ps.alpha.size())) {
                ps.alpha_up = ps.alpha;
                client_.bind(ps.layer, "u_mask", ps.mask_asset);
            }
            else {
                if (ps.mask_asset)
                    client_.drop(ps.mask_asset);
                ps.mask_asset = 0;
                log_warn("render: %s card keeps a hard edge: its %ux%u glass mask was refused",
                         name, rect.w, rect.h);
            }
        }
        log_info("render: PMG %s card %ux%u at %u,%u on %s, %u fps, map rows %u..%u cols %u..%u",
                 name, rect.w, rect.h, rect.x, rect.y, card_target.c_str(), pod.fps,
                 ps.window.y, ps.window.y + ps.window.h, ps.window.x, ps.window.x + ps.window.w);
    }
}

void MapFeed::show_guidance_slot(unsigned c, bool want)
{
    GuidancePodSlot &ps = guidance_[c];
    if (!ps.layer)
        return;
    /* No active reading means no card at all: an empty glass on the map
     * would be worse than nothing, and a stale turn must never be shown.
     * A card switched off in the layout file is off on the same terms: it is
     * not drawn, but its layer and its reading are kept, so switching it
     * back on shows the next frame rather than waiting for a new one. */
    const bool on = c == 0 ? sw_.turn : sw_.trip;
    const bool visible = want && on && ps.has_frame && ps.card_active;
    if (ps.lo.visible == visible)
        return;
    ps.lo.visible = visible;
    client_.set(ps.layer, ps.lo);
}

void MapFeed::show_guidance_pod(bool want)
{
    for (unsigned c = 0; c < kGuidanceCards; c++)
        show_guidance_slot(c, want);
}

void MapFeed::make_bc_pod(const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th)
{
    BcPodSlot &bs = bc_;
    const BcPod &pod = fv.bc_pod;
    /* The BC page is the right wing of the *panel*: on the small map's
     * 1088x480 target its rect is outside the frame, and the stock map keeps
     * its own right dial anyway. Only the fullscreen layer carries it. */
    if (bs.layer || !layer_ || !pod.enabled || cfg_.target != "panel")
        return;
    MapRect rect = pod.rect;
    rect.x &= ~1u;
    rect.y &= ~1u;
    if (!rect.fits(tw, th)) {
        log_warn("render: bc pod rect %u,%u %ux%u is outside %s (%ux%u); left out", rect.x, rect.y,
                 rect.w, rect.h, target_.c_str(), tw, th);
        return;
    }
    BcOverlaySpec spec;
    spec.w = rect.w;
    spec.h = rect.h;
    spec.blur = pod.blur;
    spec.feather = pod.feather;
    spec.alpha = (uint8_t)pod.alpha;
    spec.liquid = pod.liquid;
    spec.plate = pod.plate;
    spec.data.page = kBcTrip;   /* draw glass mask for plate */
    if (!bc_spec_valid(spec)) {
        log_warn("render: bc pod %ux%u is not a usable video frame; left out", spec.w, spec.h);
        return;
    }
    bs.pod = pod;
    bs.pod.rect = rect;
    bs.window = speed_cover_window((int32_t)q.x, (int32_t)q.y, q.w, q.h, cfg_.video.w, cfg_.video.h,
                                   (int32_t)rect.x, (int32_t)rect.y, rect.w, rect.h, fv.fit == 1);
    cr::LayerOptions plo;
    plo.target = target_;
    plo.klass = "overlay";
    plo.contend = false;
    plo.guide_hold = cfg_.guide_hold;
    plo.yield = 1;
    plo.x = (int)rect.x;
    plo.y = (int)rect.y;
    plo.w = rect.w;
    plo.h = rect.h;
    plo.visible = false;
    bs.lo = plo;
    if (!pod.plate) {
        cr::ImageOptions pio;
        pio.w = rect.w;
        pio.h = rect.h;
        pio.fps = pod.fps;
        pio.bilinear = true;
        bs.is_image = true;
        bs.want = (size_t)rect.w * rect.h * 4;
        bs.layer = client_.image(plo, pio);
        if (!bs.layer)
            return;
        bs.rgba_up.assign(bs.want, 0);
        client_.pixels(bs.layer, {}, bs.rgba_up.data(), bs.rgba_up.size());
        log_info("render: BC pod %ux%u at %u,%u on %s (RGBA image, %u fps)", rect.w, rect.h,
                 rect.x, rect.y, target_.c_str(), pod.fps);
        return;
    }
    cr::VideoOptions pvo;
    pvo.w = rect.w;
    pvo.h = rect.h;
    pvo.fps = pod.fps;
    pvo.level_bits = cfg_.video.level_bits;
    pvo.dirty_threshold = cfg_.video.dirty_threshold;
    pvo.settle_ms = cfg_.video.settle_ms;
    pvo.pan_blocks = false;
    pvo.stall_ms = cfg_.video.stall_ms;
    pvo.fit = 0;
    bs.is_image = false;
    bs.want = (size_t)rect.w * (rect.h + rect.h / 2);
    bs.layer = client_.video(plo, pvo);
    if (!bs.layer)
        return;
    if (bc_overlay_draw(nullptr, 0, 0, bs.window, spec, &bs.atlas, &bs.alpha)) {
        cr::AssetOptions ao;
        ao.target = target_;
        ao.r8 = true;
        ao.w = rect.w;
        ao.h = rect.h;
        ao.bilinear = true;
        bs.mask_asset = client_.asset(ao);
        if (bs.mask_asset && client_.pixels(bs.mask_asset, {}, bs.alpha.data(), bs.alpha.size())) {
            bs.alpha_up = bs.alpha;
            client_.bind(bs.layer, "u_mask", bs.mask_asset);
        } else {
            if (bs.mask_asset)
                client_.drop(bs.mask_asset);
            bs.mask_asset = 0;
            log_warn("render: bc pod keeps a hard edge: its %ux%u glass mask was refused", rect.w, rect.h);
        }
    }
    log_info("render: BC pod %ux%u at %u,%u on %s, %u fps, map rows %u..%u cols %u..%u", rect.w,
             rect.h, rect.x, rect.y, target_.c_str(), pod.fps, bs.window.y,
             bs.window.y + bs.window.h, bs.window.x, bs.window.x + bs.window.w);
}

void MapFeed::show_bc_pod(bool want)
{
    if (!bc_.layer)
        return;
    const BcData cur = BcStore::instance().get();
    const bool visible = want && sw_.bc && bc_.has_frame && cur.page != kBcOff;
    if (bc_.lo.visible == visible)
        return;
    bc_.lo.visible = visible;
    client_.set(bc_.layer, bc_.lo);
}

/* A guidance pod's own overlay layer. This is the speed pod's plumbing --
 * one small NV12 frame, one fixed r8 glass, its own fps -- with the phone's
 * own card pixels in place of the seven-segment digits. `under` maps the
 * panel rect back into the decoded frame for the blur; `card` is the frame
 * rect ICSafeAreaProvider made the phone draw the guidance UI in. */
void MapFeed::make_info_pod(unsigned i, const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th)
{
    InfoPodSlot &ps = info_[i];
    const InfoPod &ip = fv.info_pods.v[i];
    ps.pod = ip;
    if (ps.layer || !layer_ || !ip.enabled || cfg_.target == "hud")
        return;
    if (!ip.rect.fits(tw, th)) {
        log_warn("render: %s pod rect %u,%u %ux%u is outside %s (%ux%u); left out", info_pod_key(i),
                 ip.rect.x, ip.rect.y, ip.rect.w, ip.rect.h, cfg_.target.c_str(), tw, th);
        return;
    }
    InfoOverlaySpec spec;
    spec.w = ip.rect.w;
    spec.h = ip.rect.h;
    spec.blur = ip.blur;
    spec.feather = ip.feather;
    spec.alpha = (uint8_t)ip.alpha;
    spec.inset = ip.inset;
    spec.smoke = ip.smoke;
    spec.fps = ip.fps;
    if (!info_spec_valid(spec)) {
        log_warn("render: %s pod %ux%u is not a usable video frame; left out", info_pod_key(i), spec.w, spec.h);
        return;
    }
    ps.under = speed_cover_window((int32_t)q.x, (int32_t)q.y, q.w, q.h, cfg_.video.w, cfg_.video.h,
                                  (int32_t)ip.rect.x, (int32_t)ip.rect.y, ip.rect.w, ip.rect.h,
                                  fv.fit == 1);
    ps.card.x = ip.src.x;
    ps.card.y = ip.src.y;
    ps.card.w = ip.src.w;
    ps.card.h = ip.src.h;

    cr::VideoOptions pvo;
    pvo.w = spec.w;
    pvo.h = spec.h;
    pvo.fps = spec.fps;
    pvo.level_bits = cfg_.video.level_bits;
    pvo.dirty_threshold = cfg_.video.dirty_threshold;
    pvo.settle_ms = cfg_.video.settle_ms;
    pvo.pan_blocks = false;
    pvo.stall_ms = cfg_.video.stall_ms;
    pvo.fit = 0;
    cr::LayerOptions plo;
    plo.target = target_;
    plo.klass = "overlay";
    plo.contend = false;
    plo.guide_hold = cfg_.guide_hold;
    plo.yield = 1;
    plo.x = (int)ip.rect.x;
    plo.y = (int)ip.rect.y;
    plo.w = spec.w;
    plo.h = spec.h;
    plo.visible = false;
    ps.lo = plo;
    ps.want = (size_t)spec.w * (spec.h + spec.h / 2);
    ps.layer = client_.video(plo, pvo);
    if (!ps.layer)
        return;

    /* The glass never changes shape: upload its r8 once. The card's pixels
     * live in the Y/U/V planes, so a changing turn never leaves a ghost. */
    if (info_overlay_draw(nullptr, 0, 0, ps.under, ps.card, spec, &ps.atlas, &ps.alpha)) {
        cr::AssetOptions ao;
        ao.target = target_;
        ao.r8 = true;
        ao.w = spec.w;
        ao.h = spec.h;
        ao.bilinear = true;
        ps.mask_asset = client_.asset(ao);
        if (ps.mask_asset && client_.pixels(ps.mask_asset, {}, ps.alpha.data(), ps.alpha.size())) {
            ps.alpha_up = ps.alpha;
            client_.bind(ps.layer, "u_mask", ps.mask_asset);
        } else {
            if (ps.mask_asset)
                client_.drop(ps.mask_asset);
            ps.mask_asset = 0;
            log_warn("render: %s pod keeps a hard edge: its %ux%u glass mask was refused",
                     info_pod_key(i), spec.w, spec.h);
        }
    }
    log_info("render: %s pod %ux%u at %u,%u on %s, %u fps, card rows %u..%u cols %u..%u, "
             "map rows %u..%u cols %u..%u",
             info_pod_key(i), spec.w, spec.h, ip.rect.x, ip.rect.y, cfg_.target.c_str(), spec.fps,
             ps.card.y, ps.card.y + ps.card.h, ps.card.x, ps.card.x + ps.card.w,
             ps.under.y, ps.under.y + ps.under.h, ps.under.x, ps.under.x + ps.under.w);
}

void MapFeed::show_info_pod(unsigned i, bool want)
{
    InfoPodSlot &ps = info_[i];
    if (!ps.layer)
        return;
    const bool visible = want && ps.has_frame;
    if (ps.lo.visible == visible)
        return;
    ps.lo.visible = visible;
    client_.set(ps.layer, ps.lo);
}

void MapFeed::ask_info_pods(int64_t now_ms)
{
    if (!client_.connected())
        return;
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        InfoPodSlot &ps = info_[i];
        if (ps.layer || !ps.pod.enabled || ps.tries >= kBandTries)
            continue;
        if (ps.try_ms && now_ms - ps.try_ms < kBandRetryMs)
            continue;
        ps.try_ms = now_ms;
        ps.tries++;
        /* The map's quad is needed for `under`; it does not change between
         * make_layer() and this retry, so rebuild it from the same target. */
        uint32_t tw = 0, th = 0;
        if (!target_size(client_.targets, target_, &tw, &th))
            continue;
        const crk::QuadRect q = quad(tw, th);
        const FullViewPlan fv = cfg_.fullview.plan(tw, th, cfg_.video.w, cfg_.video.h);
        make_info_pod(i, fv, q, tw, th);
    }
}

/* The strips whose layer the renderer has not given: a place frees when
 * another video layer goes, so ask again -- kBandTries times, kBandRetryMs
 * apart. A car that never has a place free should say so five times, not
 * every three seconds for the rest of the drive. */
void MapFeed::ask_bands(int64_t now_ms)
{
    if (!client_.connected())
        return;
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        BandSlot &bs = bands_[i];
        if (bs.layer || !bs.band.enabled || bs.tries >= kBandTries)
            continue;
        if (bs.try_ms && now_ms - bs.try_ms < kBandRetryMs)
            continue;
        bs.try_ms = now_ms;
        bs.tries++;
        make_band(i);
    }
}

void MapFeed::set_host(const cr::Host &h)
{
    if (h == host_)
        return;
    host_ = h;
    if (!hosted())
        log_info("render: %s is not hosted any more: the map on its own target", cfg_.target.c_str());
    else
        log_info("render: %s hosted by a scene on %s at %ux%u+%d+%d%s", cfg_.target.c_str(), h.into.c_str(), h.w, h.h,
                 h.x, h.y, h.shown ? "" : ", hidden there: nothing sent");
    if (layer_) {
        keep_newest();
        client_.drop(layer_);
        layer_ = 0;
    }
    if (client_.connected())
        make_layer();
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
    /* hosted, the host places it: the offset waits for the HUD's own */
    if (cfg_.target != "hud" || !layer_ || hosted() || !target_size(client_.targets, "hud", &tw, &th))
        return;
    const crk::QuadRect q = quad(tw, th);
    lo_.x = (int)q.x;
    lo_.y = (int)q.y;
    client_.set(layer_, lo_);
    sync_mask();
    for (unsigned c = 0; c < kGuidanceCards; c++) {
        GuidancePodSlot &gs = guidance_[c];
        if (!gs.layer)
            continue;
        const MapRect r = hud_card_rect(gs.pod, tw, th, q);
        if (r.x == gs.pod.rect.x && r.y == gs.pod.rect.y)
            continue;
        gs.pod.rect = r;
        gs.q = q;
        gs.lo.x = (int)r.x;
        gs.lo.y = (int)r.y;
        client_.set(gs.layer, gs.lo);
        gs.rgba_up.clear();
        gs.last_ms = 0;
    }
    log_info("render: HUD map moved to %u,%u (offset %+d,%+d)", q.x, q.y, placed_x_, placed_y_);
}

void MapFeed::set_hud_keep_shown(bool keep)
{
    cfg_.hud_keep_shown = keep;
    const bool yield = hosted() || cfg_.target != "hud" || !keep;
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
    /* A test picture stands in for the whole map, the bands included. */
    const bool want = !on && live_ && !frozen_ && picture_ == Picture::Shown;
    for (unsigned i = 0; i < kMaxRoadBands; i++)
        show_band(i, want);
    show_pod(want);
    show_guidance_pod(want);
    show_bc_pod(want);
    for (unsigned i = 0; i < kMaxInfoPods; i++)
        show_info_pod(i, want);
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
    /* hosted, the host sizes it: the width waits for the HUD's own */
    if (cfg_.target != "hud" || !layer_ || hosted() || !target_size(client_.targets, "hud", &tw, &th))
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
    auto host = client_.hosts.find(t);
    host_ = host == client_.hosts.end() ? cr::Host() : host->second;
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
    /* The strips carry the map's setting: one left at the old value vetoes
     * the hold for the whole target (stack.cpp), so turning it back on would
     * not take. */
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        BandSlot &bs = bands_[i];
        if (!bs.layer || bs.lo.guide_hold == hold)
            continue;
        bs.lo.guide_hold = hold;
        client_.set(bs.layer, bs.lo);
    }
    if (pod_.layer && pod_.lo.guide_hold != hold) {
        pod_.lo.guide_hold = hold;
        client_.set(pod_.layer, pod_.lo);
    }
    for (unsigned c = 0; c < kGuidanceCards; c++) {
        GuidancePodSlot &gs = guidance_[c];
        if (gs.layer && gs.lo.guide_hold != hold) {
            gs.lo.guide_hold = hold;
            client_.set(gs.layer, gs.lo);
        }
    }
    if (bc_.layer && bc_.lo.guide_hold != hold) {
        bc_.lo.guide_hold = hold;
        client_.set(bc_.layer, bc_.lo);
    }
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        InfoPodSlot &ps = info_[i];
        if (ps.layer && ps.lo.guide_hold != hold) {
            ps.lo.guide_hold = hold;
            client_.set(ps.layer, ps.lo);
        }
    }
}

void MapFeed::refresh_alert(int64_t now_ms)
{
    if (!layer_ || !client_.connected() || !alert_capable_)
        return;
    const ClusterShape &sh = cfg_.fullview.profile().shape;
    int limit = SpeedStore::instance().limit();
    if (limit <= 0)
        limit = (int)sh.alert_limit;
    uint32_t s = 0, b = 0, hz = 0;
    SpeedAlert a;
    if (speed_alert(SpeedStore::instance().get(now_ms), limit, sh.alert_grace, &a)) {
        s = a.strength;
        b = sh.alert_band;
        hz = a.hz_x10;
    }
    /* The rim's bottom band is a per-car constant, and client_.alert()
     * defaults it to 0: sending it every time is what keeps refresh_alert()
     * from wiping the shape the layer was built with. */
    const uint32_t bt = sh.alert_bottom;
    if (s == alert_sent_[0] && b == alert_sent_[1] && hz == alert_sent_[2] && bt == alert_sent_[3])
        return;
    client_.alert(layer_, s, b, hz, bt);
    alert_sent_[0] = s;
    alert_sent_[1] = b;
    alert_sent_[2] = hz;
    alert_sent_[3] = bt;
}

void MapFeed::poll(int64_t now_ms)
{
    if (layer_ && old_ios_fallback() != compat_applied_old_ios_) {
        keep_newest();
        client_.drop(layer_);
        layer_ = 0;
        make_layer();
    }
    client_.poll(now_ms);
    ask_bands(now_ms);
    ask_info_pods(now_ms);
    send_pending(now_ms);
    if (connected_ && !client_.connected()) {
        connected_ = false;
        log_warn("render: the cluster renderer went away; reconnecting");
        /* Its hosts went with it: the layer comes back on the feed's own
         * target, and in the host's scene again once it says so. */
        set_host(cr::Host());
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
    if (!layer_ || !client_.connected())
        return false;
    if (cfg_.target == "hud" && cfg_.hud_cards_only)
        return live_ && !frozen_ && picture_ == Picture::Shown;
    return lo_.visible || show_due_;
}

void MapFeed::update_speed_pod(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                               uint64_t id, int64_t now_ms, bool is_repeat)
{
    if (!pod_.layer || !pod_.pod.enabled || !client_.connected() || test_on_ || !sending())
        return;
    if (pod_.pod.plate && (scaling_ || !src)) {
        if (is_repeat && pod_.has_frame && client_.repeat(pod_.layer, id))
            show_pod(map_shown());
        return;
    }
    const int cur_kmh = SpeedStore::instance().get(now_ms);
    const int64_t interval_ms = (int64_t)(1000 / (pod_.pod.fps ? pod_.pod.fps : 1));
    const bool due = !pod_.has_frame || pod_.last_ms == 0 || cur_kmh != pod_.last_kmh ||
                     (!pod_.is_image && now_ms - pod_.last_ms >= interval_ms);
    if (!due) {
        if (is_repeat && pod_.has_frame && (pod_.is_image || client_.repeat(pod_.layer, id)))
            show_pod(map_shown());
        return;
    }
    SpeedOverlaySpec spec;
    spec.w = pod_.pod.rect.w;
    spec.h = pod_.pod.rect.h;
    spec.blur = pod_.pod.blur;
    spec.feather = pod_.pod.feather;
    spec.alpha = (uint8_t)pod_.pod.alpha;
    spec.digits = pod_.pod.digits;
    spec.font_pct = pod_.pod.font_pct;
    spec.unit = pod_.pod.unit;
    spec.liquid = pod_.pod.liquid;
    spec.plate = pod_.pod.plate;
    spec.kmh = cur_kmh;
    if (pod_.is_image) {
        if (!speed_overlay_draw_rgba(spec, &pod_.rgba))
            return;
        if (pod_.rgba.size() != pod_.want) {
            if (!pod_.refused) {
                pod_.refused = true;
                log_warn("render: speed pod draws %zu bytes, its layer takes %zu; not sent",
                         pod_.rgba.size(), pod_.want);
            }
            return;
        }
        const bool ok_up = (!pod_.has_frame || pod_.rgba != pod_.rgba_up)
                               ? rgba_write_changed(client_, pod_.layer, pod_.rgba, &pod_.rgba_up,
                                                    spec.w, spec.h)
                               : true;
        if (ok_up) {
            pod_.last_ms = now_ms;
            pod_.last_kmh = cur_kmh;
            pod_.has_frame = true;
            pod_.refused = false;
            show_pod(map_shown());
        } else if (!pod_.refused) {
            pod_.refused = true;
            log_warn("render: the speed pod's image pixels were refused");
        }
        return;
    }
    if (speed_overlay_draw(src, src_w, src_h, pod_.window, spec, &pod_.atlas, nullptr)) {
        if (pod_.atlas.size() != pod_.want) {
            if (!pod_.refused) {
                pod_.refused = true;
                log_warn("render: speed pod draws %zu bytes, its layer takes %zu; not sent",
                         pod_.atlas.size(), pod_.want);
            }
        } else if (client_.frame(pod_.layer, pod_.atlas.data(), pod_.atlas.size(), id)) {
            pod_.last_ms = now_ms;
            pod_.last_kmh = cur_kmh;
            pod_.has_frame = true;
            pod_.refused = false;
            show_pod(map_shown());
        } else if (!pod_.refused) {
            pod_.refused = true;
            log_warn("render: the speed pod's frame was refused");
        }
    }
}

void MapFeed::update_guidance_pods(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                                   uint64_t id, int64_t now_ms, bool is_repeat)
{
    const unsigned only = guidance_rr_;
    guidance_rr_ = (guidance_rr_ + 1) % kGuidanceCards;
    for (unsigned c = 0; c < kGuidanceCards; c++) {
        GuidancePodSlot &gs = guidance_[c];
        if (!gs.layer || !gs.pod.enabled || !client_.connected() || test_on_ || !sending())
            continue;
        const bool hud_pill = cfg_.target == "hud" && gs.pod.plate;
        const bool map_zoom_glass = cfg_.target != "hud" && scaling_;
        if (scaling_ && gs.pod.plate && !hud_pill && !map_zoom_glass) {
            if (is_repeat && gs.has_frame && (gs.is_image || client_.repeat(gs.layer, id)))
                show_guidance_slot(c, map_shown());
            continue;
        }
        /* Draw undrawn cards or lightweight RGBA overlays immediately; rotate
         * already-shown video glass cards so only one video card encodes per pass. */
        if (!is_repeat && gs.has_frame && !gs.is_image && c != only)
            continue;
        const int64_t interval_ms = (int64_t)(1000 / (gs.pod.fps ? gs.pod.fps : 1));
        const bool due = !gs.has_frame || gs.last_ms == 0 || now_ms - gs.last_ms >= interval_ms;
        if (!due) {
            if (is_repeat && gs.has_frame && (gs.is_image || client_.repeat(gs.layer, id)))
                show_guidance_slot(c, map_shown());
            continue;
        }
        /* A plate card blurs the phone's picture under its glass, so it needs
         * a whole frame to sample. On the small map the frame is cropped and
         * scaled in the worker, and navigation never holds still long enough
         * for a repeat: waiting for a whole frame here is waiting for a frame
         * that never comes, which is why the turn card stayed off the small
         * map for the whole drive while the fullscreen one drew. Let the
         * glass fall back to its own tint instead (speed_overlay's null-src
         * path: a dark pane), and the small map gets its card every pass. */
        const bool glass_needs_frame = !hud_pill && !src && !scaling_;
        if (gs.pod.plate && ((cfg_.hud_cards_only && !hud_pill) || (!is_repeat && glass_needs_frame)))
            continue;
        GuidanceOverlaySpec spec;
        spec.w = gs.pod.rect.w;
        spec.h = gs.pod.rect.h;
        spec.blur = gs.pod.blur;
        spec.feather = gs.pod.feather;
        spec.alpha = (uint8_t)gs.pod.alpha;
        spec.liquid = gs.pod.liquid;
        spec.plate = gs.pod.plate;
        spec.kind = gs.pod.kind;
        if (cfg_.target == "hud")
            spec.cap = gs.pod.hud_cap;
        spec.oem_box = true;
        spec.data = GuidanceStore::instance().get(now_ms);
        const bool was_active = gs.card_active;
        gs.card_active = spec.data.active(gs.pod.kind);
        if (gs.card_active != was_active)
            log_info("render: %s %s card %s", target_.c_str(), c ? "trip" : "turn",
                     gs.card_active ? "active" : "inactive");
        gs.last_ms = now_ms;
        if (!gs.card_active) {
            show_guidance_slot(c, false);
            continue;
        }
        if (gs.is_image) {
            if (!guidance_overlay_draw_rgba(spec, &gs.rgba))
                continue;
            if (gs.rgba.size() != gs.want) {
                if (!gs.refused) {
                    gs.refused = true;
                    log_warn("render: %s card draws %zu bytes, its layer takes %zu; not sent",
                             c ? "trip" : "turn", gs.rgba.size(), gs.want);
                }
                continue;
            }
            const bool ok_up = (!gs.has_frame || gs.rgba != gs.rgba_up)
                                   ? rgba_write_changed(client_, gs.layer, gs.rgba, &gs.rgba_up, spec.w,
                                                        spec.h)
                                   : true;
            if (ok_up) {
                gs.has_frame = true;
                gs.refused = false;
                show_guidance_slot(c, map_shown());
            } else if (!gs.refused) {
                gs.refused = true;
                log_warn("render: the %s card's pixels were refused", c ? "trip" : "turn");
            }
            continue;
        }
        const uint8_t *src_ptr = (scaling_ && hud_pill) ? nullptr : src;
        const uint32_t sw = src_ptr ? src_w : 0;
        const uint32_t sh = src_ptr ? src_h : 0;
        if (guidance_overlay_draw(src_ptr, sw, sh, gs.window, spec, &gs.atlas, nullptr)) {
            if (gs.atlas.size() != gs.want) {
                if (!gs.refused) {
                    gs.refused = true;
                    log_warn("render: %s card draws %zu bytes, its layer takes %zu; not sent",
                             c ? "trip" : "turn", gs.atlas.size(), gs.want);
                }
            } else if (client_.frame(gs.layer, gs.atlas.data(), gs.atlas.size(), id)) {
                gs.has_frame = true;
                gs.refused = false;
                show_guidance_slot(c, map_shown());
            } else if (!gs.refused) {
                gs.refused = true;
                log_warn("render: the %s card's frame was refused", c ? "trip" : "turn");
            }
        }
    }
}

void MapFeed::update_bc_pod(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                            uint64_t id, int64_t now_ms, bool is_repeat)
{
    if (!bc_.layer || !bc_.pod.enabled || !client_.connected() || scaling_ || test_on_ || !sending())
        return;
    const BcData cur = BcStore::instance().get();
    if (cur.page == kBcOff || !sw_.bc) {
        show_bc_pod(false);
        return;
    }
    const bool page_changed = !bc_.has_frame || cur.page != bc_.last_data.page;
    const bool dirty = page_changed || !cur.same(bc_.last_data);
    if (dirty && (page_changed || band_due(now_ms, bc_.last_ms, bc_.pod.fps))) {
        BcOverlaySpec spec;
        spec.w = bc_.pod.rect.w;
        spec.h = bc_.pod.rect.h;
        spec.blur = bc_.pod.blur;
        spec.feather = bc_.pod.feather;
        spec.alpha = (uint8_t)bc_.pod.alpha;
        spec.liquid = bc_.pod.liquid;
        spec.plate = bc_.pod.plate;
        spec.data = cur;
        if (bc_.is_image) {
            if (!bc_overlay_draw_rgba(spec, &bc_.rgba))
                return;
            if (bc_.rgba.size() != bc_.want) {
                if (!bc_.refused) {
                    bc_.refused = true;
                    log_warn("render: bc pod draws %zu bytes, its layer takes %zu; not sent",
                             bc_.rgba.size(), bc_.want);
                }
                return;
            }
            const bool ok_up = (!bc_.has_frame || bc_.rgba != bc_.rgba_up)
                                   ? rgba_write_changed(client_, bc_.layer, bc_.rgba, &bc_.rgba_up,
                                                        spec.w, spec.h)
                                   : true;
            if (ok_up) {
                bc_.last_ms = now_ms;
                bc_.last_data = cur;
                bc_.has_frame = true;
                bc_.refused = false;
                show_bc_pod(map_shown());
            } else if (!bc_.refused) {
                bc_.refused = true;
                log_warn("render: the bc pod's image pixels were refused");
            }
            return;
        }
        if (!is_repeat && !src)
            return;
        if (bc_overlay_draw(src, src_w, src_h, bc_.window, spec, &bc_.atlas, nullptr)) {
            if (bc_.atlas.size() != bc_.want) {
                if (!bc_.refused) {
                    bc_.refused = true;
                    log_warn("render: bc pod draws %zu bytes, its layer takes %zu; not sent",
                             bc_.atlas.size(), bc_.want);
                }
            } else if (client_.frame(bc_.layer, bc_.atlas.data(), bc_.atlas.size(), id)) {
                bc_.last_ms = now_ms;
                bc_.last_data = cur;
                bc_.has_frame = true;
                bc_.refused = false;
                show_bc_pod(map_shown());
            } else if (!bc_.refused) {
                bc_.refused = true;
                log_warn("render: the bc pod's frame was refused");
            }
        }
    } else if (bc_.has_frame) {
        if (!bc_.is_image && is_repeat)
            client_.repeat(bc_.layer, id);
        show_bc_pod(map_shown());
    }
}

/* Counted as the frames the client would send, whether or not they go. */
void MapFeed::offer(std::vector<uint8_t> *atlas, uint64_t id, int64_t now_ms)
{
    if (layer_ && client_.connected())
        frames_++;
    /* The bands copy their rows before the map layer swaps the whole atlas
     * away. The map's own scaling path only runs on the HUD, never here.
     * They go only while the map is on its way to visible: hidden, their
     * pictures would spend the upload budget the map needs and draw nothing. */
    const size_t whole = (size_t)cfg_.video.w * (cfg_.video.h + cfg_.video.h / 2);
    /* One debug frame: touch /dev/shm/waze-on-cluster-dump and the next
     * decoded atlas lands in /tmp/waze-on-cluster-frame.nv12 (the yuv_atlas
     * layout: Y rows 0..h-1, U rows h..h+h/4-1 in columns 0..w/2-1, V the
     * same rows in columns w/2..w-1) and the trigger file goes away, so one
     * touch is one frame. Pulled off the car and unpacked, it shows where
     * the phone really draws its guidance UI -- the only honest way to pin
     * the guidance pods' source rects. Checked at most twice a second. */
    if (now_ms - dump_check_ms_ >= 500) {
        dump_check_ms_ = now_ms;
        struct stat st;
        if (atlas->size() == whole && ::stat("/dev/shm/waze-on-cluster-dump", &st) == 0) {
            const char *out = "/tmp/waze-on-cluster-frame.nv12";
            const std::string tmp = std::string(out) + ".tmp";
            FILE *f = fopen(tmp.c_str(), "wb");
            if (f) {
                const bool okw = fwrite(atlas->data(), 1, whole, f) == whole;
                fclose(f);
                if (okw && rename(tmp.c_str(), out) == 0) {
                    ::chmod(out, 0644);
                    log_info("render: dumped the decoded frame to %s (%zu bytes, %ux%u atlas)", out,
                             whole, cfg_.video.w, cfg_.video.h + cfg_.video.h / 2);
                } else {
                    ::unlink(tmp.c_str());
                    log_warn("render: the frame dump failed to write %s", tmp.c_str());
                }
            }
            ::unlink("/dev/shm/waze-on-cluster-dump");
        }
    }
    if (client_.connected() && !scaling_ && !test_on_ && sending() && atlas->size() == whole) {
        for (unsigned i = 0; i < kMaxRoadBands; i++) {
            BandSlot &bs = bands_[i];
            if (!bs.layer || !bs.band.enabled || !band_due(now_ms, bs.last_ms, bs.band.fps) ||
                !band_cut(atlas->data(), cfg_.video.w, cfg_.video.h, bs.band.src_y, bs.band.src_h,
                          bs.band.src_x, bs.band.src_w, &bs.atlas))
                continue;
            if (bs.atlas.size() != bs.want) {
                /* A band of the wrong size is refused by the client every
                 * time and would stay invisible with nothing in the log. */
                if (!bs.refused) {
                    bs.refused = true;
                    log_warn("render: road band %u cuts %zu bytes, its layer takes %zu; not sent", i + 1,
                             bs.atlas.size(), bs.want);
                }
            } else if (client_.frame(bs.layer, bs.atlas.data(), bs.atlas.size(), id)) {
                bs.last_ms = now_ms;
                bs.has_frame = true;
                bs.refused = false;
                show_band(i, live_ && !frozen_ && picture_ == Picture::Shown);
            } else if (!bs.refused) {
                bs.refused = true;
                log_warn("render: road band %u's frame was refused", i + 1);
            }
        }
    }
    const uint8_t *src_ptr = atlas->size() == whole ? atlas->data() : nullptr;
    const uint32_t src_w = src_ptr ? cfg_.video.w : 0;
    const uint32_t src_h = src_ptr ? cfg_.video.h : 0;
    update_speed_pod(src_ptr, src_w, src_h, id, now_ms, false);
    update_guidance_pods(src_ptr, src_w, src_h, id, now_ms, false);
    /* The two guidance pods: cut the phone's card / ETA pixels out of this
     * very frame, before the map layer swaps the atlas away. The glass under
     * them is the map the pod covers (ps.under), the content is the frame's
     * own guidance UI (ps.card). Each keeps its own low fps. */
    if (client_.connected() && !scaling_ && !test_on_ && sending() && atlas->size() == whole) {
        for (unsigned i = 0; i < kMaxInfoPods; i++) {
            InfoPodSlot &ps = info_[i];
            if (!ps.layer || !ps.pod.enabled || !band_due(now_ms, ps.last_ms, ps.pod.fps))
                continue;
            InfoOverlaySpec spec;
            spec.w = ps.pod.rect.w;
            spec.h = ps.pod.rect.h;
            spec.blur = ps.pod.blur;
            spec.feather = ps.pod.feather;
            spec.alpha = (uint8_t)ps.pod.alpha;
            spec.inset = ps.pod.inset;
            spec.smoke = ps.pod.smoke;
            spec.fps = ps.pod.fps;
            if (!info_overlay_draw(atlas->data(), cfg_.video.w, cfg_.video.h, ps.under, ps.card, spec,
                                   &ps.atlas, nullptr))
                continue;
            if (ps.atlas.size() != ps.want) {
                if (!ps.refused) {
                    ps.refused = true;
                    log_warn("render: %s pod draws %zu bytes, its layer takes %zu; not sent",
                             info_pod_key(i), ps.atlas.size(), ps.want);
                }
            } else if (client_.frame(ps.layer, ps.atlas.data(), ps.atlas.size(), id)) {
                ps.last_ms = now_ms;
                ps.has_frame = true;
                ps.refused = false;
                show_info_pod(i, live_ && !frozen_ && picture_ == Picture::Shown);
            } else if (!ps.refused) {
                ps.refused = true;
                log_warn("render: the %s pod's frame was refused", info_pod_key(i));
            }
        }
    }
    update_bc_pod(src_ptr, src_w, src_h, id, now_ms, false);
    if (cfg_.target == "hud" && cfg_.hud_cards_only) {
        id_ = id;
    } else if (scaling_ || !sending() || !client_.frame(layer_, atlas, id)) {
        hold(atlas, id);
    } else {
        id_ = id;
        held_new_ = elsewhere_ = in_worker_ = false;
        show_when_sent();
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
     * which is how the bands come back without waiting for the phone. */
    if (client_.connected()) {
        for (unsigned i = 0; i < kMaxRoadBands; i++) {
            BandSlot &bs = bands_[i];
            if (bs.layer && bs.has_frame && band_due(now_ms, bs.last_ms, bs.band.fps) &&
                client_.repeat(bs.layer, id)) {
                bs.last_ms = now_ms;
                show_band(i, live_ && !frozen_ && picture_ == Picture::Shown);
            }
        }
        const size_t whole = (size_t)cfg_.video.w * (cfg_.video.h + cfg_.video.h / 2);
        std::vector<uint8_t> bg;
        const uint8_t *bg_ptr = nullptr;
        if (held_.size() == whole)
            bg_ptr = held_.data();
        else if (latest(&bg) && bg.size() == whole)
            bg_ptr = bg.data();
        const uint32_t bg_w = bg_ptr ? cfg_.video.w : 0;
        const uint32_t bg_h = bg_ptr ? cfg_.video.h : 0;
        update_speed_pod(bg_ptr, bg_w, bg_h, id, now_ms, true);
        update_guidance_pods(bg_ptr, bg_w, bg_h, id, now_ms, true);
        update_bc_pod(bg_ptr, bg_w, bg_h, id, now_ms, true);
        /* The guidance pods' last card comes back the same way. */
        for (unsigned i = 0; i < kMaxInfoPods; i++) {
            InfoPodSlot &ps = info_[i];
            if (ps.layer && ps.has_frame && client_.repeat(ps.layer, id))
                show_info_pod(i, live_ && !frozen_ && picture_ == Picture::Shown);
        }
    }
    if (sending())
        send_newest();
    count_second(now_ms);
}

void MapFeed::send_newest()
{
    if (cfg_.target == "hud" && cfg_.hud_cards_only)
        return;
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
    auto d = client_.disabled.find(target_);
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
    if (cfg_.target == "hud" && cfg_.hud_cards_only) {
        show_due_ = false;
        return;
    }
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
     * pictures coming. A band is part of the map, so it goes with it: it is
     * hidden the moment the map is, and shown again by the next picture
     * (offer, repeat) rather than ahead of the map it belongs to. */
    if (!test_on_ && (!live || frozen || picture != Picture::Shown)) {
        for (unsigned i = 0; i < kMaxRoadBands; i++)
            show_band(i, false);
        show_pod(false);
        show_guidance_pod(false);
        show_bc_pod(false);
        for (unsigned i = 0; i < kMaxInfoPods; i++)
            show_info_pod(i, false);
    }
    if (test_on_ || (cfg_.target == "hud" && cfg_.hud_cards_only))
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
    s.target = drawn_target();
    s.hosted = hosted();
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
    auto g = client_.guide_disabled.find(target_);
    s.guide_disabled = client_.connected() && g != client_.guide_disabled.end() && g->second;
    s.disabled = disabled();
    s.resolution_compat = cfg_.res_compat ? cfg_.res_compat->describe() : std::string();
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
    } else if (hosted() && !host_.shown) {
        s.state = "idle";   /* no layer: nothing sent */
        s.page = decode;
        s.reason = kHostHidden;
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
