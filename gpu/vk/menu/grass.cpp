// The per-area simulated-turf controls page. The merged short-decorative-blade Grass distance row stays in detail.cpp;
// the renderer's private turf lists measure this page's resulting demand and resize independently
// (vk_draw.cpp grass_private_binding).
#include "menu_module.h"

#include "menu/grass.h"

#ifndef MENU_LAYOUT_ONLY
#include "vk_internal.h"
#include "vk_paths.h"
#include "menu/grass_settings.h"
#endif

#include <array>
#include <string>

namespace mkwvk {
namespace {
std::string grass_decimal_text(int value, int scale, int decimals, bool multiplier = false) {
#ifndef MENU_LAYOUT_ONLY
    return grass_settings::decimal(value, scale, decimals, multiplier);
#else
    char text[24];
    snprintf(text, sizeof text, "%.*f%s", decimals, double(value) / scale, multiplier ? "x" : "");
    return text;
#endif
}
} // namespace

#ifndef MENU_LAYOUT_ONLY
void grass_settings_init() { grass_settings::load_config(); }
void grass_settings_tick(int64_t now) {
    if (grass_settings::tick(now)) menu_redraw();
}
void grass_settings_flush() { grass_settings::flush_config(); }
#else
void grass_settings_init() {}
void grass_settings_tick(int64_t) {}
void grass_settings_flush() {}
#endif

MENU_MODULE(grass) {
    menu::tab("graphics")
        .link("@Grass settings", "Grass settings", "grass_settings", menu::after("grass_distance"));

#ifndef MENU_LAYOUT_ONLY
    using namespace grass_settings;
#else
    static int global = 0;
    static std::array<int, 4> multipliers{10, 10, 10, 10};
    static std::array<int, 4> values{};
    constexpr int max_factor = 100;
#endif
    auto page = menu::page("grass_settings");
    page.row({.key = "grass_global_multipliers",
              .label = "Use global multipliers",
              .help = "Apply multipliers to each area's installed grass profile. 1.0x uses the profile value.",
              .kind = menu::Kind::Toggle,
              .value = &global,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .on_change = MENU_HOOK([](int) { mode_changed(); })}, menu::order(10));

    page.row({.key = "grass_fade_start_multiplier",
              .label = "Fade start multiplier",
              .help = "Scales each area's fade start within the game's fade range.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[0],
              .lo = 0, .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global != 0; }),
              .text = [](int v) { return grass_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })}, menu::order(20))
        .row({.key = "grass_turf_density_multiplier",
              .label = "Turf density multiplier",
              .help = "Scales density relative to each area. 0.0x reduces density to near zero.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[1],
              .lo = 0, .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global != 0; }),
              .text = [](int v) { return grass_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })}, menu::order(30))
        .row({.key = "grass_minimum_blades_multiplier",
              .label = "Minimum blades multiplier",
              .help = "Scales each area's minimum blade count. The result is rounded to a whole blade.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[2],
              .lo = 0, .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global != 0; }),
              .text = [](int v) { return grass_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })}, menu::order(40))
        .row({.key = "grass_far_power_multiplier",
              .label = "Far power multiplier",
              .help = "Scales each area's grass density falloff exponent.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[3],
              .lo = 0, .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global != 0; }),
              .text = [](int v) { return grass_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })}, menu::order(50));

    page.row({.key = "grass_fade_start",
              .label = "Fade start",
              .help = "Distance at which grass begins fading.",
              .kind = menu::Kind::Slider,
              .value = &values[0],
              .lo = 0, .hi = 649,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global == 0; }),
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return grass_decimal_text(v, 10, 1); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(0); })}, menu::order(20))
        .row({.key = "grass_turf_density",
              .label = "Turf density",
              .help = "Controls how densely grass is placed.",
              .kind = menu::Kind::Slider,
              .value = &values[1],
              .lo = 1, .hi = 500,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global == 0; }),
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return grass_decimal_text(v, 1, 0); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(1); })}, menu::order(30))
        .row({.key = "grass_minimum_blades",
              .label = "Minimum blades",
              .help = "Lower blade count as grass thins with distance.",
              .kind = menu::Kind::Slider,
              .value = &values[2],
              .lo = 0, .hi = 128,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global == 0; }),
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return grass_decimal_text(v, 1, 0); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(2); })}, menu::order(40))
        .row({.key = "grass_far_power",
              .label = "Far power",
              .help = "Shapes the grass density falloff with distance.",
              .kind = menu::Kind::Slider,
              .value = &values[3],
              .lo = 0, .hi = 400, .step = 5,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return global == 0; }),
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return grass_decimal_text(v, 100, 2); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(3); })}, menu::order(50));

    page.row({.key = "@Reset current grass area",
              .label = "Reset current area",
              .help = "Clear this area's saved edits and restore its installed grass preset.",
              .kind = menu::Kind::Action,
              .locked = MENU_HOOK([]() -> const char* { return can_reset_area() ? nullptr : ready ? "This area already uses its installed preset." : "Load an area."; }),
              .text = MENU_HOOK([](int) { return std::string(can_reset_area() ? "Reset" : ready ? "Using preset" : "Load an area"); }),
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_activate = MENU_HOOK(reset_area),
              .verb = "Reset"}, menu::order(70));
}

} // namespace mkwvk
