// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) Linux memory pressure (MemAvailable and SwapFree in /proc/meminfo): the textures' budget, compaction, idle imports
// and spare capture buffers give memory back before earlyoom or kernel direct reclaim acts. The hold and the shortfall are
// ram_pressure.h's, Windows' too since the map-change proposal 03's step 2; what is Linux's own is here: the file, its
// reserves' reasons, and the shader modules let go. Nothing of Vulkan here: tests/test_linux_pressure.py.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ram_pressure.h"

namespace linux_pressure {

/// Default reserves on Linux:
/// - kDefaultAvailReserve (1536 MB, RX_VK_AVAIL_RESERVE_MB): physical RAM available without swapping (MemAvailable). On a 16 GB
///   Steam Deck OLED (~14.8 GB MemTotal), earlyoom sends SIGTERM at ~5% available (~750 MB) when swap is low, and direct reclaim
///   stalls texture uploads once MemAvailable dips below ~1-1.5 GB. Every VMA block, staging arena, spare capture buffer and
///   imported guest pool is kernel-pinned in physical RAM and cannot be swapped to zram or disk, so freeing them raises
///   MemAvailable directly.
/// - kDefaultCommitReserve (2560 MB, RX_VK_COMMIT_RESERVE_MB): MemAvailable + SwapFree, the Linux counterpart to Windows'
///   ullAvailPageFile commit reserve.
/// - kClearMargin (256 MB) and kBudgetFloor (512 MB): hysteresis and floor for texture_frame()'s budget hold.
/// - kModuleDropMaxRam (20 GB): post-precompile VkShaderModule release runs by default only on <= 20 GB RAM systems (16 GB
///   handhelds and PCs; RX_VK_DROP_MODULES=1 forces it on larger desktops, RX_VK_KEEP_MODULES=1 or RX_VK_DROP_MODULES=0 keeps them).
using ram_pressure::kDefaultAvailReserve;
using ram_pressure::kDefaultCommitReserve;
using ram_pressure::kClearMargin;
using ram_pressure::kBudgetFloor;
constexpr uint64_t kModuleDropMaxRam = 20ull << 30;

inline uint64_t reserve_from_env(const char* env, uint64_t def_bytes) {
    if (!env || !*env) return def_bytes;
    return (uint64_t)std::max(0, std::atoi(env)) << 20;
}

inline uint64_t avail_reserve(const char* env) { return reserve_from_env(env, kDefaultAvailReserve); }
inline uint64_t commit_reserve(const char* env) { return reserve_from_env(env, kDefaultCommitReserve); }

/// Parses MemAvailable and SwapFree (in bytes) from /proc/meminfo text, and optionally MemTotal and whether swap is configured
/// (SwapTotal > 0 or SwapFree > 0). Returns false when MemAvailable is not present; SwapFree defaults to 0 when absent.
inline bool parse_meminfo(const char* text, uint64_t* avail_bytes, uint64_t* swap_free_bytes, uint64_t* total_bytes = nullptr,
                          bool* has_swap = nullptr) {
    if (!text || !avail_bytes || !swap_free_bytes) return false;
    *avail_bytes = 0;
    *swap_free_bytes = 0;
    if (total_bytes) *total_bytes = 0;
    bool have_avail = false, seen_swap_total = false;
    uint64_t swap_total = 0;
    for (const char* p = text; *p;) {
        const char* end = std::strchr(p, '\n');
        const size_t len = end ? (size_t)(end - p) : std::strlen(p);
        unsigned long long kb = 0;
        if (len >= 13 && !std::memcmp(p, "MemAvailable:", 13) && std::sscanf(p + 13, "%llu", &kb) == 1) {
            *avail_bytes = (uint64_t)kb << 10;
            have_avail = true;
        } else if (len >= 9 && !std::memcmp(p, "SwapFree:", 9) && std::sscanf(p + 9, "%llu", &kb) == 1) {
            *swap_free_bytes = (uint64_t)kb << 10;
        } else if (len >= 10 && !std::memcmp(p, "SwapTotal:", 10) && std::sscanf(p + 10, "%llu", &kb) == 1) {
            swap_total = (uint64_t)kb << 10;
            seen_swap_total = true;
        } else if (total_bytes && len >= 9 && !std::memcmp(p, "MemTotal:", 9) && std::sscanf(p + 9, "%llu", &kb) == 1) {
            *total_bytes = (uint64_t)kb << 10;
        }
        if (!end) break;
        p = end + 1;
    }
    if (has_swap) *has_swap = !seen_swap_total || swap_total > 0 || *swap_free_bytes > 0;
    return have_avail;
}

/// Reads MemAvailable and SwapFree (and optionally MemTotal and has_swap) from path (or /proc/meminfo on Linux). Off Linux, only
/// an explicit path is read (for tests).
inline bool read_meminfo(uint64_t* avail_bytes, uint64_t* swap_free_bytes, const char* path = nullptr,
                         uint64_t* total_bytes = nullptr, bool* has_swap = nullptr) {
#if !defined(__linux__)
    if (!path || !*path) return false;
#endif
    const char* target = (path && *path) ? path : "/proc/meminfo";
    FILE* f = std::fopen(target, "rb");
    if (!f) return false;
    char buf[4096];
    const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    return parse_meminfo(buf, avail_bytes, swap_free_bytes, total_bytes, has_swap);
}

/// How many bytes short of the reserves the system is: the larger of the physical-RAM shortfall (below avail_reserve_bytes) and,
/// when swap is enabled (has_swap), the total-memory-plus-swap shortfall (below commit_reserve_bytes). 0 when both reserves are
/// met or turned off (0). ram_pressure::shortfall over the Linux sample
constexpr uint64_t shortfall(uint64_t avail_bytes, uint64_t swap_free_bytes,
                             uint64_t avail_reserve_bytes = kDefaultAvailReserve,
                             uint64_t commit_reserve_bytes = kDefaultCommitReserve,
                             bool has_swap = true) {
    return ram_pressure::shortfall(ram_pressure::from_meminfo(avail_bytes, swap_free_bytes, 0, has_swap), avail_reserve_bytes,
                                   commit_reserve_bytes);
}

/// Whether post-precompile VkShaderModules should be let go at pipeline_cache_play(): off when keep_env (RX_VK_KEEP_MODULES) is
/// on or drop_env (RX_VK_DROP_MODULES) is explicitly off ("0", "off", "false", "no"); on when drop_env is on or when the machine
/// has <= kModuleDropMaxRam (20 GB) of physical RAM (16 GB handhelds and PCs) or already has a memory shortfall at start-up.
/// 32-64 GB Linux desktops keep their modules by default so new pipeline variants in play never read the disk.
inline bool should_drop_modules(uint64_t total_ram_bytes, uint64_t current_shortfall, const char* keep_env,
                                const char* drop_env = nullptr) {
    if (keep_env && *keep_env && std::strcmp(keep_env, "0") != 0 && std::strcmp(keep_env, "off") != 0 &&
        std::strcmp(keep_env, "false") != 0 && std::strcmp(keep_env, "no") != 0)
        return false;
    if (drop_env && *drop_env) {
        if (!std::strcmp(drop_env, "0") || !std::strcmp(drop_env, "off") || !std::strcmp(drop_env, "false") ||
            !std::strcmp(drop_env, "no"))
            return false;
        return true;
    }
    return (total_ram_bytes > 0 && total_ram_bytes <= kModuleDropMaxRam) || current_shortfall > 0;
}

/// Hysteresis state for texture_frame()'s memory-pressure budget hold, as a Linux sample reads it: ram_pressure::Hold (its
/// states are described there), entered at the first short sample. linux_pressure_test.cpp pins Linux's numbers through it
struct PressureHold : ram_pressure::Hold {
    constexpr uint64_t step(uint64_t total_bytes, uint64_t avail_bytes, uint64_t swap_free_bytes,
                            uint64_t avail_res = kDefaultAvailReserve, uint64_t commit_res = kDefaultCommitReserve,
                            uint64_t margin_bytes = kClearMargin, uint64_t floor_bytes = kBudgetFloor,
                            bool has_swap = true) {
        return Hold::step(total_bytes, ram_pressure::from_meminfo(avail_bytes, swap_free_bytes, 0, has_swap), avail_res,
                          commit_res, 1, margin_bytes, floor_bytes);
    }
};

/// How many bytes of idle unmirrored guest-pool imports imports_give_back() should unpin under a Linux memory shortfall,
/// counting imports already queued for destruction (pending_dead_bytes) as given back.
constexpr uint64_t import_want(uint64_t shortfall_bytes, uint64_t pending_dead_bytes) {
    return shortfall_bytes > pending_dead_bytes ? shortfall_bytes - pending_dead_bytes : 0;
}

/// What imports_give_back() may still unpin in this pressure episode: want, at most the deepest shortfall of the episode less what
/// it has unpinned for it already. The texture cut, the staging arenas and malloc_trim cover the same bytes, and asking for the
/// whole shortfall again at every sample unpinned the idle imports over and over while the episode lasted
constexpr uint64_t episode_want(uint64_t want, uint64_t deepest_shortfall, uint64_t given_in_episode) {
    const uint64_t room = deepest_shortfall > given_in_episode ? deepest_shortfall - given_in_episode : 0;
    return want < room ? want : room;
}

} // namespace linux_pressure
