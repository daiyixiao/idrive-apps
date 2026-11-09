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
    check(safe.set_scale_pct(150, &err), "panel-safe 150 % parses");
    rect_is(safe.plan(1920, 720, 1088, 480).rect, 416, 120, 1088, 480,
            "panel-safe cannot grow past the default safe area");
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
    check(verified.set_scale_pct(150, &err), "verified profile scale parses");
    check(verified.set_offset(20, 10, &err), "verified profile offset parses");
    rect_is(verified.plan(1920, 720, 1088, 480).rect, 164, 0, 1632, 720,
            "verified panel-safe scales within the full safe rect");
    check(verified.set_keep_aspect(false), "aspect stretching is accepted");
    rect_is(verified.plan(1920, 720, 1088, 480).rect, 164, 0, 1632, 720,
            "stretched panel-safe keeps the requested shape");

    FullViewEngine unverified;
    check(unverified.load_profile(source_root() + "vehicles/G20.conf", &err), "loads the G20 profile: " + err);
    check(unverified.set_mode("auto", &err), "auto parses for G20");
    check(unverified.resolved_mode() == FullViewMode::Stock && unverified.target_name() == "map",
          "auto keeps an unverified profile on the stock target");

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

    if (failures) {
        std::cerr << "fullview_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "fullview_test: ok\n";
    return 0;
}
