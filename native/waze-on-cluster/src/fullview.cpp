// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
#include "fullview.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

#include "config.h"
#include "map_geometry.h"

namespace woc {

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

bool whole(const std::string &text, long lo, long hi, long *out)
{
    if (text.empty())
        return false;
    char *end = nullptr;
    const long v = std::strtol(text.c_str(), &end, 10);
    if (!end || *end || v < lo || v > hi)
        return false;
    *out = v;
    return true;
}

bool boolean(const std::string &text, bool *out)
{
    const std::string v = lower(text);
    if (v == "0" || v == "false" || v == "no" || v == "off") {
        *out = false;
        return true;
    }
    if (v == "1" || v == "true" || v == "yes" || v == "on") {
        *out = true;
        return true;
    }
    return false;
}

/* A band slot's key: slot 0 is the bare `band`, the rest are band2_ and
 * band3_, so a profile's numbers and the log's stay the same thing. */
std::string band_key(unsigned slot, const char *suffix = "")
{
    return "band" + (slot ? std::to_string(slot + 1) : std::string()) + suffix;
}

/* An info pod's key: maneuver_pod_*, eta_pod_*. Kept in one place so the
 * conf, the parse errors and the run-time log all name the same slot. */
std::string pod_key(unsigned slot, const char *suffix = "")
{
    return std::string(info_pod_key(slot)) + "_pod" + suffix;
}

MapRect centred(const MapRect &box, uint32_t w, uint32_t h)
{
    MapRect r;
    r.w = w;
    r.h = h;
    r.x = box.x + (box.w > w ? (box.w - w) / 2 : 0);
    r.y = box.y + (box.h > h ? (box.h - h) / 2 : 0);
    return r;
}

/* The largest rect of tex_w x tex_h's shape inside box. keep false: box. */
MapRect fitted(const MapRect &box, uint32_t tex_w, uint32_t tex_h, bool keep)
{
    if (!keep || !tex_w || !tex_h)
        return box;
    uint64_t w = box.w, h = box.h;
    if ((uint64_t)tex_w * h <= (uint64_t)w * tex_h)
        w = ((uint64_t)h * tex_w + tex_h / 2) / tex_h;
    else
        h = ((uint64_t)w * tex_h + tex_w / 2) / tex_w;
    return centred(box, (uint32_t)w, (uint32_t)h);
}

/* r moved by offset, then held inside bounds (the panel). A rect too large
 * for allowed (the safe area) is fitted to allowed first: growth past the
 * safe area is refused, but a deliberate offset may reposition the map
 * anywhere inside the panel. */
MapRect constrained(MapRect r, const MapRect &allowed, const MapRect &bounds, int dx, int dy, bool keep,
                    uint32_t tex_w, uint32_t tex_h)
{
    if ((uint64_t)r.w > allowed.w || (uint64_t)r.h > allowed.h)
        r = fitted(allowed, tex_w, tex_h, keep);
    const long cx = (long)allowed.x + ((long)allowed.w - (long)r.w) / 2 + dx;
    const long cy = (long)allowed.y + ((long)allowed.h - (long)r.h) / 2 + dy;
    const long max_x = (long)bounds.x + (long)bounds.w - (long)r.w;
    const long max_y = (long)bounds.y + (long)bounds.h - (long)r.h;
    r.x = (uint32_t)(cx < (long)bounds.x ? bounds.x : cx > max_x ? max_x : cx);
    r.y = (uint32_t)(cy < (long)bounds.y ? bounds.y : cy > max_y ? max_y : cy);
    return r;
}

}  // namespace

const char *fullview_mode_name(FullViewMode mode)
{
    switch (mode) {
    case FullViewMode::Off: return "off";
    case FullViewMode::Stock: return "stock";
    case FullViewMode::Central: return "central";
    case FullViewMode::Center: return "center";
    case FullViewMode::PanelSafe: return "panel-safe";
    case FullViewMode::PanelFull: return "panel-full";
    case FullViewMode::Auto: return "auto";
    }
    return "off";
}

bool FullViewEngine::set_mode(const std::string &text, std::string *err)
{
    const std::string v = lower(text);
    if (v == "off") settings_.mode = FullViewMode::Off;
    else if (v == "stock") settings_.mode = FullViewMode::Stock;
    else if (v == "central" || v == "full") settings_.mode = FullViewMode::Central;
    else if (v == "center" || v == "centre") settings_.mode = FullViewMode::Center;
    else if (v == "panel-safe" || v == "safe") settings_.mode = FullViewMode::PanelSafe;
    else if (v == "panel-full" || v == "full-panel") settings_.mode = FullViewMode::PanelFull;
    else if (v == "auto") settings_.mode = FullViewMode::Auto;
    else {
        *err = "mode must be off, stock, central, center, panel-safe, panel-full or auto, not \"" + text + "\"";
        return false;
    }
    return true;
}

bool FullViewEngine::set_scale_pct(unsigned pct, std::string *err)
{
    if (pct < 50 || pct > 300) {
        *err = "scale_pct must be from 50 to 300, not " + std::to_string(pct);
        return false;
    }
    settings_.scale_pct = pct;
    return true;
}

bool FullViewEngine::set_offset(int x, int y, std::string *err)
{
    if (x < -1000 || x > 1000 || y < -1000 || y > 1000) {
        *err = "offsets must be from -1000 to 1000, not " + std::to_string(x) + "," + std::to_string(y);
        return false;
    }
    settings_.offset_x = x;
    settings_.offset_y = y;
    return true;
}

const char *info_pod_key(unsigned i)
{
    return i == 0 ? "maneuver" : "eta";
}

std::string resolve_profile_path(const std::string &dir, const std::string &name)
{
    if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
        return name;
    if (dir.empty())
        return name + ".conf";
    const std::string base = dir;
    std::ifstream direct((base + "/" + name).c_str());
    if (direct.good())
        return base + "/" + name;
    return base + "/" + name + ".conf";
}

/* A profile may name another one it inherits from: "base = ID7". Every key the
 * child does not set comes from that file, so the five iDrive 7 profiles that
 * share one measured geometry carry their identity only, and a retune lands in
 * one file instead of six. A bare name resolves beside the child (<name>.conf
 * in the same directory), which is how the vehicle directory is laid out; a
 * name with a separator is a path. A cycle, or a chain longer than
 * kMaxProfileChain, is an error rather than a silent stop: a profile that only
 * half inherits is worse than one that does not load at all. */
namespace {

const size_t kMaxProfileChain = 4;

std::string trimmed(const std::string &text)
{
    const size_t b = text.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return std::string();
    const size_t e = text.find_last_not_of(" \t\r\n");
    return text.substr(b, e - b + 1);
}

/* The "base" line of a profile, read before the file reaches the config
 * parser: the base has to be loaded first, and the parser rejects keys it has
 * not been told about. */
bool profile_base_of(const std::string &path, std::string *base, std::string *err)
{
    std::ifstream f(path.c_str());
    if (!f) {
        *err = "cannot read " + path;
        return false;
    }
    base->clear();
    std::string line;
    while (std::getline(f, line)) {
        const size_t hash = line.find('#');
        if (hash != std::string::npos)
            line.erase(hash);
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        if (trimmed(line.substr(0, eq)) != "base")
            continue;
        *base = trimmed(line.substr(eq + 1));
        return true;
    }
    return true;
}

std::string resolve_beside(const std::string &file, const std::string &name)
{
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
        return name;
    const size_t slash = file.find_last_of("/\\");
    const std::string dir = slash == std::string::npos ? std::string() : file.substr(0, slash + 1);
    if (std::ifstream((dir + name).c_str()).good())
        return dir + name;
    return dir + name + ".conf";
}

}  // namespace

