// (longshot) Threaded rendering, the Insert menu's row (vk_menu.cpp, threaded_rendering= in longshot_options.ini): Auto, On or
// Off, as one rule every reader shares: the menu (vk_menu.cpp threaded_choice resolves it once, at the start: menu_render_thread),
// the replay (vk_replay.cpp render_thread_mode), the host's present poll (HOS_OPT_RENDER_THREAD, host/nvn_native.c, through
// async_on) and the checks (tests/test_threaded_rendering.py compiles this file alone).
//
//   Off    the replay on the game's submitting thread, each command buffer recorded there
//   On     the render thread (what RX_VK_ASYNC=1 gives: the replay on a thread of its own, the game a frame ahead of it),
//          whatever the CPU
//   Auto   (the default) decided from the physical cores among the logical processors the process may run on (its
//          affinity mask, not the PC's count; a core with two usable SMT siblings counts once: vk_progcache.cpp usable_cores,
//          cores_of below): kAutoRenderCores (4) or more, the render thread; fewer, off, as Off. And off where the mode is
//          not safe, whatever the CPU (the caller says so: the capture off, pools with no mirrors, RX_VK_LOW_SPEC, a frame
//          dump, a benchmark replay). All of that behind kAutoEnabled, below, which is on: turned off, Auto is Off on every PC.
//
// The tiers (18 Nov 2026: a Ryzen 9 9950X3D with SMT off, held to N cores by its affinity, Castle Town's market entrance, two
// runs each; fps, then the share of frames of 16.7 ms or more):
//
//   cores   serial replay (Off)        the render thread
//   4       65.5 / 65.0, 12.7 / 15.0%  67.6 / 67.9, 7.7 / 8.7%
//   6       67.4 / 68.4, 6.9 / 4.5%    69.5 / 69.0, 3.3 / 4.2%
//   8       67.0 / 66.9, 5.5 / 6.6%    69.9 / 69.9, 3.1 / 2.9%
//
// One thread records every command buffer. Two designs that split it were measured and removed: a recorder thread that made
// the replay's Vulkan calls one at a time (woken 20-25 times a frame: on an i7-9700K those short sleeps let the CPU's clock
// control slow every core, Kokiri Forest 15 fps against 48, and kept spinning it cost a Ryzen 9 7900X 3-11%), and segment
// workers that recorded a big command buffer's segments in parallel (19 Nov 2026, with every core's worth: an RTX 3090 / Ryzen
// 9 7900X 10-25% slower, an RTX 3070 on Windows 10-35% and an access violation, an RX 7900 XTX on Linux 3-34%; on the 7900X
// the game's own draw building is the frame, two workers made it 28% slower and the render thread, busy 22% of the time,
// gained nothing).
//
// RX_VK_ASYNC set chooses the render thread, for testing; unset, the row decides. Read once, at the start: a change of the
// row takes effect at the next start.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace mkwvk::threaded {

enum { AUTO = 0, ON = 1, OFF = 2 };   // (the row's values, in V-Sync's order: Auto, On, Off)

/// THE GATE: Auto's one switch. True: Auto follows the rule below (from 4 cores the render thread, and off where unsafe).
/// False: Auto is Off everywhere and the row changes nobody's default. Still open with it on: the game's large GPU-written
/// tables (Hyrule Field's culling tables) can be read a frame old behind the game.
constexpr bool kAutoEnabled = true;
/// (longshot) Auto's tier, in physical cores the process may run on (the game's own threads and the render thread beside one
/// another): from kAutoRenderCores the render thread (on 4 cores 67.6 / 67.9 fps against 65.5 / 65.0 serial)
constexpr unsigned kAutoRenderCores = 4;

enum class Why {
    On,                 // the row says On
    Off,                // the row says Off
    AutoGate,           // Auto, kAutoEnabled off: off everywhere
    AutoUnsafe,         // Auto, and the mode is not safe on this run
    AutoFewCores,       // Auto, fewer than kAutoRenderCores cores (or their count unknown: 0): off
    AutoRenderThread,   // Auto, kAutoRenderCores or more: the render thread
};
/// The row's answer
struct Choice {
    bool render_thread;   // the render thread, RX_VK_ASYNC=1's (vk_replay.cpp render_thread_mode; the host's poll by it)
    Why why;
};

/// What Auto picks for `cores` physical cores where the mode is safe, the gate aside
constexpr Choice auto_picks(unsigned cores) {
    if (cores >= kAutoRenderCores) return {true, Why::AutoRenderThread};
    return {false, Why::AutoFewCores};
}

/// The rule, from the row's value, the physical cores the process may run on and whether the mode is unsafe on this run: no
/// environment, no clock, for the checks. `auto_enabled`: the gate (the checks pass it both ways). A value that is none of
/// the row's is Auto
constexpr Choice choose(int setting, unsigned cores, bool unsafe, bool auto_enabled = kAutoEnabled) {
    (void)cores;
    if (setting == ON) return {true, Why::On};
    if (setting == OFF) return {false, Why::Off};
    if (!auto_enabled) return {false, Why::AutoGate};
    if (unsafe) return {false, Why::AutoUnsafe};
    return auto_picks(cores);
}

/// (longshot) Auto picked the render thread: the caller's last safety check, one that reads the device (the buffer pools'
/// mirrors), is asked only then
constexpr bool auto_picked(const Choice& c) { return c.why == Why::AutoRenderThread; }

/// (longshot) Auto's count: the physical cores among the logical processors the process may run on. `core_masks`: one mask
/// a physical core, of its logical processors (GetLogicalProcessorInformation's RelationProcessorCore entries, an SMT core's
/// two siblings in one mask; on Linux host/posix's, from sysfs core_id and physical_package_id), `n` of them; `usable`: the
/// affinity mask. A core counts once when any of its logical processors is usable, so a 4-core, 8-thread CPU is 4. 0: none
/// counted (nothing read, or no core in the mask): the caller then counts logical processors, as before
constexpr unsigned cores_of(const uint64_t* core_masks, unsigned n, uint64_t usable) {
    unsigned cores = 0;
    for (unsigned i = 0; i < n; i++) cores += (core_masks[i] & usable) != 0;
    return cores;
}

/// (longshot) The start's line for the choice (vk_menu.cpp logs it once, after "vk: Threaded rendering: "): `cores` Auto's
/// count, `cpus` the logical processors the process may run on, `unsafe` what made Auto not safe (AutoUnsafe only)
inline void describe(char* out, size_t size, const Choice& c, unsigned cores, unsigned cpus, const char* unsafe) {
    switch (c.why) {
    case Why::On: std::snprintf(out, size, "On (the render thread)"); return;
    case Why::Off: std::snprintf(out, size, "Off"); return;
    case Why::AutoGate:
        std::snprintf(out, size, "Auto: off (Auto is turned off in this build; %u cores of %u logical processors, its rule is "
                      "the render thread from %u cores)", cores, cpus, kAutoRenderCores);
        return;
    case Why::AutoUnsafe: std::snprintf(out, size, "Auto: off (not safe on this run: %s)", unsafe ? unsafe : "?"); return;
    case Why::AutoFewCores:
        std::snprintf(out, size, "Auto: off (%u cores of %u logical processors; the render thread from %u cores)", cores, cpus,
                      kAutoRenderCores);
        return;
    case Why::AutoRenderThread:
        std::snprintf(out, size, "Auto: the render thread (%u cores of %u logical processors)", cores, cpus);
        return;
    }
    std::snprintf(out, size, "?");
}

} // namespace mkwvk::threaded
