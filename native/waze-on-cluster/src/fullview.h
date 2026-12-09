// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
/* FullView Engine: vehicle-profile-driven geometry for the map layer on the
 * instrument cluster. It decides which cluster-render target the map uses and
 * where the layer's quad goes; it does not touch the CarPlay capture, the
 * H.264 decoder or cluster-render's protocol.
 *
 * Modes:
 *   off        FullView is inactive; waze-on-cluster behaves as it always has.
 *   stock      The native central-map slot, with the renderer's fitted map.
 *   central    The native central-map slot, explicitly filled to its scene.
 *   center     The native central-map slot, filled edge to edge: when no crop
 *              is configured, a centre slice of the frame matching the map
 *              canvas's shape (map_canvas) is cut, so nothing distorts. This
 *              is the iDrive 8 centre-category look: the map between the
 *              gauges, as large as the cluster hands the canvas out.
 *   panel-safe The whole-panel slot, held inside the profile's safe rectangle
 *              so configured cluster elements remain visible; the layer's
 *              corners follow the cluster's shape (corner_radius).
 *   panel-full The whole-panel slot, fitted to the same safe rectangle: the
 *              cluster's visible area inset one bezel ring, with the layer's
 *              corners rounded to follow it. Without a safe_rect in the
 *              profile it falls back to the old experimental edge-to-edge
 *              stretch, which covers the gauges.
 *   auto       panel-safe for a profile marked verified or testing (in-car
 *              trial); stock for unverified and blocked profiles.
 *
 * A vehicle profile is a key = value file (see vehicles/ profiles). Its crop is
 * handed to the existing src_crop machinery; its map and safe rectangles,
 * scale, offsets and aspect setting produce the renderer layer's rectangle.
 */
#ifndef WOC_FULLVIEW_H
#define WOC_FULLVIEW_H

#include <stdint.h>
#include <string>

#include "map_rect.h"
#include "pod_layout.h"
#include "source_crop.h"

