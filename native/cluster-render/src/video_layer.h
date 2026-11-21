/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* A video layer: decoded 4:2:0 frames, such as a CarPlay map, drawn with
 * these upload rules:
 *
 * - one persistent R8 buffer holding the frame's Y, U and V planes as an
 *   atlas (yuv_atlas.h), turned into colour by the renderer's GPU, with one
 *   sampler, made when the scene is: no texture or sampler per frame;
 * - each update writes only the 64x64 tiles that differ visibly from what
 *   the buffer holds (the noise filter and settle time, dirty_tiles.h), the
 *   whole atlas when most do, in place with setData;
 * - fast motion whose exact write the byte budget cannot cover at once goes
 *   as 4x4 colour blocks into a second persistent RGBA8 buffer drawn by a
 *   second quad (block_pack.h), and the exact atlas comes back with the next
 *   update the budget covers, or kRefineMs after the last packed one. While
 *   the blocks are what shows, a packed write carries only the blocks whose
 *   packed bytes differ from what the shown bank holds, in place like the
 *   atlas's tiles: the packing's own quantisation absorbs the decoder's
 *   noise, so a block whose packed bytes did not change cannot change what
 *   the cluster shows, and the bytes a whole packing would have resent are
 *   budget the moving frames can spend. A whole packing (the first after the
 *   scene is made, one after a failed write, or one the blocks' own dirty
 *   plan says is most of them) fills the bank not shown, which the flush
 *   then shows; a failed write leaves the shown bank suspect, and the next
 *   one is whole;
 * - updates go on the frame clock's grid (frame_clock.h) and within the
 *   service's one byte budget (upload_pacer.h), shared by every layer;
 * - only the newest frame waits: a frame not yet written is replaced by each
 *   newer one, so the picture skips ahead and memory stays four atlases, a
 *   rectangle scratch and, with packed blocks, the packing;
 * - setData and the flush are checked: on a refusal the newest frame stays
 *   pending and the next write is whole.
 *
 * The target's scene carries every layer, so stage() writes and the
 * compositor flushes once for all of them; committed() then settles the
 * flush's outcome: what it wrote is shown, or after a refusal the next write
 * is whole. Frames come from a client (offer). */
#ifndef CRS_VIDEO_LAYER_H
#define CRS_VIDEO_LAYER_H

#include "layer.h"

namespace crs {

struct VideoParams {
    uint32_t w = 1088, h = 480;      /* the frame's size; the atlas is w x h*3/2 */
    uint32_t level_bits = 2;         /* round_levels (yuv_atlas.h); 0: exact */
    uint32_t dirty_threshold = 8;    /* dirty_tiles.h; 0: every difference */
    int dirty_settle_ms = 1000;      /* 0: never */
    uint32_t fps = 30;               /* updates a second at most; 0: no clock */
    bool pan_blocks = true;          /* packed fast motion; needs h a multiple of 4 */
    int stall_ms = 6000;             /* no frame for this long: not ready */
    uint32_t corner_rx = 0, corner_ry = 0;   /* the quad's rounded corners, scene
        px (the placed rect's, u_corners in the atlas and block effects; 0: square) */
    uint32_t shape_trx = 0, shape_try = 0;   /* cluster silhouette: top corners'
        elliptical radii, scene px. shape_bottom_* the bottom corners'. All
        zero: the legacy corner_rx/ry rounded rectangle. */
    uint32_t shape_brx = 0, shape_bry = 0;
    uint32_t shape_arch = 0;                /* flat top/bottom pulled in at the
        centre by this many scene px (0: straight edges) */
    uint32_t shape_fade_top = 0, shape_fade_bottom = 0;   /* the inner arc's
        top and bottom falloff, quad px (shape_mask.h u_fade; 0: shipped
        bands). A small top value lets the phone's cards at the frame's top
        through while keeping the bezel edge soft. */
    uint32_t shape_feather_top = 0;         /* the inner arc's upper half's
        own ellipse feather, quad px (shape_mask.h u_fade.z; 0: the shipped
        feather). The shipped feather dissolves the top edge over ~140 px,
        which hid the phone's cards. */
    uint32_t fit = 0;                       /* 0: stretch the frame to the quad;
        1: centre crop (cover), keeping the frame's own aspect */
    uint32_t shape_fade_black = 0;          /* the bottom falloff darkens the
        picture instead of fading its alpha (shape_mask.h u_fade.w) */
    /* The overspeed rim (shape_mask.h cluster_alert): a breathing red glow
     * along the inner arc's contour. Only the panel map's arc layer carries
     * one; every other layer sends zeros and keeps its pixels untouched. */
    uint32_t alert_strength = 0;            /* 0..255: peak mix towards red */
    uint32_t alert_band = 0;                /* ring width inside the contour,
        quad px; 0: no rim */
    uint32_t alert_hz_x10 = 0;              /* breaths a second, x10 (12 = 1.2 Hz) */
    uint32_t alert_bottom = 0;              /* quad px at the bottom the rim
        fades out over, so it never runs into the speed pod and the trip
        dial; 0: the rim follows the picture all the way down */
};

class VideoLayer : public Layer {
public:
    /* The packed quad gives way to the exact atlas once no update has needed
     * it for this long, and the packing runs on this many threads (the
     * caller's and two more; MGU has four cores). */
    static const int64_t kRefineMs = 250;
    static const unsigned kPackThreads = 3;

