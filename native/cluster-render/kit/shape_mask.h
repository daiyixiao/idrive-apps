/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Robert Nisipeanu */
#pragma once

/* Shared by the atlas and the packed-block effect: both quads must clip the
 * picture to exactly the same silhouette, or fast motion would make the
 * outline jump when the renderer switches between them.
 *
 * The cluster's visible area is not a rounded square. On the G08 (MGU,
 * iDrive 7) it is a dome: the long top and bottom edges bow OUTWARDS, highest
 * in the middle, and the ends are the speedometer's inner scale rings. The
 * uniforms carry the corner radii:
 *
 *   u_corners = (half w, half h, legacy radius x, legacy radius y), scene px
 *   u_shape   = (top rx, top ry, bottom rx, bottom ry), scene px
 *               0 for a pair: fall back to u_corners.zw (a rounded square)
 *   u_arch    = how far the long edges sit back at the ENDS, scene px
 *               (0: straight capsule; positive: a dome, full height in the
 *               middle, `u_arch` lower where the end arcs begin)
 *
 * All four radii are clamped to the quad's half size. Radii of zero in both
 * pairs and in the legacy field draw the whole quad.
 *
 * WHERE THE OLD VERSION WENT WRONG. The dome used to be a vertical squash of
 * the quad: p.y *= hy / (hy - pull(|p.x|)), so the long edge sat at
 * hy - pull(x) and met the end ring at the ring's apex, where its tangent is
 * horizontal. pull(x) then had to arrive at the apex flat, and a flat arrival
 * from above forces the edge to curve the OTHER way just before the apex. Every
 * easing tried had one of two faults:
 *
 *   - arch * x^2 : the edge is still coming down at 2*arch/edge when it hits
 *     the apex -- a 4~9 deg crease, clearly visible where the ring starts;
 *   - arch * smoothstep : the tangents agree but the edge flattens to
 *     horizontal over the last ~50 px and then the ring bends away from it:
 *     a shelf, then a bend. Worse than the crease it replaced, which is what
 *     the car showed.
 *
 * There is no easing that avoids both, because an edge that is above the
 * ring's apex can only reach it with an upward (convex) curvature while the
 * ring leaves it concave. The outline on the car is not a dome landing on an
 * apex at all: the long edge runs into the ring TANGENTIALLY, a little past
 * the apex, and the junction is invisible because both sides share a tangent.
 *
 * So the outline is built as two pieces that are tangent by construction:
 *
 *   1. the box, `u_arch` shorter than the quad, with the end rings as its
 *      corner circles -- so an end is exactly `rx` round, no ry fudge needed;
 *   2. the dome, a circular arc through the quad's own top/bottom edge,
 *      internally tangent to those rings. Its radius follows from the
 *      tangency: R = (cx^2 + e^2 - rr^2) / 2(e - rr), with cx the ring's
 *      centre, rr its radius and e = u_arch + rr.
 *
 * The arc is only used up to the tangency point xt = cx*R/(R - rr); past it
 * the ring is the boundary (the arc would bulge over it). At xt the two
 * tangents are equal to within 0.1 deg and the curvature steps from 1/R to
 * 1/rr at a tangent point -- the same step a capsule's straight side makes
 * into its end cap, which reads as one continuous line.
 *
 * Both pieces are combined with max() on the mask: the arc's own distance is
 * measured straight up the column (|p.y| - h), which is what the mask needs
 * for a near horizontal edge and stays within 4 % of the true distance even
 * at xt, where the edge is at 8.7 deg. */
