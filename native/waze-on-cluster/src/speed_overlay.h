// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* The self-drawn speed: a liquid-glass pod with the reading in the same
 * Arial Bold the cards use, drawn over the map as its own overlay video layer
 * instead of cutting a hole in the silhouette mask for the KOMBI's readout.
 *
 * The number arrives over the control socket from the companion app, which
 * subscribes to Vehicle2.statusCarSpeed2. SpeedStore is the one shared value
 * between the control thread and the render thread; a reading older than
 * kSpeedStaleMs is not a speed we should keep showing.
 *
 * The glass is not a static bitmap: speed_cover_window() maps the pod's rect
 * back into the decoded phone frame, and speed_overlay_draw() blurs those
 * pixels, mixes in the glass tint and rim light, then rasterises the digits
 * on top. Both the NV12 atlas and the r8 alpha are tiny (a few hundred by a
 * hundred), so the pod costs very little of the upload budget. */
#ifndef WOC_SPEED_OVERLAY_H
#define WOC_SPEED_OVERLAY_H

#include <stdint.h>

#include <mutex>
#include <string>
#include <vector>

namespace woc {

/* A speed the app has not refreshed in this long is unknown, not a number to
 * keep on the cluster. The app polls every 2 s, so this is several misses. */
const int64_t kSpeedStaleMs = 10000;

/* The app's page closes the control socket when hidden, but the speed still
 * has to reach the pod. It also writes this world-readable file in /dev/shm
 * every couple of seconds; the tool polls it. A plain integer, no JSON.
 * An optional second integer on its own line is the road's limit. */
const char *const kSpeedSharedPath = "/dev/shm/waze-on-cluster-speed";

/* The road's limit for the overspeed rim, as one integer, world readable and
 * writable: whoever knows it writes it here (the app, a script on the car, a
 * future road-data feed). It is a setting, not a reading, so it does not go
 * stale -- a sign stays a sign -- and 0 or a missing file means "unknown".
 * This is the route that does not need the control socket's owner slot, which
 * the HMI app holds. */
const char *const kLimitSharedPath = "/dev/shm/waze-on-cluster-limit";

/* False when the file is missing. True with 0 when it says so. */
bool limit_read_shared(int *kmh);

/* False when the file is not there at all. True with -1 when it is stale or
 * unreadable, so a stopped app shows dashes rather than an old number. */
bool speed_read_shared(int *kmh);
bool speed_read_shared(int *kmh, int *limit);

class SpeedStore {
public:
    static SpeedStore &instance();

    /* kmh < 0: unknown (--). The app sends a whole km/h; 65535, the SOME/IP
     * invalid reading, is turned into -1 before it gets here. */
    void set(int kmh, int64_t now_ms);
    int get(int64_t now_ms) const;

    /* A fixed value for the bench, set over the control socket with a
     * negative test command to clear. -1: follow the app. */
    void set_test(int kmh);
    int test() const;

    /* The road's limit, from whichever source knows it: pushed over the
     * control socket (set_limit: what a driver or a bench pins), or read out
     * of the guidance feed's shared file when a provider publishes one
     * (set_feed_limit). 0: unknown, and the overspeed rim stays off.
     * A limit does not age like a speed: the sign the feed read a minute ago
     * is still the sign we are passing, so this only changes when a new one
     * arrives. A hand-set value outranks the feed's until cleared with 0. */
    void set_limit(int kmh);
    void set_feed_limit(int kmh);
    int limit() const;

private:
    SpeedStore() = default;
    mutable std::mutex mu_;
    int kmh_ = -1;
    int test_ = -1;
    int limit_ = 0;         /* hand-set, and it wins while it is set */
    int feed_limit_ = 0;    /* the limit the guidance feed last reported */
    bool manual_ = false;
    int64_t at_ms_ = 0;
};

/* Everything the pod needs that is not the phone's frame. w must be a
 * multiple of four and h even: a video layer's frame needs both. */
struct SpeedOverlaySpec {
    uint32_t w = 0, h = 0;         /* the layer's own frame, and its rect */
    uint32_t blur = 12;             /* background box-blur radius, px */
    uint32_t feather = 14;          /* rounded corner and edge ramp, px */
    uint8_t alpha = 214;            /* the glass's opacity, 0..255 */
    uint32_t digits = 3;            /* right-aligned, no leading zeroes */
    uint32_t font_pct = 84;         /* digit height as a % of the card height */
    bool unit = true;               /* the small km/h beside the digits */
    bool liquid = false;            /* liquid glass: capsule, lens rim, specular */
    /* 1: the content sits on a glass plate whose alpha is the squircle, so the
     * map under it is blurred and dimmed. 0: the plate is dropped -- the
     * picture is transparent everywhere but the content and a dark halo around
     * it, so a map label underneath still reads. Needs an alpha buffer per
     * content change: the mask is the reading, not the shape. */
    bool plate = true;
    int kmh = -1;                   /* -1: unknown, drawn as two dashes */
};

/* Where in the decoded frame the pod's rect sits. A fit=cover map scales the
 * frame to the quad and crops the overflow, so undoing that is what makes the
 * blur line up with the map actually under the glass. */
struct SpeedSourceWindow {
    uint32_t x = 0, y = 0, w = 0, h = 0;
};

/* cover: the frame is scaled by max(quad/src) and centre-cropped. false:
 * stretch, each axis scaled on its own with no crop. */
SpeedSourceWindow speed_cover_window(int32_t quad_x, int32_t quad_y, uint32_t quad_w, uint32_t quad_h,
                                     uint32_t src_w, uint32_t src_h, int32_t rect_x, int32_t rect_y,
                                     uint32_t rect_w, uint32_t rect_h, bool cover = true);

/* The frame and its alpha. Returns false, leaving the vectors alone, when a
 * dimension or the source window cannot be used. Without a decoded frame,
 * pass a null src: the glass then falls back to a neutral tint. */
bool speed_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h, const SpeedSourceWindow &win,
                        const SpeedOverlaySpec &spec, std::vector<uint8_t> *atlas,
                        std::vector<uint8_t> *alpha);

