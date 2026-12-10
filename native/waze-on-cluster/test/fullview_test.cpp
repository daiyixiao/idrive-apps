// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
#include "fullview.h"

#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <string>

namespace {

int failures = 0;

/* The component's directory, whichever directory the test runs from. */
std::string source_root()
{
    const std::string file = __FILE__;
    const std::string tail = "test/fullview_test.cpp";
    const size_t pos = file.rfind(tail);
    return pos == std::string::npos ? std::string() : file.substr(0, pos);
}

void check(bool ok, const std::string &what)
{
    if (!ok) {
        std::cerr << "fullview_test: FAIL: " << what << "\n";
        failures++;
    }
}

void rect_is(const woc::MapRect &r, unsigned x, unsigned y, unsigned w, unsigned h, const std::string &what)
{
    if (r.x != x || r.y != y || r.w != w || r.h != h) {
        std::cerr << "fullview_test: FAIL: " << what << ": got " << r.x << "," << r.y << " " << r.w << "x" << r.h
                  << ", want " << x << "," << y << " " << w << "x" << h << "\n";
        failures++;
    }
}

bool write_test_profile(const std::string &path)
{
    std::ofstream f(path);
    f << "car_code = TEST\n"
         "mgu_version = MGU-TEST\n"
         "cluster_hardware = KOMBI-TEST\n"
         "cluster_software = SW-TEST\n"
         "map_slot = 0x100\n"
         "display_slot = 0x203\n"
         "display_size = 1920x720\n"
         "map_rect = 416,120,1088,480\n"
         "safe_rect = 0,0,1920,720\n"
         "src_crop = 1280x720:0,0,1280,564\n"
         "scale_pct = 100\n"
         "offset_x = 0\n"
         "offset_y = 0\n"
         "keep_aspect = 1\n"
         "transparent = 1\n"
         "daynight = auto\n"
         "compatibility = verified\n";
    return !!f;
}

}  // namespace