#define CRK_SHAPE_MASK_GLSL \
"uniform vec4 u_corners;\n" \
"uniform vec4 u_shape;\n" \
"uniform float u_arch;\n" \
"uniform vec4 u_fade;\n" \
"uniform sampler2D u_mask;\n" \
"uniform float u_mask_on;\n" \
"/* ID7 ordinary inner arc (ParkReel id7-ordinary-arc-v1). Selected by\n" \
"   u_arch == 400; no profile uses an arch that large. In that mode the\n" \
"   shape radii carry the arc instead of corner ellipses, in quad-local px:\n" \
"     u_shape = (cy, ry_top, ry_bottom, feather)\n" \
"   The map covers the whole quad -- including the inside of both gauges --\n" \
"   and fades out at the contour with straight alpha. The gauge rings,\n" \
"   tell-tales, speed and gear stay the stock KOMBI's and draw above it.\n" \
"   This is the same construction the native ParkReel renderer uses: an\n" \
"   asymmetric ellipse (shorter above the centre line, longer below) with a\n" \
"   wide smoothstep feather, plus a top and bottom falloff. It replaces the\n" \
"   r8 silhouette, which cut the two dials out of the picture and left a hard\n" \
"   seam against the bezel. */\n" \
"float cluster_arc() {\n" \
"    vec2 hs = max(u_corners.xy, vec2(1.0));\n" \
"    vec2 p = v_uv * (2.0 * hs);\n" \
"    float cy = clamp(u_shape.x, 1.0, 2.0 * hs.y);\n" \
"    float ryt = max(u_shape.y, 1.0);\n" \
"    float ryb = max(u_shape.z, 1.0);\n" \
"    float feather = clamp(u_shape.w, 1.0, 1000.0);\n" \
"    /* The upper half's own feather (u_fade.z, quad px): the shipped 168 px\n" \
"       feather dissolves the arc's top edge into the bezel, which also\n" \
"       erased the phone's own cards at the top of the frame. A smaller\n" \
"       value keeps the edge but lets them through. 0: the shipped feather. */\n" \
"    float feather_use = (p.y < cy && u_fade.z > 0.5) ? clamp(u_fade.z, 1.0, 1000.0) : feather;\n" \
"    float ry = p.y < cy ? ryt : ryb;\n" \
"    vec2 radii = vec2(max(hs.x, 1.0), ry);\n" \
"    vec2 n = vec2((p.x - hs.x) / radii.x, (p.y - cy) / radii.y);\n" \
"    float r = length(n);\n" \
"    float slope = length(n / radii) / max(r, 0.0001);\n" \
"    float d = (r - 1.0) / max(slope, 0.0001);\n" \
"    float a = 1.0 - smoothstep(-feather_use, 0.0, d);\n" \
"    float H = 2.0 * hs.y;\n" \
"    /* The top and bottom falloffs are configurable (u_fade, quad px):\n" \
"       u_fade.x is where the top ramp reaches full alpha -- 0 keeps the\n" \
"       shipped 0.044H..0.194H band, a small value like 12 keeps the bezel\n" \
"       soft while letting the phone's own cards at the top of the frame\n" \
"       through; u_fade.y is the bottom ramp's height -- 0 keeps the shipped\n" \
"       0.667H..0.889H band, otherwise it runs from H - u_fade.y to H;\n" \
"       u_fade.z is the upper half's own ellipse feather (see above);\n" \
"       u_fade.w > 0.5 turns that bottom band into a fade to black rather\n" \
"       than a fade to transparent (cluster_bottom_darken). */\n" \
"    float topEnd = u_fade.x > 0.5 ? u_fade.x : 0.194 * H;\n" \
"    float topA = u_fade.x > 0.5 ? smoothstep(0.0, topEnd, p.y)\n" \
"                                : smoothstep(0.044 * H, topEnd, p.y);\n" \
"    float botStart = u_fade.y > 0.5 ? H - u_fade.y : 0.667 * H;\n" \
"    float botEnd = u_fade.y > 0.5 ? H : 0.889 * H;\n" \
"    float bot = 1.0 - smoothstep(botStart, botEnd, p.y);\n" \
"    /* u_fade.w: darken the bottom band instead of fading it out. The\n" \
"       picture then keeps the silhouette all the way down and only its\n" \
"       colour goes to black (cluster_bottom_darken), so the black ends\n" \
"       exactly on the contour -- an overlay that tried to cover the fade\n" \
"       had to be either narrower than the map's 168 px feather (a dark\n" \
"       band past the visible edge) or wider (a grey one inside it). */\n" \
"    if (u_fade.w < 0.5) a *= bot;\n" \
"    a *= topA;\n" \
"    return clamp(a, 0.0, 1.0);\n" \
"}\n" \
"/* How far the bottom band is pushed towards black, 0..1. Only the arc mode\n" \
"   with u_fade.w set has one; every other layer returns 0 and keeps its\n" \
"   picture untouched. */\n" \
"float cluster_bottom_darken() {\n" \
"    if (u_arch < 399.5 || u_fade.w < 0.5 || u_fade.y < 0.5) return 0.0;\n" \
"    float H = 2.0 * max(u_corners.y, 1.0);\n" \
"    return smoothstep(H - u_fade.y, H, v_uv.y * H);\n" \
"}\n" \
"float cluster_mask() {\n" \
"    if (u_arch > 399.5) return cluster_arc();\n" \
"    /* A profile's r8 silhouette, bound on the video layer itself, becomes\n" \
"       the picture's alpha: outside the outline the map is transparent and\n" \
"       the stock KOMBI scene shows through. u_mask_on keeps every other\n" \
"       video layer on the parametric path without sampling an unbound\n" \
"       texture. Both quads of a video layer must agree. */\n" \
"    float tex = 1.0;\n" \
"    if (u_mask_on > 0.5) tex = texture2D(u_mask, v_uv).r;\n" \
"    vec2 hs = max(u_corners.xy, vec2(1.0));\n" \
"    vec2 p = (v_uv - 0.5) * (2.0 * hs);\n" \
"    vec2 legacy = max(u_corners.zw, vec2(0.0));\n" \
"    vec2 rt = u_shape.xy, rb = u_shape.zw;\n" \
"    if (rt.x + rt.y <= 1.0) rt = legacy;\n" \
"    if (rb.x + rb.y <= 1.0) rb = legacy;\n" \
"    if (max(rt.x, rb.x) <= 0.5 && max(rt.y, rb.y) <= 0.5)\n" \
"        return tex;\n" \
"    float arch = clamp(u_arch, 0.0, hs.y - 2.0);\n" \
"    vec2 hb = vec2(hs.x, hs.y - arch);\n" \
"    vec2 r = clamp(p.y < 0.0 ? rt : rb, vec2(0.5), hb);\n" \
"    vec2 q = (abs(p) - (hb - r)) / r;\n" \
"    float d = (length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - 1.0) * min(r.x, r.y);\n" \
"    vec2 ap = abs(p);\n" \
"    float m = clamp(0.5 - d, 0.0, 1.0);\n" \
"    /* the dome: an arc through the quad's edge, tangent to the end ring */\n" \
"    float e = arch + r.y;\n" \
"    if (e - r.y > 0.5 && r.y > 0.5) {\n" \
"        float cx = hb.x - r.x;\n" \
"        float R = (cx * cx + e * e - r.y * r.y) / (2.0 * (e - r.y));\n" \
"        float xt = min(cx * R / max(R - r.y, 1e-3), hs.x);\n" \
"        if (ap.x <= xt) {\n" \
"            float sag = ap.x * ap.x / (R + sqrt(max(R * R - ap.x * ap.x, 0.0)));\n" \
"            m = max(m, clamp(0.5 - (ap.y - (hs.y - sag)), 0.0, 1.0));\n" \
"        }\n" \
"    }\n" \
"    return m * tex;\n" \
"}\n"