bool FullViewEngine::load_profile(const std::string &path, std::string *err)
{
    if (path.empty())
        return true;
    cld::Config cfg;
    cfg.define("car_code", "unknown");
    cfg.define("mgu_version", "");
    cfg.define("cluster_hardware", "");
    cfg.define("cluster_software", "");
    cfg.define("map_slot", "0x100");
    cfg.define("display_slot", "0x203");
    cfg.define("display_size", "1920x720");
    cfg.define("map_rect", "");
    cfg.define("safe_rect", "");
    cfg.define("src_crop", "");
    cfg.define("crop_output", "0");
    cfg.define("map_canvas", "");
    cfg.define("corner_radius", "0");
    cfg.define("shape_top", "");
    cfg.define("shape_bottom", "");
    cfg.define("shape_arch", "0");
    cfg.define("shape_fade_top", "0");
    cfg.define("shape_fade_bottom", "0");
    cfg.define("shape_fade_black", "0");
    cfg.define("shape_feather_top", "0");
    /* The small map's soft edges, on the map target only: a profile that asks
     * for nothing gets the plain rectangle. The slot shape below
     * (map_slot_rect) is the one that ships, and it dissolves its own edges. */
    cfg.define("map_shape_fade_bottom", "0");
    cfg.define("map_shape_fade_top", "0");
    /* The small map's contour, the panel's numbers scaled from the panel quad
     * (1632x608) to the stock navigation area (1088x480) -- the same
     * proportions the inner arc was tuned at: centre 342/608 (it was 374/720
     * before the band crop re-based the quad), 354 above it, 360 below, 168 of
     * feather. The bottom arc ends past the quad's last row on purpose, so the
     * map keeps the middle of its bottom edge all the way down while the sides
     * uncover the KOMBI. Written as RxRy, the same way shape_top/shape_bottom
     * are: map_shape_top is (cy, ry_top), map_shape_bottom is (ry_bottom,
     * feather).
     *
     * Empty by default, and deliberately so: these four numbers are in the
     * quad's own pixels, and a platform whose map target is not the ID7's
     * 1088x480 box (i20's 874x749 centre canvas) would get an arc in the
     * wrong place. The ID7 family and the G08 set them in their profiles. */
    cfg.define("map_shape_top", "");
    cfg.define("map_shape_bottom", "");
    cfg.define("alert", "1");
    cfg.define("alert_limit_kmh", "0");
    cfg.define("alert_grace", "1");
    /* 80 / 170 are the tuned values, not placeholders: the contour's
     * curvature radius at the left and right extremes is only ry^2/rx, so a
     * wider band piles up at the two ends and reads as a pear, and a rim that
     * does not fade out over the quad's bottom rows spreads across the
     * instruments. A profile may still override either key. */
    cfg.define("alert_band", "80");
    cfg.define("alert_bottom", "170");
    cfg.define("shape_mask", "");
    cfg.define("shape_mask_size", "");
    cfg.define("speed_window", "");
    cfg.define("speed_window_skew", "0");
    cfg.define("speed_window_feather", "28");
    cfg.define("speed_pod", "0");
    cfg.define("speed_pod_rect", "");
    /* The pod's rect on the small-map target, in that target's own pixels.
     * Empty: the pod stays off the small map. It cannot reuse speed_pod_rect
     * there -- that one is measured on the panel, and 370,326 on a 1088x480
     * slot is a different place entirely (it would sit under the left gauge,
     * not on the map). */
    cfg.define("speed_pod_map_rect", "");
    cfg.define("speed_pod_blur", "12");
    cfg.define("speed_pod_feather", "14");
    cfg.define("speed_pod_alpha", "214");
    cfg.define("speed_pod_digits", "3");
    cfg.define("speed_pod_font_pct", "84");
    cfg.define("speed_pod_fps", "5");
    cfg.define("speed_pod_unit", "1");
    cfg.define("speed_pod_liquid", "0");
    cfg.define("speed_pod_plate", "1");
    cfg.define("guidance_pod", "0");
    cfg.define("guidance_pod_rect", "");
    cfg.define("guidance_pod_blur", "12");
    cfg.define("guidance_pod_feather", "14");
    cfg.define("guidance_pod_alpha", "214");
    /* The turn and arrival cards are event driven: their content changes
     * seconds apart, so repeating them every 200 ms only spends the shared
     * upload budget the map needs. The speed digits, which do change per
     * frame, stay at 5. */
    cfg.define("guidance_pod_fps", "2");
    cfg.define("guidance_pod_liquid", "1");
    cfg.define("guidance_pod_plate", "1");
    /* The card's rect on the small-map target (the stock central map
     * slot), in that target's own pixels. Empty: the card stays off it. */
    cfg.define("guidance_pod_map_rect", "");
    /* The card's place on the HUD: no rect, because it is laid out from the
     * HUD map's own quad (centred across it, hud_gap above its top edge).
     * That keeps it above the arrow when the HUD map is resized or moved by
     * the two settings the app writes. The HUD draws it plate-less. */
    cfg.define("guidance_pod_hud", "0");
    cfg.define("guidance_pod_hud_w", "400");
    cfg.define("guidance_pod_hud_h", "72");
    cfg.define("guidance_pod_hud_gap", "6");
    /* Where on the HUD the card sits: 0 the map's top right, 1 its bottom
     * right, 2 the HUD's own top right, 3 its bottom right; hud_gap inside
     * that corner, then dx/dy pixels of nudge. The size is the card's own and
     * never follows the map's quad, so the app's HUD width setting moves the
     * picture under an unchanged card. hud_cap is the reading's height, px
     * (0: from the card's height, as on the panel). */
    cfg.define("guidance_pod_hud_anchor", "0");
    cfg.define("guidance_pod_hud_dx", "0");
    cfg.define("guidance_pod_hud_dy", "0");
    cfg.define("guidance_pod_hud_cap", "0");
    cfg.define("trip_pod", "0");
    cfg.define("trip_pod_rect", "");
    cfg.define("trip_pod_blur", "12");
    cfg.define("trip_pod_feather", "14");
    cfg.define("trip_pod_alpha", "214");
    cfg.define("trip_pod_fps", "2");
    cfg.define("trip_pod_liquid", "1");
    cfg.define("trip_pod_plate", "1");
    cfg.define("trip_pod_map_rect", "");
    cfg.define("trip_pod_hud", "0");
    cfg.define("trip_pod_hud_w", "400");
    cfg.define("trip_pod_hud_h", "72");
    cfg.define("trip_pod_hud_gap", "6");
    cfg.define("trip_pod_hud_anchor", "0");
    cfg.define("trip_pod_hud_dx", "0");
    cfg.define("trip_pod_hud_dy", "0");
    cfg.define("trip_pod_hud_cap", "0");
    cfg.define("bc_pod", "0");
    cfg.define("bc_pod_rect", "");
    cfg.define("bc_pod_blur", "20");
    cfg.define("bc_pod_feather", "14");
    cfg.define("bc_pod_alpha", "214");
    cfg.define("bc_pod_fps", "1");
    cfg.define("bc_pod_liquid", "1");
    cfg.define("bc_pod_plate", "1");
    /* The stock navigation slot on the panel, and the tongue that carries the
     * middle of its bottom edge down to the cluster's own bottom. Set, the
     * small map is drawn on the panel target over this rectangle; unset, it
     * stays on the map's 1088x480 scene as before. A tongue of 0 makes the
     * layer a plain rectangle the height of slot + extend. */
    cfg.define("map_slot_rect", "");
    cfg.define("map_slot_extend", "0");
    cfg.define("map_slot_tab", "0");
    cfg.define("map_slot_feather", "40");
    cfg.define("map_cards_on_panel", "0");
    /* Where the cards sit on a bezel that is not the measured one: an M badge
     * in the left dial, the driver-attention camera window in the top centre,
     * both, or neither. Six numbers a preset, the speed card's dx,dy then the
     * turn and trip cards', in the target's pixels. All zero leaves the rects
     * above exactly where they are. A profile fills the numbers in; the
     * layout file picks the preset while the service runs. */
    cfg.define("layout_preset", "none");
    cfg.define("layout_none", "0,0,0,0,0,0");
    cfg.define("layout_m", "0,0,0,0,0,0");
    cfg.define("layout_camera", "0,0,0,0,0,0");
    cfg.define("layout_both", "0,0,0,0,0,0");
    cfg.define("map_layout_none", "0,0,0,0,0,0");
    cfg.define("map_layout_m", "0,0,0,0,0,0");
    cfg.define("map_layout_camera", "0,0,0,0,0,0");
    cfg.define("map_layout_both", "0,0,0,0,0,0");
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        cfg.define(pod_key(i).c_str(), "0");
        cfg.define(pod_key(i, "_rect").c_str(), "");
        cfg.define(pod_key(i, "_src").c_str(), "");
        cfg.define(pod_key(i, "_blur").c_str(), "8");
        cfg.define(pod_key(i, "_feather").c_str(), "16");
        cfg.define(pod_key(i, "_alpha").c_str(), "222");
        cfg.define(pod_key(i, "_inset").c_str(), "8");
        cfg.define(pod_key(i, "_smoke").c_str(), "62");
        cfg.define(pod_key(i, "_fps").c_str(), "5");
    }
    cfg.define("fit", "stretch");
    cfg.define("scale_pct", "100");
    cfg.define("offset_x", "0");
    cfg.define("offset_y", "0");
    cfg.define("keep_aspect", "1");
    cfg.define("transparent", "1");
    cfg.define("daynight", "auto");
    cfg.define("compatibility", "unverified");
    cfg.define("base", "");
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        cfg.define(band_key(i).c_str(), "0");
        cfg.define(band_key(i, "_src_y").c_str(), "0");
        cfg.define(band_key(i, "_src_h").c_str(), "0");
        cfg.define(band_key(i, "_src_x").c_str(), "0");
        cfg.define(band_key(i, "_src_w").c_str(), "0");
        cfg.define(band_key(i, "_rect").c_str(), "");
        cfg.define(band_key(i, "_fps").c_str(), "5");
        cfg.define(band_key(i, "_feather").c_str(), "24");
    }
    /* The base chain, root first, then this file over it: the child's keys win
     * and everything it leaves out keeps the base's value. */
    std::vector<std::string> chain;
    std::string base;
    if (!profile_base_of(path, &base, err))
        return false;
    std::string from = path;
    while (!base.empty()) {
        if (chain.size() >= kMaxProfileChain) {
            *err = path + ": base chain longer than " + std::to_string(kMaxProfileChain);
            return false;
        }
        const std::string next = resolve_beside(from, base);
        if (next == path || std::find(chain.begin(), chain.end(), next) != chain.end()) {
            *err = path + ": base cycle through " + next;
            return false;
        }
        chain.push_back(next);
        from = next;
        if (!profile_base_of(next, &base, err))
            return false;
    }
    for (size_t i = chain.size(); i-- > 0;) {
        if (!cfg.load(chain[i], err))
            return false;
    }
    if (!cfg.load(path, err))
        return false;

    FullViewProfile p;
    p.car_code = cfg.str("car_code");
    p.mgu_version = cfg.str("mgu_version");
    p.cluster_hardware = cfg.str("cluster_hardware");
    p.cluster_software = cfg.str("cluster_software");
    p.map_slot = cfg.str("map_slot");
    p.display_slot = cfg.str("display_slot");
    p.compatibility = lower(cfg.str("compatibility"));
    p.daynight_mode = lower(cfg.str("daynight"));
    if (p.daynight_mode != "auto") {
        *err = "daynight must be auto (the phone supplies the day/night picture)";
        return false;
    }
    if (p.compatibility != "unverified" && p.compatibility != "testing" && p.compatibility != "verified" &&
        p.compatibility != "blocked") {
        *err = "compatibility must be unverified, testing, verified or blocked, not \"" + p.compatibility + "\"";
        return false;
    }
    if (!cfg.size("display_size", &p.display_w, &p.display_h) || !p.display_w || !p.display_h) {
        *err = "display_size must be WxH";
        return false;
    }
    const std::string canvas = cfg.str("map_canvas");
    if (!canvas.empty()) {
        if (!cfg.size("map_canvas", &p.map_canvas_w, &p.map_canvas_h) || !p.map_canvas_w || !p.map_canvas_h) {
            *err = "map_canvas must be WxH";
            return false;
        }
    }
    long v = 0;
    if (!whole(cfg.str("corner_radius"), 0, 1000, &v)) {
        *err = "corner_radius must be a whole number from 0 to 1000";
        return false;
    }
    p.corner_radius = (uint32_t)v;
    /* The measured silhouette: top and bottom corners are separate elliptical
     * radii. Zero/empty keeps the plain corner_radius rounded rectangle. */
    for (int i = 0; i < 2; i++) {
        const char *key = i ? "shape_bottom" : "shape_top";
        uint32_t &rx = i ? p.shape.bottom_rx : p.shape.top_rx;
        uint32_t &ry = i ? p.shape.bottom_ry : p.shape.top_ry;
        if (cfg.str(key).empty())
            continue;
        if (!cfg.size(key, &rx, &ry) || !rx || !ry) {
            *err = std::string(key) + " must be RxRy (two positive whole numbers, e.g. 420x300)";
            return false;
        }
        if (rx > 1000 || ry > 1000) {
            *err = std::string(key) + " radii must be at most 1000";
            return false;
        }
    }
    if (!whole(cfg.str("shape_arch"), 0, 400, &v)) {
        *err = "shape_arch must be a whole number from 0 to 400";
        return false;
    }
    p.shape.arch = (uint32_t)v;
    /* The arc falloffs, in quad px (shape_mask.h u_fade). Zero keeps the
     * shipped bands; a small shape_fade_top lets the phone's own cards at
     * the top of the frame through the contour. */
    if (!whole(cfg.str("shape_fade_top"), 0, 480, &v)) {
        *err = "shape_fade_top must be a whole number from 0 to 480";
        return false;
    }
    p.shape.fade_top = (uint32_t)v;
    if (!whole(cfg.str("shape_fade_bottom"), 0, 480, &v)) {
        *err = "shape_fade_bottom must be a whole number from 0 to 480";
        return false;
    }
    p.shape.fade_bottom = (uint32_t)v;
    /* With the map kept opaque to the panel's bottom edge, the band cannot
     * stay transparent: it would reveal the stock scene under a card that
     * sits on it. flag: darken the picture there instead of fading it. */
    if (!whole(cfg.str("shape_fade_black"), 0, 1, &v)) {
        *err = "shape_fade_black must be 0 or 1";
        return false;
    }
    p.shape.fade_black = (uint32_t)v;
    if (!whole(cfg.str("shape_feather_top"), 0, 1000, &v)) {
        *err = "shape_feather_top must be a whole number from 0 to 1000";
        return false;
    }
    p.shape.feather_top = (uint32_t)v;
    /* The small map's soft edges run over its own 480 rows, so the same
     * limit applies; 0 is a straight edge. */
    if (!whole(cfg.str("map_shape_fade_bottom"), 0, 480, &v)) {
        *err = "map_shape_fade_bottom must be a whole number from 0 to 480";
        return false;
    }
    p.map_shape.fade_bottom = (uint32_t)v;
    if (!whole(cfg.str("map_shape_fade_top"), 0, 480, &v)) {
        *err = "map_shape_fade_top must be a whole number from 0 to 480";
        return false;
    }
    p.map_shape.fade_top = (uint32_t)v;
    /* The small map's own inner arc: map_shape_top is (cy, ry_top) and
     * map_shape_bottom is (ry_bottom, feather), the same pair format as the
     * panel's shape_top/shape_bottom. Either pair empty: no arc, and the
     * layer keeps the rectangle with the soft edges the two values above
     * describe. */
    for (int i = 0; i < 2; i++) {
        const char *key = i ? "map_shape_bottom" : "map_shape_top";
        uint32_t &rx = i ? p.map_shape.ry_bottom : p.map_shape.cy;
        uint32_t &ry = i ? p.map_shape.feather : p.map_shape.ry_top;
        if (cfg.str(key).empty())
            continue;
        if (!cfg.size(key, &rx, &ry) || !rx || !ry) {
            *err = std::string(key) + " must be RxRy (two positive whole numbers, e.g. 249x236)";
            return false;
        }
        if (rx > 1000 || ry > 1000) {
            *err = std::string(key) + " radii must be at most 1000";
            return false;
        }
    }
    /* Half an arc cannot be drawn: the renderer takes all four numbers or
     * none, so a profile that sets one pair only gets the rectangle. */
    if (!p.map_shape.arc())
        p.map_shape.cy = p.map_shape.ry_top = p.map_shape.ry_bottom = p.map_shape.feather = 0;
    /* The stock slot on the panel, and the tongue that carries the middle of
     * its bottom edge down to the cluster's bottom. */
    if (!cfg.str("map_slot_rect").empty()) {
        const char *swhy = parse_map_rect(cfg.str("map_slot_rect"), &p.map_slot_rect);
        if (swhy) {
            *err = std::string("map_slot_rect: ") + swhy;
            return false;
        }
        const MapRect &sr = p.map_slot_rect;
        if (!sr.set() || (sr.w & 3u) || sr.w < 256 || sr.h < 128) {
            *err = "map_slot_rect needs a whole rect with W a multiple of 4, at least 256x128";
            return false;
        }
        if (!whole(cfg.str("map_slot_extend"), 0, 400, &v)) {
            *err = "map_slot_extend must be a whole number from 0 to 400";
            return false;
        }
        p.map_slot_extend = (uint32_t)v;
        if (!whole(cfg.str("map_slot_tab"), 0, 1920, &v)) {
            *err = "map_slot_tab must be a whole number from 0 to 1920";
            return false;
        }
        p.map_slot_tab = (uint32_t)v;
        if (!whole(cfg.str("map_slot_feather"), 0, 400, &v)) {
            *err = "map_slot_feather must be a whole number from 0 to 400";
            return false;
        }
        p.map_slot_feather = (uint32_t)v ? (uint32_t)v : 40;
        if (p.map_slot_tab && p.map_slot_tab > sr.w)
            p.map_slot_tab = sr.w;
        /* A tongue narrower than its own feather could not dissolve; keep it
         * wide enough to be seen. */
        if (p.map_slot_tab && p.map_slot_tab / 2 <= p.map_slot_feather)
            p.map_slot_tab = 2 * p.map_slot_feather + 8;
    }
    if (!whole(cfg.str("map_cards_on_panel"), 0, 1, &v)) {
        *err = "map_cards_on_panel must be 0 or 1";
        return false;
    }
    p.map_cards_on_panel = v != 0;
    /* The overspeed rim. Defaults come from the profile parser's own values,
     * so a profile written before this existed keeps the effect on and waits
     * for a limit rather than turning it off. */
    if (!whole(cfg.str("alert"), 0, 1, &v)) {
        *err = "alert must be 0 or 1";
        return false;
    }
    p.shape.alert = (uint32_t)v;
    if (!whole(cfg.str("alert_limit_kmh"), 0, 250, &v)) {
        *err = "alert_limit_kmh must be a whole number from 0 to 250";
        return false;
    }
    p.shape.alert_limit = (uint32_t)v;
    if (!whole(cfg.str("alert_grace"), 0, 30, &v)) {
        *err = "alert_grace must be a whole number from 0 to 30";
        return false;
    }
    p.shape.alert_grace = (uint32_t)v;
    if (!whole(cfg.str("alert_band"), 0, 300, &v)) {
        *err = "alert_band must be a whole number from 0 to 300";
        return false;
    }
    p.shape.alert_band = (uint32_t)v;
    /* The band at the bottom of the map the rim must not enter, quad px:
     * the speed pod and the trip dial live there, and the arc's own outline
     * is already past the panel's last row, so an unclipped rim spread along
     * the bottom edge instead of ringing the picture. 0 keeps the rim
     * following the contour all the way down. */
    if (!whole(cfg.str("alert_bottom"), 0, 480, &v)) {
        *err = "alert_bottom must be a whole number from 0 to 480";
        return false;
    }
    p.shape.alert_bottom = (uint32_t)v;
    /* The stock silhouette as an alpha mask: an overlay layer paints the
     * bezel black outside it. Relative paths are resolved beside the profile,
     * where fullview-profile.sh puts the vehicles/ tree. */
    p.shape_mask = cfg.str("shape_mask");
    if (!p.shape_mask.empty()) {
        if (!cfg.size("shape_mask_size", &p.shape_mask_w, &p.shape_mask_h) || !p.shape_mask_w ||
            !p.shape_mask_h) {
            *err = "shape_mask_size must be WxH (e.g. 960x360) when shape_mask is set";
            return false;
        }
        if ((uint64_t)p.shape_mask_w * p.shape_mask_h > 4u * 1024u * 1024u) {
            *err = "shape_mask is larger than 4 megapixels";
            return false;
        }
        if (p.shape_mask[0] != '/') {
            const size_t slash = path.find_last_of('/');
            p.shape_mask = (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + p.shape_mask;
        }
    }
    /* The window is cut in the mask at upload time (map_feed.cpp), in mask
     * pixels, so moving it on the car is a profile push, not a new mask. */
    if (!cfg.str("speed_window").empty()) {
        if (p.shape_mask.empty()) {
            *err = "speed_window needs shape_mask: the window is cut in the mask";
            return false;
        }
        const char *why = parse_map_rect(cfg.str("speed_window"), &p.speed_window);
        if (why) {
            *err = std::string("speed_window: ") + why;
            return false;
        }
        if (p.speed_window.w < 64 || p.speed_window.h < 64 ||
            (uint64_t)p.speed_window.x + p.speed_window.w > p.shape_mask_w ||
            (uint64_t)p.speed_window.y + p.speed_window.h > p.shape_mask_h) {
            *err = "speed_window must be at least 64x64 and lie inside shape_mask_size";
            return false;
        }
    }
    {
        long v = 0;
        if (!whole(cfg.str("speed_window_skew"), -200, 200, &v)) {
            *err = "speed_window_skew must be a whole number from -200 to 200";
            return false;
        }
        p.speed_window_skew = (int32_t)v;
    }
    {
        long v = 0;
        if (!whole(cfg.str("speed_window_feather"), 0, 64, &v)) {
            *err = "speed_window_feather must be a whole number from 0 to 64";
            return false;
        }
        p.speed_window_feather = (uint32_t)v;
    }
    /* The speed is drawn, not cut out of the silhouette. Its rect doubles as
     * the overlay layer's frame, so the same even/multiple-of-four rules a
     * video layer imposes on a frame apply here. */
    {
        long v = 0;
        if (!whole(cfg.str("speed_pod"), 0, 1, &v)) {
            *err = "speed_pod must be 0 or 1";
            return false;
        }
        p.speed_pod.enabled = (v == 1);
    }
    if (p.speed_pod.enabled) {
        const char *why = parse_map_rect(cfg.str("speed_pod_rect"), &p.speed_pod.rect);
        if (why) {
            *err = std::string("speed_pod_rect: ") + why;
            return false;
        }
        const MapRect &r = p.speed_pod.rect;
        if (!r.set() || (r.w & 3u) || (r.h & 1u) || r.w < 64 || r.h < 32 || r.w > 1024 || r.h > 512) {
            *err = "speed_pod_rect needs W a multiple of 4, H even, 64x32..1024x512";
            return false;
        }
        if (!cfg.str("speed_pod_map_rect").empty()) {
            const char *mwhy = parse_map_rect(cfg.str("speed_pod_map_rect"), &p.speed_pod.map_rect);
            if (mwhy) {
                *err = std::string("speed_pod_map_rect: ") + mwhy;
                return false;
            }
            const MapRect &mr = p.speed_pod.map_rect;
            if (!mr.set() || (mr.w & 3u) || (mr.h & 1u) || mr.w < 64 || mr.h < 32 ||
                mr.w > 1024 || mr.h > 512) {
                *err = "speed_pod_map_rect needs W a multiple of 4, H even, 64x32..1024x512";
                return false;
            }
        }
        const char *keys[] = {"speed_pod_blur", "speed_pod_feather", "speed_pod_alpha",
                              "speed_pod_digits", "speed_pod_fps", "speed_pod_unit"};
        const long maxes[] = {64, 64, 255, 3, 30, 1};
        const long mins[] = {0, 0, 1, 1, 1, 0};
        uint32_t *dst[] = {&p.speed_pod.blur, &p.speed_pod.feather, &p.speed_pod.alpha,
                           &p.speed_pod.digits, &p.speed_pod.fps, nullptr};
        for (unsigned i = 0; i < 6; i++) {
            long v = 0;
            if (!whole(cfg.str(keys[i]), mins[i], maxes[i], &v)) {
                *err = std::string(keys[i]) + " is out of range";
                return false;
            }
            if (dst[i])
                *dst[i] = (uint32_t)v;
            else
                p.speed_pod.unit = (v == 1);
        }
        long font_pct = 0;
        if (!whole(cfg.str("speed_pod_font_pct"), 40, 90, &font_pct)) {
            *err = "speed_pod_font_pct is out of range";
            return false;
        }
        p.speed_pod.font_pct = (uint32_t)font_pct;

        long liquid = 0, plate = 1;
        if (!whole(cfg.str("speed_pod_liquid"), 0, 1, &liquid)) {
            *err = "speed_pod_liquid is out of range";
            return false;
        }
        if (!whole(cfg.str("speed_pod_plate"), 0, 1, &plate)) {
            *err = "speed_pod_plate is out of range";
            return false;
        }
        p.speed_pod.liquid = (liquid == 1);
        p.speed_pod.plate = (plate == 1);
    }
    /* The PMG guidance cards: three independent overlay layers, stacked down
     * the panel's centre line. The top one draws the next maneuver, the
     * middle what is left of the trip, the bottom the arrival clock. None is
     * a rect of the phone's frame -- all are drawn from carplay's route
     * data, so they can sit anywhere on the panel without touching the
     * map's shape or falloff bands. The slot order is the card's `kind`. */
    const char *card_names[] = {"guidance_pod", "trip_pod"};
    GuidancePod *cards[] = {&p.guidance_pod, &p.trip_pod};
    const unsigned card_count = (unsigned)(sizeof(cards) / sizeof(cards[0]));
    for (unsigned c = 0; c < card_count; c++) {
        const std::string key = card_names[c];
        GuidancePod &card = *cards[c];
        long v = 0;
        if (!whole(cfg.str(key.c_str()), 0, 1, &v)) {
            *err = key + " must be 0 or 1";
            return false;
        }
        card.enabled = (v == 1);
        card.kind = (int)c;
        if (!card.enabled)
            continue;
        const std::string rect_key = key + "_rect";
        const char *why = parse_map_rect(cfg.str(rect_key.c_str()), &card.rect);
        if (why) {
            *err = rect_key + ": " + why;
            return false;
        }
        const MapRect &r = card.rect;
        if (!r.set() || (r.w & 3u) || (r.h & 1u) || r.w < 64 || r.h < 32 || r.w > 1024 || r.h > 512) {
            *err = rect_key + " needs W a multiple of 4, H even, 64x32..1024x512";
            return false;
        }
        const char *suffix[] = {"_blur", "_feather", "_alpha", "_fps"};
        const long maxes[] = {64, 64, 255, 30};
        const long mins[] = {0, 0, 1, 1};
        uint32_t *dst[] = {&card.blur, &card.feather, &card.alpha, &card.fps};
        for (unsigned i = 0; i < 4; i++) {
            long n = 0;
            const std::string k = key + suffix[i];
            if (!whole(cfg.str(k.c_str()), mins[i], maxes[i], &n)) {
                *err = k + " is out of range";
                return false;
            }
            *dst[i] = (uint32_t)n;
        }
        long liquid = 1;
        if (!whole(cfg.str((key + "_liquid").c_str()), 0, 1, &liquid)) {
            *err = key + "_liquid is out of range";
            return false;
        }
        card.liquid = (liquid == 1);
        long plate = 1;
        if (!whole(cfg.str((key + "_plate").c_str()), 0, 1, &plate)) {
            *err = key + "_plate is out of range";
            return false;
        }
        card.plate = (plate == 1);
        /* The card's place on the small-map target, in that target's own
         * pixels. Optional: without it the card stays off the small map, so a
         * profile that only ever runs full-panel keeps one rect to think
         * about. */
        const std::string map_rect_key = key + "_map_rect";
        if (!cfg.str(map_rect_key.c_str()).empty()) {
            const char *mwhy = parse_map_rect(cfg.str(map_rect_key.c_str()), &card.map_rect);
            if (mwhy) {
                *err = map_rect_key + ": " + mwhy;
                return false;
            }
            const MapRect &mr = card.map_rect;
            if (!mr.set() || (mr.w & 3u) || (mr.h & 1u) || mr.w < 64 || mr.h < 32 ||
                mr.w > 1024 || mr.h > 512) {
                *err = map_rect_key + " needs W a multiple of 4, H even, 64x32..1024x512";
                return false;
            }
        }
        /* The card above the HUD's arrow: a size and the distance it keeps
         * from the map's top edge. The place itself is worked out from the
         * map's quad at draw time, so a HUD map resized or moved after this
         * profile was written still carries the card right above it. */
        long hud = 0;
        if (!whole(cfg.str((key + "_hud").c_str()), 0, 1, &hud)) {
            *err = key + "_hud is out of range";
            return false;
        }
        card.hud = (hud == 1);
        if (!card.hud)
            continue;
        long hud_num = 0;
        const char *hud_keys[] = {"_hud_w", "_hud_h", "_hud_gap", "_hud_anchor", "_hud_cap"};
        uint32_t *hud_dst[] = {&card.hud_w, &card.hud_h, &card.hud_gap, &card.hud_anchor, &card.hud_cap};
        const long hud_maxes[] = {1024, 512, 200, 3, 200};
        const long hud_mins[] = {64, 32, 0, 0, 0};
        for (unsigned i = 0; i < 5; i++) {
            const std::string k = key + hud_keys[i];
            if (!whole(cfg.str(k.c_str()), hud_mins[i], hud_maxes[i], &hud_num)) {
                *err = k + " is out of range";
                return false;
            }
            *hud_dst[i] = (uint32_t)hud_num;
        }
        /* The nudge away from that corner, signed: the card has to be able to
         * line up with the factory speed readout beside the map. */
        const char *nudge_keys[] = {"_hud_dx", "_hud_dy"};
        int32_t *nudge_dst[] = {&card.hud_dx, &card.hud_dy};
        for (unsigned i = 0; i < 2; i++) {
            const std::string k = key + nudge_keys[i];
            if (!whole(cfg.str(k.c_str()), -512, 512, &hud_num)) {
                *err = k + " is out of range";
                return false;
            }
            *nudge_dst[i] = (int32_t)hud_num;
        }
        if ((card.hud_w & 3u) || (card.hud_h & 1u)) {
            *err = key + "_hud_w needs a multiple of 4 and _hud_h an even number";
            return false;
        }
    }
    /* Right-dial OEM BC (on-board computer) card, fullscreen only. */
    {
        long v = 0;
        if (!whole(cfg.str("bc_pod"), 0, 1, &v)) {
            *err = "bc_pod must be 0 or 1";
            return false;
        }
        p.bc_pod.enabled = (v == 1);
    }
    if (p.bc_pod.enabled) {
        const char *why = parse_map_rect(cfg.str("bc_pod_rect"), &p.bc_pod.rect);
        if (why) {
            *err = std::string("bc_pod_rect: ") + why;
            return false;
        }
        const MapRect &r = p.bc_pod.rect;
        /* The BC page covers the cluster's right wing, not a small card: the
         * wing is ~536x520 on a 1920x720 panel, so the height limit is the
         * panel's own, not a card's. */
        if (!r.set() || (r.w & 3u) || (r.h & 1u) || r.w < 64 || r.h < 32 || r.w > 1024 || r.h > 720) {
            *err = "bc_pod_rect needs W a multiple of 4, H even, 64x32..1024x720";
            return false;
        }
        const char *keys[] = {"bc_pod_blur", "bc_pod_feather", "bc_pod_alpha", "bc_pod_fps"};
        const long mins[] = {0, 0, 1, 1};
        const long maxes[] = {64, 64, 255, 30};
        uint32_t *dst[] = {&p.bc_pod.blur, &p.bc_pod.feather, &p.bc_pod.alpha, &p.bc_pod.fps};
        for (unsigned i = 0; i < 4; i++) {
            long n = 0;
            if (!whole(cfg.str(keys[i]), mins[i], maxes[i], &n)) {
                *err = std::string(keys[i]) + " is out of range";
                return false;
            }
            *dst[i] = (uint32_t)n;
        }
        long liquid = 1, plate = 1;
        if (!whole(cfg.str("bc_pod_liquid"), 0, 1, &liquid)) {
            *err = "bc_pod_liquid is out of range";
            return false;
        }
        if (!whole(cfg.str("bc_pod_plate"), 0, 1, &plate)) {
            *err = "bc_pod_plate is out of range";
            return false;
        }
        p.bc_pod.liquid = (liquid == 1);
        p.bc_pod.plate = (plate == 1);
    }
    /* The card places a dash variant needs. A preset only moves a card, so
     * a bad number is a profile error the car should hear about at start,
     * not a silent zero. */
    for (unsigned i = 0; i < kLayoutPresets; i++) {
        const std::string key = std::string("layout_") + kLayoutPresetNames[i];
        const char *why = parse_pod_shift(cfg.str(key.c_str()), &p.layout.presets[i]);
        if (why) {
            *err = key + ": " + why;
            return false;
        }
        const std::string mkey = std::string("map_layout_") + kLayoutPresetNames[i];
        const char *mwhy = parse_pod_shift(cfg.str(mkey.c_str()), &p.layout.map_presets[i]);
        if (mwhy) {
            *err = mkey + ": " + mwhy;
            return false;
        }
    }
    if (!p.layout.select(cfg.str("layout_preset"))) {
        *err = "layout_preset must be none, m, camera or both";
        return false;
    }
    /* The phone's maneuver card and arrival time: two glass pods, each with
     * its own rect on the panel and its own source rect in the decoded frame.
     * The source rect is where ICSafeAreaProvider's view/safe area made the
     * phone draw them; nothing here asks the phone for route data. */
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        InfoPod &ip = p.info_pods.v[i];
        const std::string name = pod_key(i);
        long v = 0;
        if (!whole(cfg.str(name.c_str()), 0, 1, &v)) {
            *err = name + " must be 0 or 1";
            return false;
        }
        ip.enabled = (v == 1);
        /* A disabled pod still parses its measured geometry when the conf
         * carries it, so switching it back on is a one-line push; a
         * disabled pod without geometry (the bare template) stays as it is. */
        if (!ip.enabled && cfg.str(pod_key(i, "_rect").c_str()).empty())
            continue;
        const char *why = parse_map_rect(cfg.str(pod_key(i, "_rect").c_str()), &ip.rect);
        if (why) {
            *err = pod_key(i, "_rect: ") + why;
            return false;
        }
        if (!ip.rect.set() || (ip.rect.w & 3u) || (ip.rect.h & 1u) || ip.rect.w < 64 ||
            ip.rect.h < 32 || ip.rect.w > 1792 || ip.rect.h > 512) {
            *err = pod_key(i, "_rect needs W a multiple of 4, H even, 64x32..1792x512");
            return false;
        }
        why = parse_map_rect(cfg.str(pod_key(i, "_src").c_str()), &ip.src);
        if (why) {
            *err = pod_key(i, "_src: ") + why;
            return false;
        }
        if (!ip.src.set() || (ip.src.x & 1u) || (ip.src.y & 1u) || (ip.src.w & 3u) ||
            (ip.src.h & 1u) || ip.src.w < 16 || ip.src.h < 16) {
            *err = pod_key(i, "_src needs X,Y even, W a multiple of 4, H even, >=16x16");
            return false;
        }
        const char *keys[] = {"_blur", "_feather", "_alpha", "_inset", "_smoke", "_fps"};
        const long mins[] = {0, 0, 1, 0, 0, 1};
        const long maxes[] = {64, 64, 255, 64, 100, 30};
        uint32_t *dst[] = {&ip.blur, &ip.feather, &ip.alpha, &ip.inset, &ip.smoke, &ip.fps};
        for (unsigned k = 0; k < 6; k++) {
            const std::string key = pod_key(i, keys[k]);
            if (!whole(cfg.str(key.c_str()), mins[k], maxes[k], &v)) {
                *err = key + " is out of range";
                return false;
            }
            *dst[k] = (uint32_t)v;
        }
        if (ip.inset & 1u) {
            *err = pod_key(i, "_inset must be even (NV12 chroma alignment)");
            return false;
        }
        if (ip.inset * 2 + 16 >= std::min(ip.rect.w, ip.rect.h)) {
            *err = pod_key(i, "_inset leaves no room for the card");
            return false;
        }
    }
    if (cfg.has("map_rect")) {
        const char *why = parse_map_rect(cfg.str("map_rect"), &p.map_area);
        if (why) {
            *err = std::string("map_rect: ") + why;
            return false;
        }
    }
    if (cfg.has("safe_rect")) {
        const char *why = parse_map_rect(cfg.str("safe_rect"), &p.safe_area);
        if (why) {
            *err = std::string("safe_rect: ") + why;
            return false;
        }
    }
    if (cfg.has("src_crop")) {
        const char *why = parse_source_crop(cfg.str("src_crop"), &p.crop);
        if (why) {
            *err = std::string("src_crop: ") + why;
            return false;
        }
    }
    bool crop_output = p.crop_output;
    if (!boolean(cfg.str("crop_output"), &crop_output)) {
        *err = "crop_output must be 0 or 1";
        return false;
    }
    if (crop_output && !p.crop.enabled()) {
        *err = "crop_output needs a src_crop to name the picture";
        return false;
    }
    p.crop_output = crop_output;
    const std::string fit = lower(cfg.str("fit"));
    if (fit == "cover")
        p.fit = 1;
    else if (fit != "stretch") {
        *err = "fit must be stretch or cover";
        return false;
    }
    if (!whole(cfg.str("offset_x"), -1000, 1000, &v)) {
        *err = "offset_x must be a whole number from -1000 to 1000";
        return false;
    }
    settings_.offset_x = (int)v;
    if (!whole(cfg.str("offset_y"), -1000, 1000, &v)) {
        *err = "offset_y must be a whole number from -1000 to 1000";
        return false;
    }
    settings_.offset_y = (int)v;
    if (!whole(cfg.str("scale_pct"), 50, 300, &v)) {
        *err = "scale_pct must be a whole number from 50 to 300";
        return false;
    }
    settings_.scale_pct = (unsigned)v;
    bool b = true;
    if (!boolean(cfg.str("keep_aspect"), &b)) {
        *err = "keep_aspect must be 0 or 1";
        return false;
    }
    settings_.keep_aspect = b;
    if (!boolean(cfg.str("transparent"), &b)) {
        *err = "transparent must be 0 or 1";
        return false;
    }
    settings_.transparent = b;
    /* The road bands: strips of the phone's frame drawn on the black bezel
     * beside the panel quad. Off by default, so every other profile keeps its
     * old behaviour. Both row numbers must be even: the atlas keeps U and V
     * in half-height planes. A slot that stays off costs nothing, so a
     * profile can use band3 without band2. */
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        RoadBand &band = p.bands.v[i];
        const std::string name = band_key(i);
        if (!boolean(cfg.str(name.c_str()), &b)) {
            *err = name + " must be 0 or 1";
            return false;
        }
        band.enabled = b;
        if (!b)
            continue;
        long y = 0, h = 0, fps = 0;
        if (!whole(cfg.str(band_key(i, "_src_y").c_str()), 0, 4000, &y)) {
            *err = name + "_src_y must be a whole number from 0 to 4000";
            return false;
        }
        if (!whole(cfg.str(band_key(i, "_src_h").c_str()), 2, (long)kMaxBandRows, &h)) {
            *err = name + "_src_h must be a whole number from 2 to " + std::to_string(kMaxBandRows);
            return false;
        }
        band.src_y = (uint32_t)y;
        band.src_h = (uint32_t)h;
        if (((band.src_y | band.src_h) & 1) != 0) {
            *err = name + "_src_y and " + name + "_src_h must both be even";
            return false;
        }
        long sx = 0, sw = 0;
        if (!whole(cfg.str(band_key(i, "_src_x").c_str()), 0, 4000, &sx)) {
            *err = name + "_src_x must be a whole number from 0 to 4000";
            return false;
        }
        if (!whole(cfg.str(band_key(i, "_src_w").c_str()), 0, 4096, &sw)) {
            *err = name + "_src_w must be a whole number from 0 to 4096";
            return false;
        }
        band.src_x = (uint32_t)sx;
        band.src_w = (uint32_t)sw;
        if ((band.src_x & 1) != 0 || (band.src_w && (band.src_w & 3) != 0)) {
            *err = name + "_src_x must be even and " + name + "_src_w a multiple of four (0: whole width)";
            return false;
        }
        if ((uint64_t)band.src_x + band.src_w > 4096) {
            *err = name + "_src_x + " + name + "_src_w must lie within 4096";
            return false;
        }
        MapRect br;
        const std::string rect_key = band_key(i, "_rect");
        const char *why = parse_map_rect(cfg.str(rect_key.c_str()), &br);
        if (why) {
            *err = rect_key + ": " + why;
            return false;
        }
        if (!br.w || !br.h) {
            *err = rect_key + " must be X,Y,W,H when " + name + " is on";
            return false;
        }
        /* parse_map_rect holds W and H; a place this far outside any target
         * is a typo, and the band would be refused at run time. */
        if (br.x > 4096 || br.y > 4096) {
            *err = rect_key + " must start within 0..4096";
            return false;
        }
        band.x = (int)br.x;
        band.y = (int)br.y;
        band.w = br.w;
        band.h = br.h;
        if (!whole(cfg.str(band_key(i, "_fps").c_str()), 1, 30, &fps)) {
            *err = name + "_fps must be a whole number from 1 to 30";
            return false;
        }
        band.fps = (unsigned)fps;
        long fe = 0;
        if (!whole(cfg.str(band_key(i, "_feather").c_str()), 0, 64, &fe)) {
            *err = name + "_feather must be a whole number from 0 to 64";
            return false;
        }
        band.feather = (unsigned)fe;
    }
    profile_ = p;
    return true;
}

