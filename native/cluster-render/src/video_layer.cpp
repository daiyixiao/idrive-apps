/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
#include "video_layer.h"

#include <algorithm>
#include <cmath>

#include <cstdio>

#include "block_pack.h"
#include "yuv_atlas.h"

namespace crs {

using crk::PixelRect;
using crk::UploadPlan;

VideoLayer::VideoLayer(uint32_t id, int target, uint64_t seq, crk::UploadPacer &pacer, int atlas_effect,
                       int block_effect, const VideoParams &p, int64_t now_ms)
    : Layer(id, target, seq, pacer), p_(p), atlas_effect_(atlas_effect), block_effect_(block_effect),
      atlas_bytes_((size_t)p.w * crk::atlas_height(p.h)), atlas_h_(crk::atlas_height(p.h)),
      planner_(p.w, crk::atlas_height(p.h), 1, crk::kTileSize, crk::kTileSize, p.dirty_threshold, p.dirty_settle_ms),
      /* The blocks' dirty plan, in the packed buffer's own texels: a block
       * whose packed bytes did not change shows exactly what it showed, so
       * no threshold -- the packing's quantisation is the filter. Tiles of
       * 16x8 texels are 32x32 picture pixels, macroblock-aligned. */
      block_planner_(crk::block_texels_w(p.w), crk::block_texels_h(p.h), 4, 16, 8, 0, 0)
{
    if (p_.h % 4)
        p_.pan_blocks = false;
    if (p_.pan_blocks)
        packed_.resize(crk::block_bytes(p_.w, p_.h));
    clock_.configure(p_.fps);
    clock_.reset(now_ms);
}

const char *VideoLayer::size_error(uint32_t w, uint32_t h)
{
    if (w < 64 || h < 32)
        return "video smaller than 64x32";
    if (w > 1920 || h > 720)
        return "video larger than 1920x720";
    if (w % 4 || h % 2)
        return "video width must be a multiple of 4 and its height even";
    return nullptr;
}

void VideoLayer::offer(const uint8_t *atlas, int64_t now_ms)
{
    if (front_pending_)
        superseded_++;   /* the newest frame replaces the unsent one: it skips ahead, never replays */
    repeated_ = front_stale_ = false;
    front_.resize(atlas_bytes_);
    crk::round_levels(front_.data(), atlas, atlas_bytes_, p_.level_bits);
    front_pending_ = true;
    front_ms_ = last_frame_ms_ = now_ms;
    have_ = true;
}

void VideoLayer::repeat(int64_t now_ms)
{
    if (!have_)
        return;
    if (front_stale_) {
        front_ = shown_;   /* once after each whole write */
        front_stale_ = false;
    }
    if (front_pending_)
        superseded_++;
    else
        repeated_ = true;
    front_pending_ = true;
    front_ms_ = last_frame_ms_ = now_ms;
}

void VideoLayer::to_source()
{
    source_ = true;
    /* The newest frame into front_, as attach() finds it. */
    if (!front_pending_ && !planner_.quiet() && !held_n_ && shown_.size() == atlas_bytes_) {
        front_.swap(shown_);
        front_ms_ = shown_ms_;
    }
    repeated_ = front_stale_ = false;
    front_pending_ = false;
}

void VideoLayer::direct()
{
    source_ = false;
    repeated_ = false;
    front_pending_ = front_.size() == atlas_bytes_ && front_ms_ >= 0;
}

uint8_t *VideoLayer::taken()
{
    if (shown_.size() != atlas_bytes_)
        shown_.assign(atlas_bytes_, 0);
    return shown_.data();
}

uint8_t *VideoLayer::canvas()
{
    if (front_.size() != atlas_bytes_) {
        front_.assign(atlas_bytes_, 128);   /* black: Y 0, U and V neutral */
        std::fill(front_.begin(), front_.begin() + (size_t)p_.w * p_.h, 0);
    } else if (front_stale_) {
        front_ = shown_;   /* once after each whole write */
    }
    front_stale_ = false;
    return front_.data();
}

void VideoLayer::canvas_changed(int64_t now_ms)
{
    if (front_pending_)
        superseded_++;
    repeated_ = front_stale_ = false;
    front_pending_ = true;
    front_ms_ = last_frame_ms_ = now_ms;
    have_ = true;
}

bool VideoLayer::due(int64_t now_ms)
{
    const bool uncover = uncovering();
    return (clock_.due(now_ms) || parked_ || uncover) && (pacer_.ready(now_ms) || (force_ && uncover));
}

void VideoLayer::hide(const uint8_t *tiles)
{
    hiding_ = false;
    shown_drawn_ = g_ && drawn_;
    if (!tiles || no_hide_)
        return;
    hidden_.assign(tiles, tiles + planner_.tiles());
    hiding_ = std::find(hidden_.begin(), hidden_.end(), 1) != hidden_.end();
}

void VideoLayer::occluded(const Coverage &cov, const Shown &s)
{
    shown_drawn_ = g_ && s.drawn;
    if (!shown_drawn_ || cov.empty() || s.turned || no_hide_) {
        hiding_ = false;
        return;
    }
    hiding_ = hidden_tiles(cov, p_.w, p_.h, s.rect, &hidden_);
}

void VideoLayer::occlude(Coverage *cov, const Shown &s)
{
    /* Drawn at u_opacity, 0 until its first frame is written. */
    if (g_ && s.drawn && opaque_ && s.opacity * s.fade >= 1.0f && !s.turned)
        cov->add(box_of(s.rect));
}

bool VideoLayer::uncovering() const
{
    if (!held_n_ || !g_ || !shown_drawn_ || blocks_shown_)
        return false;
    if (!hiding_)
        return true;
    for (size_t i = 0; i < held_.size(); i++)
        if (held_[i] && !hidden_[i])
            return true;
    return false;
}

bool VideoLayer::held_differ()
{
    const uint32_t T = crk::kTileSize, cols = (p_.w + T - 1) / T;
    bool any = false;
    for (size_t i = 0; i < held_.size(); i++) {
        if (!held_[i] || (hiding_ && hidden_[i]))
            continue;
        const uint32_t x0 = (uint32_t)(i % cols) * T, y0 = (uint32_t)(i / cols) * T;
        const uint32_t w = std::min(T, p_.w - x0), h = std::min(T, atlas_h_ - y0);
        bool differs = false;
        for (uint32_t y = y0; y < y0 + h && !differs; y++) {
            const size_t off = (size_t)y * p_.w + x0;
            differs = crk::max_abs_diff(&front_[off], &shown_[off], w) > p_.dirty_threshold;
        }
        if (differs) {
            any = true;
        } else {
            held_[i] = 0;
            held_n_--;
        }
    }
    return any;
}

void VideoLayer::planned_hidden(bool whole)
{
    if (!held_n_ && !hiding_)
        return;
    held_n_ = 0;
    if (whole || !hiding_) {
        std::fill(held_.begin(), held_.end(), 0);
        return;
    }
    for (size_t i = 0; i < held_.size(); i++) {
        held_[i] = hidden_[i] ? held_plan_[i] : 0;
        held_n_ += held_[i];
    }
}

bool VideoLayer::ready(int64_t now_ms) const
{
    return have_ && now_ms - last_frame_ms_ <= p_.stall_ms;
}

bool VideoLayer::attach(Graph *g, int64_t now_ms, std::string *err)
{
    g_ = g;
    /* The scene starts from the newest frame: one not yet written, the
     * newest partly written (quiet or held tiles), or what the last scene's
     * buffer held. The first stage() writes it whole, checked like any other
     * write; a layer whose frames have stopped is not ready, so not drawn. */
    if (!front_pending_ && !planner_.quiet() && !held_n_ && shown_.size() == atlas_bytes_) {
        front_.swap(shown_);
        front_ms_ = shown_ms_;
    }
    repeated_ = front_stale_ = false;
    front_pending_ = front_.size() == atlas_bytes_ && front_ms_ >= 0;
    shown_.assign(atlas_bytes_, 0);
    shown_ms_ = -1;
    planner_.reset();
    held_.assign(planner_.tiles(), 0);
    held_n_ = 0;
    hiding_ = shown_drawn_ = false;
    buffer_stale_ = true;
    opaque_ = false;
    blocks_shown_ = parked_ = false;
    /* The block buffer is new and empty: whatever block_src_ remembers, the
     * next packing writes whole. */
    block_stale_ = true;
    first_ = true;
    refine_due_ms_ = -1;
    drawn_ = false;

    atlas_buf_ = g->buffer(TexFormat::R8, p_.w, atlas_h_, Sampling::Bilinear);
    bool good = atlas_buf_ && make_atlas_quads(g);
    if (good && p_.pan_blocks) {
        const uint32_t bw = crk::block_texels_w(p_.w), bh = crk::block_texels_h(p_.h);
        for (int k = 0; k < 2 && good; k++)
            good = (block_buf_[k] = g->buffer(TexFormat::RGBA8, bw, bh, Sampling::Nearest)) != 0;
        good = good && make_block_quads(g);
        block_bank_ = 0;
    }
    if (good) {
        set_corners();
        set_crop();
    }
    if (!good) {
        *err = p_.pan_blocks ? "video buffers, samplers or quads refused" : "video buffer, sampler or quad refused";
        detach(true);
        return false;
    }
    clock_.reset(now_ms);
    return true;
}

bool VideoLayer::make_atlas_quads(Graph *g)
{
    const float size[2] = {(float)p_.w, (float)p_.h}, zero = 0.0f;
    atlas_quad_ = g->quad(atlas_effect_, drawn_params().rect);
    /* The shared effect declares u_mask (shape_mask.h) and the renderer draws a
     * quad only once every sampler its effect declares is bound. A layer with no
     * silhouette of its own -- the HUD -- binds u_mask to the image buffer until
     * bind_sampler() swaps in the profile's mask; u_mask_on stays 0, so it is
     * never sampled. */
    return atlas_quad_ && g->turn(atlas_quad_, drawn_params().turn()) && g->texture(atlas_quad_, "u_image", atlas_buf_) &&
           g->texture(atlas_quad_, "u_mask", atlas_buf_) &&
           g->uniform(atlas_quad_, "u_size", size, 2) && g->uniform(atlas_quad_, "u_opacity", &zero, 1) &&
           g->uniform(atlas_quad_, "u_mask_on", &zero, 1) &&
           g->show(atlas_quad_, false) && g->order(atlas_quad_, order_);
}

bool VideoLayer::make_block_quads(Graph *g)
{
    const float size[2] = {(float)p_.w, (float)p_.h}, zero = 0.0f;
    block_quad_ = g->quad(block_effect_, drawn_params().rect);
    return block_quad_ && g->turn(block_quad_, drawn_params().turn()) && g->texture(block_quad_, "u_image", block_buf_[0]) &&
           g->texture(block_quad_, "u_mask", block_buf_[0]) &&
           g->uniform(block_quad_, "u_size", size, 2) && g->uniform(block_quad_, "u_opacity", &zero, 1) &&
           g->uniform(block_quad_, "u_mask_on", &zero, 1) &&
           g->show(block_quad_, false) && g->order(block_quad_, order_ + 1);
}

void VideoLayer::drop_quads()
{
    if (atlas_quad_) g_->drop_quad(atlas_quad_);
    if (block_quad_) g_->drop_quad(block_quad_);
}

void VideoLayer::drop_objects()
{
    if (!g_)
        return;
    drop_quads();
    if (atlas_buf_) g_->drop_buffer(atlas_buf_);
    for (int k = 0; k < 2; k++)
        if (block_buf_[k]) g_->drop_buffer(block_buf_[k]);
}

void VideoLayer::detach(bool drop)
{
    if (drop)
        drop_objects();
    /* A frame the packed quad showed never reached the atlas: the next scene
     * starts from it. */
    if (blocks_shown_)
        front_pending_ = true;
    g_ = nullptr;
    hiding_ = shown_drawn_ = forced_write_ = false;
    atlas_buf_ = atlas_quad_ = block_quad_ = 0;
    block_buf_[0] = block_buf_[1] = 0;
    blocks_shown_ = parked_ = false;
    drawn_ = false;
    refine_due_ms_ = -1;
    staged_ = Staged();
}

void VideoLayer::show_blocks(bool on)
{
    blocks_shown_ = on;
    if (!g_)
        return;
    show_quads(on);
}

void VideoLayer::show_quads(bool blocks)
{
    g_->show(atlas_quad_, drawn_ && !blocks);
    if (block_quad_)
        g_->show(block_quad_, drawn_ && blocks);
}

bool VideoLayer::bank_quads(int buf)
{
    return g_->texture(block_quad_, "u_image", buf) && g_->texture(block_quad_, "u_mask", buf);
}

void VideoLayer::set_opacity()
{
    const float a = opaque_ ? drawn_params().opacity * fade_ : 0.0f;
    g_->uniform(atlas_quad_, "u_opacity", &a, 1);
    if (block_quad_)
        g_->uniform(block_quad_, "u_opacity", &a, 1);
}

/* The placed rect's half size and the cluster silhouette, in scene px:
 * u_corners holds the half size and the legacy radii, u_shape the top and
 * bottom elliptical radii, u_arch the flat edges' central pull-in. The atlas
 * and packed-block quads both get the same values (shape_mask.h). */
bool VideoLayer::bind_sampler(Graph *g, const char *sampler, int buf, std::string *err)
{
    const float one = 1.0f;
    if (!g->texture(atlas_quad_, sampler, buf) || !g->uniform(atlas_quad_, "u_mask_on", &one, 1)) {
        *err = std::string("the video shader has no sampler ") + sampler;
        return false;
    }
    if (block_quad_) {
        g->texture(block_quad_, sampler, buf);
        g->uniform(block_quad_, "u_mask_on", &one, 1);
    }
    return true;
}

void VideoLayer::set_corners()
{
    const float c[4] = {(float)params.rect.w / 2.0f, (float)params.rect.h / 2.0f, (float)p_.corner_rx,
                        (float)p_.corner_ry};
    const float s[4] = {(float)p_.shape_trx, (float)p_.shape_try, (float)p_.shape_brx, (float)p_.shape_bry};
    const float a = (float)p_.shape_arch;
    const float f[4] = {(float)p_.shape_fade_top, (float)p_.shape_fade_bottom, (float)p_.shape_feather_top,
                        p_.shape_fade_black ? 1.0f : 0.0f};
    g_->uniform(atlas_quad_, "u_corners", c, 4);
    g_->uniform(atlas_quad_, "u_shape", s, 4);
    g_->uniform(atlas_quad_, "u_arch", &a, 1);
    g_->uniform(atlas_quad_, "u_fade", f, 4);
    if (block_quad_) {
        g_->uniform(block_quad_, "u_corners", c, 4);
        g_->uniform(block_quad_, "u_shape", s, 4);
        g_->uniform(block_quad_, "u_arch", &a, 1);
        g_->uniform(block_quad_, "u_fade", f, 4);
    }
}

/* The overspeed rim's phase. A raised sine, not a sawtooth: the glow breathes
 * between 55 % and 100 % of the strength the client asked for, never fully
 * off -- a rim that blinks out reads as a broken layer, not as a warning, and
 * Amap's own animation never goes dark either. The old floor of 35 % left the
 * dim half of every cycle under a fifth of full strength, which on a bright
 * map is below what anyone notices; 55 % keeps the pulse visible without
 * turning it into a steady ring. The phase comes from the renderer's clock so
 * the same frame offered twice still breathes. */
void VideoLayer::set_alert(int64_t now_ms)
{
    float s = 0.0f;
    if (p_.alert_strength && p_.alert_band && p_.alert_hz_x10) {
        const double hz = (double)p_.alert_hz_x10 / 10.0;
        /* Drop whole cycles before the sine: now_ms is a boot-relative
         * millisecond count, and a double that large loses the phase to
         * rounding within a day. */
        const int64_t period_ms = (int64_t)std::lround(1000.0 / hz);
        const double t = period_ms > 0 ? (double)(now_ms % period_ms) / 1000.0 : 0.0;
        const double pulse = 0.5 - 0.5 * std::cos(2.0 * M_PI * hz * t);
        s = (float)((double)p_.alert_strength / 255.0 * (0.55 + 0.45 * pulse));
    }
    const float a[4] = {s, (float)p_.alert_band, (float)p_.alert_bottom, 0.0f};
    g_->uniform(atlas_quad_, "u_alert", a, 4);
    if (block_quad_)
        g_->uniform(block_quad_, "u_alert", a, 4);
}

/* Live rim update from the speed feed: no new layer, no geometry change.
 * set_alert() reads p_ on every stage (the map stages ~30x/s), so the next
 * flush carries the new strength/rate; no explicit redraw is needed. */
bool VideoLayer::set_alert_params(uint32_t strength, uint32_t band, uint32_t hz_x10,
                                  uint32_t bottom)
{
    if (p_.alert_strength == strength && p_.alert_band == band && p_.alert_hz_x10 == hz_x10 &&
        p_.alert_bottom == bottom)
        return true;
    p_.alert_strength = strength;
    p_.alert_band = band;
    p_.alert_hz_x10 = hz_x10;
    p_.alert_bottom = bottom;
    return true;
}

void VideoLayer::set_crop()
{
    /* Centre crop ("cover"): the frame keeps its own aspect, scaled up until
     * it fills the quad, with the overflow cut equally at both ends. u_crop
     * maps the quad's v_uv into that frame-space sub-rect. The silhouette
     * mask keeps sampling v_uv, so the outline and its feather never move.
     * Both quads get the same numbers: switching to the packed fast-motion
     * path must not jump the picture. */
    float c[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    if (p_.fit == 1 && p_.w && p_.h && params.rect.w > 0 && params.rect.h > 0) {
        const double fa = (double)p_.w / (double)p_.h;
        const double qa = (double)params.rect.w / (double)params.rect.h;
        if (fa > qa) {          /* frame wider: cut its left and right */
            c[0] = (float)(qa / fa);
            c[2] = (1.0f - c[0]) * 0.5f;
        } else {                /* frame taller: cut its top and bottom */
            c[1] = (float)(fa / qa);
            c[3] = (1.0f - c[1]) * 0.5f;
        }
    }
    g_->uniform(atlas_quad_, "u_crop", c, 4);
    if (block_quad_)
        g_->uniform(block_quad_, "u_crop", c, 4);
}

void VideoLayer::arrange(bool drawn, int32_t order)
{
    order_ = order;
    if (!g_)
        return;
    drawn_ = drawn;
    show_blocks(blocks_shown_);
    g_->order(atlas_quad_, order);
    if (block_quad_)
        g_->order(block_quad_, order + 1);
}

void VideoLayer::place()
{
    if (!g_)
        return;
    g_->place(atlas_quad_, drawn_params().rect);
    g_->turn(atlas_quad_, drawn_params().turn());
    if (block_quad_) {
        g_->place(block_quad_, drawn_params().rect);
        g_->turn(block_quad_, drawn_params().turn());
    }
    set_corners();
    set_crop();   /* the quad's ratio may have changed */
    set_opacity();
}

Stage VideoLayer::stage(int64_t now_ms)
{
    staged_ = Staged();
    if (!g_ || !drawn_)
        return Stage::Idle;
    /* Quiet tiles due to settle are written from front_, still the newest
     * frame, when no newer one waits; the packed quad gives way to the exact
     * atlas when no newer frame needed it for kRefineMs. */
    const int64_t settle_ms = planner_.settle_due_ms();
    const bool settle = !front_pending_ && settle_ms >= 0 && now_ms >= settle_ms;
    const bool refine = blocks_shown_ && !front_pending_ && now_ms >= refine_due_ms_;
    /* Held tiles no longer hidden go now, whatever the frame clock. */
    const bool uncover = uncovering();
    if (!(front_pending_ || settle || refine || uncover) || (!clock_.due(now_ms) && !parked_ && !uncover))
        return Stage::Idle;
    const bool paced = pacer_.ready(now_ms);
    if (!paced && !(force_ && uncover)) {
        held_budget_++;
        return Stage::Idle;
    }
    /* A forced write (compositor.h) hides nothing. With packed blocks it is
     * the newest frame packed, the atlas hidden until a write the budget
     * allows brings it back exact; without, every changed tile, the held
     * ones with it. */
    forced_write_ = !paced;
    if (forced_write_) {
        /* Held tiles the newest frame no longer differs from past the
         * threshold are as the planner leaves quiet ones: no write. */
        if (!held_differ()) {
            forced_write_ = false;
            return Stage::Idle;
        }
        hiding_ = false;
        if (p_.pan_blocks && !first_)
            return stage_blocks(now_ms, front_pending_);
    }
    return stage_exact(now_ms, front_pending_);
}

/* The plan's rectangles go into the one buffer in place; the compositor's
 * one flush then shows them, so the cluster never shows a frame half
 * written. setData's bytes travel raw in the flush: what the budget
 * charges. A new frame whose exact write costs more than the packed one and
 * more than the budget allows at that moment goes packed instead, except
 * the layer's first frame in a scene: that goes whole and exact, its bytes
 * charged as debt. */
Stage VideoLayer::stage_exact(int64_t now_ms, bool fresh)
{
    /* A repeat of the picture last staged: its plan would find what that
     * picture's found, nothing to write, unless tiles are due to settle. */
    const int64_t settle_ms = planner_.settle_due_ms();
    const bool uncover = uncovering();
    if (fresh && repeated_ && !uncover &&
        (blocks_shown_ || (opaque_ && !buffer_stale_ && (settle_ms < 0 || now_ms < settle_ms)))) {
        repeated_ = false;
        (planner_.quiet() ? quiet_ : same_)++;
        if (!blocks_shown_)
            shown_ms_ = front_ms_;
        front_pending_ = false;
        return Stage::Idle;
    }
    repeated_ = false;
    const bool refine = blocks_shown_;
    const uint8_t *hidden = hiding_ ? hidden_.data() : nullptr;
    if (hidden)
        held_plan_.assign(planner_.tiles(), 0);
    const UploadPlan p = planner_.plan(shown_.data(), front_.data(), now_ms, hidden, hidden ? held_plan_.data() : nullptr);
    hidden_tiles_ += p.hidden_tiles;
    if (p.rects.empty() && opaque_ && !refine && !buffer_stale_) {
        planned_hidden(false);
        if (uncover)
            uncovers_++;
        if (fresh)
            (p.quiet_tiles ? quiet_ : same_)++;
        shown_ms_ = front_ms_;   /* the buffer is front_ to within the threshold */
        front_pending_ = false;
        return Stage::Idle;
    }
    /* Whole: a plan of most tiles, or a buffer a failed write (or a new
     * scene) left unlike shown_. */
    const bool whole = p.whole || buffer_stale_;
    const size_t raw = whole ? front_.size() : p.bytes;
    if (fresh && !first_ && p_.pan_blocks && raw > packed_.size() && pacer_.allowance() < (int64_t)raw) {
        planner_.reset();   /* the atlas is not written: no tile of it is left quiet */
        /* Nor are the held ones written: they stay held, with the hidden
         * tiles this plan found changed. */
        for (size_t i = 0; hidden && i < held_.size(); i++)
            if (hidden_[i] && held_plan_[i] && !held_[i]) {
                held_[i] = 1;
                held_n_++;
            }
        return stage_blocks(now_ms, fresh);
    }
    settled_ += p.settled_tiles;
    const std::vector<PixelRect> all{PixelRect{0, 0, p_.w, atlas_h_}};
    staged_.kind = Kind::Exact;
    staged_.fresh = fresh;
    staged_.offered_ms = front_ms_;
    staged_.whole = whole;
    staged_.refine = refine;
    staged_.raw = raw;
    staged_.rects = whole ? all : p.rects;
    bool written = true;
    staged_.accepted = crk::write_rects(
        front_.data(), p_.w, 1, staged_.rects, &rect_scratch_,
        [this](const uint8_t *px, const PixelRect &r) { return g_->write(atlas_buf_, r.x, r.y, r.w, r.h, px); },
        &written);
    if (!written) {
        refused_++;
        return Stage::Failed;
    }
    /* A failed flush makes the next write whole, and until it goes the
     * target holds or the packed quad shows: the held tiles can be taken as
     * written now. */
    planned_hidden(whole);
    if (uncover)
        uncovers_++;
    if (!opaque_) {
        opaque_ = true;   /* undone in committed() if the flush fails */
        set_opacity();
    }
    parked_ = false;
    set_alert(now_ms);   /* this flush's phase */
    show_blocks(refine ? false : blocks_shown_);
    return Stage::Wrote;
}

/* front_ packed in 4x4 colour blocks (block_pack.h) and written into the
 * block buffer. A whole packing fills the bank not shown, which the flush
 * then shows; a refusal leaves the shown bank and quad as they were. While
 * the blocks are what shows and the packing of the newest frame differs
 * from what that bank holds in only part of its blocks, only those blocks
 * are written, in place, like the atlas's tiles: the packing's own
 * quantisation absorbs the decoder's noise, so a block whose packed bytes
 * did not change cannot change what the cluster shows either, and the
 * bytes a whole packing would have resent are budget the moving frames can
 * spend. */
Stage VideoLayer::stage_blocks(int64_t now_ms, bool fresh)
{
    crk::pack_blocks(front_.data(), p_.w, p_.h, packed_.data(), kPackThreads);
    staged_ = Staged();
    staged_.kind = Kind::Blocks;
    staged_.fresh = fresh;
    staged_.offered_ms = front_ms_;
    staged_.was_shown = blocks_shown_;
    staged_.was_parked = parked_;
    const uint32_t bw = crk::block_texels_w(p_.w), bh = crk::block_texels_h(p_.h);
    bool whole = block_stale_ || block_src_.size() != packed_.size();
    if (!whole) {
        const UploadPlan bp = block_planner_.plan(block_src_.data(), packed_.data(), now_ms);
        if (bp.rects.empty()) {
            /* No packed byte differs: the packing's quantisation absorbed
             * the frame's change, so nothing there is to write. */
            (bp.quiet_tiles ? quiet_ : same_)++;
            front_pending_ = false;
            return Stage::Idle;
        }
        whole = bp.whole;
        if (!whole)
            staged_.rects = bp.rects;
    }
    if (whole) {
        staged_.rects.assign(1, PixelRect{0, 0, bw, bh});
        staged_.next_bank = 1 - block_bank_;   /* the whole packing fills the bank not shown */
    } else {
        staged_.next_bank = block_bank_;       /* an incremental write goes in place */
    }
    staged_.whole = whole;
    staged_.raw = 0;
    for (const PixelRect &r : staged_.rects)
        staged_.raw += (size_t)r.w * r.h * 4;
    bool written = true;
    staged_.accepted = crk::write_rects(
        packed_.data(), bw, 4, staged_.rects, &rect_scratch_,
        [this](const uint8_t *px, const PixelRect &r) {
            return g_->write(block_buf_[staged_.next_bank], r.x, r.y, r.w, r.h, px);
        }, &written);
    if (!written) {
        refused_++;
    if (written)
        written = bank_quads(block_buf_[staged_.next_bank]);
    if (!written)
        return Stage::Failed;
    }
    if (whole && !g_->texture(block_quad_, "u_image", block_buf_[staged_.next_bank])) {
        refused_++;
        return Stage::Failed;
    }
    if (!opaque_) {
        opaque_ = true;
        set_opacity();
    }
    parked_ = false;   /* the stale atlas is hidden in this flush */
    set_alert(now_ms);
    show_blocks(true);
    return Stage::Wrote;
}

void VideoLayer::committed(bool ok, int64_t now_ms)
{
    const Staged s = staged_;
    staged_ = Staged();
    const bool forced = forced_write_;
    forced_write_ = false;
    if (s.kind != Kind::None && ok) {
        /* After a forced write nothing is hidden until a write the budget
         * allowed has gone: it started from a positive allowance, so the
         * forced write's debt was repaid. */
        if (forced) {
            no_hide_ = true;
            forced_++;
        } else {
            no_hide_ = false;
        }
    }
    if (s.kind == Kind::None)
        return;
    /* A failed update is retried with the newest frame: packed blocks at the
     * next deadline, an exact write as soon as the budget allows. */
    clock_.sent(now_ms);
    if (!ok) {
        failed_++;
        pacer_.spend(s.accepted);
        if (s.kind == Kind::Blocks) {
            bank_quads(block_buf_[block_bank_]);
            /* Part of the write may be in the bank, unflushed or half sent:
             * the shown bank no longer holds what block_src_ remembers, so
             * the next packing is whole. */
            block_stale_ = true;
            parked_ = s.was_parked;
            show_blocks(s.was_shown);
        } else {
            /* Part of front_ may be in the buffer, unflushed: the next write
             * is whole, and until it goes the target holds its flushes
             * (holds_flush), so the cluster keeps showing the last frame
             * and never a half-written one. The packed quad keeps showing
             * if it was. */
            buffer_stale_ = true;
            parked_ = !s.refine;
            show_blocks(s.refine ? true : blocks_shown_);
            /* A settle write that failed still has a frame to show: the next
             * deadline writes it whole. */
            if (!s.refine)
                front_pending_ = true;
        }
        if (shown_ms_ < 0 && !blocks_shown_) {
            opaque_ = false;
            set_opacity();
        }
        return;
    }
    if (s.fresh) {
        sent_++;
        age_ms_ += (uint64_t)std::max<int64_t>(0, now_ms - s.offered_ms);
    }
    bytes_ += s.raw;
    pacer_.spend(s.raw);
    if (s.kind == Kind::Blocks) {
        block_bank_ = s.next_bank;
        /* block_src_ becomes what the shown bank holds: the whole packing,
         * or its rectangles. */
        if (s.whole)
            block_src_.assign(packed_.begin(), packed_.end());
        else
            crk::copy_rects(block_src_.data(), packed_.data(), crk::block_texels_w(p_.w), 4, s.rects);
        block_planner_.reset();
        block_stale_ = false;
        refine_due_ms_ = now_ms + kRefineMs;
        packed_writes_++;
        front_pending_ = false;   /* buffer_stale_ stays: the atlas still needs a whole write */
        return;
    }
    buffer_stale_ = false;
    first_ = false;
    /* shown_ is what the buffer holds: all of front_, or front_ in the
     * written rectangles; front_ stays the newest frame while quiet tiles
     * are left (planner_.quiet()). */
    if (s.whole) {
        shown_.swap(front_);
        front_stale_ = true;
        planner_.reset();
        whole_writes_++;
    } else {
        crk::copy_rects(shown_.data(), front_.data(), p_.w, 1, s.rects);
        partial_writes_++;
    }
    if (s.refine) {
        refine_due_ms_ = -1;
        refines_++;
    }
    rects_ += s.rects.size();
    shown_ms_ = front_ms_;
    front_pending_ = false;
}

int64_t VideoLayer::wake_in_ms(int64_t now_ms) const
{
    if (!g_ || !drawn_ || !front_pending_)
        return -1;
    const int64_t w = clock_.ms_until_due(now_ms);
    return w > 0 ? w : -1;
}

WriteStats VideoLayer::write_stats() const
{
    WriteStats w;
    w.frames = sent_;
    w.age_ms = age_ms_;
    w.bytes = bytes_;
    w.failed = failed_;
    w.holds = held_budget_;
    return w;
}

std::string VideoLayer::stats() const
{
    char b[400];
    std::snprintf(b, sizeof b,
                  "%s%llu sent, %llu unchanged, %llu within threshold, %llu superseded, %llu settled, %llu failed "
                  "(%llu refused), %llu KB, %llu whole, %llu partial, %llu rects, %llu packed, %llu back to exact, "
                  "%llu budget holds",
                  source_ ? "drawn by the target's composite; " : "", (unsigned long long)sent_,
                  (unsigned long long)same_, (unsigned long long)quiet_,
                  (unsigned long long)superseded_, (unsigned long long)settled_, (unsigned long long)failed_,
                  (unsigned long long)refused_, (unsigned long long)(bytes_ / 1024),
                  (unsigned long long)whole_writes_, (unsigned long long)partial_writes_, (unsigned long long)rects_,
                  (unsigned long long)packed_writes_, (unsigned long long)refines_,
                  (unsigned long long)held_budget_);
    if (!hidden_tiles_)
        return b;
    char h[96];
    std::snprintf(h, sizeof h, ", %llu tiles left hidden, %llu uncovered (%llu forced)",
                  (unsigned long long)hidden_tiles_, (unsigned long long)uncovers_, (unsigned long long)forced_);
    return std::string(b) + h;
}

}  // namespace crs
