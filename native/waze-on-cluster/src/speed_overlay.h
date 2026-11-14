// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* The self-drawn speed: a liquid-glass pod with seven-segment digits, drawn
 * over the map as its own overlay video layer instead of cutting a hole in
 * the silhouette mask for the KOMBI's own readout.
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
#include <vector>

namespace woc {

/* A speed the app has not refreshed in this long is unknown, not a number to
 * keep on the cluster. The app polls every 2 s, so this is several misses. */
const int64_t kSpeedStaleMs = 10000;

/* The app's page closes the control socket when hidden, but the speed still
 * has to reach the pod. It also writes this world-readable file in /dev/shm
 * every couple of seconds; the tool polls it. A plain integer, no JSON. */
const char *const kSpeedSharedPath = "/dev/shm/waze-on-cluster-speed";

/* False when the file is not there at all. True with -1 when it is stale or
 * unreadable, so a stopped app shows dashes rather than an old number. */
bool speed_read_shared(int *kmh);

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

private:
    SpeedStore() = default;
    mutable std::mutex mu_;
    int kmh_ = -1;
    int test_ = -1;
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
    bool unit = true;               /* the small km/h beside the digits */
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

/* Ten dw x dh alpha glyphs, one per digit, 0..9. Exposed for the host test:
 * the segments must be solid and the corners must not bleed into each other. */
void speed_seven_segment(uint32_t dw, uint32_t dh, uint32_t thickness, std::vector<uint8_t> glyphs[10]);

/* True when the spec's dimensions can be sent as a video layer's frame. */
bool speed_spec_valid(const SpeedOverlaySpec &spec);

}  // namespace woc

#endif
