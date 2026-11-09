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
 *   panel-safe The whole-panel slot, held inside the profile's safe rectangle
 *              so configured cluster elements remain visible.
 *   panel-full The whole-panel slot, stretched over the whole panel. This is
 *              experimental and does not retain the gauges.
 *   auto       panel-safe only for a profile marked verified; stock otherwise.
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
#include "source_crop.h"

namespace woc {

enum class FullViewMode { Off, Stock, Central, PanelSafe, PanelFull, Auto };

struct FullViewSettings {
    FullViewMode mode = FullViewMode::Off;
    unsigned scale_pct = 100;   /* 50-300, around the profile's map area */
    int offset_x = 0, offset_y = 0;   /* scene pixels, -1000..1000 */
    bool keep_aspect = true;
    bool transparent = true;   /* the rest of a panel scene stays clear */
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
    std::string daynight_mode = "auto";   /* the phone's own day/night picture */
    std::string compatibility = "unverified";   /* unverified/testing/verified/blocked */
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
    std::string daynight = "auto";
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
    std::string car_summary() const;
    std::string status_text() const;

private:
    FullViewProfile profile_;
    FullViewSettings settings_;
};

const char *fullview_mode_name(FullViewMode mode);

}  // namespace woc

#endif
