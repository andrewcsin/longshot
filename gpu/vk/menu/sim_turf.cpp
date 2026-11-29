// The actor-centered simulated turf settings page.
#include "menu_module.h"
#include "menu/sim_turf.h"
#include "sim_turf_population.h"

#ifndef MENU_LAYOUT_ONLY
#include "vk_internal.h"
#endif

namespace mkwvk {
namespace {
using namespace sim_turf_population;

int turf_density = sim_turf_population::default_density;
int turf_reach = sim_turf_population::default_reach;
int turf_fade_start = sim_turf_population::default_settings.fade_start;
int turf_preset = games_preset;
bool turf_actor_at_start = false;

void sim_turf_sync_options() {
    settings_key.store(pack_settings({turf_density, turf_reach, turf_fade_start}), std::memory_order_relaxed);
}

void edit_turf_settings(int) {
    turf_preset = matching_preset({turf_density, turf_reach, turf_fade_start});
    sim_turf_sync_options();
}

void apply_turf_preset(int preset) {
    const auto chosen = preset_settings(preset, {turf_density, turf_reach, turf_fade_start});
    turf_density = chosen.density;
    turf_reach = chosen.reach;
    turf_fade_start = chosen.fade_start;
    sim_turf_sync_options();
}

const char* turf_sliders_locked() {
    return turf_preset == games_preset ? "Choose another Turf preset to adjust these values." : nullptr;
}
}

void sim_turf_init_options() {
    // Capture the saved renderer choice before any shaders are translated.
    turf_actor_at_start = actor_turf_for_preset(turf_preset);
    sim_turf_sync_options();
}

bool sim_turf_actor_at_start() { return turf_actor_at_start; }

MENU_MODULE(sim_turf) {
    menu::tab("graphics")
        .row({.key = "@Simulated turf", .label = "Simulated turf",
              .help = "Density, reach and fade of the flowing turf around Link.",
              .kind = menu::Kind::Page, .opens = "sim_turf_settings",
              .shown = MENU_HOOK(sim_turf_pools_available)}, menu::after("grass_distance"));

    auto page = menu::page("sim_turf_settings");
    page.row({.key = "sim_turf_actor_preset", .label = "Turf preset",
              .help = "Game's uses the original turf. Switching between Game's and the other presets takes a restart.",
              .kind = menu::Kind::Choice,
              .value = &turf_preset, .lo = custom_preset, .hi = preset_count - 1, .restart = true, .preset_exempt = true,
              .shown = MENU_HOOK(sim_turf_pools_available),
              .text = [](int v) -> std::string {
                  return v == custom_preset ? "Custom" : presets[v].name;
              },
              .on_change = apply_turf_preset,
              .restart_value = actor_turf_for_preset}, menu::order(0));
    page.row({.key = "sim_turf_actor_blades", .label = "Density",
              .help = "Maximum blades for a full-size patch. Set to 0 to disable simulated turf.",
              .kind = menu::Kind::Slider,
              .value = &turf_density, .lo = 0, .hi = sim_turf_population::max_blades_per_patch,
              .preset_exempt = true,
              .shown = MENU_HOOK(sim_turf_pools_available), .locked = turf_sliders_locked,
              .on_change = edit_turf_settings}, menu::order(1));
    page.row({.key = "sim_turf_actor_reach", .label = "Reach",
              .help = "Maximum distance from Link for simulated turf.",
              .kind = menu::Kind::Slider,
              .value = &turf_reach, .lo = 1, .hi = sim_turf_population::max_reach, .preset_exempt = true,
              .shown = MENU_HOOK(sim_turf_pools_available), .locked = turf_sliders_locked,
              .on_change = edit_turf_settings}, menu::order(2));
    page.row({.key = "sim_turf_actor_fade_start", .label = "Fade start",
              .help = "Percentage of Reach where grass starts thinning. It fades out completely at Reach.",
              .kind = menu::Kind::Slider,
              .value = &turf_fade_start, .lo = 0, .hi = sim_turf_population::max_fade_start, .preset_exempt = true,
              .shown = MENU_HOOK(sim_turf_pools_available), .locked = turf_sliders_locked,
              .text = [](int v) { return std::to_string(v) + "%"; },
              .on_change = edit_turf_settings}, menu::order(3));
}
} // namespace mkwvk
