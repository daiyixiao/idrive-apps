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
"/* The overspeed rim (cluster_alert): x is the breathing strength already\n" \
"   multiplied by its pulse, 0..1; y the ring's width inside the contour,\n" \
"   quad px. x = 0 leaves every pixel alone, so every other layer and every\n" \
"   non-arc profile is unaffected. */\n" \
"uniform vec4 u_alert;\n" \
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
"vec3 cluster_arc_field() {\n" \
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
"    float r;\n" \
"    float slope;\n" \
"    /* Above the centre line: the plain ellipse the arc was tuned as. Below\n" \
"       it: a superellipse of the same radii, |x/a|^1.6 + |y/b|^1.6 = 1. The\n" \
"       ellipse pulled in far too fast down there -- 816 px wide on the\n" \
"       centre line, 436 px at the last row, with the tangent already leaving\n" \
"       horizontally -- so the sides bulged out over the instrument frame and\n" \
"       then dived in. The exponent below 2 has the opposite effect to a\n" \
"       rectangle: the walls leave the centre line heading more steeply\n" \
"       downwards and reach the bottom row 330 px out instead of 436, which\n" \
"       keeps the silhouette inside the frame. On the centre line both forms\n" \
"       coincide exactly (q = |x|, gradient 1/rx), so the halves meet without\n" \
"       a seam. Raising the exponent towards 2 walks it back to the plain\n" \
"       ellipse, which is the knob to turn if this ever reads too narrow. */\n" \
"    if (p.y < cy) {\n" \
"        r = length(n);\n" \
"        slope = length(n / radii) / max(r, 0.0001);\n" \
"    } else {\n" \
"        vec2 an = abs(n);\n" \
"        float s = pow(an.x, 1.6) + pow(an.y, 1.6);\n" \
"        r = pow(s, 0.625);                     /* s^(1/1.6) */\n" \
"        vec2 g = vec2(pow(an.x, 0.6) / radii.x, pow(an.y, 0.6) / radii.y);\n" \
"        slope = length(g) / max(pow(s, 0.375), 0.0001);   /* s^(1-1/1.6) */\n" \
"    }\n" \
"    float d = (r - 1.0) / max(slope, 0.0001);\n" \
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
"    /* x = signed distance to the contour (quad px, negative inside),\n" \
"       y = the left/right feather in use, z = how visible the picture is\n" \
"       there once the straight ramps are applied. */\n" \
"    return vec3(d, feather_use, topA * (u_fade.w < 0.5 ? bot : 1.0));\n" \
"}\n" \
"float cluster_arc(vec3 f) {\n" \
"    return clamp((1.0 - smoothstep(-f.y, 0.0, f.x)) * f.z, 0.0, 1.0);\n" \
"}\n" \
"/* How far the bottom band is pushed towards black, 0..1. Only the arc mode\n" \
"   with u_fade.w set has one; every other layer returns 0 and keeps its\n" \
"   picture untouched. */\n" \
"float cluster_bottom_darken() {\n" \
"    if (u_arch < 399.5 || u_fade.w < 0.5 || u_fade.y < 0.5) return 0.0;\n" \
"    float H = 2.0 * max(u_corners.y, 1.0);\n" \
"    return smoothstep(H - u_fade.y, H, v_uv.y * H);\n" \
"}\n" \
"/* The overspeed rim: a red band riding the map's contour. It is built from\n" \
"   the arc's own field (cluster_arc_field), not from the mask's alpha: the\n" \
"   alpha also carries the straight top and bottom ramps, and a band derived\n" \
"   from it peaks halfway up those ramps -- a horizontal red streak across\n" \
"   the frame instead of a rim around it. The caller mixes it into the\n" \
"   colour AND takes max() with it for the alpha, so the rim shows on the\n" \
"   contour even where the picture has already faded out.\n" \
"   Only arc mode has this outline; a bitmap silhouette, a plain rounded\n" \
"   rectangle and every overlay layer (the pods are not arches) return 0. */\n" \
"float cluster_alert(vec3 f) {\n" \
"    if (u_arch < 399.5 || u_arch > 400.5 || u_alert.x < 0.004) return 0.0;\n" \
"    /* x = d, y = feather, z = ramps; shared with cluster_mask(). */\n" \
"    /* Peak ON the contour, not halfway up the feather. Riding the alpha's\n" \
"       4a(1-a) put the glow a half-feather inside the edge (84 px on the\n" \
"       G08) and, worse, multiplied it by the picture's own alpha: along the\n" \
"       top and bottom ramps that alpha is near zero, so the two ends of the\n" \
"       ring vanished and only the left and right arcs were left -- the whole\n" \
"       thing read as a wash inside the map, not as a rim around it. */\n" \
"    float band = clamp(u_alert.y, 10.0, 300.0);\n" \
"    float din = clamp(-f.x / band, 0.0, 1.0);  /* 0 on the contour, 1 a band in */\n" \
"    float dout = clamp(f.x / (0.5 * band), 0.0, 1.0);  /* and half a band out */\n" \
"    /* A plateau, not a peak. (1-din)(1-dout) squared was at full strength\n" \
"       only on the contour itself and already down to a quarter of it 40 px\n" \
"       in, so an 80 px band read as a thin wash at the very edge. Holding\n" \
"       full strength through the inner 55 % and easing out after it keeps\n" \
"       the same outline -- and the same rounded ends -- but makes the band\n" \
"       solid, which is what the driver has to see at a glance. */\n" \
"    float core = 1.0 - smoothstep(0.55, 1.0, din);\n" \
"    float outer = 1.0 - smoothstep(0.0, 1.0, dout);\n" \
"    float ring = core * outer;\n" \
"    /* u_alert.z: the band at the bottom of the quad the rim must not enter\n" \
"       (quad px, 0 = none). The speed pod and the trip dial sit down there,\n" \
"       and the ellipse's own outline is already past the panel's last row,\n" \
"       so an unclipped rim piled up along the bottom edge as a red slab\n" \
"       across the instruments instead of an outline. Only the rim is faded:\n" \
"       the picture keeps its own shape_fade_bottom, which was set to cover\n" \
"       the stock speed readout and must not be traded away for this. */\n" \
"    float H = 2.0 * max(u_corners.y, 1.0);\n" \
"    float botA = u_alert.z > 0.5\n" \
"        ? 1.0 - smoothstep(H - u_alert.z, H, v_uv.y * H) : 1.0;\n" \
"    /* The straight ramps dim the rim, they must not cut it: sqrt keeps most\n" \
"       of the glow through the top and bottom fades so the ring stays closed. */\n" \
"    return clamp(ring * sqrt(clamp(f.z, 0.0, 1.0) * botA) * u_alert.x, 0.0, 1.0);\n" \
"}\n" \
"/* u_arch == 401: a rectangle with soft top and bottom edges. The small map\n" \
"   is a 1088x480 space of its own (the stock navigation area between the\n" \
"   dials) and no arc fits it, but its bottom row has to dissolve the way the\n" \
"   panel's does -- the stock area ends there and the KOMBI's own strip shows\n" \
"   under it. u_fade.x / u_fade.y are the top and bottom ramps in quad px;\n" \
"   0 leaves that edge alone, so a layer that sets neither is the plain\n" \
"   rectangle it was before. The sides are untouched: this is not an arc. */\n" \
"float cluster_rect_fade() {\n" \
"    float H = 2.0 * max(u_corners.y, 1.0);\n" \
"    float y = v_uv.y * H;\n" \
"    float topA = u_fade.x > 0.5 ? smoothstep(0.0, u_fade.x, y) : 1.0;\n" \
"    float botA = u_fade.y > 0.5 ? 1.0 - smoothstep(H - u_fade.y, H, y) : 1.0;\n" \
"    return topA * botA;\n" \
"}\n" \
"/* u_arch == 402: the stock navigation slot filled on the panel, its bottom\n" \
"   dissolving on its way down. The map target's scene is only 1088x480, so a\n" \
"   slot whose picture runs past its own last row can only be drawn here, on\n" \
"   the panel; the sides stay clear and the KOMBI's own gauges read through\n" \
"   them.\n" \
"     u_shape = (slot_h, unused, feather, 0), quad px\n" \
"   slot_h is where the bottom ramp starts, feather the dissolve on the top\n" \
"   and side edges. The first cut of this shape had a tongue -- a 560 px\n" \
"   wide strip that carried the middle of the bottom edge down to the\n" \
"   cluster's bottom -- but the tongue's own top edge sat exactly on the\n" \
"   slot's bottom edge, and both edges are alpha zero there: the picture\n" \
"   faded out across the whole bottom row, then the tongue faded back in\n" \
"   under it, a transparent seam and a floating block. On the car that read\n" \
"   as a map cut in two. There is no contour at the bottom now: the picture\n" \
"   runs to the quad's last row and fades out over the H - slot_h px above\n" \
"   it, one continuous ramp, no seam. */\n" \
"float sd_rbox(vec2 p, vec2 b, float r) {\n" \
"    vec2 q = abs(p) - (b - vec2(r));\n" \
"    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;\n" \
"}\n" \
"float smin_poly(float a, float b, float k) {\n" \
"    float h = clamp(0.5 + 0.5 * (b - a) / max(k, 1.0), 0.0, 1.0);\n" \
"    return mix(b, a, h) - k * h * (1.0 - h);\n" \
"}\n" \
"float cluster_slot() {\n" \
"    float W = 2.0 * max(u_corners.x, 1.0);\n" \
"    float H = 2.0 * max(u_corners.y, 1.0);\n" \
"    float x = v_uv.x * W;\n" \
"    float y = v_uv.y * H;\n" \
"    float cx = W * 0.5;\n" \
"    float slot_h = clamp(u_shape.x, 1.0, H);\n" \
"    float tab_half = clamp(u_shape.y, 0.0, W * 0.5);\n" \
"    float f = clamp(u_shape.z, 1.0, 400.0);\n" \
"    /* Stock central map slot silhouette: concave bracket shape ') (' hugging\n" \
"       the inner dial arcs -- narrowest at mid-height (y=254 -> panel y=374,\n" \
"       half-width 330 px -> panel x=630..1290) to clear left speed and right\n" \
"       BC/gear readouts, widening smoothly to 408 px at top and bottom. */\n" \
"    float dy_c = (y - slot_h * 0.53) / max(slot_h * 0.53, 1.0);\n" \
"    float arch = clamp(dy_c * dy_c, 0.0, 1.0);\n" \
"    float slot_hw = min(W * 0.5, mix(330.0, 408.0, arch));\n" \
"    float r_slot = min(68.0, slot_hw * 0.35);\n" \
"    float d = sd_rbox(vec2(x - cx, y - slot_h * 0.5), vec2(slot_hw, slot_h * 0.5), r_slot);\n" \
"    /* Seamless bottom tongue protruding out of the map slot down to H to hold\n" \
"       the arrival card. Starts well inside the slot (y = slot_h * 0.5) and is\n" \
"       combined via polynomial SDF smooth-union BEFORE smoothstep feathering,\n" \
"       so alpha stays 1.0 continuously across y = slot_h with zero seam. */\n" \
"    if (tab_half > 1.0 && H > slot_h + 1.0) {\n" \
"        float t_top = slot_h * 0.5;\n" \
"        float t_cy = 0.5 * (t_top + H);\n" \
"        float t_hh = 0.5 * (H - t_top);\n" \
"        float r_tab = min(44.0, min(tab_half * 0.4, t_hh * 0.4));\n" \
"        float dt = sd_rbox(vec2(x - cx, y - t_cy), vec2(tab_half, t_hh), r_tab);\n" \
"        d = smin_poly(d, dt, 36.0);\n" \
"    }\n" \
"    return clamp(1.0 - smoothstep(-f, 0.0, d), 0.0, 1.0);\n" \
"}\n" \
"float cluster_mask(vec3 f) {\n" \
"    if (u_arch > 401.5) return cluster_slot();\n" \
"    if (u_arch > 400.5) return cluster_rect_fade();\n" \
"    if (u_arch > 399.5) return cluster_arc(f);\n" \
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
