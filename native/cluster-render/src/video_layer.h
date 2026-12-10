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
 *   one is whole; with always_packed the atlas is never written or shown:
 *   each update is planned as an exact one would be (the noise filter,
 *   settle time and tiles), and only the 4x4 blocks in its tiles that pack
 *   otherwise than what the packed buffer holds are packed and written, in
 *   place in one buffer (the whole buffer for a scene's first write, or
 *   after a failed one), so a still map writes nothing;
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
 * is whole. Frames come from a client (offer).
 *
 * Hidden tiles (occlusion.h). Each tick before stage() the compositor
 * tells the layer what the next flush shows opaquely above it (occluded();
 * a composite's tiles are given by hide()), and so which of its atlas tiles
 * are wholly under opaque layers. Those are not written while they
 * stay hidden; the buffer keeps what it held there. A hidden tile that has
 * come to differ from the frame past the threshold is held: once it is no
 * longer hidden (the layer above moved, went, turned translucent or
 * faded, or this one moved), it must be written before any flush shows it.
 * The layer is then uncovering(): its next stage() plans and writes, its
 * frame clock notwithstanding, every visible tile that differs, held ones
 * included, and until that write goes the compositor holds the change that
 * uncovers them back (compositor.h); a forced write (force()) hides
 * nothing. While the packed quad shows, the atlas is not drawn and nothing
 * is uncovered; the write that brings the atlas back is planned
 * with the tiles hidden then. A whole write (the first in a scene, or after
 * a failed one) writes hidden tiles too. With no tile hidden the layer
 * writes exactly as without any of this.
 *
 * A target with several videos draws them through one composite
 * (video_composite.h): each client video is then a source, with no objects
 * in the scene; it keeps its newest frame for the composite to take, and
 * goes back to drawing itself, its newest frame written whole, once the
 * display holds every video's buffers separately again (compositor.h). */
#ifndef CRS_VIDEO_LAYER_H
#define CRS_VIDEO_LAYER_H

#include "layer.h"
#include "occlusion.h"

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
    /* Every write packed, the first and a still picture's too, never the
     * exact atlas; needs pan_blocks (without, off). */
    bool always_packed = false;
};

class VideoLayer : public Layer {
public:
    /* The packed quad gives way to the exact atlas once no update has needed
     * it for this long, and the packing runs on this many threads (the
     * caller's and two more; MGU has four cores). */
    static const int64_t kRefineMs = 250;
    static const unsigned kPackThreads = 3;
    /* always_packed: rects a write at most, fewer than an exact write can
     * take (1088x480: 204 tiles, up to 152 before it goes whole). */
    static const size_t kPackedRects = 64;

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

    const VideoParams &video() const { return p_; }

    /* The atlas tiles (row by row, planner's) the next flush shows wholly
     * under opaque layers, given each tick before stage(); null: none. */
    void hide(const uint8_t *tiles);
    /* Called each tick before stage() with the coverage of the layers drawn
     * above it (occlusion.h): hides what that covers. */
    void occluded(const Coverage &cov, const Shown &s) override;
    /* Adds what it draws opaquely, as the next flush shows it. */
    void occlude(Coverage *cov, const Shown &s) override;
    /* Held tiles are no longer hidden: the next flush must carry them. */
    bool uncovering() const override;
    /* Its first frame written (a composite's source: the composite's). */
    bool on_display() const override { return opaque_ || source_; }
    /* The next stage() writes what uncovering() needs whatever the budget
     * allows (charged as any write), for an uncover the compositor cannot
     * hold back (compositor.h). Such a write hides nothing: with packed
     * blocks it is the newest frame packed (the exact atlas comes back with
     * a write the budget allows), without them every changed tile; and it
     * does not go when no tile it uncovers differs from the newest frame
     * past the threshold. The
     * layer hides no tile again until a write the budget allowed (so from a
     * positive allowance: the forced write's debt repaid) has gone. */
    void force(bool on) { force_ = on; }
    /* It hides tiles, or holds tiles a write left unwritten under cover. */
    bool holds_tiles() const { return hiding_ || held_n_ > 0; }
    /* The tiles hidden this tick; null: none. */
    const uint8_t *hidden_mask() const { return hiding_ ? hidden_.data() : nullptr; }

    /* A source of its target's composite (video_composite.h): detached, its
     * newest frame in newest(). direct() makes it a layer of its own again,
     * before it is attached: its newest frame then goes whole. */
    void to_source();
    void direct();
    bool source() const { return source_; }
    /* The newest frame, frame_bytes() long; null before the first. */
    const uint8_t *newest() const { return have_ ? front_.data() : nullptr; }
    /* A source's frame or repeat waits for the composite, and whether it is
     * a frame (not a repeat). took(): the composite has taken it. */
    bool waiting() const { return front_pending_; }
    bool fresh() const { return front_pending_ && !repeated_; }
    void took() { front_pending_ = repeated_ = false; }
    /* A source's copy of what the composite last took from it, frame_bytes()
     * long, which its next frame is compared with. */
    uint8_t *taken();

protected:
    void faded() override
    {
        if (g_)
            set_opacity();
    }