FullViewMode FullViewEngine::resolved_mode() const
{
    if (settings_.mode != FullViewMode::Auto)
        return settings_.mode;
    /* Auto enables the full panel only for profiles the fleet has accepted
     * for use: "verified" (real-car sign-off) and "testing" (in-car trial,
     * the state the calibrated G08 profile ships in). A profile that is
     * still "unverified" or explicitly "blocked" keeps the stock map target,
     * so dropping a new vehicle config onto a car cannot turn the panel on
     * by accident. An explicitly chosen mode bypasses this gate entirely. */
    const std::string &c = profile_.compatibility;
    return (c == "verified" || c == "testing") ? FullViewMode::PanelSafe : FullViewMode::Stock;
}

std::string FullViewEngine::mode_name() const { return fullview_mode_name(settings_.mode); }

std::string FullViewEngine::target_name() const
{
    if (!enabled())
        return std::string();
    const FullViewMode mode = resolved_mode();
    return mode == FullViewMode::PanelSafe || mode == FullViewMode::PanelFull ? "panel" : "map";
}

FullViewPlan FullViewEngine::plan(uint32_t tw, uint32_t th, uint32_t tex_w, uint32_t tex_h) const
{
    FullViewPlan p;
    if (!enabled())
        return p;
    const FullViewMode mode = resolved_mode();
    p.enabled = true;
    /* The small map's soft edges travel with every plan: plan() picks the
     * target further down, and the map one needs them (panel modes ignore it). */
    p.map_shape = profile_.map_shape;
    p.crop = profile_.crop;
    p.keep_aspect = settings_.keep_aspect;
    p.transparent = settings_.transparent;
    p.daynight = profile_.daynight_mode;
    p.fit = profile_.fit;
    p.bands = profile_.bands;
    /* A band's rows are the phone frame's. A profile whose rows run past the
     * frame it gets draws nothing there, and the cut would read past the
     * atlas: turn that band off here, where MapFeed's own line says it was
     * left out and why, instead of failing every frame at run time. */
    for (unsigned i = 0; i < kMaxRoadBands; i++) {
        RoadBand &band = p.bands.v[i];
        if (band.enabled && tex_h && (uint64_t)band.src_y + band.src_h > tex_h)
            band.enabled = false;
    }
    p.info_pods = profile_.info_pods;
    /* A source rect that runs past the decoded frame would have its card
     * sampled out of bounds every frame. Turn just that pod off and let
     * MapFeed log it, rather than refusing the whole profile. */
    for (unsigned i = 0; i < kMaxInfoPods; i++) {
        InfoPod &ip = p.info_pods.v[i];
        if (ip.enabled && tex_w && tex_h &&
            ((uint64_t)ip.src.x + ip.src.w > tex_w || (uint64_t)ip.src.y + ip.src.h > tex_h))
            ip.enabled = false;
    }

    /* The stock slot filled on the panel target. Stock, central and centre
     * all put the picture in the same 1088x480 slot and differ only in how it
     * fills it, so all three take this path when the profile names the slot;
     * the panel is the only target whose scene can carry the slot's bottom
     * edge past the slot and down to the cluster's own bottom. The slot's
     * cards keep their map_rects -- those were measured in the slot's own
     * pixels -- and MapFeed adds this plan's origin to them (slot_mode). */
    if (profile_.map_slot_rect.set() &&
        (mode == FullViewMode::Stock || mode == FullViewMode::Central || mode == FullViewMode::Center)) {
        const MapRect &s = profile_.map_slot_rect;
        p.target = "panel";
        p.slot_mode = true;
        p.rect = MapRect{s.x, s.y, s.w, s.h + profile_.map_slot_extend};
        p.map_shape.slot_h = s.h;
        p.map_shape.tab_half = profile_.map_slot_tab ? profile_.map_slot_tab / 2 : 0;
        p.map_shape.slot_feather = profile_.map_slot_feather ? profile_.map_slot_feather : 40;
        p.map_shape.cy = p.map_shape.ry_top = p.map_shape.ry_bottom = p.map_shape.feather = 0;
        p.map_shape.fade_top = p.map_shape.fade_bottom = 0;
        p.corner_radius = 0;
        p.speed_pod = profile_.speed_pod;
        p.guidance_pod = profile_.guidance_pod;
        p.trip_pod = profile_.trip_pod;
        p.map_cards_on_panel = profile_.map_cards_on_panel;
        return p;
    }
    if (mode == FullViewMode::Stock) {        p.target = "map";
        p.rect = MapRect();
        /* The cards still belong on this target. Stock draws the map itself
         * from MapFeed's own quad, but the cards are separate overlay layers
         * on the same slot, and the small map is where they are wanted most:
         * the gauges are in place and the map is the only thing between them.
         * Each card places itself with its own _map_rect (see make_guidance_pod
         * / make_speed_pod); a card without one stays off, because its panel
         * rect would land at the wrong place in this 1088x480 space. */
        p.speed_pod = profile_.speed_pod;
        p.guidance_pod = profile_.guidance_pod;
        p.trip_pod = profile_.trip_pod;
        p.map_cards_on_panel = profile_.map_cards_on_panel;
        return p;
    }
    if (mode == FullViewMode::Central) {
        p.target = "map";
        const MapRect target{0, 0, tw, th};
        p.rect = fitted(target, tex_w, tex_h, settings_.keep_aspect);
        p.speed_pod = profile_.speed_pod;
        p.guidance_pod = profile_.guidance_pod;
        p.trip_pod = profile_.trip_pod;
        p.map_cards_on_panel = profile_.map_cards_on_panel;
        return p;
    }
    if (mode == FullViewMode::Center) {
        /* The map fills the map target edge to edge. The centre slice cut by
         * auto_crop (or a configured crop) matches the frame to the canvas's
         * shape, so the fill does not distort. */
        p.target = "map";
        p.rect = MapRect{0, 0, tw, th};
        p.keep_aspect = false;
        SourceCrop auto_c;
        if (auto_crop(tex_w, tex_h, &auto_c))
            p.crop = auto_c;
        p.speed_pod = profile_.speed_pod;
        p.guidance_pod = profile_.guidance_pod;
        p.trip_pod = profile_.trip_pod;
        p.map_cards_on_panel = profile_.map_cards_on_panel;
        return p;
    }
    if (mode == FullViewMode::PanelFull) {
        /* The panel is the cluster's whole display. Drawing to its edge puts
         * the map over the gauges' scales (seen on the G08 real car). A
         * profile's safe_rect is the visible area inset one bezel ring, so a
         * picture fitted into it follows the cluster's shape and leaves the
         * outer ring clear. A profile without one keeps the original
         * experimental edge-to-edge stretch. */
        p.target = "panel";
        if (profile_.safe_area.set()) {
            /* The panel's own ratio, never a zoomed one: the profile's rect is
             * measured on the car, so it is used as it is. */
            const MapRect want = fitted(profile_.safe_area, tex_w, tex_h, settings_.keep_aspect);
            p.rect = constrained(want, profile_.safe_area, MapRect{0, 0, tw, th}, settings_.offset_x,
                                 settings_.offset_y, settings_.keep_aspect, tex_w, tex_h);
        } else {
            p.rect = MapRect{0, 0, tw, th};
            p.keep_aspect = false;
        }
        p.retain_cluster_elements = false;
        p.experimental = true;
        p.corner_radius = profile_.corner_radius;
        p.shape = profile_.shape;
        p.shape_mask = profile_.shape_mask;
        p.shape_mask_w = profile_.shape_mask_w;
        p.shape_mask_h = profile_.shape_mask_h;
        p.speed_window = profile_.speed_window;
        p.speed_window_skew = profile_.speed_window_skew;
        p.speed_window_feather = profile_.speed_window_feather;
        p.speed_pod = profile_.speed_pod;
        p.guidance_pod = profile_.guidance_pod;
        p.trip_pod = profile_.trip_pod;
        p.bc_pod = profile_.bc_pod;
        p.warning = profile_.safe_area.set()
            ? "panel-full fills the cluster's visible area inset one ring; the outer gauge ring stays clear"
            : "panel-full is experimental and can cover the gauges, tell-tales and guidance";
        return p;
    }

    /* panel-safe, also auto's answer for a verified or testing profile. */
    p.target = "panel";
    MapRect allowed = profile_.safe_area;
    if (!allowed.set()) {
        const crk::QuadRect q = crk::map_quad(tw, th, tex_w, tex_h);
        allowed = MapRect{q.x, q.y, q.w, q.h};
    }
    if ((uint64_t)allowed.x + allowed.w > tw || (uint64_t)allowed.y + allowed.h > th)
        allowed = MapRect{0, 0, tw, th};
    MapRect base = profile_.map_area.set() ? profile_.map_area : allowed;
    if ((uint64_t)base.x + base.w > tw || (uint64_t)base.y + base.h > th ||
        (uint64_t)base.x + base.w > (uint64_t)allowed.x + allowed.w ||
        (uint64_t)base.y + base.h > (uint64_t)allowed.y + allowed.h || base.w > allowed.w || base.h > allowed.h)
        base = allowed;
    /* The profile's rect is the map's real place and size on this car: no
     * zoom is applied, so the picture always keeps the measured ratio. The
     * offset alone moves it, clamped to the whole target (constrained), not
     * to the safe area: a large offset can carry the quad over the gauges,
     * and a speed window in the mask away from the factory readout. */
    MapRect want = base;
    if (settings_.keep_aspect)
        want = fitted(want, tex_w, tex_h, true);
    p.rect = constrained(want, allowed, MapRect{0, 0, tw, th}, settings_.offset_x, settings_.offset_y,
                         settings_.keep_aspect, tex_w, tex_h);
    if (p.rect.w == 0 || p.rect.h == 0)
        p.rect = fitted(allowed, tex_w, tex_h, settings_.keep_aspect);
    p.corner_radius = profile_.corner_radius;
    p.shape = profile_.shape;
    p.shape_mask = profile_.shape_mask;
    p.shape_mask_w = profile_.shape_mask_w;
    p.shape_mask_h = profile_.shape_mask_h;
    p.speed_window = profile_.speed_window;
    p.speed_window_skew = profile_.speed_window_skew;
    p.speed_window_feather = profile_.speed_window_feather;
    p.speed_pod = profile_.speed_pod;
    p.guidance_pod = profile_.guidance_pod;
    p.trip_pod = profile_.trip_pod;
    p.bc_pod = profile_.bc_pod;
    return p;
}