namespace woc {

enum class FullViewMode { Off, Stock, Central, Center, PanelSafe, PanelFull, Auto };

struct FullViewSettings {
    FullViewMode mode = FullViewMode::Off;
    /* Parsed for compatibility and reported in the status, but no longer
     * applied to a plan: the panel takes the profile's measured rectangle at
     * its real ratio, never a zoomed one. */
    unsigned scale_pct = 100;
    int offset_x = 0, offset_y = 0;   /* scene pixels, -1000..1000 */
    bool keep_aspect = true;
    bool transparent = true;   /* the rest of a panel scene stays clear */
};

/* The cluster's visible-area silhouette, in scene px. The top corners are
 * broad elliptical shoulders (a flat top falling away at both ends), the
 * bottom corners are much tighter; arch pulls the flat edges in at the
 * centre. All zero: the legacy corner_radius rounded rectangle. */
struct ClusterShape {
    uint32_t top_rx = 0, top_ry = 0;
    uint32_t bottom_rx = 0, bottom_ry = 0;
    uint32_t arch = 0;
    /* The inner arc's own top and bottom falloff, quad px (shape_mask.h
     * u_fade). Zero: the shipped bands. A small top value -- the phone draws
     * its maneuver cards at the very top of the frame -- keeps them visible
     * while the bezel edge stays soft. */
    uint32_t fade_top = 0, fade_bottom = 0;
    /* shape_fade_black: the bottom band darkens the picture instead of
     * fading its alpha out (shape_mask.h u_fade.w). The map then reaches the
     * panel's bottom edge with its contour intact and goes to black on its
     * own outline, which is what a card sitting down there needs: no overlay
     * can match a 168 px feather exactly, and a narrower one leaves a dark
     * band past the visible edge. */
    uint32_t fade_black = 0;
    /* The upper half's own ellipse feather (shape_mask.h u_fade.z). The
     * shipped 168 px feather dissolves the arc's top edge over ~140 px and
     * hid the phone's cards; a small value keeps the edge and shows them.
     * 0: the shipped feather. */
    uint32_t feather_top = 0;
    /* The overspeed rim (shape_mask.h cluster_alert): once the car is
     * `alert_grace` km/h over the road's limit, the map's contour gets a red
     * glow that breathes faster the further over it goes. alert = 0 turns it
     * off; alert_limit_kmh is the fallback limit for when nothing else knows
     * one (0: none, and the rim simply stays off); alert_band is the ring's
     * width inside the contour, quad px. Only the arc mode has the outline
     * this rings. */
    uint32_t alert = 1;
    uint32_t alert_limit = 0;
    uint32_t alert_grace = 1;
    uint32_t alert_band = 120;
    /* The band at the bottom of the quad (px) the rim fades out over: the
     * speed pod and the trip dial sit down there, and the outline itself is
     * past the panel's last row, so without this the glow piles up along the
     * bottom edge as a red slab instead of ringing the picture. The map's
     * own shape_fade_bottom is untouched -- it covers the stock speed
     * readout and is not this effect's to spend. */
    uint32_t alert_bottom = 0;
    bool set() const { return top_rx || top_ry || bottom_rx || bottom_ry; }
};

/* The small map's own contour. Two shapes, in this quad's own pixels:
 *
 *   - the straight edges it has always had, with `fade_top`/`fade_bottom`
 *     letting the long edges dissolve the way the panel's do (arch 401 in
 *     shape_mask.h). 0 leaves that edge square.
 *   - the panel's inner arc (`shape_arc` above, arch 400): `cy`, `ry_top`,
 *     `ry_bottom` and `feather` in the same order and with the same meaning,
 *     scaled to the stock navigation area. The middle of both long edges then
 *     runs to the quad's own rows while the sides fall away -- on the G08 the
 *     bottom arc ends below the last row on purpose, so the map keeps a
 *     full-height middle down there instead of stopping on a straight line.
 *
 * ry_top and ry_bottom both non-zero selects the arc; the fade values keep
 * their meaning either way (u_fade.x/.y). */
struct MapShape {
    uint32_t fade_top = 0, fade_bottom = 0;
    uint32_t cy = 0, ry_top = 0, ry_bottom = 0, feather = 0;
    /* The slot shape (arch 402). The map covers the stock navigation slot
     * whole, its top and side edges dissolve into the bezel by `slot_feather`
     * px, and from `slot_h` down the picture runs to the layer's own last row,
     * fading out over those rows (the profile's map_slot_extend). The first
     * cut carried the middle of the bottom edge down on a tongue instead;
     * its top edge sat on the slot's bottom edge and both were alpha zero
     * there, so the map read as cut in two. `tab_half` is kept only so old
     * profiles parse; the shader no longer reads it. `slot_h` is the ramp's
     * start inside the layer's own quad, in quad px. */
    uint32_t slot_h = 0, tab_half = 0, slot_feather = 0;
    bool arc() const { return ry_top && ry_bottom; }
    bool slot() const { return slot_h && slot_feather; }
    bool set() const { return fade_top || fade_bottom || arc() || slot(); }
};

/* How many strips the frame's information rows can be cut into, each with
 * its own rows, its own place on the panel and its own refresh cap: the
 * bottom rows are Waze's remaining time and distance, the top ones its status
 * bar -- the road the car is on, with the speed limit beside it. What is
 * where is the phone's layout, read off the shipped pictures, and a car's
 * photo is what settles it. Every strip is a video layer of its own, so this
 * is where the renderer's video budget is decided -- see kMaxBandRows. */
const unsigned kMaxRoadBands = 3;

/* A band at most this many source rows tall. The renderer copies four
 * atlases per video layer: at the 1632x720 source two maps are 1762560 B
 * each and three 160-row bands 391680 B each, so four atlases per layer
 * come to about 18.8 MB -- above the 16 MB the CPU copies were budgeted
 * for at 1088x480 (783360 B + 261120 B -> 9.4 MB). Watch this on the car:
 * the band rows, not the map geometry, are what would have to shrink. A
 * taller band would make the arithmetic a run-time refusal instead. */
const unsigned kMaxBandRows = 160;

/* A strip of the phone's frame, drawn on the panel's black bezel beside the
 * map quad. `fit = cover` centre-crops the frame's top and bottom rows away;
 * this puts the road / ETA / position information they carry back on the
 * screen. src_* are source-frame rows (both even), x/y/w/h panel pixels,
 * fps caps its refresh. It is a video layer of its own on the same target,
 * fed a cut-down atlas: no second decode, no second full-frame upload. */
struct RoadBand {
    bool enabled = false;
    uint32_t src_y = 0, src_h = 0;
    /* Source columns, both even and src_w a multiple of four; 0: the whole
     * frame width. A sub-rect isolates one block of the info rows (the ETA)
     * instead of the full-width bar. */
    uint32_t src_x = 0, src_w = 0;
    int x = 0, y = 0;
    uint32_t w = 0, h = 0;
    unsigned fps = 5;
    /* Soft edge on the strip's own rectangle, in panel px: a feathered r8
     * bound as the band layer's alpha so the pod blends into the map and the
     * bezel instead of reading as a punched box. 0: hard rectangle. */
    unsigned feather = 24;
};

/* The bands, in fixed slots: v[0] is a profile's `band`, v[1] its `band2`,
 * v[2] its `band3`. An off slot keeps its neighbours' numbers, so a log line
 * about band 2 is about the profile's band2_ keys. */
struct RoadBands {
    RoadBand v[kMaxRoadBands];
    unsigned on() const
    {
        unsigned n = 0;
        for (unsigned i = 0; i < kMaxRoadBands; i++)
            n += v[i].enabled;
        return n;
    }
};

/* The self-drawn speed: a small liquid-glass pod on its own overlay video
 * layer, fed the car's live speed over the control socket. `rect` is in the
 * target's pixels and is also the layer's frame size, so w must be a multiple
 * of four and h even. It replaces the mask's speed_window: nothing is cut
 * out of the silhouette, the KOMBI's own readout stays covered, and this pod
 * is the number the driver sees. */
struct SpeedPod {
    bool enabled = false;
    MapRect rect;
    /* The same pod on the small-map target (the stock central-map slot), in
     * that target's own pixels. Empty: the pod stays off the small map --
     * the panel rect would land in the wrong place there. */
    MapRect map_rect;
    uint32_t blur = 12;         /* background blur of the map under the glass */
    uint32_t feather = 14;      /* rounded corner radius and edge ramp */
    uint32_t alpha = 214;       /* the glass's opacity, 1..255 */
    uint32_t digits = 3;        /* seven-segment digits, right aligned */
    uint32_t font_pct = 84;    /* speed digit height as a % of the pod height */
    uint32_t fps = 5;           /* refresh cap */
    bool unit = true;           /* small km/h beside the digits */
    bool liquid = false;        /* liquid glass: capsule, lens rim, specular */
    bool plate = true;          /* 1: glass backdrop, 0: floating halo-only tech digits */
};

/* The PMG guidance card. Same glass as the speed pod, but its content is
 * carplay's own route guidance (the data behind the BMW HUD arrow), not a
 * cut-out of the phone's picture. It is its own overlay layer, so the inner
 * arc's falloff cannot fade it and the map's shape is never touched. */
struct GuidancePod {
    bool enabled = false;
    MapRect rect;
    /* The same card on the small-map target (the stock central-map slot,
     * 1088x480 on iDrive 7). That is a different coordinate space from the
     * panel's 1920x720, so it carries its own rect rather than a scaled one:
     * unset means the card is not drawn on that target. */
    MapRect map_rect;
    /* The same card on the HUD, where the phone draws one big arrow and
     * nothing else. No rect of its own: the card is laid out from the map's
     * quad -- centred across it, hud_gap above its top edge -- so it stays
     * above the arrow when the HUD map is resized or moved. It is drawn
     * plate-less there (the HUD's own background is black), which is also
     * what lets it sit outside the map's quad at all: a plate would blur a
     * part of the frame that does not exist at that place. */
    bool hud = false;
    uint32_t hud_w = 400;
    uint32_t hud_h = 72;
    uint32_t hud_gap = 6;
    /* Where on the HUD the card sits, and how far it is nudged from there.
     * The card's size is its own (hud_w/hud_h) and never follows the map's
     * quad, so resizing the HUD map -- the app's width setting -- moves the
     * picture under a card of the same size instead of shrinking the card
     * with it. The anchors are the four corners that matter on a head-up
     * display:
     *   0 the map's top right, 1 the map's bottom right (hud_gap inside),
     *   2 the HUD's own top right, 3 the HUD's own bottom right.
     * dx/dy then move it, signed, in HUD pixels. */
    uint32_t hud_anchor = 0;
    int32_t hud_dx = 0, hud_dy = 0;
    /* The reading's cap height in px; 0 sizes it from the card's height the
     * way every other card is sized. A head-up reading wants to sit a step
     * or two smaller than the same card on the panel. */
    uint32_t hud_cap = 0;
    uint32_t blur = 12;
    uint32_t feather = 14;
    uint32_t alpha = 214;
    uint32_t fps = 5;
    bool liquid = true;
    /* 1: a glass plate behind the reading; 0: the reading alone, with a dark
     * halo, straight on the map. A plate that sits over the map's own street
     * name hides it -- the blur removes every letter under the pane -- so a
     * card parked on the map's label band is drawn plate-less instead. */
    bool plate = true;
    int kind = 0;               /* 0: top turn card, 1: bottom arrival card */
};

/* The right-dial OEM BC (on-board computer) glass card, fullscreen only:
 * cycles Trip / TPMS / Media / Off via the steering column BC stalk button. */
struct BcPod {
    bool enabled = false;
    MapRect rect;
    uint32_t blur = 20;
    uint32_t feather = 14;
    uint32_t alpha = 214;
    uint32_t fps = 1;
    bool liquid = true;
    bool plate = true;
};

/* The phone's maneuver card and its arrival-time bar, lifted out of the
 * decoded alternate-screen frame and drawn as two more glass pods above the
 * full-panel map. CarPlay has no route-data request a head unit can make:
 * ICSafeAreaProvider (patch/carplay_patch.js) tells the phone where the
 * cluster screen's view and safe areas are, and the phone draws the card and
 * the ETA into the H.264 picture it sends. Waze publishes nothing on iAP2's
 * route-guidance stream -- the stream Audi's RGI reads -- so those pixels are
 * the only guidance this platform can show.
 *
 * `src` is the rect in the DECODED FRAME (1632x720 by default; the shipped
 * rects were measured at 1088x480 and both pods ship off) where the
 * phone put the card; `rect` is where the glass goes in PANEL pixels and is
 * also the overlay layer's frame. The two are independent, so moving a card
 * is a profile push, not a patch to the head unit's CarPlay binary. */
const unsigned kMaxInfoPods = 2;   /* 0: maneuver card, 1: arrival time */

struct InfoPod {
    bool enabled = false;
    MapRect rect;                  /* panel px, also the layer's frame */
    MapRect src;                   /* the card's rect in the decoded frame */
    uint32_t blur = 8;             /* blur of the map under the glass */
    uint32_t feather = 16;         /* rounded corner and edge ramp, px */
    uint32_t alpha = 222;          /* glass opacity, 1..255 */
    uint32_t inset = 8;            /* card's margin inside the glass, even */
    uint32_t smoke = 62;           /* 0..100: how dark the glass is */
    uint32_t fps = 5;              /* refresh cap */
};

const char *info_pod_key(unsigned i);   /* "maneuver", "eta" */

struct InfoPods {
    InfoPod v[kMaxInfoPods];
    unsigned on() const
    {
        unsigned n = 0;
        for (unsigned i = 0; i < kMaxInfoPods; i++)
            n += v[i].enabled;
        return n;
    }
};

struct FullViewProfile {
    std::string car_code = "unknown";
    std::string mgu_version;
    std::string cluster_hardware;
    std::string cluster_software;
    std::string map_slot = "0x100";
    std::string display_slot = "0x203";
    uint32_t display_w = 1920, display_h = 720;
    MapRect map_area;       /* unset: the renderer's centred map area */
    MapRect safe_area;      /* unset: the same; cluster elements stay outside */
    SourceCrop crop;        /* unset: no FullView crop */
    /* 1: the crop's rect IS the map picture, not a slice to stretch back to
     * tex_size. The decoder then converts only those rows, at their own size
     * (VideoConfig::output_width), the atlas and the layer are made at
     * crop.w x crop.h, and the upload carries the visible band alone. 0: the
     * shipped behaviour, where a crop only picks the part of the frame the
     * map shows and VPP still outputs tex_size (centre mode's aspect match). */
    bool crop_output = false;
    uint32_t map_canvas_w = 0, map_canvas_h = 0;   /* the map target's canvas
        (874x749 on iDrive 8's centre category); centre mode's auto crop
        matches the frame to this shape. 0: not set. */
    uint32_t corner_radius = 0;   /* the panel layer's rounded corners, scene px:
        the map follows the cluster's shape, inset a ring. 0: square. */
    ClusterShape shape;     /* the measured silhouette; takes precedence */
    MapShape map_shape;     /* the small map's soft top and bottom edges */
    /* The stock navigation slot in panel px. Set, the small map is drawn on
     * the PANEL target, over the slot, instead of on the map's own 1088x480
     * scene -- and only there can the middle of its bottom edge run past the
     * slot and down to the cluster's bottom, because the map scene ends at
     * its own last row. map_slot_extend is how far below the slot the layer
     * reaches, map_slot_tab the width of the tongue that reaches it (0: the
     * whole slot's width, so the layer is a plain rectangle) and
     * map_slot_feather the dissolve on its edges. Unset: the map stays on its
     * own target, exactly as before this key existed. */
    MapRect map_slot_rect;
    uint32_t map_slot_extend = 0;
    uint32_t map_slot_tab = 0;
    uint32_t map_slot_feather = 40;
    bool map_cards_on_panel = false;    /* The stock silhouette as an 8-bit alpha mask beside the profile, bound
     * as the map layer's own alpha: outside it the map is transparent and
     * the stock KOMBI scene shows through, with a soft feathered edge
     * instead of the parametric rounded rectangle. Empty: no mask. */
    std::string shape_mask;
    uint32_t shape_mask_w = 0, shape_mask_h = 0;
    /* A window cut in that mask over the factory speed readout, in mask
     * pixels. The panel draws over the gauges without taking them over, so
     * alpha 0 here lets the KOMBI's own number show through the map.
     * Unset: the mask as it ships. */
    MapRect speed_window;
    /* Horizontal shear of that window, in mask px from its bottom edge to its
     * top: 0 keeps the rounded rectangle, non-zero slants it into the
     * parallelogram the factory speed backdrop uses. */
    int32_t speed_window_skew = 0;
    /* Edge feather of that window, in mask px: the clear core is the window
     * inset by this on every side, so a wider value softens the edge and pulls
     * the core in tighter around the digits. */
    uint32_t speed_window_feather = 28;
    std::string daynight_mode = "auto";   /* the phone's own day/night picture */
    uint32_t fit = 0;          /* how the frame covers the quad: 0 stretch,
        1 centre crop (cover). The renderer samples a centred sub-rect of the
        frame, so the picture keeps its own aspect without moving the quad,
        the silhouette mask or its feather. */
    std::string compatibility = "unverified";   /* unverified/testing/verified/blocked */
    RoadBands bands;            /* the phone frame's info strips on the bezel */
    SpeedPod speed_pod;         /* the self-drawn liquid-glass speed */
    GuidancePod guidance_pod;    /* top: arrow + distance + the road */
    GuidancePod trip_pod;        /* top right: what is left, and when we arrive */
    BcPod bc_pod;               /* right dial: OEM BC (Trip/TPMS/Media) */
    InfoPods info_pods;         /* maneuver card and arrival time, as glass */
    /* Where the three cards sit on this bezel: a preset per dash variant and
     * the one in force. The rects above are the measured place; a preset
     * moves them without changing their size (pod_layout.h). */
    PodLayout layout;
};

struct FullViewPlan {
    bool enabled = false;
    std::string target;             /* a cluster-render target, or empty */
    MapRect rect;                   /* unset: the renderer's fitted map area */
    SourceCrop crop;
    bool keep_aspect = true;
    bool retain_cluster_elements = true;
    bool transparent = true;
    bool experimental = false;
    uint32_t corner_radius = 0;     /* the layer quad's rounded corners, scene px */
    ClusterShape shape;             /* measured cluster silhouette (panel modes) */
    MapShape map_shape;             /* the small map's soft edges (map target) */
    /* The small map drawn over the stock slot on the PANEL target: its cards
     * then place themselves with their map_rects plus this plan's origin,
     * because those rects were measured in the 1088x480 slot's own pixels. */
    bool slot_mode = false;
    bool map_cards_on_panel = false;
    std::string shape_mask;         /* r8 silhouette mask, absolute path; empty: none */
    uint32_t shape_mask_w = 0, shape_mask_h = 0;
    MapRect speed_window;           /* mask-local window over the factory speed; unset: none */
    int32_t speed_window_skew = 0;  /* its horizontal shear, mask px bottom->top */
    uint32_t speed_window_feather = 28;  /* its edge ramp, mask px; core = window inset by this */
    std::string daynight = "auto";
    uint32_t fit = 0;                   /* 0 stretch, 1 centre crop (cover) */
    RoadBands bands;                   /* the phone frame's info strips on the bezel */
    SpeedPod speed_pod;                /* the self-drawn liquid-glass speed */
    GuidancePod guidance_pod;           /* top: arrow, distance, road */
    GuidancePod trip_pod;               /* top right: remaining and arrival */
    BcPod bc_pod;                       /* right dial: OEM BC (Trip/TPMS/Media) */
    InfoPods info_pods;                /* maneuver card and arrival time, as glass */
    std::string warning;
};

class FullViewEngine {
public:
    FullViewEngine() = default;

