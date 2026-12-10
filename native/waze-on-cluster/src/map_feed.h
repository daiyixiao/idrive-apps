// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* MapFeed: the decoded map as a video layer of the shared cluster renderer
 * (cluster-render, its PROTOCOL.md), and what the Waze app is told about it.
 *
 * One video layer, class content and contending with the stock map, on the
 * target the map goes to: `map` (the native central-map slot 0x100, whose
 * 1088x480 scene the map fills) unless a control start chose another; on a
 * whole-panel or HUD target it is the centred map area (map_geometry.h).
 * The renderer draws every frame the way waze-on-cluster always has (one
 * persistent R8 atlas written in changed tiles, packed fast motion, the
 * frame clock, newest frame only) within the budget all its clients share,
 * and maps the slot from the first frame the visible layer has. The layer
 * is visible while CarPlay's cluster stream is live, not frozen and shows a
 * picture (set_stream, freeze_watch.h): hidden, the renderer lets the slot
 * go and the stock map comes back. stall_ms, which releases the slot once
 * the frames stop that long, is only a backstop, since how often a static
 * map sends a frame depends on the phone (one about every ten seconds,
 * another about 30 a second).
 *
 * Only what the renderer needs goes: a frame whose picture is the last one
 * again goes as a repeat (the client's), and nothing goes while the layer
 * is hidden or the renderer is not reachable. The newest frame not sent is
 * held, and goes with the next frame or repeat; when the layer shows again
 * it goes (or a repeat of the last one sent) before the layer is made
 * visible, so the renderer never draws an older picture first. A new
 * layer (another target) starts from a copy of the old one's newest. A
 * layer that scales (the HUD's) keeps the newest picture whole, scales it
 * once, at most video.fps a second, and sends a repeat as a repeat of its
 * last scaled frame.
 *
 * The app's status line follows the stream, the layer and its target: idle
 * until the first frame or while the stream is not live, idle with kWaiting
 * while the stream's picture is blank, frozen while the stream is, starting
 * while the slot is asked for or held by the stock map and while the
 * renderer starts, showing with the frames handed over a second, error when
 * the renderer refused the layer or stays unreachable. Showing, and idle
 * while the stream is live, carry the stream's own reason (stream_health.h:
 * the stream lost) when it has one, in place of kWaiting.
 *
 * Hosted: while a scene on another target hosts the feed's target
 * (cluster-render PROTOCOL.md "host"), the layer is there instead, where its
 * part lands in the host's rect (host_crop), and nothing is on the feed's
 * own target, so the renderer lets
 * that slot go. Its frames are the part of the picture the host's src
 * covers (host_crop), scaled on the head unit to at most the rect's size by
 * the scaling worker, as the HUD's are: one decode, one upload, of that part
 * only. Hidden by the host, there is no layer at all and nothing goes to the
 * renderer; the newest picture is held, and goes first when shown again.
 * The host ending, or the renderer going away, puts the layer back on the
 * feed's own target. */
#ifndef WOC_MAP_FEED_H
#define WOC_MAP_FEED_H

#include <stdint.h>
#include <string>
#include <vector>

#include "atlas_scale.h"
#include "bc_overlay.h"
#include "cluster_render/client.h"
#include "freeze_watch.h"
#include "fullview.h"
#include "map_rect.h"
#include "map_geometry.h"
#include "speed_overlay.h"
#include "resolution_compat.h"

namespace woc {

/* The HUD map's widest size, % of the HUD's width: wider is cut off at its
 * edges. A larger hud_width_pct is held to it. */
const unsigned kHudMaxPct = 85;

/* Cuts a feathered window in an r8 silhouette mask, in mask pixels: alpha 0
 * inside, a `feather` px ramp at its edge, the rest untouched. The panel layer
 * draws over the gauges without taking them over, so the window lets the
 * KOMBI's own speed readout show through the map. An unset window, or a buffer
 * that is not w x h, leaves the mask alone. */
void mask_speed_window(std::vector<uint8_t> *px, uint32_t w, uint32_t h, const MapRect &win, int32_t skew = 0,
                       uint32_t feather = 28);

struct FeedConfig {
    std::string socket = "/dev/shm/cluster-render/render.sock";
    std::string target = "map";
    cr::VideoOptions video;   /* w and h are the decoded frame's */
    MapRect rect;             /* where in the target; unset: the map area */
    bool guide_hold = true;   /* the layer's guide_hold: BMW's turn box hidden while the map shows */
    /* On the HUD: the map's width in percent of the HUD's (its height follows
     * the picture's shape, at most the HUD's), centred. 0: the kit's fitted
     * box (about 57 %). */
    unsigned hud_width_pct = 0;
    /* On the HUD: the map moved from its centred place, in the HUD scene's
     * pixels (+x right, +y down), held inside the HUD's scene. */
    int hud_offset_x = 0, hud_offset_y = 0;
    /* On the HUD: kept shown over the stock HMI's pop-ups (the layer's
     * yield 0); else it gives way to them (cluster-render's hud_yield_slots). */
    bool hud_keep_shown = false;
    /* A target shown smaller than the decoded frame (the HUD) gets the frame
     * scaled on the head unit to the size it is shown at (atlas_scale.h), on
     * a worker thread, at most video.fps a second, rounded to these level
     * bits. */
    bool scale_down = true;
    unsigned scaled_level_bits = 2;
    /* the HUD map's corners rounded (a twelfth of its height, at least 6 px) */
    bool hud_round_corners = true;
    /* the HUD map's dark background made black (see-through on a HUD) */
    bool hud_black_background = true;
    /* HUD feed renders only its profile cards (e.g. arrival strip), keeping the HUD map layer hidden */
    bool hud_cards_only = false;
    /* FullView Engine: inactive (mode off) unless configured. */
    FullViewEngine fullview;
    /* Old-iOS resolution-compat (plan 1): shared tracker, and whether to
     * apply the stretch fallback (auto) or only observe (off). */
    const ResolutionCompat *res_compat = nullptr;
    std::string old_ios_compat = "auto";
    /* always_packed: every update of the layer as packed 4x4 blocks, the
     * changed ones only (cluster-render's always_packed), where the
     * renderer's hello takes it and the frame's width and height are
     * multiples of 4; else as pan_blocks decides, with one log line */
    bool always_packed = false;
};

/* The status the Waze app shows (its render socket's "status" event), with
 * the shared upload cap and why it is what it is, for the diagnostics. */
struct FeedStatus {
    std::string state = "idle";   /* idle, starting, showing, frozen, error */
    std::string target;           /* where the map is drawn: the host's target while hosted */
    bool hosted = false;          /* inside another app's scene (MapFeed, "Hosted") */
    std::string page;
    std::string reason;
    bool stream_reason = false;   /* the reason is the stream's (MapFeed::status) */
    unsigned upload_cap_kb = 0;   /* 0 until the renderer reports it */
    std::string upload_reason;
    bool guide_hold = true;
    bool guide_disabled = false;   /* cluster-render reports the turn box's hold disabled */
    bool disabled = false;         /* cluster-render reports the target disabled */
    bool cluster = true;           /* the cluster setting (MapFeeds) */
    bool hud = false;              /* the HUD setting (MapFeeds) */
    std::string hud_state = "off";   /* off, disabled, or the HUD feed's state */
    unsigned hud_width_pct = 0;   /* the HUD map's size setting (0: the default) */
    int hud_offset_x = 0, hud_offset_y = 0;   /* and where it is moved to from the centre */
    /* FullView Engine's setting as the render has it (mode off: inactive). */
    std::string fullview_mode;
    std::string fullview_car;
    std::string fullview_compatibility;
    bool fullview_retain_cluster_elements = true;
    bool fullview_experimental = false;
    std::string fullview_warning;
    int fullview_scale_pct = 100;   /* 50-300, around the profile's map area */
    int fullview_offset_x = 0, fullview_offset_y = 0;   /* scene pixels */
    bool hud_keep_shown = false;   /* the HUD map kept shown over the stock HMI's pop-ups */
    bool hud_test = false;   /* a test picture on the HUD instead of the map */
    std::string resolution_compat;  /* plan 1: honored / old-iOS fallback, for the status line */
};

/* Whether a status is worth a log line: its state, reason or target differs
 * from the last one logged. The page (the frame rate, the bytes captured)
 * and the upload cap change every second and do not count. A change of the
 * reason alone to or from the stream's waits until kStreamMs after the last
 * such line, so a flaky link's losses, which have lines of their own, do not
 * fill the log; a change of state or target is logged at once. Called
 * with every status, so a change that waited is logged when due. */
class StatusLog {
public:
    static const int64_t kStreamMs = 10000;
    bool due(const FeedStatus &s, int64_t now_ms);

private:
    std::string state_, reason_;
    bool stream_ = false, logged_ = false;
    int64_t stream_ms_ = 0;
};

class MapFeed {
public:
    /* The reason while the stream is live and its picture blank. */
    static const char *const kWaiting;
    /* The reason while hosted and hidden by the host. */
    static const char *const kHostHidden;
    /* How often poll() looks for the worker's frame while it scales. */
    static const int64_t kScaleWaitMs = 5;

    explicit MapFeed(const FeedConfig &cfg);

    /* Where the map goes from now on: a renderer target, or "sail" for the
     * native central-map slot. False for a name the renderer has not got
     * (known once connected). */
    bool set_target(const std::string &name);
    /* The layer's guide_hold from now on. */
    void set_guide_hold(bool hold);
    const std::string &target() const { return cfg_.target; }
    /* The HUD map's size (FeedConfig::hud_width_pct), applied at once to a
     * map on the HUD. */
    void set_hud_width(unsigned pct);
    /* The HUD map moved (FeedConfig::hud_offset_x/y), at once: the layer
     * only changes place, no new texture. Held inside the HUD: the offset
     * the map is at (hud_offset_x/y, the status's) then is as far as it
     * goes, and the one asked for is kept for the next size. */
    void set_hud_offset(int dx, int dy);
    int hud_offset_x() const { return placed_x_; }
    int hud_offset_y() const { return placed_y_; }
    /* The HUD map kept shown over the stock HMI's pop-ups or not
     * (FeedConfig::hud_keep_shown), at once. */
    void set_hud_keep_shown(bool keep);
    /* A test picture on this target instead of the map: eight colour bars
     * with a white block marching across the middle, shown whatever the
     * phone sends (it needs no stream at all). A target that draws nothing
     * at all is then told from one that draws the map too dimly to see --
     * the question a HUD that stays empty leaves open. */
    void set_test_pattern(bool on);
    bool test_pattern() const { return test_on_; }
    bool hud_cards_only() const { return cfg_.hud_cards_only; }
    /* Move the three cards from where the profile puts them (pod_layout.h).
     * Only their place changes: the layers keep their size and are not made
     * again, so a shift costs one frame each. The picture under the glass is
     * re-sampled at the new place by the next frame the card draws, which is
     * within 1/fps of a second. Held inside the target: a shift that would
     * take a card off it stops at its edge. */
    void set_pod_shift(const PodShift &shift, const PodShift &map_shift = PodShift());
    const PodShift &pod_shift() const { return shift_; }
    /* Take a card off the glass, or put it back, while the service runs
     * (pod_layout.h). The layer is kept, so a card that is switched off and
     * on again draws its next frame straight away rather than being made
     * again; the map under it is untouched. A card the profile never built
     * has no layer and stays off whatever this says. */
    void set_pod_switch(const PodSwitch &sw);
    const PodSwitch &pod_switch() const { return sw_; }
    /* One test picture when the next step is due; nothing otherwise. */
    void pattern(int64_t now_ms);
    /* A layer to take frames: made, and not reported disabled by
     * cluster-render. */
    bool takes_frames() const { return layer_ && !disabled(); }
    int fd() const { return client_.fd(); }
    bool wants_write() const { return client_.wants_write(); }
    void poll(int64_t now_ms);
    /* Recompute the overspeed rim from the live speed/limit and refresh it
     * on the map layer in place, without rebuilding the layer. Cheap: sends
     * nothing while the numbers are unchanged. Call once a second. */
    void refresh_alert(int64_t now_ms);
    /* Until poll() has work: a scaled frame to take, or the next one due
     * (-1: none). */
    int64_t wake_in_ms(int64_t now_ms) const;

    /* The newest decoded frame (the whole atlas), taken without a copy;
     * replaces one not yet sent. *atlas comes back as a buffer to fill next
     * (its size and contents undefined). A layer that scales keeps it and
     * hands it to its worker when one is due (poll). */
    void offer(std::vector<uint8_t> *atlas, uint64_t id, int64_t now_ms);
    /* The newest decoded frame, whose picture is the last one offered
     * again. */
    void repeat(uint64_t id, int64_t now_ms);
    /* The newest decoded frame, held for the layer to take when it can
     * (swapped, as offer does): a feed made after it starts from it. */
    void hold(std::vector<uint8_t> *atlas, uint64_t id);
    /* A new picture that another feed holds (the cluster's, beside the
     * HUD's): taken with offer() once wants_picture(). */
    void changed(uint64_t id);
    /* changed()'s picture is not here yet. */
    bool picture_elsewhere() const { return elsewhere_; }
    /* The picture changed() named is due here: offer() a copy of it. */
    bool wants_picture(int64_t now_ms) const;
    /* A copy of the newest picture into *out; false when this feed has none
     * at hand. */
    bool latest(std::vector<uint8_t> *out) const;
    /* cluster-render reports the target disabled. */
    bool disabled() const;
    /* Frames scaled for this feed. */
    uint64_t scaled_frames() const { return worker_.frames(); }

    /* Whether CarPlay's cluster stream is live, whether it is frozen and
     * what it has to show: the layer is visible only while it is live, not
     * frozen and shows a picture. */
    void set_stream(bool live, bool frozen, Picture picture);

    /* The status for the app, with decode the capture and decode part of
     * the line and stream why the picture is not whole (empty: it is). */
    FeedStatus status(const std::string &decode, const std::string &stream = std::string()) const;
    /* The renderer's own status text (targets, layers, the upload cap),
     * asked for again once the last request is answered. */
    void request_report();
    const std::string &report() const { return report_; }

private:
    void make_layer();
    /* Plan 1: old-iOS fallback applies only on the regular "map" target. */
    bool old_ios_fallback() const
    {
        return cfg_.old_ios_compat != "off" && cfg_.res_compat && cfg_.res_compat->old_ios() &&
               cfg_.target == "map";
    }
    bool compat_applied_old_ios_ = false;
    /* The stock silhouette as an overlay: the profile's r8 mask, an effect
     * layer over the map's rect that paints the cluster's black outside it
     * (alpha from the mask, so the edge is feathered where the mask is).
     * Nothing when the profile has no mask or it cannot be read: the map
     * keeps the parametric shape the renderer draws. */
    void make_mask(const crk::QuadRect &q, const FullViewPlan &fv);
    /* The mask follows the map's place, size and visibility. */
    void sync_mask();
    /* The band's video layer. The renderer takes five video layers in all --
     * the panel map, the same map on the HUD and kMaxRoadBands strips -- so a
     * sixth claimant, or a map layer not yet released, refuses it until a
     * place frees. The service answers asynchronously, so a refusal clears the
     * slot's layer in on_error rather than here. */
    void make_band(unsigned i);
    /* The strip visible only when it is wanted and has a picture: a layer
     * made visible before its first frame is a black strip on the bezel,
     * which reads as the band being broken. */
    void show_band(unsigned i, bool want);
    /* Every strip whose layer is missing and has asks left: a place frees
     * when another video layer goes, so poll() asks again -- a few times,
     * this far apart. A car that never has a place free should say so five
     * times, not every three seconds for the rest of the drive. */
    void ask_bands(int64_t now_ms);
    /* The self-drawn speed pod: one more overlay video layer, its own small
     * NV12 atlas composited from the map under it, and one fixed r8 glass
     * shape bound as u_mask. Only a panel profile with speed_pod on gets
     * one; the HUD has no room for it and never asks. */
    void make_speed_pod(const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th);
    /* Visible only once it has a picture, and only while the map shows. */
    void show_pod(bool want);
    /* The PMG guidance card: a third overlay layer, fed by the same
     * ProjectedModeGuiding fields the BMW HUD arrow comes from. It is
     * visible only while that feed reports an active maneuver. */
    void make_guidance_pod(const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th);
    void show_guidance_slot(unsigned c, bool want);
    void show_guidance_pod(bool want);
    /* Right-dial OEM BC card: fullscreen only, dirty-marked 1 fps upload. */
    void make_bc_pod(const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th);
    void show_bc_pod(bool want);
    /* The phone's maneuver card and arrival time, as two more glass pods.
     * They use the speed pod's overlay layer, small NV12 atlas and fixed r8
     * mask, but lift their content from the decoded frame instead of drawing
     * digits. The renderer has five video places in all, so a pod whose layer
     * was refused is asked for again like a road band is. */
    void make_info_pod(unsigned i, const FullViewPlan &fv, const crk::QuadRect &q, uint32_t tw, uint32_t th);
    void show_info_pod(unsigned i, bool want);
    void ask_info_pods(int64_t now_ms);
    /* The host of the feed's target from now on (into empty: none): the
     * layer made again where it goes, or none while hidden. */
    void set_host(const cr::Host &h);
    bool hosted() const { return !host_.into.empty(); }
    /* The target the layer is on: the host's, or the feed's own -- except
     * for the small map a profile carries on the panel's stock slot. That
     * one is drawn on the panel, because a map-target layer's scene is
     * 1088x480 and stops at the slot's last row, while the slot's rect is in
     * panel pixels (416,120 1088x600): sent to the map it would be cut off at
     * 1088 wide, a small square in the corner. */
    const std::string &drawn_target() const { return hosted() ? host_.into : target_; }
    /* A layer that scales: the scaled frame to the renderer, and the newest
     * frame to the worker once the frame rate allows (offer and poll). */
    void send_pending(int64_t now_ms);
    /* Before the layer goes: the next layer starts from the newest
     * picture. */
    void keep_newest();
    /* On the HUD also notes the offset it places the map at. */
    crk::QuadRect quad(uint32_t tw, uint32_t th) const;
    void count_second(int64_t now_ms);
    /* The layer is visible or about to be, on a connection. */
    bool sending() const;
    /* The newest picture to the layer: the held frame, else a repeat. */
    void send_newest();
    /* Makes the layer visible once the newest frame has gone. */
    void show_when_sent();

    FeedConfig cfg_;
    /* The target this feed actually draws on: cfg_.target, or "panel" when
     * the small map is carried on the panel's stock slot (see
     * drawn_target()). Fixed when the layer is made. */
    std::string target_;
    cr::Client client_;
    cr::Host host_;   /* the feed's target's host, from the renderer's events */
    uint32_t layer_ = 0;
    /* The rim values last pushed to the renderer, to avoid a round trip on
     * every tick while the reading is unchanged. alert_capable_ is fixed at
     * layer creation (profile has a rim and no bitmap mask). */
    uint32_t alert_sent_[4] = {0, 0, 0, 0};
    bool alert_capable_ = false;
    cr::LayerOptions lo_;   /* the layer's options as last sent */
    uint32_t mask_layer_ = 0;   /* the silhouette overlay, 0: none */
    uint32_t mask_asset_ = 0;   /* its r8 mask */
    cr::LayerOptions mask_lo_;
    std::vector<uint8_t> mask_px_;   /* the mask, read once from the profile */
    std::string mask_key_;           /* the path and size mask_px_ was read for */
    /* One strip of the phone's frame on the bezel: its video layer on this
     * same connection, fed only the source rows cut out of the newest atlas.
     * A layer of 0 means it was never made, or the renderer refused it; it
     * never holds a guide slot and never contends for the target. */
    struct BandSlot {
        RoadBand band;              /* the profile's geometry, or off */
        uint32_t layer = 0;
        uint32_t mask_asset = 0;    /* its feathered r8 edge, bound as u_mask */
        cr::LayerOptions lo;
        std::vector<uint8_t> atlas; /* the cut strip, sent whole */
        size_t want = 0;            /* the layer's frame size, 0: unknown */
        int64_t last_ms = 0;        /* when its last picture went */
        bool has_frame = false;     /* it has had a picture on this connection */
        bool refused = false;       /* a frame of its size was refused; said once */
        int64_t try_ms = 0;         /* when its layer was last asked for */
        unsigned tries = 0;         /* asks since it was last made, kBandTries at most */
        uint32_t dropped = 0;       /* a refused layer's ref, dropped: its echo is not an error */
        /* Back to nothing, but a refusal's ref stays: its echo can arrive
         * after the map layer was rebuilt around it. */
        void reset()
        {
            const uint32_t d = dropped;
            *this = BandSlot();
            dropped = d;
        }
    };
    BandSlot bands_[kMaxRoadBands];
    /* The speed pod, drawn by us rather than read off the KOMBI. Its alpha
     * is a fixed glass shape uploaded once; the frame changes with the map
     * under it and with the reading, at the pod's own fps. */
    struct SpeedPodSlot {
        SpeedPod pod;
        SpeedSourceWindow window;
        /* The profile's rect, before the layout's shift: what a shift moves
         * from, and what it returns to. */
        MapRect base;
        crk::QuadRect q;             /* the map quad the blur samples */
        bool cover = false;          /* the map's fit was centre crop */
        uint32_t tw = 0, th = 0;     /* the target's size, to hold a shift inside */
        uint32_t layer = 0;
        uint32_t mask_asset = 0;
        bool is_image = false;
        cr::LayerOptions lo;
        std::vector<uint8_t> atlas, alpha, alpha_up, rgba, rgba_up;
        size_t want = 0;
        int64_t last_ms = 0;
        int last_kmh = -2;
        bool has_frame = false;      /* it has had a picture on this connection */
        bool refused = false;        /* a frame of its size was refused; said once */
        uint32_t dropped = 0;        /* a refused layer's ref: its echo is not an error */
        void reset()
        {
            const uint32_t d = dropped;
            *this = SpeedPodSlot();
            dropped = d;
        }
    };
    SpeedPodSlot pod_;
    /* The layout file's shift from the profile's rects (set_pod_shift):
     * kept, so a card made after a shift starts at the shifted place. */
    PodShift shift_;
    PodShift map_shift_;
    bool small_map_ = false;
    const PodShift &active_shift() const { return small_map_ ? map_shift_ : shift_; }
    /* Which cards are drawn at all (set_pod_switch). Every show_* asks it
     * last, so a switch thrown while the map is up hides or shows the card
     * without the map's own visibility being touched. */
    PodSwitch sw_;
    /* Is the map on the glass right now: what a show_* is passed as `want`. */
    bool map_shown() const { return !test_on_ && live_ && !frozen_ && picture_ == Picture::Shown; }
    /* Puts every card whose layer exists at shift_ from its base rect, and
     * has the next frame draw it there. */
    void apply_pod_shift();
    void update_speed_pod(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                          uint64_t id, int64_t now_ms, bool is_repeat);
    void update_guidance_pods(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                              uint64_t id, int64_t now_ms, bool is_repeat);
    void update_bc_pod(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                       uint64_t id, int64_t now_ms, bool is_repeat);
    /* The PMG guidance card's own layer, glass and picture. Its content is
     * carplay's route data, not a cut-out of the phone's frame, so it can sit
     * anywhere on the panel without touching the map's falloff bands. */
    struct GuidancePodSlot {
        GuidancePod pod;
        SpeedSourceWindow window;
        /* The profile's rect, before the layout's shift (see SpeedPodSlot). */
        MapRect base;
        crk::QuadRect q;
        bool cover = false;
        uint32_t tw = 0, th = 0;
        uint32_t layer = 0;
        uint32_t mask_asset = 0;
        bool is_image = false;
        cr::LayerOptions lo;
        std::vector<uint8_t> atlas, alpha;
        /* What the r8 mask asset currently holds. A glass never changes shape,
         * so this only differs from `alpha` when the card is plate-less: there
         * the mask is the reading itself and follows every content change. */
        std::vector<uint8_t> alpha_up, rgba, rgba_up;
        size_t want = 0;
        int64_t last_ms = 0;
        bool has_frame = false;
        bool card_active = false;    /* the PMG feed reports a maneuver */
        bool refused = false;
        uint32_t dropped = 0;
        void reset()
        {
            const uint32_t d = dropped;
            *this = GuidancePodSlot();
            dropped = d;
        }
    };
    /* Three cards from the same PMG reading: [0] turn, [1] 剩余, [2] arrival.
     * Each has its own layer, glass, fps and visibility. */
    static const unsigned kGuidanceCards = 2;
    GuidancePodSlot guidance_[kGuidanceCards];
    struct BcPodSlot {
        BcPod pod;
        SpeedSourceWindow window;
        uint32_t layer = 0;
        uint32_t mask_asset = 0;
        bool is_image = false;
        cr::LayerOptions lo;
        std::vector<uint8_t> atlas, alpha, alpha_up, rgba, rgba_up;
        size_t want = 0;
        int64_t last_ms = 0;
        BcData last_data;
        bool has_frame = false;
        bool refused = false;
        uint32_t dropped = 0;
        void reset()
        {
            const uint32_t d = dropped;
            *this = BcPodSlot();
            dropped = d;
        }
    };
    BcPodSlot bc_;
    /* The two guidance pods. `under` is where the pod's rect sits in the
     * decoded frame (for the glass blur); `card` is where the phone drew the
     * card or the ETA (for the content). Both are frame pixels. */
    struct InfoPodSlot {
        InfoPod pod;
        SpeedSourceWindow under, card;
        uint32_t layer = 0;
        uint32_t mask_asset = 0;
        bool is_image = false;
        cr::LayerOptions lo;
        std::vector<uint8_t> atlas, alpha, alpha_up, rgba, rgba_up;
        size_t want = 0;
        int64_t last_ms = 0;
        int64_t try_ms = 0;
        unsigned tries = 0;
        bool has_frame = false;
        bool refused = false;
        uint32_t dropped = 0;
        void reset()
        {
            const uint32_t d = dropped;
            *this = InfoPodSlot();
            dropped = d;
        }
    };
    InfoPodSlot info_[kMaxInfoPods];
    int64_t dump_check_ms_ = 0; /* last look for the one-frame dump trigger */
    /* The test picture (set_test_pattern): its own atlas, rebuilt each step,
     * and the id that makes the renderer take each one for a new picture. */
    bool test_on_ = false;
    int64_t pattern_ms_ = 0;
    uint64_t pattern_id_ = 0;
    std::vector<uint8_t> pattern_atlas_;
    unsigned guidance_rr_ = 0;
    bool show_due_ = false;   /* visible once the frame waiting has gone */
    /* The newest frame, while held_new_; on a layer that scales, once there
     * is one, unless another feed or the worker has it. */
    std::vector<uint8_t> held_;
    bool held_new_ = false;       /* the newest picture has not gone to the layer */
    bool elsewhere_ = false;      /* another feed has it (changed) */
    bool in_worker_ = false;      /* the worker has it, given back with its scaled frame */
    uint64_t id_ = 0;             /* the newest frame's */
    bool live_ = false, frozen_ = false;
    Picture picture_ = Picture::None;
    const char *stream_line_ = nullptr;   /* the stream's state as last logged */
    std::string layer_state_ = "stalled", layer_reason_;
    std::string target_state_, holder_;
    /* the HUD map's offset as quad() last placed it; as asked until then */
    mutable int placed_x_ = 0, placed_y_ = 0;
    unsigned cap_kb_ = 0, max_kb_ = 0;
    std::string budget_reason_, refused_, report_;
    bool connected_ = false, status_asked_ = false;
    /* Unreachable this long (it starts with the first client): an error. */
    static const int64_t kUnreachableMs = 15000;
    int64_t down_since_ms_ = -1;
    bool down_long_ = false;
    int64_t second_ms_ = 0;
    int frames_ = 0, rate_ = 0;
    ScaleWorker worker_;
    ScaleShape shape_;
    bool scaling_ = false;
    std::vector<uint8_t> scaled_;
    int64_t next_send_ms_ = 0;
    /* why always_packed did not apply, as last logged: one line per reason,
     * not one per re-made layer */
    const char *unpacked_why_ = nullptr;
    /* whether the layer made last was packed (always_packed): the renderer's
     * hello decides it, and a hello that says otherwise gets a new layer */
    bool layer_packed_ = false;
};

}  // namespace woc

#endif