    VideoLayer(uint32_t id, int target, uint64_t seq, crk::UploadPacer &pacer, int atlas_effect, int block_effect,
               const VideoParams &p, int64_t now_ms);
    const char *kind() const override { return "video"; }
    static const char *size_error(uint32_t w, uint32_t h);
    size_t frame_bytes() const { return atlas_bytes_; }

    /* A frame's atlas, frame_bytes() long; its levels are rounded on the
     * way in. Replaces a frame not yet written. */
    void offer(const uint8_t *atlas, int64_t now_ms);
    /* A frame that is the last one offered again, byte for byte: staged,
     * counted and kept live as that frame would be, with nothing to copy and
     * no plan to make unless tiles are due to settle. */
    void repeat(int64_t now_ms);

    bool ready(int64_t now_ms) const override;
    bool attach(Graph *g, int64_t now_ms, std::string *err) override;
    /* An r8 silhouette bound as the picture's alpha. Both the exact atlas
     * quad and the packed fast-motion quad must sample it, or the outline
     * would flicker whenever the renderer switches between them. */
    bool bind_sampler(Graph *g, const char *sampler, int buf, std::string *err);
    int drawable(uint32_t part) const override { return part ? 0 : atlas_quad_; }
    void detach(bool drop) override;
    void arrange(bool drawn, int32_t order) override;
    void place() override;
    bool set_alert_params(uint32_t strength, uint32_t band, uint32_t hz_x10,
                          uint32_t bottom) override;
    Stage stage(int64_t now_ms) override;
    void committed(bool ok, int64_t now_ms) override;
    size_t staged_bytes() const override { return staged_.raw; }
    bool holds_flush() const override { return parked_ && drawn_; }
    int64_t wake_in_ms(int64_t now_ms) const override;
    std::string stats() const override;
    WriteStats write_stats() const override;
    size_t buffer_bytes() const override
    {
        return g_ ? atlas_bytes_ + (p_.pan_blocks ? 2 * packed_.size() : 0) : 0;
    }
    bool fades() const override { return true; }

protected:
    void faded() override
    {
        if (g_)
            set_opacity();
    }

private:
    enum class Kind { None, Exact, Blocks };
    /* A write staged into the scene, awaiting the flush's outcome. */
    struct Staged {
        Kind kind = Kind::None;
        bool fresh = false, whole = false, refine = false, was_shown = false, was_parked = false;
        int next_bank = 0;
        size_t raw = 0, accepted = 0;
        int64_t offered_ms = 0;   /* when its frame was offered */
        std::vector<crk::PixelRect> rects;
    };

    Stage stage_exact(int64_t now_ms, bool fresh);
    Stage stage_blocks(int64_t now_ms, bool fresh);
    void show_blocks(bool on);
    void set_opacity();
    void set_corners();
    /* u_alert for this instant. The client sends how strong and how fast, the
     * renderer owns the phase, so the glow keeps its rhythm across a repeated
     * frame and needs no bytes on the wire. */
    void set_alert(int64_t now_ms);
    void set_crop();
    void drop_objects();

    VideoParams p_;
    int atlas_effect_, block_effect_;
    size_t atlas_bytes_;
    uint32_t atlas_h_;
    crk::UploadPlanner planner_;   /* each update against shown_, and its quiet tiles */
    crk::UploadPlanner block_planner_;  /* packed bytes against block_src_ (block_pack.h) */
    crk::FrameClock clock_;

    /* The newest frame, not yet written while front_pending_; shown_ is what
     * the buffer holds, the reference the next frame is diffed against, and
     * outlives the scene so the next one starts from it. */
    std::vector<uint8_t> front_, shown_, rect_scratch_;
    bool front_pending_ = false;
    /* repeated_: front_ waits as a repeat of the picture last staged.
     * front_stale_: a whole write swapped the newest frame into shown_. */
    bool repeated_ = false, front_stale_ = false;
    int64_t front_ms_ = -1, shown_ms_ = -1, last_frame_ms_ = -1;
    bool have_ = false;

    int atlas_buf_ = 0, atlas_quad_ = 0;
    int block_buf_[2] = {0, 0}, block_quad_ = 0;
    int block_bank_ = 0;
    /* parked_: a failed exact write left the atlas unlike any frame; the
     * target holds its flushes until the next whole write. first_: the
     * scene's first write is still to go. */
    bool blocks_shown_ = false, buffer_stale_ = false, opaque_ = false, parked_ = false, first_ = false;
    /* block_src_ is the packed bytes the shown bank holds; a whole packing
     * fills it, an incremental one updates its rectangles. block_stale_:
     * the bank may not hold block_src_ (the scene was made again, or a
     * write failed), so the next packing is whole. */
    std::vector<uint8_t> block_src_, packed_;
    bool block_stale_ = true;
    int64_t refine_due_ms_ = -1;
    Staged staged_;

    uint64_t age_ms_ = 0;   /* the sent frames' ages at their flush, summed */
    uint64_t sent_ = 0, same_ = 0, quiet_ = 0, superseded_ = 0, settled_ = 0, failed_ = 0, refused_ = 0,
             bytes_ = 0, whole_writes_ = 0, partial_writes_ = 0, rects_ = 0, packed_writes_ = 0, refines_ = 0,
             held_budget_ = 0;
};

}  // namespace crs

#endif