    /* Loads a vehicle profile. An empty path leaves the built-in default
     * profile. Returns false with *err set on an unreadable or invalid file. */
    bool load_profile(const std::string &path, std::string *err);

    bool set_mode(const std::string &text, std::string *err);
    bool set_scale_pct(unsigned pct, std::string *err);
    bool set_offset(int x, int y, std::string *err);
    bool set_keep_aspect(bool keep) { settings_.keep_aspect = keep; return true; }
    bool set_transparent(bool transparent) { settings_.transparent = transparent; return true; }

    bool enabled() const { return settings_.mode != FullViewMode::Off; }
    FullViewMode resolved_mode() const;
    std::string mode_name() const;
    std::string target_name() const;   /* map or panel; empty while off */

    /* The layer rectangle and metadata for a target of tw x th and a decoded
     * texture of tex_w x tex_h. */
    FullViewPlan plan(uint32_t tw, uint32_t th, uint32_t tex_w, uint32_t tex_h) const;

    const FullViewProfile &profile() const { return profile_; }
    const FullViewSettings &settings() const { return settings_; }

    /* centre mode's crop: a centre slice of a tex_w x tex_h frame matching
     * the profile's map_canvas shape. False when the mode is not centre or
     * no canvas is configured. */
    bool auto_crop(uint32_t tex_w, uint32_t tex_h, SourceCrop *out) const;

    std::string car_summary() const;
    std::string status_text() const;

private:
    FullViewProfile profile_;
    FullViewSettings settings_;
};

/* A profile named on the configuration as a bare word (G20) resolves to the
 * file fullview_dir holds it in (G20.conf); a name with a directory
 * separator in it is a path, taken as given. */
std::string resolve_profile_path(const std::string &dir, const std::string &name);

const char *fullview_mode_name(FullViewMode mode);

}  // namespace woc

#endif
