// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) Whether the VkShaderModules of the programs the start-up precompile built are let go once it ends
// (pipeline_cache_play, vk_draw.cpp), one rule for Linux and Windows (issues 223 and 1474; on Windows only RX_VK_DROP_MODULES=1 lets
// them go, decide's kWindowsOptIn). Their pipelines are made; a program
// remakes its modules from longshot_programs.bin, on a worker, if play ever builds a new state for it. ~37,000 modules, 1.5-1.8 GB of
// uncompressed SPIR-V in the driver's heap, on a start that kept every listed program ready (RX_VK_LOAD=start).
//
// The rule is one pure function. What differs between the OSes is how the two numbers it takes are read, at the site:
// - the PC's physical RAM: /proc/meminfo's MemTotal on Linux, GlobalMemoryStatusEx's ullTotalPhys on Windows;
// - how far its free memory is under the reserves that say "short" now: Linux's MemAvailable and SwapFree under RX_VK_AVAIL_RESERVE_MB
//   and RX_VK_COMMIT_RESERVE_MB (linux_pressure.h shortfall), Windows' commit headroom (what Windows lets the process commit before
//   its limit, and what the page files can grow by) under RX_VK_COMMIT_RESERVE_MB, the textures' own reader and reserve
//   (commit_room.h short_by, vk_texture.cpp commit_now).
// Nothing of Vulkan or the OS here: tests/test_module_drop.py.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace module_drop {

/// The RAM up to which the modules go by default: 20 GB (16 GB handhelds and PCs). 32 to 64 GB PCs keep them, so that a new pipeline
/// variant in play never reads the disk; RX_VK_DROP_MODULES=1 lets them go on any RAM size
constexpr uint64_t kMaxRam = 20ull << 30;

/// RAM known and 20 GB or less (device_policy.h's drop_modules_small_ram is this)
constexpr bool small_ram(uint64_t ram_bytes) { return ram_bytes > 0 && ram_bytes <= kMaxRam; }

/// What a PC gets with no switch set (device_policy.h's drop_modules_small_ram): Linux with RAM known and 20 GB or less. Windows: never,
/// the release is opt-in there (RX_VK_DROP_MODULES=1) until a Windows run shows what it frees and what it costs
constexpr bool by_default(bool windows, uint64_t ram_bytes) { return !windows && small_ram(ram_bytes); }

/// What decided, in the order it is asked
enum class Why {
    kPreparation,   // (LONGSHOT_PREPARE_ONLY: the shader preparation's own process: kept)
    kWorkersLeft,   // (the precompile left builds running in the driver: kept)
    kKeepSwitch,    // (RX_VK_KEEP_MODULES says keep: kept)
    kDropOff,       // (RX_VK_DROP_MODULES=0 and its off words: kept)
    kDropSwitch,    // (RX_VK_DROP_MODULES says drop: dropped)
    kWindowsOptIn,  // (Windows, no switch: kept, the release is opt-in there until it is measured)
    kSmallRam,      // (20 GB of RAM or less: dropped)
    kShortfall,     // (already short of memory: dropped)
    kRoomy,         // (none of them: kept)
};

struct Inputs {
    uint64_t ram_bytes = 0;         // (physical RAM; 0: not known)
    uint64_t shortfall_bytes = 0;   // (how far the PC's free memory is under its reserves now; 0: not short, or not read)
    const char* keep_env = nullptr;   // (RX_VK_KEEP_MODULES)
    const char* drop_env = nullptr;   // (RX_VK_DROP_MODULES)
    bool preparing = false;         // (LONGSHOT_PREPARE_ONLY)
    bool workers_left = false;      // (prepare_left_workers(): builds may still be in the driver)
    bool windows = false;           // (the build's OS: the release is opt-in there)
};

struct Decision {
    bool drop;
    Why why;
};

/// Whether a switch's value says off: "0", "off", "false" or "no" (what linux_pressure.h's rule took before, kept as it was)
inline bool off_word(const char* v) {
    return !std::strcmp(v, "0") || !std::strcmp(v, "off") || !std::strcmp(v, "false") || !std::strcmp(v, "no");
}

/// The shader preparation's own process and a start whose precompile left builds in the driver keep every module, whatever else
/// says so. RX_VK_KEEP_MODULES set to anything but an off word keeps them; RX_VK_DROP_MODULES set (not empty) forces the answer, off
/// words keeping and anything else dropping; unset, on Linux the RAM line and a shortfall at the start drop them, and on Windows
/// nothing is let go (opt-in: nothing says yet what the release frees there or what it costs, issue 1474)
inline Decision decide(const Inputs& in) {
    if (in.preparing) return {false, Why::kPreparation};
    if (in.workers_left) return {false, Why::kWorkersLeft};
    if (in.keep_env && *in.keep_env && !off_word(in.keep_env)) return {false, Why::kKeepSwitch};
    if (in.drop_env && *in.drop_env) return off_word(in.drop_env) ? Decision{false, Why::kDropOff} : Decision{true, Why::kDropSwitch};
    if (in.windows) return {false, Why::kWindowsOptIn};   // (opt-in only until the release is measured on Windows: RX_VK_DROP_MODULES=1)
    if (small_ram(in.ram_bytes)) return {true, Why::kSmallRam};
    if (in.shortfall_bytes > 0) return {true, Why::kShortfall};
    return {false, Why::kRoomy};
}

/// The reason for the answer, in words, into out (at most room bytes, ended with a NUL). short_of: what the shortfall is of, as the OS
/// reads it ("commit headroom", "available RAM and swap")
inline void say(char* out, size_t room, const Inputs& in, const Decision& d, const char* short_of) {
    if (!out || !room) return;
    const unsigned long long ram_mb = (unsigned long long)(in.ram_bytes >> 20), max_mb = (unsigned long long)(kMaxRam >> 20),
                             short_mb = (unsigned long long)(in.shortfall_bytes >> 20);
    const char* const keep = in.keep_env ? in.keep_env : "";
    const char* const drop = in.drop_env ? in.drop_env : "";
    switch (d.why) {
        case Why::kPreparation: std::snprintf(out, room, "this run is the shader preparation"); break;
        case Why::kWorkersLeft:
            std::snprintf(out, room, "builds the precompile left running in the driver may still be using them");
            break;
        case Why::kKeepSwitch: std::snprintf(out, room, "RX_VK_KEEP_MODULES=%s keeps them", keep); break;
        case Why::kDropOff: std::snprintf(out, room, "RX_VK_DROP_MODULES=%s keeps them", drop); break;
        case Why::kDropSwitch: std::snprintf(out, room, "RX_VK_DROP_MODULES=%s lets them go", drop); break;
        case Why::kWindowsOptIn:
            std::snprintf(out, room, "on Windows the release is opt-in until it is measured there (RX_VK_DROP_MODULES=1 lets them go)");
            break;
        case Why::kSmallRam:
            std::snprintf(out, room, "%llu MB of RAM, %llu MB or less lets them go (RX_VK_KEEP_MODULES=1 keeps them)", ram_mb, max_mb);
            break;
        case Why::kShortfall:
            std::snprintf(out, room, "the %s is short by %llu MB of its reserve (RX_VK_KEEP_MODULES=1 keeps them)",
                          short_of ? short_of : "free memory", short_mb);
            break;
        case Why::kRoomy:
            std::snprintf(out, room, "%llu MB of RAM, more than %llu MB, and nothing short (RX_VK_DROP_MODULES=1 lets them go)", ram_mb,
                          max_mb);
            break;
    }
    out[room - 1] = '\0';
}

}   // namespace module_drop
