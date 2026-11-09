/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Robert Nisipeanu */
#pragma once

/* Shared by the atlas and the packed-block effect: both quads must clip the
 * picture to exactly the same silhouette, or fast motion would make the
 * outline jump when the renderer switches between them.
 *
 * The cluster's visible area is not a rounded square. On the G08 (MGU,
 * iDrive 7) it is a flat top, two shoulders falling away in broad elliptical
 * arcs, a flat bottom and much tighter bottom corners -- the arch measured
 * on the real-car photo. u_shape carries the two ellipse radii:
 *
 *   u_corners = (half w, half h, legacy radius x, legacy radius y), scene px
 *   u_shape   = (top rx, top ry, bottom rx, bottom ry), scene px
 *               0 for a pair: fall back to u_corners.zw (a rounded square)
 *   u_arch    = how far the flat top and bottom pull in at the centre,
 *               scene px (0: straight; positive: a shallow concave arch)
 *
 * All four radii are clamped to the quad's half size. Radii of zero in both
 * pairs and in the legacy field draw the whole quad.
 */
#define CRK_SHAPE_MASK_GLSL R"(
uniform vec4 u_corners;
uniform vec4 u_shape;
uniform float u_arch;
float cluster_mask() {
    vec2 hs = max(u_corners.xy, vec2(1.0));
    vec2 p = (v_uv - 0.5) * (2.0 * hs);
    vec2 legacy = max(u_corners.zw, vec2(0.0));
    vec2 rt = u_shape.xy, rb = u_shape.zw;
    if (rt.x + rt.y <= 1.0) rt = legacy;
    if (rb.x + rb.y <= 1.0) rb = legacy;
    if (max(rt.x, rb.x) <= 0.5 && max(rt.y, rb.y) <= 0.5)
        return 1.0;
    float nx = clamp(p.x / hs.x, -1.0, 1.0);
    float pull = u_arch * (1.0 - nx * nx);
    p.y *= hs.y / max(hs.y - pull, 1.0);
    rt = clamp(rt, vec2(0.5), hs);
    rb = clamp(rb, vec2(0.5), hs);
    vec2 r = p.y < 0.0 ? rt : rb;
    vec2 q = (abs(p) - (hs - r)) / r;
    float d = (length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - 1.0) * min(r.x, r.y);
    return clamp(0.5 - d, 0.0, 1.0);
}
)"