/* Atomic RGBA8888 rendering for plate-less speed pod (zero RGB/mask desync). */
bool speed_overlay_draw_rgba(const SpeedOverlaySpec &spec, std::vector<uint8_t> *rgba);

/* Ten dw x dh alpha glyphs, one per digit, 0..9. Exposed for the host test:
 * the segments must be solid and the corners must not bleed into each other. */
void speed_seven_segment(uint32_t dw, uint32_t dh, uint32_t thickness, std::vector<uint8_t> glyphs[10]);

/* True when the spec's dimensions can be sent as a video layer's frame. */
bool speed_spec_valid(const SpeedOverlaySpec &spec);

/* ---- Overspeed rim -------------------------------------------------------
 * AMAP's own overspeed warning is a red glow breathing along the map's
 * border. Here the border is the inner arc the map fades out on, and the
 * glow is drawn by the map layer's own fragment shader (shape_mask.h
 * cluster_alert), so it follows the silhouette exactly, costs no layer, no
 * uplink and no extra bytes: the shader re-colours pixels already going out.
 *
 * What the client sends is how strong and how fast, never a phase. The
 * renderer owns the breathing, so the rhythm survives a repeated frame and
 * needs nothing on the wire per frame.
 *
 * The strength ramps so that just over the limit is a hint and well over it
 * is unmistakable, and the rate rises with how far over: that is the whole
 * "the more over, the faster it flashes" behaviour, with a cap so a
 * motorway overspeed does not turn into a strobe. */
struct SpeedAlert {
    uint32_t strength = 0;   /* 0..255: peak mix of red over the map */
    uint32_t hz_x10 = 0;     /* breaths a second, x10 (12 = 1.2 Hz) */
};

/* False when there is nothing to warn about: no reading, no limit, or still
 * within `grace` km/h of it. `grace` is the profile's alert_grace. */
bool speed_alert(int kmh, int limit_kmh, unsigned grace, SpeedAlert *out);

/* ---- Guidance / ETA pods -------------------------------------------------
 * The phone draws its maneuver card and its arrival time into the alternate
 * screen's H.264 picture; CarPlay has no JSON route API for a head unit to
 * ask for them (and Waze publishes nothing on iAP2's route-guidance stream,
 * the one Audi's RGI reads). What makes them readable over a full-panel map
 * is therefore the same trick as the speed pod: an independent overlay video
 * layer, a small NV12 atlas and a fixed r8 glass alpha, refreshed at its own
 * low fps. The layer sits above the map's own alpha, so the inner-arc
 * vignette cannot fade the card the way it fades the top of the map.
 *
 * Two source windows are involved and they are NOT the same rect:
 *   under  where in the decoded frame the pod's panel rect sits, so the glass
 *          blurs exactly the map beneath it (speed_cover_window);
 *   card   the rect of the frame where the phone actually drew the card or
 *          the ETA, cut out and scaled into the glass.
 * That is what "requesting" the card means here: the head unit advertises the
 * cluster screen's view/safe area (patch/carplay_patch.js), the iPhone places
 * its guidance UI inside it, and this pod lifts those pixels back out. */
struct InfoOverlaySpec {
    uint32_t w = 0, h = 0;         /* the layer's own frame, and its rect */
    uint32_t blur = 8;             /* box-blur radius of the map under the glass */
    uint32_t feather = 16;         /* rounded corner and edge ramp, px */
    uint8_t alpha = 222;           /* the glass's opacity, 1..255 */
    uint32_t inset = 8;            /* the lifted card's margin inside the glass */
    uint32_t smoke = 62;           /* 0..100: how much dark glass hides the map */
    uint32_t fps = 5;              /* refresh cap, kept here for the plan */
};

