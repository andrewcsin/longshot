// (longshot) The GPU's clock on the Steam Deck: whether the renderer asks amdgpu for a stable power state (vk_gpu_clock.cpp
// asks), and which. The rules alone: no Vulkan, no system calls (tests/test_gpu_clock.cpp).
//
// The Deck's automatic clocks hold its GPU at about 1040 MHz of its 1600 in play, while the GPU is what the frame waits for:
// 99% busy, the APU at about 9 W of its 15 W cap (Kokiri Forest, 2026-11-14, docs/steam-deck-playbook.md). An amdgpu context may ask
// the driver for a stable power state, as profilers do (RADV's RADV_PROFILE_PSTATE): no privilege, only the render node every
// user has. On the Deck's APU the peak state holds the GPU at 1300 MHz: 13.9 fps where automatic clocks gave 11.7 (three
// interleaved runs each), the APU at about 13.4 W, still under its cap. The driver gives the level back when the context goes
// (the game's end, a crash too), and a write to the device's power_dpm_force_performance_level (the player's tools,
// SteamOS's GPU clock) goes over it.
#pragma once

#include <cstring>

namespace gpu_clock {

/// amdgpu's stable power states (include/uapi/drm/amdgpu_drm.h, AMDGPU_CTX_STABLE_PSTATE_*): NONE the driver's own clocks,
/// STANDARD a fixed middle clock (1100 MHz on the Deck), PEAK the profile's peak (1300 MHz on the Deck)
enum Pstate : unsigned { NONE = 0, STANDARD = 1, PEAK = 4 };

/// The Steam Deck's APU, LCD (Custom GPU 0405) or OLED (Custom GPU 0932), or SteamOS's own flag (SteamDeck=1): as
/// vk_main.cpp auto_profile's hw.handheld
inline bool steam_deck(const char* device_name, const char* steamdeck_env) {
    return (steamdeck_env && !strcmp(steamdeck_env, "1")) ||
           (device_name && (strstr(device_name, "Custom GPU 0405") || strstr(device_name, "Custom GPU 0932")));
}

struct Facts {
    bool amd = false;              // (the GPU's vendor is AMD, 0x1002)
    bool deck = false;             // (steam_deck)
    const char* level = nullptr;   // (the device's power_dpm_force_performance_level, its newline cut; null: not read)
    const char* env = nullptr;     // (RX_VK_GPU_CLOCK)
};
struct Choice {
    unsigned pstate = NONE;
    const char* why = "";
};

/// RX_VK_GPU_CLOCK=0 (or off): the driver's own clocks. peak or standard: that state on any AMD GPU, whatever its level
/// (asked by name: what to measure elsewhere). Unset: the peak on the Steam Deck's APU while its level is auto, so that a level
/// someone chose (manual, a profile) stays theirs; elsewhere the driver's own, where it was not measured
inline Choice choose(const Facts& f) {
    const char* e = f.env && *f.env ? f.env : nullptr;
    if (e && (!strcmp(e, "0") || !strcmp(e, "off"))) return {NONE, "RX_VK_GPU_CLOCK=0"};
    if (!f.amd) return {NONE, "not an AMD GPU"};
    if (e && !strcmp(e, "peak")) return {PEAK, "RX_VK_GPU_CLOCK=peak"};
    if (e && !strcmp(e, "standard")) return {STANDARD, "RX_VK_GPU_CLOCK=standard"};
    if (e) return {NONE, "RX_VK_GPU_CLOCK is not 0, peak or standard"};
    if (!f.deck) return {NONE, "measured on the Steam Deck only (RX_VK_GPU_CLOCK=peak asks for it here)"};
    if (!f.level) return {NONE, "the GPU's power level could not be read"};
    if (strcmp(f.level, "auto")) return {NONE, "the GPU's power level was chosen (not auto): it stays"};
    return {PEAK, "the Steam Deck's APU"};
}

/// The state's name for the log
inline const char* name(unsigned pstate) {
    return pstate == PEAK ? "peak" : pstate == STANDARD ? "standard" : "none";
}

} // namespace gpu_clock
