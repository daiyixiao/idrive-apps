/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Robert Nisipeanu */
/* Where the map quad goes in the scene the cluster maps.
 *
 * The cluster's central map area is the stock navigation map's rect between
 * the dials: 1088x480 panel pixels (the Kombi's navicontent mesh). A scene
 * reaches the cluster in one of two shapes:
 *   - the Map slot 0x100: the cluster draws the scene onto that area 1:1, so
 *     the 1088x480 scene is the map area and the map fills it, under the
 *     gauges like the stock map;
 *   - a whole-panel slot such as 0x203: the scene is the 1920x720 panel and
 *     the map takes the map area's size, centred, with the rest of the scene
 *     transparent so the gauges show around it.
 * A scene at least the map area's size in both dimensions is a panel scene;
 * a smaller one (the Map slot) is itself the map area. The 800x480 HUD uses
 * a smaller centred map. The texture is fitted with its aspect kept, in whole
 * pixels. */
#ifndef CRK_MAP_GEOMETRY_H
#define CRK_MAP_GEOMETRY_H

#include <stdint.h>

namespace crk {

constexpr uint32_t kMapAreaWidth = 1088;
constexpr uint32_t kMapAreaHeight = 480;

/* The largest decoded frame the renderer accepts. The map AREA above
 * stays the stock 1088x480: map_quad() fits to it. A phone may send more
 * source pixels than that area shows -- 1632x720 has the same 2.2667
 * aspect and fills the ID7 fullscreen quad 1:1 -- and the GPU scales
 * them down. Capped by the panel's 720 rows and the patch's --res max
 * width (1920). */
constexpr uint32_t kMaxTextureWidth = 1920;
constexpr uint32_t kMaxTextureHeight = 720;

/* Scene pixels. The quad is centred on both axes, so y is the same measured
 * from the top or (as the scene's camera does) from the bottom. */
struct QuadRect {
    uint32_t x, y, w, h;
};

QuadRect map_quad(uint32_t scene_w, uint32_t scene_h, uint32_t tex_w, uint32_t tex_h);

/* Why a tex_w x tex_h frame cannot be the map texture (its 4:2:0 atlas,
 * yuv_atlas.h), or null. Both sides even (the H.264 4:2:0 picture the phone
 * sends), at least 64x32, and at most kMaxTextureWidth x kMaxTextureHeight.
 * The width is a multiple of 4, so every atlas row is a whole number of
 * 4-byte words (GL's default unpack alignment). Frames larger than the
 * 1088x480 map AREA are allowed: map_quad() still fits to that area, and a
 * same-aspect 1632x720 frame produces the identical quad. */
const char *texture_size_error(uint32_t tex_w, uint32_t tex_h);

}  // namespace crk

#endif