bool info_spec_valid(const InfoOverlaySpec &spec);

/* The glass shape, uploaded once when the layer is made. Fixed, like the
 * speed pod's: the card's pixels change in the Y plane, never in the mask. */
void info_overlay_alpha(const InfoOverlaySpec &spec, std::vector<uint8_t> *alpha);

/* Draws the pod. `under` and `card` are both in the decoded frame's pixels.
 * A null src still draws an empty glass, which is what a layer needs before
 * its first picture. Returns false, leaving *atlas alone, on a bad spec.
 * Pass a null alpha to skip the mask once it has been uploaded. */
bool info_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                       const SpeedSourceWindow &under, const SpeedSourceWindow &card,
                       const InfoOverlaySpec &spec, std::vector<uint8_t> *atlas,
                       std::vector<uint8_t> *alpha);

/* ---- PMG guidance card ---------------------------------------------------
 * The BMW HUD arrow is drawn from ProjectedModeGuiding: carplay turns the
 * phone's iAP2 route guidance (0x5201 ETA / 0x5202 maneuver) into SOME/IP
 * calls, and KOMBI draws its own turn box from those fields. The full-panel
 * map hides that box, so patch/guidance_feed.js listens to the very same
 * fields (read-only, never calls a method) and publishes them here. The
 * native side rasterises them into a third liquid-glass overlay: its own
 * video layer, its own alpha, above the map's inner-arc falloff. Nothing
 * about the map's shape or vignette is touched.
 *
 * The turn codes are the card's own, shared verbatim with guidance_feed.js. */
enum GuidanceTurn {
    kTurnNone = 0,
    kTurnStraight = 1,
    kTurnSlightRight = 2,
    kTurnRight = 3,
    kTurnHardRight = 4,
    kTurnUturn = 5,
    kTurnHardLeft = 6,
    kTurnLeft = 7,
    kTurnSlightLeft = 8,
    kTurnKeepRight = 9,
    kTurnKeepLeft = 10,
    kTurnRoundabout = 11,
    kTurnExit = 12,
    kTurnMerge = 13,
    kTurnArrive = 14,
    kTurnUnknown = 15
};

/* Two cards from one PMG reading, as BMW's own cluster lays them out: the
 * maneuver at the top, the trip (what is left and when we get there) at the
 * top right. The speed is a third card, drawn by the speed pod.
 *
 *   kCardTurn  arrow + distance + the road to turn onto
 *   kCardTrip  remaining distance, then the arrival clock
 */
enum GuidanceCardKind {
    kCardTurn = 0,
    kCardTrip = 1,
};

struct GuidanceData {
    int turn = kTurnNone;         /* 0: no maneuver reported for this reading */
    int distance_m = -1;          /* to the NEXT TURN; -1: unknown */
    int next_turn = kTurnNone;    /* follow-up maneuver after the first; 0: none */
    int next_dist_m = -1;         /* distance of follow-up maneuver; -1: unknown */
    int remain_m = -1;            /* whole route left; -1: unknown */
    int arrival_hh = -1, arrival_mm = -1;  /* clock of arrival, -1: unknown */
    int eta_min = -1;             /* minutes left, -1: unknown */
    std::string road;             /* the street to turn onto, "" when unknown */
    std::string lanes;            /* compact lane strip: e.g. "L:0,S:1,SR:1,R:0" */
    /* Set by the feed from GuidanceEventList itself: an empty / INVALID view
     * means the route was cancelled or finished. waypoints keep arriving for
     * a while afterwards (travelTime, estimatedArrivalTime) and used to leave
     * a stale arrival clock and a stale arrow on the glass. 0 hides both
     * cards, glass included -- map_feed's card_active drives the layer. */
    int nav_active = 0;
    /* The road's speed limit, when the provider publishes one: the event
     * list's speedLimitAssistInfo is the HUD's own carrier for it. AMAP
     * leaves it at NO_VALUE on this unit, so -1 (unknown) is the normal
     * reading; a provider that fills it makes the overspeed rim work with no
     * setting of its own. The value is copied into SpeedStore, so it
     * outlives the reading the way the sign it came from does. */
    int limit_kmh = -1;
    /* ProjectedModeGuiding publishes waypoints (arrival clock, travel time)
     * about every ten seconds, but the maneuver itself only travels in method
     * arguments we never intercept.
     *
     * Each card therefore has its own test. The turn card needs a real
     * maneuver distance: when none has been announced the route's total is
     * NOT a stand-in, because "11.4 km to the next turn" is a false
     * instruction and a blank pane is the honest answer. The trip card only
     * needs what it prints. */
    bool active(int kind = -1) const {
        if (!nav_active)
            return false;         /* no route: nothing to put on either card */
        if (kind == kCardTurn)
            return distance_m >= 0 || turn > kTurnNone;
        if (kind == kCardTrip)
            return remain_m >= 0 || arrival_hh >= 0 || eta_min >= 0;
        return turn > kTurnNone || arrival_hh >= 0 || distance_m >= 0 || eta_min >= 0 ||
               remain_m >= 0;
    }
};

