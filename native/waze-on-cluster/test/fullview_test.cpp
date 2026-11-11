// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
#include "fullview.h"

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
    rect_is(testing_car.plan(1920, 720, 1088, 480).rect, 217, 87, 1504, 520,
            "G20 auto uses the shared G08 panel quad");

    /* The road band ships on all six iDrive 7 profiles with the same numbers:
     * they share the panel geometry, and the strip comes from the phone's own
     * 1088x480 frame, not from the car. */
    for (const char *car : {"G05", "G08", "G20", "G28", "G30", "G38"}) {
        FullViewEngine banded;
        check(banded.load_profile(source_root() + "vehicles/" + car + ".conf", &err),
              std::string(car) + " loads with the road band: " + err);
        check(banded.set_mode("auto", &err), std::string(car) + " auto parses: " + err);
        const RoadBand &band = banded.plan(1920, 720, 1088, 480).band;
        check(band.enabled && band.src_y == 400 && band.src_h == 80 && band.x == 400 && band.y == 615 &&
                  band.w == 1120 && band.h == 82 && band.fps == 5,
              std::string(car) + " ships the road band: rows 400..479 onto 400,615 1120x82 at 5 fps");
    }

    FullViewEngine unverified_car;
    check(unverified_car.load_profile(source_root() + "vehicles/i20.conf", &err), "loads the i20 profile: " + err);
    check(unverified_car.set_mode("auto", &err), "auto parses for i20");
    check(unverified_car.resolved_mode() == FullViewMode::Stock && unverified_car.target_name() == "map",
          "auto keeps an unverified profile on the stock target");
    check(!unverified_car.plan(1920, 720, 1088, 480).band.enabled,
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
     * frame it is given must leave the band off: cutting there reads past
     * the atlas, and the layer would be refused on every frame. */
    const std::string past_band_path = source_root() + "build/host/fullview-past-band.conf";
    std::ofstream past_band(past_band_path);
    past_band << "car_code = PAST\ncompatibility = testing\nband = 1\nband_src_y = 400\nband_src_h = 100\n"
                 "band_rect = 400,615,1120,82\n";
    past_band.close();
    FullViewEngine past_band_load;
    check(past_band_load.load_profile(past_band_path, &err), "a band past a 480-row frame still loads: " + err);
    check(past_band_load.set_mode("panel-safe", &err), "panel-safe parses for the band rows: " + err);
    check(!past_band_load.plan(1920, 720, 1088, 480).band.enabled,
          "rows 400..499 of a 480-row frame leave the band off, not cut out of bounds");
    check(past_band_load.plan(1920, 720, 1088, 600).band.enabled,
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
    check(g08.load_profile(source_root() + "vehicles/G08.conf", &err), "loads the G08 profile: " + err);
    check(g08.profile().shape.set() && g08.profile().shape.top_rx == 220 &&
              g08.profile().shape.top_ry == 220 && g08.profile().shape.bottom_rx == 220 &&
              g08.profile().shape.bottom_ry == 220 && g08.profile().shape.arch == 40,
          "G08 carries the fallback dome: rx = ry = half height - arch");
    check(g08.set_mode("panel-safe", &err), "G08 panel-safe parses");
    const FullViewPlan g08_safe = g08.plan(1920, 720, 1088, 480);
    rect_is(g08_safe.rect, 217, 87, 1504, 520, "G08 panel-safe starts at its own map area");
    check(g08.profile().fit == 1, "G08 asks for a centre crop, not a stretched frame");
    check(g08_safe.fit == 1, "the G08 plan carries fit=cover to the map layer");
    check(g08.set_scale_pct(120, &err), "G08 panel-safe 120 % parses");
    rect_is(g08.plan(1920, 720, 1088, 480).rect, 217, 87, 1504, 520,
            "G08 keeps its measured size whatever the scale");
    check(g08.set_scale_pct(100, &err) && g08.set_offset(20, 10, &err), "G08 scale and position reset");
    rect_is(g08.plan(1920, 720, 1088, 480).rect, 237, 97, 1504, 520,
            "G08 position moves the map inside the safe ring");
    /* The bitmap silhouette: relative to the profile's own directory, and its
     * pixel size has to travel with it -- map_feed.cpp stretches the mask over
     * the quad, so a size that does not match the rect feathered the edge onto
     * the wrong pixels on 2026-11-10. */
    check(g08.profile().shape_mask == source_root() + "vehicles/masks/G08-mask-1504x520.r8",
          "G08 resolves shape_mask beside the profile: " + g08.profile().shape_mask);
    check(g08.profile().shape_mask_w == 1504 && g08.profile().shape_mask_h == 520,
          "G08 carries the mask's own 1504x520 size");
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
    FullViewEngine centre_off;
    check(!centre_off.auto_crop(1088, 480, &c), "no auto crop without the centre mode");
    const std::string bad_canvas_path = source_root() + "build/host/fullview-bad-canvas.conf";
    std::ofstream(bad_canvas_path) << "car_code = BAD\nmap_canvas = wide\n";
    FullViewEngine bad_canvas_load;
    check(!bad_canvas_load.load_profile(bad_canvas_path, &err), "a map_canvas that is not WxH is refused");

    if (failures) {
        std::cerr << "fullview_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "fullview_test: ok\n";
    return 0;
}
