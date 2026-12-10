// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
#include "map_feeds.h"

#include "log.h"

namespace woc {

namespace {

/* The renderer target a cluster target names: "map" ("sail" too) or
 * "panel"; empty for anything else (the HUD is its own setting). */
std::string cluster_target(const std::string &name)
{
    return name == "map" || name == "sail" ? "map" : name == "panel" ? name : std::string();
}

/* The two guidance cards as they stand on the HUD: whether each is drawn
 * there at all, at what size, and how far above the map it sits. That is
 * everything a FullView profile gives the HUD -- its map is the phone's own
 * picture, not the profile's silhouette -- so a change in any of it is what
 * needs a new HUD feed, and a change in nothing else must not cost one. */
bool same_hud_cards(const FullViewProfile &a, const FullViewProfile &b)
{
    const GuidancePod *pa[] = {&a.guidance_pod, &a.trip_pod};
    const GuidancePod *pb[] = {&b.guidance_pod, &b.trip_pod};
    for (unsigned i = 0; i < 2; i++) {
        if (pa[i]->enabled != pb[i]->enabled || pa[i]->hud != pb[i]->hud || pa[i]->hud_w != pb[i]->hud_w ||
            pa[i]->hud_h != pb[i]->hud_h || pa[i]->hud_gap != pb[i]->hud_gap || pa[i]->plate != pb[i]->plate ||
            pa[i]->hud_anchor != pb[i]->hud_anchor || pa[i]->hud_dx != pb[i]->hud_dx ||
            pa[i]->hud_dy != pb[i]->hud_dy || pa[i]->hud_cap != pb[i]->hud_cap)
            return false;
    }
    return true;
}

}  // namespace

MapFeeds::MapFeeds(const FeedConfig &base, bool cluster, bool hud, unsigned hud_fps)
    : base_(base), hud_fps_(hud_fps), cluster_on_(cluster), hud_on_(hud)
{
    base_.target = cluster_target(base.target);
    if (base_.target.empty()) {
        log_error("target %s is not the cluster's (map, panel); using map", base.target.c_str());
        base_.target = "map";
    }
    if (base_.fullview.enabled())
        base_.target = cluster_target(base_.fullview.target_name());
    if (base_.target.empty()) {
        log_error("fullview mode %s names no cluster target; using map", base_.fullview.mode_name().c_str());
        base_.target = "map";
    }
    if (base_.hud_width_pct > kHudMaxPct)
        base_.hud_width_pct = kHudMaxPct;
    follow();
}

void MapFeeds::follow()
{
    const bool want_hud_cards_only = !hud_on_ && cluster_on_ && base_.fullview.enabled() &&
                                     ((base_.fullview.profile().trip_pod.enabled && base_.fullview.profile().trip_pod.hud) ||
                                      (base_.fullview.profile().guidance_pod.enabled && base_.fullview.profile().guidance_pod.hud));
    const bool want_hud = hud_on_ || want_hud_cards_only;
    if (hud_ && (!want_hud || hud_->hud_cards_only() != want_hud_cards_only)) {
        /* its connection closes: the renderer drops its layer and lets the
         * HUD's slot go (or recreates it when switching between map+cards and cards-only) */
        hud_.reset();
        copy_ = std::vector<uint8_t>();
        if (!want_hud)
            log_info("hud: off");
    }
    /* A feed made while the other is there starts from its newest picture:
     * the HUD's is made first, so it can still take the cluster's. */
    if (want_hud && !hud_) {
        FeedConfig fc = base_;
        fc.target = "hud";
        fc.rect = MapRect();   /* map_rect is the cluster's */
        fc.video.fps = hud_fps_;
        fc.hud_cards_only = want_hud_cards_only;
        /* the HUD's frames go exact, into debt, and wait while the HUD's
         * share is in debt: no packing on the renderer's thread for the HUD */
        fc.video.pan_blocks = false;
        fc.always_packed = false;   /* and goes exact (the cluster map only) */
        hud_.reset(new MapFeed(fc));
        hud_->set_stream(live_, frozen_, picture_);
        hud_->changed(id_);
        hud_->set_test_pattern(hud_test_);
        if (want_hud_cards_only)
            log_info("hud: cards only (arrival strip on stock speed row)");
        else
            log_info("hud: on, at most %u frames a second", hud_fps_);
    }
    if (cluster_on_ != !!cluster_) {
        /* off, its connection closes: the renderer drops its layer and the
         * KOMBI shows its own content again */
        if (cluster_on_) {
            cluster_.reset(new MapFeed(base_));
            cluster_->set_pod_shift(shift_, map_shift_);
            cluster_->set_pod_switch(sw_);
            cluster_->set_stream(live_, frozen_, picture_);
            if (hud_ && !hud_->hud_cards_only() && hud_->latest(&copy_))
                cluster_->hold(&copy_, id_);
        } else {
            if (hud_ && !hud_->hud_cards_only() && hud_->picture_elsewhere() && cluster_->latest(&copy_))
                hud_->hold(&copy_, id_);
            cluster_.reset();
        }
        log_info("cluster: %s", cluster_on_ ? "on" : "off");
    }
}

bool MapFeeds::set_target(const std::string &name)
{
    const std::string t = cluster_target(name);
    if (t.empty() || (cluster_ && !cluster_->set_target(t)))
        return false;
    /* A direct target choice is the original tool's command: it wins over
     * FullView until a fullview command chooses a mode again. */
    std::string fv_err;
    base_.fullview.set_mode("off", &fv_err);
    base_.target = t;
    follow();
    return true;
}

bool MapFeeds::set_fullview(const FullViewEngine &fullview, std::string *err)
{
    /* Off goes back to the native central-map slot: without this, a mode
     * switch off left the map on the panel target and looked identical to
     * panel-safe, which made the app's control items appear to do nothing. */
    std::string t = "map";
    if (fullview.enabled()) {
        t = cluster_target(fullview.target_name());
        if (t.empty()) {
            *err = "fullview mode " + fullview.mode_name() + " names no cluster target";
            return false;
        }
    }
    const bool changed = fullview.enabled() != base_.fullview.enabled() ||
                         t != base_.target ||
                         fullview.status_text() != base_.fullview.status_text();
    /* The HUD draws the profile's cards too (the arrival card above its
     * arrow), and a feed keeps the profile it was made with. Only a change
     * that touches them needs a new HUD feed: the map there is the phone's
     * picture, so its size, offset and mode reach nothing on it. Turning
     * FullView off does reach them -- they go with it -- but only if the
     * profile put one on the HUD to begin with. */
    const bool has_hud_card = (fullview.profile().trip_pod.enabled && fullview.profile().trip_pod.hud) ||
                              (fullview.profile().guidance_pod.enabled && fullview.profile().guidance_pod.hud);
    const bool hud_cards_same =
        same_hud_cards(base_.fullview.profile(), fullview.profile()) &&
        !(base_.fullview.enabled() != fullview.enabled() && has_hud_card);
    base_.fullview = fullview;
    base_.target = t;
    std::vector<uint8_t> saved;
    const bool had_latest = changed && cluster_ && cluster_->latest(&saved);
    if (changed && cluster_) {
        if (hud_ && !hud_->hud_cards_only() && hud_->picture_elsewhere() && had_latest) {
            copy_ = saved;
            hud_->hold(&copy_, id_);
        }
        cluster_.reset();
    }
    if (changed && !hud_cards_same)
        hud_.reset();
    /* The panel has a scene id of its own, so the HUD keeps running beside it.
     * A car that refuses the panel's id falls back to the HUD's, and then the
     * two take turns: cluster-render's status.txt names the id each one took. */
    if (hud_on_ && cluster_on_ && t != "map")
        log_info("hud: on beside the %s target; status.txt names the scene id each took", t.c_str());
    follow();
    if (had_latest && cluster_)
        cluster_->hold(&saved, id_);
    const std::string target_note = base_.fullview.enabled() ? ", target " + t : "";
    log_info("fullview: %s%s", base_.fullview.status_text().c_str(), target_note.c_str());
    return true;
}

void MapFeeds::rebuild_cluster()
{
    if (!cluster_)
        return;
    std::vector<uint8_t> saved;
    const bool had_latest = cluster_->latest(&saved);
    if (hud_ && !hud_->hud_cards_only() && hud_->picture_elsewhere() && had_latest) {
        copy_ = saved;
        hud_->hold(&copy_, id_);
    }
    cluster_.reset();
    follow();
    if (had_latest && cluster_)
        cluster_->hold(&saved, id_);
}

void MapFeeds::rebuild_hud()
{
    if (!hud_)
        return;
    hud_.reset();
    follow();
}

void MapFeeds::set_cluster(bool on)
{
    cluster_on_ = on;
    follow();
}

void MapFeeds::set_pod_shift(const PodShift &shift, const PodShift &map_shift)
{
    shift_ = shift;
    map_shift_ = map_shift;
    if (cluster_)
        cluster_->set_pod_shift(shift, map_shift);
}

void MapFeeds::set_pod_switch(const PodSwitch &sw)
{
    sw_ = sw;
    if (cluster_)
        cluster_->set_pod_switch(sw);
}

void MapFeeds::set_hud(bool on)
{
    hud_on_ = on;
    follow();
}

bool MapFeeds::wants_frames() const
{
    return cluster_ || (hud_ && hud_->takes_frames());
}

void MapFeeds::set_hud_width(unsigned pct)
{
    if (pct > kHudMaxPct)
        pct = kHudMaxPct;
    base_.hud_width_pct = pct;
    if (hud_)
        hud_->set_hud_width(pct);
}

void MapFeeds::set_hud_offset(int dx, int dy)
{
    base_.hud_offset_x = dx;
    base_.hud_offset_y = dy;
    if (!hud_)
        return;
    hud_->set_hud_offset(dx, dy);
}

void MapFeeds::set_hud_keep_shown(bool keep)
{
    base_.hud_keep_shown = keep;
    if (hud_)
        hud_->set_hud_keep_shown(keep);
}

void MapFeeds::set_guide_hold(bool hold)
{
    base_.guide_hold = hold;
    if (cluster_)
        cluster_->set_guide_hold(hold);
}

size_t MapFeeds::poll_fds(std::vector<pollfd> *fds) const
{
    const size_t first = fds->size();
    for (const MapFeed *f : {cluster_.get(), hud_.get()})
        if (f)
            fds->push_back(pollfd{f->fd(), (short)(f->fd() >= 0 ? (POLLIN | (f->wants_write() ? POLLOUT : 0)) : 0), 0});
    return first;
}

void MapFeeds::poll(int64_t now_ms)
{
    if (cluster_)
        cluster_->poll(now_ms);
    if (hud_)
        hud_->poll(now_ms);
    feed_hud(now_ms);
}

void MapFeeds::set_hud_test(bool on)
{
    hud_test_ = on;
    if (hud_) {
        hud_->set_test_pattern(on);
        if (!on) {
            /* The test picture was the HUD's newest picture: ask for the
             * map's own at once, or the bars stay on the HUD until the
             * phone happens to send another frame. */
            hud_->changed(id_);
        }
    } else if (on) {
        log_warn("hud: the test picture needs the HUD on (hud = 1)");
    }
}

void MapFeeds::feed_hud(int64_t now_ms)
{
    /* The test picture is made here, not taken from the phone: it has to
     * show while there is no stream at all. */
    if (hud_test_) {
        if (hud_)
            hud_->pattern(now_ms);
        return;
    }
    if (cluster_ && hud_ && hud_->takes_frames() && hud_->wants_picture(now_ms)) {
        if (hud_->hud_cards_only()) {
            copy_.clear();
            hud_->offer(&copy_, id_, now_ms);
        } else if (cluster_->latest(&copy_)) {
            hud_->offer(&copy_, id_, now_ms);
        }
    }
}

int64_t MapFeeds::wake_in_ms(int64_t now_ms) const
{
    if (hud_test_ && hud_)
        return hud_->wake_in_ms(now_ms);
    return hud_ ? hud_->wake_in_ms(now_ms) : -1;
}

/* The cluster's without a copy. The HUD's copy of a new picture is made
 * only when its scale is due (feed_hud), so a still map, and pictures
 * between two of its frames, cost the HUD nothing. The HUD alone takes the
 * frame itself. */
void MapFeeds::offer(std::vector<uint8_t> *atlas, uint64_t id, int64_t now_ms)
{
    id_ = id;
    if (!cluster_) {
        if (hud_ && hud_->takes_frames())
            hud_->offer(atlas, id, now_ms);
        return;
    }
    cluster_->offer(atlas, id, now_ms);
    if (hud_)
        hud_->changed(id);
    feed_hud(now_ms);
}

void MapFeeds::repeat(uint64_t id, int64_t now_ms)
{
    id_ = id;
    if (cluster_)
        cluster_->repeat(id, now_ms);
    if (hud_)
        hud_->repeat(id, now_ms);
    feed_hud(now_ms);
}

void MapFeeds::set_stream(bool live, bool frozen, Picture picture)
{
    live_ = live;
    frozen_ = frozen;
    picture_ = picture;
    if (cluster_)
        cluster_->set_stream(live, frozen, picture);
    if (hud_)
        hud_->set_stream(live, frozen, picture);
}

FeedStatus MapFeeds::status(const std::string &decode, const std::string &stream) const
{
    FeedStatus s;
    if (cluster_) {
        s = cluster_->status(decode, stream);
    } else {
        s.state = "off";
        s.target = base_.target;
        s.page = decode;
        s.guide_hold = base_.guide_hold;
    }
    s.cluster = cluster_on_;
    s.hud = hud_on_;
    if (!hud_) {
        s.hud_state = "off";
    } else {
        const FeedStatus h = hud_->status(decode, stream);
        s.hud_state = h.disabled ? "disabled" : h.state;
        if (!cluster_) {
            s.upload_cap_kb = h.upload_cap_kb;
            s.upload_reason = h.upload_reason;
        }
    }
    s.hud_width_pct = base_.hud_width_pct;
    s.hud_keep_shown = base_.hud_keep_shown;
    s.hud_test = hud_test_;
    s.hud_offset_x = hud_ ? hud_->hud_offset_x() : base_.hud_offset_x;
    s.hud_offset_y = hud_ ? hud_->hud_offset_y() : base_.hud_offset_y;
    return s;
}

void MapFeeds::request_report()
{
    if (cluster_)
        cluster_->request_report();
    if (hud_)
        hud_->request_report();
}

std::string MapFeeds::report() const
{
    return (cluster_ ? cluster_->report() : std::string()) + (hud_ ? "--- hud\n" + hud_->report() : std::string());
}

}  // namespace woc