/* A reading the feed has not refreshed in this long is a route that ended,
 * not a card to keep on the cluster. It publishes every event and clears
 * itself after 12 s, so this is one missed clear. */
const int64_t kGuidanceStaleMs = 15000;

/* Plain key=value lines, world readable, written atomically by the feed.
 * Keeping it text (not JSON) means the native side needs no parser. */
const char *const kGuidanceSharedPath = "/dev/shm/waze-on-cluster-guidance";

bool guidance_read_shared(GuidanceData *out);

class GuidanceStore {
public:
    static GuidanceStore &instance();

    void set(const GuidanceData &d, int64_t now_ms);
    GuidanceData get(int64_t now_ms) const;

    /* A fixed turn for the bench, set over the control socket with a
     * negative test command to clear. -1: follow the feed. */
    void set_test(int turn);
    int test() const;

private:
    GuidanceStore() = default;
    mutable std::mutex mu_;
    GuidanceData d_;
    int64_t at_ms_ = 0;
    int test_ = -1;
};

/* Same glass as SpeedOverlaySpec, with a turn arrow, the distance and the
 * arrival clock in place of the seven-segment speed. w must be a multiple
 * of four and h even, exactly as a video layer's frame requires. */

struct GuidanceOverlaySpec {
    uint32_t w = 0, h = 0;
    uint32_t blur = 12;
    uint32_t feather = 14;
    uint8_t alpha = 214;
    bool liquid = true;
    /* false: no glass, the reading is set straight on the map with a halo.
     * The arrival card parks on the map's own street-name band, and a plate
     * there blurs the name away; plate-less it stays readable around the
     * glyphs. Costs one r8 upload per reading change instead of one ever. */
    bool plate = true;
    int kind = kCardTurn;
    /* The arrival strip's reading height, px; 0 sizes it from the card's own
     * height. A head-up card is asked to sit a step or two below that, and it
     * carries its own value rather than a percentage of a height it shares
     * with the panel's card. */
    uint32_t cap = 0;
    bool oem_box = false;         /* BMW iDrive 7 0x105 two-column turn box with lanes & next turn */
    GuidanceData data;
};

bool guidance_spec_valid(const GuidanceOverlaySpec &spec);

/* Advance of a label run at a given cap height. The card sizes its columns
 * from this, so the host test can lay the card out the way the code does
 * instead of guessing at the face's metrics. */
uint32_t guidance_text_width(const char *text, uint32_t cap);

/* The card's foreground as a coverage/alpha mask, exposed for the host test:
 * arrow, digits and the clock all have to be solid and must not overlap. */
void guidance_overlay_content(const GuidanceOverlaySpec &spec, std::vector<uint8_t> *mask);

bool guidance_overlay_draw(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                           const SpeedSourceWindow &win, const GuidanceOverlaySpec &spec,
                           std::vector<uint8_t> *atlas, std::vector<uint8_t> *alpha);

/* Atomic RGBA8888 rendering for plate-less guidance/trip strip (zero RGB/mask desync). */
bool guidance_overlay_draw_rgba(const GuidanceOverlaySpec &spec, std::vector<uint8_t> *rgba);

/* Shared text & liquid-glass compositing helpers for overlay cards (BC card). */
uint32_t overlay_text_width(const char *text, uint32_t th);
void overlay_put_text(std::vector<uint8_t> *mask, uint32_t w, uint32_t h, const char *text,
                      uint32_t x0, uint32_t y0, uint32_t th);
uint32_t overlay_run_width_scaled(const char *text, uint32_t cap, uint32_t han_em);
void overlay_put_run_scaled(std::vector<uint8_t> *mask, uint32_t w, uint32_t h, uint32_t x0,
                            int baseline, uint32_t cap, uint32_t han_em, const char *text);
std::string overlay_clip_run_scaled(const std::string &text, uint32_t cap, uint32_t han_em, uint32_t room);
bool overlay_draw_glass_masked(const uint8_t *src, uint32_t src_w, uint32_t src_h,
                               const SpeedSourceWindow &win, const SpeedOverlaySpec &spec,
                               const std::vector<uint8_t> &fg,
                               const std::vector<uint8_t> *fg_u,
                               const std::vector<uint8_t> *fg_v,
                               std::vector<uint8_t> *atlas, std::vector<uint8_t> *alpha);

}  // namespace woc

#endif