std::string FullViewEngine::car_summary() const
{
    return profile_.car_code + " (" + profile_.compatibility + ")";
}

bool FullViewEngine::auto_crop(uint32_t tex_w, uint32_t tex_h, SourceCrop *out) const
{
    out->seq_w = 0;
    if (resolved_mode() != FullViewMode::Center || !profile_.map_canvas_w || !profile_.map_canvas_h || !tex_w || !tex_h)
        return false;
    /* The largest rect of the canvas's shape that fits the frame, centred;
     * every number even, at least 16x16. */
    uint64_t w = tex_w, h = (w * profile_.map_canvas_h) / profile_.map_canvas_w;
    if (h > tex_h) {
        h = tex_h;
        w = (h * profile_.map_canvas_w) / profile_.map_canvas_h;
    }
    w &= ~(uint64_t)1;
    h &= ~(uint64_t)1;
    if (w < 16 || h < 16)
        return false;
    out->seq_w = tex_w;
    out->seq_h = tex_h;
    out->w = (uint32_t)w;
    out->h = (uint32_t)h;
    out->x = (uint32_t)((tex_w - w) / 2) & ~1u;
    out->y = (uint32_t)((tex_h - h) / 2) & ~1u;
    return true;
}

std::string FullViewEngine::status_text() const
{
    std::ostringstream out;
    out << mode_name() << ", resolved " << fullview_mode_name(resolved_mode()) << ", scale " << settings_.scale_pct
        << "%, offset " << settings_.offset_x << "," << settings_.offset_y << ", aspect "
        << (settings_.keep_aspect ? "kept" : "stretched") << ", car " << car_summary();
    return out.str();
}

}  // namespace woc
