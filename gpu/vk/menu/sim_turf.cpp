// The per-area simulated-turf controls page. The merged short-decorative-blade
// Grass distance row stays in detail.cpp; the renderer's private turf lists
// measure this page's resulting demand and resize independently (vk_draw.cpp
// sim_turf_private_binding).
#include "menu_module.h"

#include "menu/sim_turf.h"

#ifndef MENU_LAYOUT_ONLY
#include "vk_internal.h"
#include "vk_paths.h"
#include "menu/sim_turf_settings.h"
#endif

#include <array>
#include <string>

namespace mkwvk {
namespace {
constexpr char sim_turf_about[] = "Simulated turf is the broad field grass animated by the game's fluid "
                                  "simulation: the dense carpet that bends and "
                                  "ripples around Link. Grass distance controls separate short decorative "
                                  "blades.";

std::string sim_turf_decimal_text(int value, int scale, int decimals, bool multiplier = false) {
#ifndef MENU_LAYOUT_ONLY
    return sim_turf_settings::decimal(value, scale, decimals, multiplier);
#else
    char text[24];
    snprintf(text, sizeof text, "%.*f%s", decimals, double(value) / scale, multiplier ? "x" : "");
    return text;
#endif
}

std::string sim_turf_percent_text(int value) { return std::to_string(value) + "%"; }

const char* sim_turf_preset_hint(int value, int variant) {
    if (variant > 0) return nullptr;
    switch (value) {
    case 0: return "Custom: the current area's own saved values. Changing any slider selects this automatically.";
    case 1: return "Off: disables simulated turf by setting its fade start to 0.";
    case 2: return "Low: installed distances and blade count, 25% density, and standard falloff.";
    case 3: return "Game's: restores every area's installed simulated-turf profile.";
    case 4: return "High: 4x fade start, 1.5x endpoint, 200% density, and 24 minimum blades.";
    case 5: return "Highest: 10x fade start, 2x endpoint, 100% density, and 36 blades. High performance cost.";
    case 6: return "Extreme: Provides maximum reach at the cost of density and may be unstable.";
    default: return nullptr;
    }
}
} // namespace

#ifndef MENU_LAYOUT_ONLY
void sim_turf_settings_init() { sim_turf_settings::load_config(); }
void sim_turf_settings_tick(int64_t now) {
    if (sim_turf_settings::tick(now)) menu_redraw();
}
void sim_turf_settings_flush() { sim_turf_settings::flush_config(); }
#else
void sim_turf_settings_init() {}
void sim_turf_settings_tick(int64_t) {}
void sim_turf_settings_flush() {}
#endif

MENU_MODULE(sim_turf) {
    menu::tab("graphics")
        .row({.key = "@Simulated turf",
              .label = "Simulated turf",
              .help = sim_turf_about,
              .kind = menu::Kind::Page,
              .opens = "sim_turf_settings"},
             menu::after("grass_distance"));

#ifndef MENU_LAYOUT_ONLY
    using namespace sim_turf_settings;
#else
    static int global = 0;
    static std::array<int, 4> multipliers{10, 10, 10, 10};
    static std::array<int, 4> values{};
    static int endpoint = 650;
    static int selected_preset = 3;
    constexpr int max_factor = 100;
#endif
    auto page = menu::page("sim_turf_settings");
    page.row({.key = "sim_turf_preset",
              .label = "Preset",
              .help = "Apply one simulated-turf preset globally. Each area is "
                      "scaled from its own installed profile; changing a value "
                      "switches the current area to Custom.",
              .value = &selected_preset,
              .lo = 0,
              .hi = 6,
              .choices = {"Custom", "Off", "Low", "Game's", "High", "Highest", "Extreme"},
              .preset_exempt = true,
              .hint = sim_turf_preset_hint,
              .on_change = MENU_HOOK([](int) { preset_changed(); })},
             menu::order(10));

    // Kept as hidden compatibility rows so existing INI files and control bridges
    // retain their saved keys.
    page.row({.key = "sim_turf_global_multipliers",
              .label = "Use global multipliers",
              .help = "Apply multipliers to each area's installed simulated-turf "
                      "profile. 1.0x uses the profile value.",
              .kind = menu::Kind::Toggle,
              .value = &global,
              .lo = 0,
              .hi = 1,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return false; }),
              .hint = [](int, int variant) -> const char* { return variant <= 0 ? sim_turf_about : nullptr; },
              .on_change = MENU_HOOK([](int) { mode_changed(); })},
             menu::order(1000));

    page.row({.key = "sim_turf_fade_start_multiplier",
              .label = "Fade start multiplier",
              .help = "Scales each area's fade start within the game's fade range.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[0],
              .lo = 0,
              .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return false; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })},
             menu::order(1010))
        .row({.key = "sim_turf_density_multiplier",
              .label = "Turf density multiplier",
              .help = "Scales simulated-turf density relative to each area. 0.0x "
                      "reduces density to near zero.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[1],
              .lo = 0,
              .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return false; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })},
             menu::order(1020))
        .row({.key = "sim_turf_minimum_blades_multiplier",
              .label = "Minimum blades multiplier",
              .help = "Scales each area's minimum simulated-turf blade count. "
                      "The result is rounded to a whole blade.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[2],
              .lo = 0,
              .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return false; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })},
             menu::order(1030))
        .row({.key = "sim_turf_far_power_multiplier",
              .label = "Far power multiplier",
              .help = "Scales each area's simulated-turf density falloff exponent.",
              .kind = menu::Kind::Slider,
              .value = &multipliers[3],
              .lo = 0,
              .hi = max_factor,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return false; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 10, 1, true); },
              .on_change = MENU_HOOK([](int) { multiplier_changed(); })},
             menu::order(1040));

    page.row({.key = "sim_turf_fade_start",
              .label = "Fade start",
              .help = "Distance at which simulated turf begins fading.",
              .kind = menu::Kind::Slider,
              .value = &values[0],
              .lo = 0,
              .hi = 2000,
              .preset_exempt = true,
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 10, 1); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(0); })},
             menu::order(20))
        .row({.key = "sim_turf_fade_endpoint",
              .label = "Fade endpoint",
              .help = "Distance at which simulated turf is fully faded. It "
                      "always remains at least 1.0 beyond Fade start.",
              .kind = menu::Kind::Slider,
              .value = &endpoint,
              .lo = 10,
              .hi = 2000,
              .preset_exempt = true,
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 10, 1); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { endpoint_changed(); })},
             menu::order(30))
        .row({.key = "sim_turf_density",
              .label = "Turf density",
              .help = "Density relative to each area's installed profile. 100% is the game's value; higher percentages place more turf.",
              .kind = menu::Kind::Slider,
              .value = &values[1],
              .lo = 1,
              .hi = 200,
              .preset_exempt = true,
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = sim_turf_percent_text,
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(1); })},
             menu::order(40))
        .row({.key = "sim_turf_minimum_blades",
              .label = "Minimum blades",
              .help = "Lower blade count as simulated turf thins with distance.",
              .kind = menu::Kind::Slider,
              .value = &values[2],
              .lo = 12,
              .hi = 36,
              .step = 12,
              .preset_exempt = true,
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 1, 0); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(2); })},
             menu::order(50))
        .row({.key = "sim_turf_far_power",
              .label = "Far power",
              .help = "Shapes the simulated-turf density falloff with distance.",
              .kind = menu::Kind::Slider,
              .value = &values[3],
              .lo = 0,
              .hi = 400,
              .step = 5,
              .preset_exempt = true,
              .shown = MENU_HOOK([] { return false; }),
              .locked = MENU_HOOK([]() -> const char* { return ready ? nullptr : "Load an area."; }),
              .text = [](int v) { return sim_turf_decimal_text(v, 100, 2); },
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_change = MENU_HOOK([](int) { area_changed(3); })},
             menu::order(1050));

    page.row({.key = "@Reset current simulated-turf area",
              .label = "Reset current area",
              .help = "Clear this area's saved edits and restore its installed "
                      "simulated-turf preset.",
              .kind = menu::Kind::Action,
              .locked = MENU_HOOK([]() -> const char* {
                  return can_reset_area() ? nullptr
                         : !ready         ? "Load an area."
                         : selected_preset != custom_preset ? "Switch to Custom to reset this area's edits."
                                                            : "This area has no Custom edits.";
              }),
              .text = MENU_HOOK([](int) {
                  return std::string(can_reset_area() ? "Reset"
                                     : !ready         ? "Load an area"
                                     : selected_preset != custom_preset ? "Global preset"
                                                                        : "No edits");
              }),
              .hint = MENU_HOOK([](int, int variant) -> const char* { return variant <= 0 ? area_note : nullptr; }),
              .on_activate = MENU_HOOK(reset_area),
              .verb = "Reset"},
             menu::order(60));
}

} // namespace mkwvk
