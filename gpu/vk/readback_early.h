// Whether a read of GPU results written in place waits for its writer's part (RX_VK_READBACK_EARLY, vk_memory.cpp
// readback_early_on), and whether a capture's late pages wait for the reads that need them (RX_VK_LATE_DEFER, late_defer_on):
// the rules alone, no Vulkan (tests/test_late_defer.py).
//
// RX_VK_READBACK_EARLY: a value given wins (on unless an off value: 0, off, false, no); unset, on on the Steam Deck's APU
// (steam_deck below: where it was measured, Kokiri Forest at 1280x720 on the LCD, interleaved: 15.77 -> 19.06 fps with
// the late pages left to their reads and the read let go only once its writer's submission is recorded to its end,
// vk_replay.cpp early_recorded_wait) and off elsewhere. Never with the parallel replay (RX_VK_PARALLEL 2 or more: its segments'
// parts are not on the recordings' timeline), and not by default with the render thread (RX_VK_ASYNC, Threaded rendering: not
// measured with it; the Deck's Auto leaves it off).
//
// RX_VK_LATE_DEFER: only where the buffer pools have no mirror and without the parallel replay; there a value given wins, and
// unset it follows RX_VK_READBACK_EARLY: with the early reads the late pages' wait was the replay's, ~19 ms a frame, and left to
// the reads it is ~1 ms; with RX_VK_READBACK_LATE=newest alone it held the game back from reads that cost more (17.6-17.9 fps
// with the wait, 15.4-16.1 without), and with neither there are almost no late pages.
#pragma once

#include "compat/longshot_env.h"
#include <cstdlib>
#include <cstring>

namespace readback_early {

struct Facts {
    const char* env = nullptr;        // (RX_VK_READBACK_EARLY)
    const char* parallel = nullptr;   // (RX_VK_PARALLEL)
    bool deck = false;                // (the Steam Deck's APU: steam_deck)
    bool render_thread = false;       // (the replay on the render thread)
};
enum Why { OFF, ON_SWITCH, ON_DECK, OFF_SWITCH, OFF_PARALLEL, OFF_RENDER_THREAD };

/// The Steam Deck's APU, LCD (Custom GPU 0405) or OLED (Custom GPU 0932), or Steam's flag on an integrated GPU: as
/// vk_main.cpp's hw.handheld
inline bool steam_deck(const char* device_name, const char* steamdeck_env, bool integrated) {
    return (steamdeck_env && atoi(steamdeck_env) == 1 && integrated) ||
           (device_name && (strstr(device_name, "Custom GPU 0405") || strstr(device_name, "Custom GPU 0932")));
}

inline bool parallel(const char* par) { return par && atoi(par) >= 2; }

inline Why choose(const Facts& f) {
    const bool given = f.env != nullptr;   // (set, even empty: env_on's reading, an empty value is off)
    if (given && env_value_off(f.env)) return OFF_SWITCH;
    if (parallel(f.parallel)) return given || f.deck ? OFF_PARALLEL : OFF;
    if (given) return ON_SWITCH;
    if (!f.deck) return OFF;
    return f.render_thread ? OFF_RENDER_THREAD : ON_DECK;
}
inline bool on(Why w) { return w == ON_SWITCH || w == ON_DECK; }

/// RX_VK_LATE_DEFER (env), with the pools' mirrors, the parallel replay and whether the early reads are on
inline bool defer(const char* env, bool mirrors, const char* par, bool early) {
    if (mirrors || parallel(par)) return false;
    if (env) return !env_value_off(env);
    return early;
}

} // namespace readback_early
