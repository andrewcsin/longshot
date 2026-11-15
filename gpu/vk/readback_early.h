// Whether a read of GPU results written in place waits for its writer's part (RX_VK_READBACK_EARLY, vk_memory.cpp
// readback_early_on), and whether a capture's late pages wait for the reads that need them (RX_VK_LATE_DEFER, late_defer_on):
// the rules alone, no Vulkan (tests/test_late_defer.py).
//
// RX_VK_READBACK_EARLY: off by default while correctness of the early boundary is investigated; set to a value other than
// 0, off, false, no or empty to try it. Never with the parallel replay (RX_VK_PARALLEL 2 or more: its segments' parts are not
// on the recordings' timeline).
//
// RX_VK_LATE_DEFER: only where the buffer pools have no mirror and without the parallel replay; there a value given wins, and
// unset it follows RX_VK_READBACK_EARLY: with the early reads the late pages' wait was the replay's, ~19 ms a frame, and left to
// the reads it is ~1 ms; with RX_VK_READBACK_LATE=newest alone it held the game back from reads that cost more (17.6-17.9 fps
// with the wait, 15.4-16.1 without), and with neither there are almost no late pages.
#pragma once

#include "compat/longshot_env.h"
#include <cstdlib>

namespace readback_early {

struct Facts {
    const char* env = nullptr;        // (RX_VK_READBACK_EARLY)
    const char* parallel = nullptr;   // (RX_VK_PARALLEL)
};
enum Why { OFF, ON_SWITCH, OFF_SWITCH, OFF_PARALLEL };

inline bool parallel(const char* par) { return par && atoi(par) >= 2; }

inline Why choose(const Facts& f) {
    const bool given = f.env != nullptr;   // (set, even empty: env_on's reading, an empty value is off)
    if (given && env_value_off(f.env)) return OFF_SWITCH;
    if (parallel(f.parallel)) return given ? OFF_PARALLEL : OFF;
    if (given) return ON_SWITCH;
    return OFF;
}
inline bool on(Why w) { return w == ON_SWITCH; }

/// RX_VK_LATE_DEFER (env), with the pools' mirrors, the parallel replay and whether the early reads are on
inline bool defer(const char* env, bool mirrors, const char* par, bool early) {
    if (mirrors || parallel(par)) return false;
    if (env) return !env_value_off(env);
    return early;
}

} // namespace readback_early