    /* The quads drawing the buffers: one over params.rect for the atlas and
     * one for the packed blocks. The composite draws one pair a source. */
    virtual bool make_atlas_quads(Graph *g);
    virtual bool make_block_quads(Graph *g);
    virtual void drop_quads();
    /* Shows the atlas quads, or with blocks the packed ones, where drawn. */
    virtual void show_quads(bool blocks);
    /* The packed quads sample buf. */
    virtual bool bank_quads(int buf);
    virtual void set_opacity();

    /* The composite's frame, composed in place: the newest frame, whole
     * (black before the first). canvas_changed(): it changed, and waits to
     * be written as an offered frame would. */
    uint8_t *canvas();
    void canvas_changed(int64_t now_ms);
    /* A write may go now: the frame clock is due (or a whole rewrite is, or
     * held tiles are uncovered) and the budget allows one. */
    bool due(int64_t now_ms);
    /* Milliseconds until the frame clock is due; 0 or less: it is. */
    int64_t clock_wait_ms(int64_t now_ms) const { return clock_.ms_until_due(now_ms); }

    VideoParams p_;
    int atlas_effect_, block_effect_;
    int atlas_buf_ = 0;
    int block_buf_[2] = {0, 0};
    int block_bank_ = 0;
    bool blocks_shown_ = false, opaque_ = false;

private:
    enum class Kind { None, Exact, Blocks };
    /* A write staged into the scene, awaiting the flush's outcome. */
    struct Staged {
        Kind kind = Kind::None;
        bool fresh = false, whole = false, refine = false, was_shown = false, was_parked = false;
        bool packed = false;   /* an exact plan written as packed blocks (always_packed) */
        int next_bank = 0;
        size_t raw = 0, accepted = 0;
        int64_t offered_ms = 0;   /* when its frame was offered */
        std::vector<crk::PixelRect> rects;
    };

    Stage stage_exact(int64_t now_ms, bool fresh);
    Stage stage_blocks(int64_t now_ms, bool fresh);
    size_t write_packed(const std::vector<crk::PixelRect> &rects, bool whole, bool fill, bool *written);
    void show_blocks(bool on);
    void set_corners();
    /* u_alert for this instant. The client sends how strong and how fast, the
     * renderer owns the phase, so the glow keeps its rhythm across a repeated
     * frame and needs no bytes on the wire. */
    void set_alert(int64_t now_ms);
    void set_crop();
    void drop_objects();
    /* Whether a held tile no longer hidden differs from the newest frame past
     * the threshold; those that do not are held no more. */
    bool held_differ();
    /* After a plan with the tiles hidden_: what the buffer will hold. */
    void planned_hidden(bool whole);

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

    int atlas_quad_ = 0, block_quad_ = 0;
    /* parked_: a failed exact write left the atlas unlike any frame; the
     * target holds its flushes until the next whole write. first_: the
     * scene's first write is still to go. source_: drawn by the composite. */
    bool buffer_stale_ = false, parked_ = false, first_ = false, source_ = false;
    /* block_src_ is the packed bytes the shown bank holds; a whole packing
     * fills it, an incremental one updates its rectangles. block_stale_:
     * the bank may not hold block_src_ (the scene was made again, or a
     * write failed), so the next packing is whole. */
    std::vector<uint8_t> block_src_, packed_;
    bool block_stale_ = true;
    std::vector<uint8_t> block_mask_, block_scratch_;   /* always_packed's blocks to write, packed */
    /* hidden_: the tiles hidden this tick (hiding_: any is). held_: tiles a
     * plan left unwritten under cover that differ from the frame past the
     * threshold (held_n_ of them); held_plan_ the last plan's. */
    std::vector<uint8_t> hidden_, held_, held_plan_;
    /* shown_drawn_: drawn as the last occlusion took it. forced_write_: the
     * write staged went past the budget; no_hide_: one did, and since then
     * no write the budget allowed has gone. */
    bool hiding_ = false, force_ = false, shown_drawn_ = false;
    bool forced_write_ = false, no_hide_ = false;
    uint32_t held_n_ = 0;
    uint64_t hidden_tiles_ = 0, uncovers_ = 0, forced_ = 0;
    int64_t refine_due_ms_ = -1;
    Staged staged_;

    uint64_t age_ms_ = 0;   /* the sent frames' ages at their flush, summed */
    uint64_t sent_ = 0, same_ = 0, quiet_ = 0, superseded_ = 0, settled_ = 0, failed_ = 0, refused_ = 0,
             bytes_ = 0, whole_writes_ = 0, partial_writes_ = 0, rects_ = 0, packed_writes_ = 0, refines_ = 0,
             held_budget_ = 0;
};

}  // namespace crs

#endif
