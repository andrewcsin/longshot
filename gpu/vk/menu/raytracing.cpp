// The Insert menu's ray-traced lighting rows (#1633): the Graphics tab's Ray traced lighting section, after Detail. The
// rows come from miojo-recomp's experimental ray tracing (gpu/vk/vk_rt.cpp): Ray tracing itself (the scene built as
// acceleration structures, once, at the start), and the five that trace against it: Ambient occlusion (the game's own
// occlusion pass, traced against the scene's geometry), Sun shadows (the sun's shadows traced into the game's own shadow
// mask), Light shadows (the lamps nearby, which the game lights without any), Traced ambient (the game's ambient light by
// how much sky each place sees) and Bounce light (one bounce off the surfaces in view).
// The rows that need the traced scene are shown with Ray tracing on, and the ones that need a temporal upscaler with it
// running: without a DLSS or DLAA upscaler there is no pass for them to happen in. The parts that ask the renderer are
// fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK).
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "vk_rt.h"          // (rt_on: the device has ray queries and the row is on)
#include "vk_temporal.h"    // (temporal_wanted: a temporal upscaler runs, and it is the pass the traced rows happen in)
#endif

#include <string>

namespace mkwvk {

namespace {
/// (the rows that trace happen in the upscaler's pass: a temporal upscaler (DLSS or DLAA) must run)
bool rt_upscaler_row() {
#ifdef MENU_LAYOUT_ONLY
    return true;   // (a layout-only build: the rows are described, not asked of the renderer)
#else
    return temporal_wanted();
#endif
}
/// (and the ones that trace the scene need Ray tracing on: its structures are built once, at the start)
bool rt_traced_row() {
#ifdef MENU_LAYOUT_ONLY
    return true;
#else
    return rt_on() && temporal_wanted();
#endif
}
} // namespace

MENU_MODULE(raytracing) {
    menu::tab("graphics")
        .heading("ray_traced_lighting", "Ray traced lighting", menu::after("detail"))
        // (the switch itself is always shown: the rows under it are the ones that need a device that traces)
        .row({.key = "ray_tracing",
              .label = "Ray tracing",
              .help = "Experimental. Builds the scene for ray tracing on RTX-class cards: Ambient occlusion is then traced. "
                      "Applies after a restart.",
              .value = &opts.rt, .lo = 0, .hi = 1,
              .restart = true, .preset_exempt = true,
              .text = [](int v) { return std::string(v ? "On" : "Off"); }})
        .row({.key = "ambient_occlusion",
              .label = "Ambient occlusion",
              .help = "Soft contact shadows in corners and under objects. From the scene's depth, or with Ray tracing on the "
                      "game's own occlusion traced against its geometry. Needs the DLSS or DLAA upscaler.",
              .value = &opts.ao, .lo = 0, .hi = 100, .step = 10,
              .preset_exempt = true,
              .shown = rt_upscaler_row,
              .text = menu_text::percent})
        .row({.key = "sun_shadows",
              .label = "Sun shadows",
              .help = "Experimental. The sun's shadows traced as well, sharp where things touch, added to the game's own. 0: "
                      "the game's alone. Needs Ray tracing on and the DLSS or DLAA upscaler.",
              .value = &opts.sun, .lo = 0, .hi = 100, .step = 10,
              .preset_exempt = true,
              .shown = rt_traced_row,
              .text = menu_text::percent})
        .row({.key = "light_shadows",
              .label = "Light shadows",
              .help = "Experimental. Shadows for the lamps nearby (lanterns, torches, a fairy), which the game lights without "
                      "any. Their darkness is an estimate. Needs Ray tracing on and the DLSS or DLAA upscaler.",
              .value = &opts.lights, .lo = 0, .hi = 100, .step = 10,
              .preset_exempt = true,
              .shown = rt_traced_row,
              .text = menu_text::percent})
        .row({.key = "traced_ambient",
              .label = "Traced ambient",
              .help = "Experimental. The game's ambient light follows how much sky each place sees: darker under eaves, in "
                      "alleys and indoors. Caves get much darker. Needs Ray tracing on and the DLSS or DLAA upscaler.",
              .value = &opts.ambient, .lo = 0, .hi = 100, .step = 10,
              .preset_exempt = true,
              .shown = rt_traced_row,
              .text = menu_text::percent})
        .row({.key = "bounce_light",
              .label = "Bounce light",
              .help = "Light bounced once off the surfaces in view: a lit wall tints the ground beside it. Needs Ray tracing on "
                      "and the DLSS or DLAA upscaler.",
              .value = &opts.gi, .lo = 0, .hi = 100, .step = 10,
              .preset_exempt = true,
              .shown = rt_traced_row,
              .text = menu_text::percent});
}

} // namespace mkwvk
