// The actor-centered simulated turf settings page.
#include "menu_module.h"
#include "menu/sim_turf.h"
#include "sim_turf_population.h"

#ifndef MENU_LAYOUT_ONLY
#include "vk_internal.h"
#endif

namespace mkwvk {
namespace {
int turf_density = sim_turf_population::default_density;
int turf_reach = sim_turf_population::default_reach;
int turf_fade_start = sim_turf_population::default_settings.fade_start;
int turf_preset = sim_turf_population::matching_preset(sim_turf_population::default_settings);

void apply_turf_preset(int preset) {
    const auto chosen = sim_turf_population::preset_settings(preset, {turf_density, turf_reach, turf_fade_start});
    turf_density = chosen.density;
    turf_reach = chosen.reach;
    turf_fade_start = chosen.fade_start;
    sim_turf_sync_options();
}
}

void sim_turf_sync_options() {
    using namespace sim_turf_population;
    settings_key.store(pack_settings({turf_density, turf_reach, turf_fade_start}), std::memory_order_relaxed);
}

MENU_MODULE(sim_turf) {
    menu::tab("graphics")
        .row({.key = "@Simulated turf", .label = "Simulated turf",
              .help = "Density, reach and fade of the flowing turf around Link.",
              .kind = menu::Kind::Page, .opens = "sim_turf_settings",
              .shown = MENU_HOOK(sim_turf_pools_on)}, menu::after("grass_distance"));

    auto page = menu::page("sim_turf_settings");
    page.row({.key = "sim_turf_actor_preset", .label = "Turf preset",
              .help = "Sets Density and Reach. Editing them by hand shows Custom if they differ from the presets.",
              .kind = menu::Kind::Choice,
              .value = &turf_preset, .lo = 0, .hi = sim_turf_population::preset_count - 1, .preset_exempt = true,
              .text = [](int v) -> std::string {
                  return v == sim_turf_population::custom_preset ? "Custom" : sim_turf_population::presets[v].name;
              },
              .step_fn = sim_turf_population::step_preset,
              .on_change = apply_turf_preset,
              .unsaved = true,
              .sync = [] { return sim_turf_population::matching_preset({turf_density, turf_reach}); }}, menu::order(0));
    page.row({.key = "sim_turf_actor_blades", .label = "Density",
              .help = "Maximum blades for a full-size patch. Set to 0 to disable simulated turf.",
              .kind = menu::Kind::Slider,
              .value = &turf_density, .lo = 0, .hi = sim_turf_population::max_blades_per_patch,
              .preset_exempt = true,
              .on_change = MENU_HOOK([](int) { sim_turf_sync_options(); })}, menu::order(1));
    page.row({.key = "sim_turf_actor_reach", .label = "Reach",
              .help = "Maximum distance from Link for simulated turf.",
              .kind = menu::Kind::Slider,
              .value = &turf_reach, .lo = 1, .hi = sim_turf_population::max_reach, .preset_exempt = true,
              .on_change = MENU_HOOK([](int) { sim_turf_sync_options(); })}, menu::order(2));
    page.row({.key = "sim_turf_actor_fade_start", .label = "Fade start",
              .help = "Percentage of Reach where grass starts thinning. It fades out completely at Reach.",
              .kind = menu::Kind::Slider,
              .value = &turf_fade_start, .lo = 0, .hi = sim_turf_population::max_fade_start, .preset_exempt = true,
              .text = [](int v) { return std::to_string(v) + "%"; },
              .on_change = MENU_HOOK([](int) { sim_turf_sync_options(); })}, menu::order(3));
}
} // namespace mkwvk