int main()
{
    using namespace woc;
    ::mkdir((source_root() + "build").c_str(), 0755);
    ::mkdir((source_root() + "build/host").c_str(), 0755);
    std::string err;

    FullViewEngine off;
    check(!off.enabled(), "off by default");
    check(off.target_name().empty(), "off names no target");
    check(!off.plan(1920, 720, 1088, 480).enabled, "off produces no plan");

    FullViewEngine stock;
    check(stock.set_mode("stock", &err), "stock mode parses");
    check(stock.target_name() == "map", "stock uses the map target");
    const FullViewPlan stock_plan = stock.plan(1088, 480, 1088, 480);
    check(stock_plan.enabled && stock_plan.target == "map" && !stock_plan.rect.set(),
          "stock keeps the renderer's fitted map area");

    FullViewEngine central;
    check(central.set_mode("central", &err), "central mode parses");
    rect_is(central.plan(1088, 480, 1088, 480).rect, 0, 0, 1088, 480, "central fills its slot");

    FullViewEngine safe;
    check(safe.set_mode("panel-safe", &err), "panel-safe parses");
    check(safe.target_name() == "panel", "panel-safe uses the panel target");
    rect_is(safe.plan(1920, 720, 1088, 480).rect, 416, 120, 1088, 480,
            "panel-safe defaults to the stock map area");
    check(safe.set_scale_pct(150, &err), "a panel-safe scale still parses");
    rect_is(safe.plan(1920, 720, 1088, 480).rect, 416, 120, 1088, 480,
            "panel-safe ignores the scale and keeps the measured rect");
    check(safe.set_offset(20, 10, &err), "panel-safe offset parses");
    rect_is(safe.plan(1920, 720, 1088, 480).rect, 436, 130, 1088, 480,
            "panel-safe offset moves inside the safe area");

    FullViewEngine full;
    check(full.set_mode("panel-full", &err), "panel-full parses");
    const FullViewPlan full_plan = full.plan(1920, 720, 1088, 480);
    rect_is(full_plan.rect, 0, 0, 1920, 720, "panel-full fills the whole panel");
    check(!full_plan.keep_aspect && !full_plan.retain_cluster_elements && full_plan.experimental &&
              !full_plan.warning.empty(),
          "panel-full is experimental and does not retain cluster elements");

    const std::string profile_path = source_root() + "build/host/fullview-test-vehicle.conf";
    check(write_test_profile(profile_path), "writes the test vehicle profile");
    FullViewEngine verified;
    check(verified.load_profile(profile_path, &err), "loads the test vehicle profile: " + err);
    check(verified.profile().car_code == "TEST" && verified.profile().compatibility == "verified",
          "profile identity and compatibility");
    check(verified.profile().crop.enabled() && verified.profile().crop.applies(1280, 720),
          "profile crop is read");
    check(!verified.profile().crop_output,
          "a crop is a slice stretched back over tex_size unless the profile says otherwise");
    check(verified.set_mode("auto", &err), "auto parses");
    check(verified.resolved_mode() == FullViewMode::PanelSafe, "auto resolves verified to panel-safe");
    check(verified.target_name() == "panel", "auto verified uses the panel target");
    check(verified.set_scale_pct(150, &err), "a verified profile's scale still parses");
    check(verified.set_offset(20, 10, &err), "verified profile offset parses");
    rect_is(verified.plan(1920, 720, 1088, 480).rect, 436, 130, 1088, 480,
            "verified panel-safe keeps the measured rect, the offset only moves it");
    check(verified.set_keep_aspect(false), "aspect stretching is accepted");
    rect_is(verified.plan(1920, 720, 1088, 480).rect, 436, 130, 1088, 480,
            "stretched panel-safe still keeps the measured rect");

    /* Auto gate: testing and verified use the panel; unverified and blocked
     * still fall back to the stock map target. */
    FullViewEngine testing_car;
    check(testing_car.load_profile(source_root() + "vehicles/G20.conf", &err), "loads the G20 profile: " + err);
    check(testing_car.profile().compatibility == "testing", "G20 is a testing profile");
    check(testing_car.set_mode("auto", &err), "auto parses for G20");
    check(testing_car.resolved_mode() == FullViewMode::PanelSafe && testing_car.target_name() == "panel",
          "auto enables the panel for a testing profile");
    rect_is(testing_car.plan(1920, 720, 1088, 480).rect, 144, 32, 1632, 608,
            "G20 auto uses the ID7-wide inner-arc quad");

    /* The settled outline shows the stock CarPlay box: the map band of the
     * phone frame, centre-cropped by fit=cover into the bezier quad. The
     * speed is no longer a hole cut in the mask for the KOMBI's readout: we
     * draw a liquid-glass pod over the map on its own overlay layer, fed the
     * car's live speed by the app. No profile draws a ROAD BAND -- a strip
     * over the bar read as a hard black box on the glass, and the renderer
     * clips the panel atlas to its silhouette anyway, so every band slot
     * stays off. The maneuver card and the ETA are NOT bands: they are two
     * more glass pods with their own overlay layers, above the arc's alpha. */
    for (const char *car : {"ID7", "G05", "G20", "G28", "G30", "G38"}) {
        FullViewEngine whole;
        check(whole.load_profile(source_root() + "vehicles/" + car + ".conf", &err),
              std::string(car) + " loads the whole-frame profile: " + err);
        check(whole.set_mode("auto", &err), std::string(car) + " auto parses: " + err);
        const auto p = whole.plan(1920, 720, 1088, 480);
        /* The uploaded picture is the visible band alone: the contour keeps
         * alpha at 0 above panel y=32 and below y=640, so those rows were
         * paid for and never shown. The crop is the map picture itself
         * (crop_output), so the decoder converts 608 rows instead of 720. */
        check(p.crop.enabled() && p.crop.seq_w == 1632 && p.crop.seq_h == 720 && p.crop.x == 0 &&
                  p.crop.y == 32 && p.crop.w == 1632 && p.crop.h == 608,
              std::string(car) + " uploads the visible band: a 1632x608 crop of the 1632x720 frame");
        check(!p.crop.applies(1632, 608) && p.crop.applies(1632, 720),
              std::string(car) + " applies the crop to the frame it was measured on, not to the crop itself");
        check(p.fit == 1, std::string(car) + " asks for a centre crop, not a stretched frame");
        check(!p.bands.v[0].enabled && !p.bands.v[1].enabled && !p.bands.v[2].enabled,
              std::string(car) + " ships no road band: the speed is a self-drawn pod, not a strip");
        check(!p.speed_window.set(), std::string(car) + " leaves the silhouette uncut");
        check(p.speed_pod.enabled && p.speed_pod.rect.set() &&
                  p.speed_pod.rect.x == 340 && p.speed_pod.rect.y == 310 &&
                  p.speed_pod.rect.w == 300 && p.speed_pod.rect.h == 128 && p.speed_pod.liquid,
              std::string(car) + " draws the 300x128 speed pod at the stock speed readout");
        /* ALL seven ID7 profiles carry the same three cards. Only G08 used to
         * define guidance_pod / trip_pod; every other chassis fell back to
         * the engine's defaults (both off), i.e. it drew the speed alone. */
        check(p.guidance_pod.enabled && p.trip_pod.enabled && p.bc_pod.enabled &&
                  p.guidance_pod.rect.x == 752 && p.guidance_pod.rect.y == 112 &&
                  p.guidance_pod.rect.w == 416 && p.guidance_pod.rect.h == 132 &&
                  p.trip_pod.rect.x == 720 && p.trip_pod.rect.y == 584 &&
                  p.trip_pod.rect.w == 480 && p.trip_pod.rect.h == 68 &&
                  p.bc_pod.rect.x == 1296 && p.bc_pod.rect.y == 204 &&
                  p.bc_pod.rect.w == 336 && p.bc_pod.rect.h == 320 &&
                  (p.bc_pod.rect.w & 3u) == 0 && (p.bc_pod.rect.h & 1u) == 0 &&
                  p.speed_pod.blur == 20 && p.guidance_pod.blur == 20 &&
                  p.trip_pod.blur == 20 && p.bc_pod.blur == 20 &&
                  p.guidance_pod.alpha == 238 && p.trip_pod.alpha == 238 && p.bc_pod.alpha == 238 &&
                  p.guidance_pod.fps == 2 && p.trip_pod.fps == 2 && p.bc_pod.fps == 1 &&
                  p.guidance_pod.liquid && p.trip_pod.liquid && p.bc_pod.liquid &&
                  p.guidance_pod.plate && p.trip_pod.plate &&
                  !p.bc_pod.plate && !p.speed_pod.plate,
              std::string(car) + " carries the whole four-card layout (speed, top-center turn, trip, right-dial BC)");
        /* One geometry for the whole platform: the inner arc is not a G08
         * special case. Every iDrive 7 profile must carry the same quad and
         * the same arc parameters, or a store install (ID7.conf) and a car
         * selected later would draw two different pictures. */
        rect_is(p.rect, 144, 32, 1632, 608,
                std::string(car) + " uses the ID7-wide 1632x608 band quad");
        /* The band source is the same 2.684 aspect: the quad and all four
         * cards are PANEL pixels and must not move. */
        const auto p_band = whole.plan(1920, 720, 1632, 608);
        rect_is(p_band.rect, 144, 32, 1632, 608,
                std::string(car) + " keeps the quad at the 1:1 band source");
        rect_is(p_band.speed_pod.rect, 340, 310, 300, 128,
                std::string(car) + " keeps the speed pod at the 1:1 band source");
        rect_is(p_band.guidance_pod.rect, 752, 112, 416, 132,
                std::string(car) + " keeps the turn pod at top-center for the 1:1 band source");
        rect_is(p_band.bc_pod.rect, 1296, 204, 336, 320,
                std::string(car) + " keeps the right-dial BC pod at the 1:1 band source");
        rect_is(p_band.trip_pod.rect, 720, 584, 480, 68,
                std::string(car) + " keeps the trip bar on the map's bottom edge at the 1:1 band source");
        check(whole.profile().shape.top_rx == 342 && whole.profile().shape.top_ry == 354 &&
                  whole.profile().shape.bottom_rx == 360 && whole.profile().shape.bottom_ry == 168 &&
                  whole.profile().shape.arch == 400,
              std::string(car) + " carries the ID7 inner-arc parameters, re-based on the band quad");
        check(whole.profile().shape_mask.empty(),
              std::string(car) + " sends no bitmap silhouette in arc mode");
        /* The two guidance pods. Their measured src rects come from a
         * 1088x480 frame; at the 1632x720 source they would need x1.5.
         * The quad is 1632x608 at (144,32), so a pod's inner rect is the
         * phone's own card scaled 1.5x at quad origin + src*1.5. The
         * pods ship off: like the upstream reference, the whole frame is the
         * display, and AMAP moves its cards between layouts, so a fixed
         * repaint rect paints stale pixels over the real card. Each profile
         * keeps its measured geometry for a re-enable with a fresh layout. */
        check(p.info_pods.on() == 0, std::string(car) + " ships both guidance pods off");
        const InfoPod &turn = p.info_pods.v[0];
        check(!turn.enabled && turn.rect.set() && turn.src.set(),
              std::string(car) + " keeps the maneuver pod measured but off");
        const InfoPod &eta = p.info_pods.v[1];
        check(!eta.enabled && eta.rect.set() && eta.src.set(),
              std::string(car) + " keeps the arrival pod measured but off");
        check(turn.rect.w - 2 * turn.inset == turn.src.w * 3 / 2 &&
                  turn.rect.h - 2 * turn.inset == turn.src.h * 3 / 2 &&
                  eta.rect.w - 2 * eta.inset == eta.src.w * 3 / 2 &&
                  eta.rect.h - 2 * eta.inset == eta.src.h * 3 / 2,
              std::string(car) + " draws both cards at the quad's 1.5x scale");
        check(turn.rect.x + turn.inset == 144 + turn.src.x * 3 / 2 &&
                  turn.rect.y + turn.inset == 32 + turn.src.y * 3 / 2 &&
                  eta.rect.x + eta.inset == 144 + eta.src.x * 3 / 2 &&
                  eta.rect.y + eta.inset == 32 + eta.src.y * 3 / 2,
              std::string(car) + " puts both cards exactly on their faded originals");
    }

    /* base = NAME: a profile that shares another one's geometry carries its
     * identity only. This is what keeps the five iDrive 7 profiles one file's
     * worth of numbers instead of six copies that drift apart. */
    const std::string base_path = source_root() + "build/host/fullview-test-base.conf";
    const std::string child_path = source_root() + "build/host/fullview-test-child.conf";
    {
        std::ofstream f(base_path);
        f << "car_code = BASE\n"
             "display_size = 1920x720\n"
             "map_rect = 144,32,1632,608\n"
             "safe_rect = 144,32,1632,608\n"
             "shape_top = 342x354\n"
             "shape_bottom = 360x168\n"
             "shape_arch = 400\n"
             "alert_band = 80\n"
             "compatibility = verified\n";
    }
    {
        std::ofstream f(child_path);
        f << "car_code = CHILD\n"
             "base = fullview-test-base\n"
             "alert_band = 96\n";
    }
    FullViewEngine child;
    check(child.load_profile(child_path, &err), "loads a profile that names a base: " + err);
    check(child.profile().car_code == "CHILD", "the child's own identity wins over its base's");
    check(child.profile().shape.arch == 400 && child.profile().shape.top_rx == 342 &&
              child.profile().shape.top_ry == 354 && child.profile().shape.bottom_rx == 360,
          "geometry the child does not set comes from its base");
    check(child.profile().shape.alert_band == 96, "a key the child sets overrides its base");
    check(child.profile().compatibility == "verified", "compatibility is inherited from the base");
    {
        std::ofstream f(base_path);
        f << "car_code = BASE\nbase = fullview-test-child\n";
    }
    FullViewEngine loop;
    std::string loop_err;
    check(!loop.load_profile(child_path, &loop_err) && loop_err.find("cycle") != std::string::npos,
          "a base cycle is refused, not followed: " + loop_err);

    /* The universal default. A store install runs no script, so the profile
     * the shipped conf names has to reach the panel by itself under auto:
     * shipping the pointer empty left the engine on the built-in defaults,
     * i.e. a plain rectangle with the car reported as unknown. ID7 claims the
     * platform rather than guessing a chassis, and carries the G08 quad. */
    FullViewEngine universal;
    check(universal.load_profile(woc::resolve_profile_path(source_root() + "vehicles", "ID7"), &err),
          "the default ID7 profile loads through the resolver: " + err);
    check(universal.profile().car_code == "ID7", "the default reports the platform, not a guessed car");
    check(universal.profile().compatibility == "testing",
          "the default is marked testing, which is what auto accepts");
    check(universal.set_mode("auto", &err), "the default mode auto parses: " + err);
    check(universal.target_name() == "panel", "auto on the default takes the whole-panel slot");
    rect_is(universal.plan(1920, 720, 1088, 480).rect, 144, 32, 1632, 608,
            "the default draws the inner-arc quad with no car selection");

    /* Three strips, each with its own rows, its own place and its own
     * refresh: what the phone's frame carries at the top and the bottom is
     * the car's to point at, not the code's to guess. */
    const std::string three_path = source_root() + "build/host/fullview-three-bands.conf";
    std::ofstream three(three_path);
    three << "car_code = THREE\ncompatibility = testing\n"
             "band = 1\nband_src_y = 400\nband_src_h = 80\nband_rect = 400,615,1120,82\nband_fps = 5\n"
             "band2 = 1\nband2_src_y = 0\nband2_src_h = 52\nband2_rect = 400,20,1120,52\nband2_fps = 2\n"
             "band3 = 1\nband3_src_y = 200\nband3_src_h = 40\nband3_rect = 100,700,300,20\nband3_fps = 1\n";
    three.close();
    FullViewEngine three_load;
    check(three_load.load_profile(three_path, &err), "a profile with three bands loads: " + err);
    check(three_load.set_mode("panel-safe", &err), "panel-safe parses for three bands: " + err);
    /* The plan is a value: its strips are read from the plan itself, so the
     * pointer into bands.v cannot outlive it. */
    const FullViewPlan three_plan = three_load.plan(1920, 720, 1088, 480);
    const RoadBand *tb = three_plan.bands.v;
    check(tb[0].enabled && tb[0].src_y == 400 && tb[0].y == 615 && tb[0].fps == 5,
          "band keeps its own slot: rows 400.. at y 615, 5 fps");
    check(tb[1].enabled && tb[1].src_y == 0 && tb[1].src_h == 52 && tb[1].x == 400 && tb[1].y == 20 &&
                  tb[1].w == 1120 && tb[1].h == 52 && tb[1].fps == 2,
          "band2 carries the frame's top rows to the strip above the quad, at its own rate");
    check(tb[2].enabled && tb[2].src_y == 200 && tb[2].src_h == 40 && tb[2].x == 100 && tb[2].y == 700 &&
                  tb[2].w == 300 && tb[2].h == 20 && tb[2].fps == 1,
          "band3 is a third strip of its own, not a repeat of the other two");

    /* A slot needs no earlier one: band off with band2 on is a profile with
     * one strip, and the numbers in the keys stay the numbers in the log. */
    const std::string gap_path = source_root() + "build/host/fullview-gap-band.conf";
    std::ofstream gap(gap_path);
    gap << "car_code = GAP\ncompatibility = testing\nband = 0\n"
           "band2 = 1\nband2_src_y = 0\nband2_src_h = 52\nband2_rect = 400,20,1120,52\n";
    gap.close();
    FullViewEngine gap_load;
    check(gap_load.load_profile(gap_path, &err), "a profile that starts at band2 loads: " + err);
    check(gap_load.set_mode("panel-safe", &err), "panel-safe parses for it: " + err);
    const FullViewPlan gap_plan = gap_load.plan(1920, 720, 1088, 480);
    const RoadBand *gb = gap_plan.bands.v;
    check(!gb[0].enabled && gb[1].enabled && gb[1].src_h == 52, "band2 alone leaves band off");

    /* A band taller than the budget the renderer's five video layers are
     * sized for is a typo, not a slow car: it is refused with its own key. */
    const std::string tall_path = source_root() + "build/host/fullview-tall-band.conf";
    std::ofstream tall(tall_path);
    tall << "car_code = TALL\ncompatibility = testing\nband = 1\nband_src_y = 0\nband_src_h = 200\n"
            "band_rect = 400,615,1120,82\n";
    tall.close();
    FullViewEngine tall_load;
    check(!tall_load.load_profile(tall_path, &err) &&
              err == "band_src_h must be a whole number from 2 to 160",
          "a band of more than 160 rows is refused");
    const std::string tall2_path = source_root() + "build/host/fullview-tall2-band.conf";
    std::ofstream tall2(tall2_path);
    tall2 << "car_code = TALL2\ncompatibility = testing\nband2 = 1\nband2_src_y = 0\nband2_src_h = 162\n"
             "band2_rect = 400,20,1120,52\n";
    tall2.close();
    FullViewEngine tall2_load;
    check(!tall2_load.load_profile(tall2_path, &err) &&
              err == "band2_src_h must be a whole number from 2 to 160",
          "and it names the band that asked for it");

    /* The same guard on the other keys, so a typo in band3 is not read as a
     * typo in band. */
    const std::string odd2_path = source_root() + "build/host/fullview-odd2-band.conf";
    std::ofstream odd2(odd2_path);
    odd2 << "car_code = ODD2\ncompatibility = testing\nband3 = 1\nband3_src_y = 401\nband3_src_h = 80\n"
            "band3_rect = 400,615,1120,82\n";
    odd2.close();
    FullViewEngine odd2_load;
    check(!odd2_load.load_profile(odd2_path, &err) &&
              err == "band3_src_y and band3_src_h must both be even",
          "an odd row is refused by the band that has it");
    const std::string fast3_path = source_root() + "build/host/fullview-fast3-band.conf";
    std::ofstream fast3(fast3_path);
    fast3 << "car_code = FAST3\ncompatibility = testing\nband3 = 1\nband3_src_y = 400\nband3_src_h = 80\n"
              "band3_rect = 400,615,1120,82\nband3_fps = 60\n";
    fast3.close();
    FullViewEngine fast3_load;
    check(!fast3_load.load_profile(fast3_path, &err) &&
              err == "band3_fps must be a whole number from 1 to 30",
          "and a refresh faster than the map is refused by its own band");

    FullViewEngine unverified_car;
    check(unverified_car.load_profile(source_root() + "vehicles/i20.conf", &err), "loads the i20 profile: " + err);
    check(unverified_car.set_mode("auto", &err), "auto parses for i20");
    check(unverified_car.resolved_mode() == FullViewMode::Stock && unverified_car.target_name() == "map",
          "auto keeps an unverified profile on the stock target");
    check(!unverified_car.plan(1920, 720, 1088, 480).bands.v[0].enabled,
          "an iDrive 8 profile leaves the road band off");

    const std::string blocked_path = source_root() + "build/host/fullview-blocked-vehicle.conf";
    std::ofstream blocked_conf(blocked_path);
    blocked_conf << "car_code = BLOCKED\ncompatibility = blocked\n";
    blocked_conf.close();
    FullViewEngine blocked_car;
    check(blocked_car.load_profile(blocked_path, &err), "loads a blocked profile: " + err);
    check(blocked_car.set_mode("auto", &err) && blocked_car.resolved_mode() == FullViewMode::Stock,
          "auto keeps a blocked profile on the stock target too");

    FullViewEngine invalid;
    check(!invalid.set_mode("giant", &err), "unknown mode is refused");
    check(!invalid.set_scale_pct(301, &err), "scale above 300 is refused");
    check(!invalid.set_offset(-1001, 0, &err), "offset below -1000 is refused");

    const std::string bad_path = source_root() + "build/host/fullview-bad-vehicle.conf";
    std::ofstream bad(bad_path);
    bad << "car_code = BAD\ndaynight = night\n";
    bad.close();
    FullViewEngine bad_load;
    check(!bad_load.load_profile(bad_path, &err), "a profile that forces day/night is refused");

    const std::string bad_corner_path = source_root() + "build/host/fullview-bad-corner.conf";
    std::ofstream bad_corner(bad_corner_path);
    bad_corner << "car_code = BAD\ncorner_radius = wide\n";
    bad_corner.close();
    FullViewEngine bad_corner_load;
    check(!bad_corner_load.load_profile(bad_corner_path, &err), "a corner_radius that is not a number is refused");

    /* The band's rows must be even (the atlas keeps U and V in half-height
     * planes), and it needs a rect to sit in. */
    const std::string odd_band_path = source_root() + "build/host/fullview-odd-band.conf";
    std::ofstream odd_band(odd_band_path);
    odd_band << "car_code = ODD\ncompatibility = testing\nband = 1\nband_src_y = 401\nband_src_h = 80\n"
                "band_rect = 400,615,1120,82\n";
    odd_band.close();
    FullViewEngine odd_band_load;
    check(!odd_band_load.load_profile(odd_band_path, &err) &&
              err == "band_src_y and band_src_h must both be even",
          "an odd band row is refused");

    /* The column cut (src_x/src_w): x even, w a multiple of four, 0 = whole
     * width; a valid one travels to the plan that cuts the atlas. */
    const std::string col_band_path = source_root() + "build/host/fullview-col-band.conf";
    std::ofstream col_band(col_band_path);
    col_band << "car_code = COL\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 80\n"
                "band_src_x = 1\nband_src_w = 144\nband_rect = 860,487,200,110\n";
    col_band.close();
    FullViewEngine col_band_load;
    check(!col_band_load.load_profile(col_band_path, &err) &&
              err == "band_src_x must be even and band_src_w a multiple of four (0: whole width)",
          "an odd band column is refused");
    col_band.open(col_band_path);
    col_band << "car_code = COL\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 80\n"
                "band_src_x = 0\nband_src_w = 146\nband_rect = 860,487,200,110\n";
    col_band.close();
    check(!col_band_load.load_profile(col_band_path, &err) &&
              err == "band_src_x must be even and band_src_w a multiple of four (0: whole width)",
          "a band column width not a multiple of four is refused");
    col_band.open(col_band_path);
    col_band << "car_code = COL\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 80\n"
                "band_src_x = 0\nband_src_w = 144\nband_rect = 860,487,200,110\n";
    col_band.close();
    check(col_band_load.load_profile(col_band_path, &err) && col_band_load.set_mode("panel-safe", &err) &&
              col_band_load.plan(1920, 720, 1088, 480).bands.v[0].src_w == 144,
          "a valid column cut loads and travels with the plan: " + err);

    const std::string bare_band_path = source_root() + "build/host/fullview-bare-band.conf";
    std::ofstream bare_band(bare_band_path);
    bare_band << "car_code = BARE\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 80\n";
    bare_band.close();
    FullViewEngine bare_band_load;
    check(!bare_band_load.load_profile(bare_band_path, &err) && err.find("band_rect") != std::string::npos,
          "a band with no rect is refused");

    const std::string fast_band_path = source_root() + "build/host/fullview-fast-band.conf";
    std::ofstream fast_band(fast_band_path);
    fast_band << "car_code = FAST\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 80\n"
                 "band_rect = 400,615,1120,82\nband_fps = 60\n";
    fast_band.close();
    FullViewEngine fast_band_load;
    check(!fast_band_load.load_profile(fast_band_path, &err) && err == "band_fps must be a whole number from 1 to 30",
          "a band faster than the map is refused");

    /* The rows are the phone frame's. A profile whose rows run past the
     * frame it is given must leave that band off: cutting there reads past
     * the atlas, and the layer would be refused on every frame. The other
     * strips stay on -- one bad row set is not a reason to lose the rest. */
    const std::string past_band_path = source_root() + "build/host/fullview-past-band.conf";
    std::ofstream past_band(past_band_path);
    past_band << "car_code = PAST\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 100\n"
                 "band_rect = 400,615,1120,82\n"
                 "band2 = 1\nband2_src_y = 0\nband2_src_h = 52\nband2_rect = 400,20,1120,52\n";
    past_band.close();
    FullViewEngine past_band_load;
    check(past_band_load.load_profile(past_band_path, &err), "a band past a 480-row frame still loads: " + err);
    check(past_band_load.set_mode("panel-safe", &err), "panel-safe parses for the band rows: " + err);
    const FullViewPlan past_plan = past_band_load.plan(1920, 720, 1088, 480);
    const RoadBand *past480 = past_plan.bands.v;
    check(!past480[0].enabled && past480[1].enabled,
          "rows 400..499 of a 480-row frame leave that band off, not cut out of bounds, and keep the other");
    check(past_band_load.plan(1920, 720, 1088, 600).bands.v[0].enabled,
          "the same rows fit a 600-row frame, and the band stays on");

    /* A rect that starts this far out is a typo no target has. */
    const std::string far_band_path = source_root() + "build/host/fullview-far-band.conf";
    std::ofstream far_band(far_band_path);
    far_band << "car_code = FAR\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 80\n"
                "band_rect = 5000,615,1120,82\n";
    far_band.close();
    FullViewEngine far_band_load;
    check(!far_band_load.load_profile(far_band_path, &err) && err == "band_rect must start within 0..4096",
          "a band rect that starts past 4096 is refused");

    FullViewEngine rounded;
    check(rounded.set_mode("panel-full", &err), "panel-full parses for the corner plan");
    const std::string rounded_path = source_root() + "build/host/fullview-rounded-vehicle.conf";
    std::ofstream rounded_conf(rounded_path);
    rounded_conf << "car_code = ROUND\ncorner_radius = 80\ncompatibility = testing\n";
    rounded_conf.close();
    check(rounded.load_profile(rounded_path, &err), "a profile with a corner radius loads: " + err);
    check(rounded.profile().corner_radius == 80, "the profile's corner radius is read");
    check(rounded.plan(1920, 720, 1088, 480).corner_radius == 80, "panel-full carries the corner radius");
    check(rounded.set_mode("panel-safe", &err), "panel-safe parses for the corner plan");
    check(rounded.plan(1920, 720, 1088, 480).corner_radius == 80, "panel-safe carries the corner radius");
    check(rounded.set_mode("center", &err), "center parses for the corner plan");
    check(rounded.plan(1088, 480, 1088, 480).corner_radius == 0, "center leaves the cluster's own shape alone");

    /* The cluster silhouette is not a rounded square: broad top shoulders,
     * tight bottom corners. Both panel modes carry it; centre leaves the
     * cluster's own shape alone. */
    const std::string shape_path = source_root() + "build/host/fullview-shape-vehicle.conf";
    std::ofstream shape_conf(shape_path);
    shape_conf << "car_code = SHAPE\nshape_top = 520x270\nshape_bottom = 150x90\nshape_arch = 24\n"
                  "compatibility = testing\n";
    shape_conf.close();
    FullViewEngine shape;
    check(shape.load_profile(shape_path, &err), "a profile with a measured silhouette loads: " + err);
    check(shape.profile().shape.set(), "the silhouette is set");
    check(shape.profile().shape.top_rx == 520 && shape.profile().shape.top_ry == 270 &&
              shape.profile().shape.bottom_rx == 150 && shape.profile().shape.bottom_ry == 90 &&
              shape.profile().shape.arch == 24,
          "the four radii and the arch are read");
    check(shape.set_mode("panel-full", &err), "panel-full parses for a shaped profile");
    const FullViewPlan shaped = shape.plan(1920, 720, 1088, 480);
    check(shaped.shape.set() && shaped.shape.top_ry == 270 && shaped.shape.arch == 24,
          "panel-full carries the silhouette");
    check(shape.set_mode("center", &err), "center parses for a shaped profile");
    check(!shape.plan(1088, 480, 1088, 480).shape.set(), "center leaves the cluster's own shape alone");

    const std::string bad_shape_path = source_root() + "build/host/fullview-bad-shape.conf";
    std::ofstream bad_shape(bad_shape_path);
    bad_shape << "car_code = BAD\nshape_top = wide\n";
    bad_shape.close();
    FullViewEngine bad_shape_load;
    check(!bad_shape_load.load_profile(bad_shape_path, &err), "a shape_top that is not RxRy is refused");
    const std::string bad_fade_path = source_root() + "build/host/fullview-bad-fade.conf";
    std::ofstream bad_fade(bad_fade_path);
    bad_fade << "car_code = BADFADE\nshape_fade_top = 600\n";
    bad_fade.close();
    FullViewEngine bad_fade_load;
    check(!bad_fade_load.load_profile(bad_fade_path, &err), "a shape_fade_top over 480 is refused");

    /* crop_output: the profile's crop is the map picture itself, so the
     * decoder converts its rows at their own size and the upload carries them
     * alone. It means nothing without a crop to name, and a flag that is not
     * 0 or 1 is a typo, not a setting. */
    const std::string crop_out_path = source_root() + "build/host/fullview-crop-output.conf";
    std::ofstream(crop_out_path) << "car_code = COUT\nsrc_crop = 1632x720:0,32,1632,608\ncrop_output = 1\n";
    FullViewEngine crop_out;
    check(crop_out.load_profile(crop_out_path, &err), "a profile whose crop is the picture loads: " + err);
    check(crop_out.profile().crop_output && crop_out.profile().crop.h == 608,
          "the crop stays what it says, and crop_output tells the decoder to convert it at that size");
    std::ofstream(crop_out_path) << "car_code = COUT\ncrop_output = 1\n";
    FullViewEngine crop_out_bare;
    check(!crop_out_bare.load_profile(crop_out_path, &err) &&
              err.find("crop_output needs a src_crop") != std::string::npos,
          "crop_output without a crop is refused: " + err);
    std::ofstream(crop_out_path) << "car_code = COUT\nsrc_crop = 1632x720:0,32,1632,608\ncrop_output = 2\n";
    FullViewEngine crop_out_bad;
    check(!crop_out_bad.load_profile(crop_out_path, &err) &&
              err.find("crop_output must be 0 or 1") != std::string::npos,
          "crop_output is a 0/1 flag, nothing else: " + err);

    /* A profile's safe rectangle is the ring where the gauge scales live:
     * panel-full fits into it instead of covering the whole panel. The G08
     * real-car profile is the one that found this (2026-11-09). */
    const std::string ring_path = source_root() + "build/host/fullview-ring-vehicle.conf";
    std::ofstream ring_conf(ring_path);
    ring_conf << "car_code = RING\nsafe_rect = 200,64,1520,592\ncorner_radius = 140\n"
                 "compatibility = testing\n";
    ring_conf.close();
    FullViewEngine ring;
    check(ring.load_profile(ring_path, &err), "a profile with a safe ring loads: " + err);
    check(ring.set_mode("panel-full", &err), "panel-full parses for a safe ring");
    const FullViewPlan ring_plan = ring.plan(1920, 720, 1088, 480);
    rect_is(ring_plan.rect, 289, 64, 1342, 592, "panel-full fits inside the safe ring");
    check(ring_plan.corner_radius == 140, "panel-full carries the ring profile's corner radius");
    check(ring_plan.keep_aspect, "panel-full keeps the phone frame's shape in the safe ring");

    FullViewEngine g08;
    check(g08.load_profile(source_root() + "vehicles/ID7.conf", &err), "loads the G08 profile: " + err);
    /* ID7 ordinary inner arc: shape_arch == 400 is the sentinel selecting
     * cluster_arc() in shape_mask.h. In that mode the four shape_* radii are
     * (centre y, ry above, ry below, feather) in quad-local pixels, not corner
     * ellipses, and there is no r8 silhouette at all. */
    check(g08.profile().shape.set() && g08.profile().shape.top_rx == 342 &&
              g08.profile().shape.top_ry == 354 && g08.profile().shape.bottom_rx == 360 &&
              g08.profile().shape.bottom_ry == 168 && g08.profile().shape.arch == 400,
          "G08 carries the inner-arc parameters: cy / ry_top / ry_bottom / feather");
    /* The two straight ramps are quad px now (the quad is 608 rows, not
     * 720): 108 holds the top ramp at panel rows 32..140, 64 runs the bottom
     * one from 544 (panel 576) to the quad's last row (panel 640), where the
     * stock KOMBI bottom bar takes over. The bottom ramp used to be 160, the
     * stock 0.667H..0.889H band reproduced exactly, which on the car read as
     * the bottom quarter of the picture being cut away (2026-12-10). */
    check(g08.profile().shape.fade_top == 108 && g08.profile().shape.fade_bottom == 64 &&
              g08.profile().shape.fade_black == 0 && g08.profile().shape.feather_top == 0,
          "G08 fades in over panel rows 32..140 and out over 576..640; no darkening band, radii intact");
    check(g08.set_mode("panel-safe", &err), "G08 panel-safe parses");
    const FullViewPlan g08_safe = g08.plan(1920, 720, 1088, 480);
    rect_is(g08_safe.rect, 144, 32, 1632, 608, "G08 panel-safe is the band quad below the M badge");
    check(g08.profile().fit == 1, "G08 asks for a centre crop, not a stretched frame");
    check(g08_safe.fit == 1, "the G08 plan carries fit=cover to the map layer");
    check(g08.set_scale_pct(120, &err), "G08 panel-safe 120 % parses");
    rect_is(g08.plan(1920, 720, 1088, 480).rect, 144, 32, 1632, 608,
            "G08 keeps its measured size whatever the scale");
    check(g08.set_scale_pct(100, &err) && g08.set_offset(20, 10, &err), "G08 scale and position reset");
    /* The quad no longer fills the panel's height, so the vertical offset is
     * no longer clamped away: both numbers move it, still inside the panel
     * (32+10 and 144+20 leave room at the bottom and the right). */
    rect_is(g08.plan(1920, 720, 1088, 480).rect, 164, 42, 1632, 608,
            "G08 position moves the map inside the panel");
    check(g08.profile().shape_mask.empty() && g08.profile().shape_mask_w == 0 &&
              g08.profile().shape_mask_h == 0,
          "G08 sends no bitmap silhouette in arc mode");
    /* The overspeed rim: on by default, a limit only when one arrives from
     * the feed or the driver sets one, one km/h of grace, a band narrow
     * enough to stay even around the ellipse's tight left and right ends,
     * and its own bottom fade so the glow never reaches the speed pod. */
    check(g08.profile().shape.alert == 1 && g08.profile().shape.alert_limit == 0 &&
              g08.profile().shape.alert_grace == 1 && g08.profile().shape.alert_band == 80 &&
              g08.profile().shape.alert_bottom == 90,
          "G08 carries the overspeed rim's defaults (on, no limit, 1 km/h grace, 80 px band, "
          "90 px bottom fade = panel row 550 on the band quad)");
    /* The speed is self-drawn now: the silhouette stays whole, and the pod's
     * rect is in panel pixels (it doubles as the overlay layer's frame). */
    check(!g08.profile().speed_window.set() && !g08_safe.speed_window.set(),
          "G08 cuts no speed hole in the silhouette any more");
    check(g08.profile().speed_pod.enabled && g08_safe.speed_pod.enabled,
          "G08 asks for the self-drawn liquid-glass speed pod");
    check(g08.profile().speed_pod.rect.x == 340 && g08.profile().speed_pod.rect.y == 310 &&
              g08.profile().speed_pod.rect.w == 300 && g08.profile().speed_pod.rect.h == 128,
          "G08 carries the pod rect in panel pixels, over the stock speed digits");
    check(g08_safe.speed_pod.rect.w == 300 && g08_safe.speed_pod.rect.h == 128 &&
              g08_safe.speed_pod.digits == 3 &&
              g08_safe.speed_pod.alpha == 238 && g08_safe.speed_pod.fps == 5 &&
              g08_safe.speed_pod.unit,
          "the G08 plan carries the pod's glass and digit settings to the overlay layer");
    check(g08.profile().speed_pod.liquid && g08_safe.speed_pod.liquid,
          "the speed glass pours into the liquid capsule");
    check(g08.profile().guidance_pod.enabled && g08_safe.guidance_pod.enabled &&
              g08.profile().trip_pod.enabled && g08_safe.trip_pod.enabled &&
              g08.profile().speed_pod.enabled,
          "G08 asks for the maneuver card, the trip card and the speed card");
    check(g08.profile().guidance_pod.rect.x == 752 && g08.profile().guidance_pod.rect.y == 112 &&
              g08.profile().guidance_pod.rect.w == 416 && g08.profile().guidance_pod.rect.h == 132 &&
              g08.profile().trip_pod.rect.x == 720 && g08.profile().trip_pod.rect.y == 584 &&
              g08.profile().trip_pod.rect.w == 480 && g08.profile().trip_pod.rect.h == 68 &&
              g08.profile().bc_pod.rect.x == 1296 && g08.profile().bc_pod.rect.y == 204 &&
              g08.profile().bc_pod.rect.w == 336 && g08.profile().bc_pod.rect.h == 320,
          "turn moves to top-center, trip on bottom, BC card centred inside right dial");

    /* Standard view is the small map, and the cards belong on it. The plan
     * used to return before the cards were copied, so the unit showed a bare
     * map: switching to Standard view lost the maneuver card and the arrival
     * strip entirely. Each card places itself with its own _map_rect, in the
     * slot's 1088x480 pixels -- a panel rect means nothing here. */
    FullViewEngine g08_map;
    check(g08_map.load_profile(source_root() + "vehicles/ID7.conf", &err) &&
              g08_map.set_mode("stock", &err),
          "the G08 profile drives the small map: " + err);
    const FullViewPlan g08_stock = g08_map.plan(1088, 480, 1632, 608);
    check(g08_stock.enabled && g08_stock.target == "map" && !g08_stock.slot_mode,
          "stock uses the native 0x100 map target");
    check(g08_stock.guidance_pod.enabled && g08_stock.trip_pod.enabled && g08_stock.speed_pod.enabled,
          "stock carries the three cards onto the small map");
    check(g08_stock.guidance_pod.map_rect.x == 336 && g08_stock.guidance_pod.map_rect.y == 8 &&
              g08_stock.guidance_pod.map_rect.w == 416 && g08_stock.guidance_pod.map_rect.h == 128 &&
              g08_stock.trip_pod.map_rect.x == 304 && g08_stock.trip_pod.map_rect.y == 412 &&
              g08_stock.trip_pod.map_rect.w == 480 && g08_stock.trip_pod.map_rect.h == 60,
          "the small map cards use their own rects (OEM turn box at top, trip on bottom)");

    /* Every card is measured against the map's OWN alpha, not against a
     * hand-rounded rectangle. This is the check the 380,40 placement failed:
     * at x = 380 the contour is already lower than the card, so it sat on the
     * black bezel and its dark glass read as a card that was never drawn.
     *
     * cluster_arc_field/cluster_arc in shape_mask.h is reproduced here in
     * full -- the ellipse above the centre line, the 1.6 superellipse below
     * it, the /slope distance correction, both ramps and the darkening band
     * -- and reads every number from the profile and from the plan's quad,
     * so re-basing the contour moves the measurement with it instead of
     * leaving a copy of the old geometry here. A point off the quad has no
     * map under it at all: the layer does not exist there. */
    auto smoothstep = [](double e0, double e1, double x) {
        double t = (x - e0) / (e1 - e0);
        t = t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
        return t * t * (3.0 - 2.0 * t);
    };
    auto map_alpha = [&](double px, double py) {
        const MapRect q = g08_safe.rect;          /* the band quad: 144,32 1632x608 */
        const ClusterShape &sh = g08.profile().shape;
        const double qx = px - q.x, qy = py - q.y;
        if (qx < 0.0 || qy < 0.0 || qx > q.w || qy > q.h)
            return 0.0;                           /* off the layer: no map under it */
        const double hsx = q.w / 2.0, H = q.h;
        const double cy = sh.top_rx, ryt = sh.top_ry, ryb = sh.bottom_rx;
        const double feather = (qy < cy && sh.feather_top > 0.5) ? sh.feather_top : sh.bottom_ry;
        const double ry = qy < cy ? ryt : ryb;
        const double nx = (qx - hsx) / hsx, ny = (qy - cy) / ry;
        double r = 0.0, slope = 0.0;
        if (qy < cy) {
            r = std::sqrt(nx * nx + ny * ny);
            if (r < 1e-6) return 1.0;
            slope = std::sqrt((nx / hsx) * (nx / hsx) + (ny / ry) * (ny / ry)) / r;
        } else {
            /* below the centre line the contour is |x/a|^1.6 + |y/b|^1.6 = 1 */
            const double ax = std::fabs(nx), ay = std::fabs(ny);
            const double s = std::pow(ax, 1.6) + std::pow(ay, 1.6);
            r = std::pow(s, 0.625);
            const double gx = std::pow(ax, 0.6) / hsx, gy = std::pow(ay, 0.6) / ry;
            slope = std::sqrt(gx * gx + gy * gy) / std::pow(s, 0.375);
        }
        const double d = (r - 1.0) / std::max(slope, 1e-4);
        double a = 1.0 - smoothstep(-feather, 0.0, d);
        const double ft = (double)sh.fade_top;
        a *= ft > 0.5 ? smoothstep(0.0, ft, qy) : smoothstep(0.044 * H, 0.194 * H, qy);
        const double fb = (double)sh.fade_bottom;
        const double botStart = fb > 0.5 ? H - fb : 0.667 * H;
        const double botEnd = fb > 0.5 ? H : 0.889 * H;
        /* shape_fade_black keeps the contour opaque through the band and takes
         * the light out of the picture instead (u_fade.w), so alpha no longer
         * follows the ramp there. */
        if (!sh.fade_black)
            a *= 1.0 - smoothstep(botStart, botEnd, qy);
        return a < 0.0 ? 0.0 : (a > 1.0 ? 1.0 : a);
    };
    /* cluster_bottom_darken(): how black the picture is at this row. */
    auto map_darken = [&](double py) {
        const double H = (double)g08_safe.rect.h;
        const double fb = (double)g08.profile().shape.fade_bottom;
        const double qy = py - g08_safe.rect.y;
        if (!g08.profile().shape.fade_black || fb < 0.5)
            return 0.0;
        return smoothstep(H - fb, H, qy);
    };
    auto darkest = [&](const MapRect &r) {
        double m = 1.0;
        for (uint32_t yy = r.y; yy <= r.y + r.h; yy += 4)
            for (uint32_t xx = r.x; xx <= r.x + r.w; xx += 4) {
                const double a = map_alpha(xx, yy);
                if (a < m) m = a;
            }
        return m;
    };
    /* The bottom strip is measured against the map's own bottom edge: walk
     * down a column and find the last row the map still lights. The 64 px
     * bottom ramp keeps the picture lit to panel y=626 at the strip's ends
     * (it was 610 with the 160 ramp), and the layer ends at the quad's last
     * row, 640, so the strip's own last 12 rows hang past it. Because the
     * strip is centred, both ends see the same contour -- unlike the old
     * right-hand card, whose outer corner sat on the ellipse as well. */
    auto map_floor = [&](uint32_t x) {
        uint32_t y = 720;
        while (y > 380 && map_alpha(x, y) <= 0.05) y--;
        return y;
    };
    auto mean_alpha = [&](const MapRect &r) -> double {
        double sum = 0.0; int n = 0;
        for (uint32_t yy = r.y; yy <= r.y + r.h; yy += 4)
            for (uint32_t xx = r.x; xx <= r.x + r.w; xx += 4) { sum += map_alpha(xx, yy); n++; }
        return n ? sum / n : 0.0;
    };
    {
        /* The BC page sits centred in the right dial (336x320 at 1296,204),
         * inside the lit map core where the readings are drawn. */
        const MapRect &bc = g08.profile().bc_pod.rect;
        const MapRect core{bc.x + bc.w / 4, bc.y + bc.h / 4, bc.w / 2, bc.h / 2};
        check(map_alpha(bc.x + bc.w / 2.0, bc.y + bc.h / 2.0) > 0.95 && mean_alpha(core) > 0.90,
              "the right-dial BC page's readings sit on the lit map inside the dial");
    }
    /* The speed card is the one card on fully lit map (99.8 % of its area).
     * Its lower-left corner still dips about 120 px into the arc's feather,
     * which is why it is measured as a mean rather than as a darkest point.
     * The trip strip is the opposite case on purpose: it sits on the bottom
     * ramp, where the map fades out to hand the last panel rows to KOMBI, so
     * its plate is what the driver reads and only its top row is still over
     * map. */
    check(mean_alpha(g08.profile().speed_pod.rect) > 0.95 &&
              mean_alpha(g08.profile().trip_pod.rect) < 0.40 &&
              map_alpha(960.0, g08.profile().trip_pod.rect.y) > 0.85,
          "the speed card is on fully lit map; the trip strip starts on nearly full map and runs down "
          "the bottom ramp (mean under 0.40: it is not a card on plain picture either)");
    {
        const MapRect &sp = g08.profile().speed_pod.rect;
        const MapRect &tp = g08.profile().trip_pod.rect;
        const int t_floor = (int)map_floor(tp.x + tp.w);
        const int t_bottom = (int)(tp.y + tp.h);
        const double t_mid = map_darken(tp.y + tp.h / 2.0);
        const double t_end = map_darken((double)t_bottom);
        /* The strip ends at y=652, twelve rows past the last panel row the
         * map reaches (alpha 0 at y=640, the quad's own last row). Nothing
         * dims it: fade_black is off, so the readings sit on the map's own
         * pixels wherever the map still is. 2.0.43 made the plate-less mode
         * take effect and the card came out as an opaque black panel, so it
         * carries the plate again. */
        check(t_bottom == 652 && t_floor >= 618 && t_floor <= 634 && t_floor < t_bottom,
              "the strip ends at y=652, past the last row the map lights (about y=626)");
        check(map_alpha(960.0, 584.0) > 0.85 && map_alpha(960.0, 632.0) < 0.05,
              "the strip's top row is on nearly full map; its middle is on the ramp and its last rows on the bezel");
        check(map_alpha(960.0, 700.0) == 0.0 && map_alpha(960.0, 719.0) == 0.0,
              "the rows below the quad carry no map at all: the layer ends at y=640");
        check(t_mid == 0.0 && t_end == 0.0,
              "no darkening band: the map keeps its own light under the strip");
        check(tp.x + tp.w / 2 == 960 && tp.h == 68,
              "the trip strip is horizontally centred on the map and only one line tall");
        check(std::fabs(map_alpha(tp.x, tp.y) - map_alpha(tp.x + tp.w, tp.y)) < 0.02,
              "both ends of the centred strip sit on equally bright map");
        /* The speed card sits over the stock speed digits: the factory
         * readout's centre is (490,376.5); the 300x128 card centres on
         * (490,374). */
        check(sp.x + sp.w / 2 == 490 && sp.y + sp.h / 2 == 374,
              "the speed card centres on the factory speed readout (490,376.5)");
        check(map_alpha(490.0, 374.0) > 0.999 && darkest(sp) > 0.70,
              "the speed card's centre is fully lit and even its worst corner keeps the map");
    }
    check(g08.profile().guidance_pod.rect.y >= 100 &&
              g08.profile().guidance_pod.rect.y + g08.profile().layout.presets[2].turn_dy >= 120,
          "the top-center turn card clears the DMS camera box (y=0..98) and layout_camera shifts it further");
    check(g08.profile().bc_pod.rect.x >
              g08.profile().trip_pod.rect.x + g08.profile().trip_pod.rect.w,
          "the right-dial BC card sits clear of the centred trip strip's right end");
    check(g08.profile().trip_pod.rect.w > g08.profile().speed_pod.rect.w &&
              g08.profile().trip_pod.rect.h < g08.profile().speed_pod.rect.h,
          "the one-line strip is wider and thinner than the speed card");
    {   const MapRect &g = g08.profile().guidance_pod.rect;
        const MapRect &sp = g08.profile().speed_pod.rect;
        const MapRect &t = g08.profile().trip_pod.rect;
        const MapRect &bc = g08.profile().bc_pod.rect;
        check(sp.x + sp.w / 2 == 490 && g.x + g.w / 2 == 960 && bc.x + bc.w / 2 == 1464,
              "speed centres on left dial (490), turn centres top-middle (960), BC centres on right dial (1464)");
        auto disjoint = [](const MapRect &a, const MapRect &b) {
            return a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y;
        };
        check(disjoint(sp, g) && disjoint(sp, t) && disjoint(sp, bc) &&
                  disjoint(g, t) && disjoint(g, bc) && disjoint(t, bc),
              "no two cards overlap on the panel");
        check(g.x >= 144 && g.x + g.w <= 1776 && bc.x + bc.w <= 1776 && t.x > 144 && t.x + t.w < 1776,
              "all four cards stay inside the map quad");
    }
    check(g08.profile().guidance_pod.kind == 0 && g08.profile().trip_pod.kind == 1 &&
              g08_safe.guidance_pod.kind == 0 && g08_safe.trip_pod.kind == 1,
          "the plan keeps the two cards' kinds apart");
    check(g08_safe.guidance_pod.liquid && g08_safe.guidance_pod.alpha == 238 &&
              g08_safe.guidance_pod.fps == 2 && g08_safe.trip_pod.liquid,
          "the plan carries both cards' glass settings to their own layers");
    const std::string win_path = source_root() + "build/host/fullview-speed-window.conf";
    FullViewEngine win;
    std::ofstream win_conf(win_path);
    win_conf << "car_code = WIN\ncompatibility = verified\nspeed_window = 10,10,64,64\n";
    win_conf.close();
    check(!win.load_profile(win_path, &err), "a speed window without a mask is refused: " + err);
    win_conf.open(win_path);
    win_conf << "car_code = WIN\ncompatibility = verified\nshape_mask = masks/G08-mask-1504x520.r8\n"
                "shape_mask_size = 1504x520\nspeed_window = 1500,500,100,100\n";
    win_conf.close();
    check(!win.load_profile(win_path, &err), "a speed window outside the mask is refused: " + err);
    win_conf.open(win_path);
    win_conf << "car_code = WIN\ncompatibility = verified\nshape_mask = masks/G08-mask-1504x520.r8\n"
                "shape_mask_size = 1504x520\nspeed_window = 10,10,32,32\n";
    win_conf.close();
    check(!win.load_profile(win_path, &err), "a speed window too small for the feather is refused: " + err);
    win_conf.open(win_path);
    win_conf << "car_code = WIN\ncompatibility = verified\nshape_mask = masks/G08-mask-1504x520.r8\n"
                "shape_mask_size = 1504x520\nspeed_window = 243,251,166,129\nspeed_window_feather = 99\n";
    win_conf.close();
    check(!win.load_profile(win_path, &err), "a speed-window feather past 64 is refused: " + err);
    win_conf.open(win_path);
    win_conf << "car_code = WIN\ncompatibility = verified\nshape_mask = masks/G08-mask-1504x520.r8\n"
                "shape_mask_size = 1504x520\nspeed_window = 243,251,166,129\n";
    win_conf.close();
    check(win.load_profile(win_path, &err), "a speed window inside the mask loads: " + err);
    check(win.set_mode("panel-safe", &err) && win.plan(1920, 720, 1088, 480).speed_window.w == 166,
          "the window travels with the panel-safe plan");
    check(g08.set_mode("panel-full", &err), "G08 panel-full parses");
    /* The G08's allowed area IS the panel's quad now, so panel-full and
     * panel-safe land on the same rect: panel-full can only grow past it on a
     * profile whose safe_rect is still wider than its map_rect. */
    check(g08.plan(1920, 720, 1088, 480).rect.w >= g08_safe.rect.w,
          "G08 panel-full covers at least the panel-safe quad");

    /* Profile names: a bare word resolves into fullview_dir, a path is taken
     * as given. */
    check(woc::resolve_profile_path("", "G20") == "G20.conf", "an empty dir resolves beside the cwd");
    check(woc::resolve_profile_path("/var/opt/waze-on-cluster/vehicles", "G20") ==
              "/var/opt/waze-on-cluster/vehicles/G20.conf",
          "a bare name resolves to <dir>/<name>.conf");
    check(woc::resolve_profile_path("/var/opt/waze-on-cluster/vehicles", "etc/custom.conf") == "etc/custom.conf",
          "a name with a separator is a path, taken as given");
    check(woc::resolve_profile_path("/v", "plain") == "/v/plain.conf",
          "a bare name with no such file still names <dir>/<name>.conf");
    FullViewEngine by_name;
    check(by_name.load_profile(woc::resolve_profile_path(source_root() + "vehicles", "G20"), &err),
          "a bare name loads through the resolver: " + err);
    check(by_name.profile().car_code == "G20", "the resolved profile is the G20 one");

    /* centre mode: the map target is filled edge to edge, and a centre slice
     * matching the map canvas's shape is cut from the frame. */
    FullViewEngine centre;
    check(centre.load_profile(source_root() + "vehicles/i20.conf", &err), "loads the i20 profile: " + err);
    check(centre.set_mode("center", &err), "center parses");
    check(centre.target_name() == "map", "centre keeps the map target");
    check(!centre.plan(874, 749, 1088, 480).keep_aspect, "centre fills, aspect not kept");
    rect_is(centre.plan(874, 749, 1088, 480).rect, 0, 0, 874, 749, "centre fills the whole canvas");
    woc::SourceCrop c;
    check(centre.auto_crop(1088, 480, &c), "centre derives a crop for a 1088x480 frame");
    check(c.seq_w == 1088 && c.seq_h == 480 && c.w == 560 && c.h == 480 && c.x == 264 && c.y == 0,
          "centre's crop is a 560x480 centre slice: " + std::to_string(c.x) + "," + std::to_string(c.y) + " " +
              std::to_string(c.w) + "x" + std::to_string(c.h));
    check(centre.plan(874, 749, 1088, 480).crop.applies(1088, 480), "centre's plan carries the crop");
    /* The small map is the stock slot filled on the panel target. The map
     * target's own scene is 1088x480 and stops at the slot's last row, so the
     * middle of the bottom edge could never run past it -- which is the one
     * thing this shape is for. */
    {
        FullViewEngine id7;
        check(id7.load_profile(source_root() + "vehicles/ID7.conf", &err), "ID7 loads: " + err);
        const FullViewProfile &pr = id7.profile();
        check(!pr.map_slot_rect.set() && pr.map_shape.fade_bottom == 20 && !pr.map_shape.arc(),
              "ID7 small map uses native 0x100 slot with 20px bottom fade");
        check(id7.set_mode("center", &err), "the small map takes the centre mode: " + err);
        const FullViewPlan slot = id7.plan(1088, 480, 1632, 608);
        check(!slot.slot_mode && slot.target == "map" && slot.rect.x == 0 && slot.rect.y == 0 &&
                  slot.rect.w == 1088 && slot.rect.h == 480 &&
                  slot.guidance_pod.enabled && slot.trip_pod.enabled,
              "the small map renders on the native map target and carries turn/trip cards");
    }
    {
        FullViewEngine g08_slot;
        check(g08_slot.load_profile(source_root() + "vehicles/ID7.conf", &err) &&
                  g08_slot.set_mode("stock", &err),
              "G08 takes stock mode as well: " + err);
        const FullViewPlan sp = g08_slot.plan(1088, 480, 1632, 608);
        check(!sp.slot_mode && sp.target == "map" && sp.map_shape.fade_bottom == 20,
              "G08 small map uses the same native 0x100 slot");
        /* The HUD carries both cards: the OEM turn + lane box at top-right of
         * the HUD visible projection (264x116, gap 104, nudged -16/+12) and
         * the arrival strip below it (280x44, cap 20, -16/+212), clear of the
         * factory speed readout at the bottom. */
        check(sp.guidance_pod.hud && sp.trip_pod.hud &&
                  sp.guidance_pod.hud_w == 264 && sp.guidance_pod.hud_h == 116 &&
                  sp.guidance_pod.hud_gap == 104 && sp.guidance_pod.hud_dx == -16 &&
                  sp.guidance_pod.hud_dy == 12 && sp.guidance_pod.hud_cap == 0 &&
                  sp.trip_pod.hud_anchor == 2 && sp.trip_pod.hud_w == 280 && sp.trip_pod.hud_h == 44 &&
                  sp.trip_pod.hud_gap == 104 && sp.trip_pod.hud_dx == -16 &&
                  sp.trip_pod.hud_dy == 212 && sp.trip_pod.hud_cap == 20 &&
                  sp.guidance_pod.enabled && sp.guidance_pod.map_rect.set() &&
                  g08_slot.profile().bc_pod.rect.x == 1296 &&
                  g08_slot.profile().bc_pod.rect.y == 204 &&
                  g08_slot.profile().bc_pod.rect.w == 336 && g08_slot.profile().bc_pod.rect.h == 320,
              "HUD draws the turn box and the arrival strip on the right, and BC fills the 336x320 right wing");
    }
    check(!centre.profile().map_shape.arc(), "a platform without the pairs keeps the plain rectangle");
    /* A slot with no tongue is a plain rectangle; a tongue that could not
     * dissolve under its own feather is widened so it is still seen. */
    {
        const std::string slot_path = source_root() + "build/host/fullview-slot.conf";
        std::ofstream f(slot_path);
        f << "car_code = SLOT\ncompatibility = verified\nmap_slot_rect = 416,120,1088,480\n"
             "map_slot_feather = 40\nmap_slot_tab = 40\n";
        f.close();
        FullViewEngine se;
        check(se.load_profile(slot_path, &err), "a slot profile loads: " + err);
        check(se.profile().map_slot_tab == 88, "a tongue narrower than its feather is widened to be visible");
        check(se.set_mode("stock", &err) && se.plan(1920, 720, 1632, 720).map_shape.tab_half == 44,
              "the widened tongue reaches the plan");
    }
    {
        const std::string bad_slot = source_root() + "build/host/fullview-bad-slot.conf";
        std::ofstream f(bad_slot);
        f << "car_code = BADSLOT\ncompatibility = verified\nmap_slot_rect = 416,120\n";
        f.close();
        FullViewEngine be;
        check(!be.load_profile(bad_slot, &err), "a map_slot_rect that is not X,Y,W,H is refused: " + err);
    }
    {
        const std::string half_path = source_root() + "build/host/fullview-half-arc.conf";
        std::ofstream half(half_path);
        half << "car_code = HALF\ncompatibility = verified\nmap_shape_top = 249x236\nmap_shape_bottom =\n";
        half.close();
        FullViewEngine half_arc;
        check(half_arc.load_profile(half_path, &err), "half an arc still loads: " + err);
        check(!half_arc.profile().map_shape.arc() && half_arc.profile().map_shape.ry_top == 0,
              "half an arc is dropped whole, not half drawn");
    }
    {
        const std::string bad_path = source_root() + "build/host/fullview-bad-arc.conf";
        std::ofstream bad(bad_path);
        bad << "car_code = BADARC\ncompatibility = verified\nmap_shape_top = 249\n";
        bad.close();
        FullViewEngine bad_arc;
        check(!bad_arc.load_profile(bad_path, &err), "a map_shape pair that is not RxRy is refused: " + err);
    }
    FullViewEngine centre_off;
    check(!centre_off.auto_crop(1088, 480, &c), "no auto crop without the centre mode");
    const std::string bad_canvas_path = source_root() + "build/host/fullview-bad-canvas.conf";
    std::ofstream(bad_canvas_path) << "car_code = BAD\nmap_canvas = wide\n";
    FullViewEngine bad_canvas_load;
    check(!bad_canvas_load.load_profile(bad_canvas_path, &err), "a map_canvas that is not WxH is refused");

    {
        const std::string bad_bc_path = source_root() + "build/host/fullview-bad-bc.conf";
        std::ofstream(bad_bc_path) << "car_code = BADBC\nbc_pod = 1\nbc_pod_rect = 1284,240,370,248\n";
        FullViewEngine bad_bc;
        check(!bad_bc.load_profile(bad_bc_path, &err), "bc_pod_rect width not divisible by 4 is refused: " + err);
    }

    if (failures) {
        std::cerr << "fullview_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "fullview_test: ok\n";
    return 0;
}
