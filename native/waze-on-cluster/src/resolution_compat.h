// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* Resolution compatibility: whether the phone honored the display size this
 * tool advertised to it (through ICSafeAreaProvider) or fell back to a stock
 * preset.
 *
 * iOS 17 and later honor the custom cluster size we advertise (tex_size,
 * 1632x720 by default: the ID7 fullscreen quad at 1:1, or the size of
 * --res). Earlier iOS ignore it and render at the stock cluster resolution
 * (1920x900 for IC_HIGH, 1920x720 for IC_MID), placing the UI for that
 * preset's safe area rather than the one we declare. On the regular second
 * screen that leaves parts of the picture hidden behind the cluster mask
 * ("看不全").
 *
 * The mismatch is detected at run time from the stream's SPS picture size:
 * the phone's actual render size differs from what we advertised. The
 * renderer then keeps the whole frame (no centre-crop) and reports the
 * mismatch, so the cause is plain in the diagnostics instead of a silently
 * cropped picture. FullView and the HUD are not altered: this is only for
 * the regular CarPlay second screen (the "map" target) on old iOS. */
#ifndef WOC_RESOLUTION_COMPAT_H
#define WOC_RESOLUTION_COMPAT_H

#include <cstdio>
#include <mutex>
#include <string>

namespace woc {

class ResolutionCompat {
public:
    /* The size we advertised (ICSafeAreaProvider's pixel size): tex_size, the
     * size the phone was asked to draw (VideoConfig::tex_width/height). Not
     * necessarily the decoder's output, which is the profile's crop when that
     * crop is the picture (VideoConfig::output_width): an SPS of the
     * advertised size is honored either way. Set once at start; read by the
     * feed. */
    void set_declared(uint32_t w, uint32_t h)
    {
        std::lock_guard<std::mutex> lock(mu_);
        declared_w_ = w;
        declared_h_ = h;
    }

    /* Called with each SPS picture size the decoder reports (the picture
     * after the SPS's own cropping: the phone's render size). */
    void observe(uint32_t sps_w, uint32_t sps_h)
    {
        std::lock_guard<std::mutex> lock(mu_);
        sps_w_ = sps_w;
        sps_h_ = sps_h;
        known_ = true;
    }

    /* Whether the phone used our declared size (new iOS) or fell back to a
     * preset (old iOS). Unknown (no SPS yet, or an unreadable one) is not a
     * fallback. */
    bool old_ios() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!known_)
            return false;
        if (sps_w_ < 2 || sps_h_ < 2 || sps_w_ > 4096 || sps_h_ > 4096)
            return false;   /* unreadable: do not accuse old iOS */
        return sps_w_ != declared_w_ || sps_h_ != declared_h_;
    }

    bool known() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return known_;
    }
    uint32_t sps_w() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return sps_w_;
    }
    uint32_t sps_h() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return sps_h_;
    }
    uint32_t declared_w() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return declared_w_;
    }
    uint32_t declared_h() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return declared_h_;
    }

    /* "honored 1632x720" or "old-iOS fallback 1920x900 != 1632x720", for the
     * status line and the log. */
    std::string describe() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        char b[160];
        if (!known_) {
            std::snprintf(b, sizeof b, "unknown (no SPS yet)");
        } else if (sps_w_ < 2 || sps_h_ < 2 || sps_w_ > 4096 || sps_h_ > 4096) {
            std::snprintf(b, sizeof b, "unreadable SPS %ux%u", sps_w_, sps_h_);
        } else if (sps_w_ == declared_w_ && sps_h_ == declared_h_) {
            std::snprintf(b, sizeof b, "honored %ux%u", sps_w_, sps_h_);
        } else {
            std::snprintf(b, sizeof b, "old-iOS fallback %ux%u != %ux%u", sps_w_, sps_h_, declared_w_,
                          declared_h_);
        }
        return std::string(b);
    }

private:
    mutable std::mutex mu_;
    uint32_t declared_w_ = 1632, declared_h_ = 720;
    uint32_t sps_w_ = 0, sps_h_ = 0;
    bool known_ = false;
};

}  // namespace woc

#endif
