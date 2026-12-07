// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot, the map-change proposal 03's step 2) Memory pressure on either OS: one hold over two samplers. Linux's look is
// /proc/meminfo's MemAvailable and SwapFree (linux_pressure.h reads it); Windows' is GlobalMemoryStatusEx's available physical
// RAM (free, zeroed and standby pages: its counterpart of MemAvailable) and the commit the process may still make
// (commit_room.h's headroom, page-file growth counted). Windows watched its commit limit alone (texture_frame's commit rule)
// and nothing read its available RAM: 16 GB PCs paged the game out going from the Field into the Market (private 17-22 GB
// against a working set of 2.4-9.6 GB, imports of up to 8.4 s each) with commit far from its limit, and no valve the renderer
// has (the staging arenas, the capture spares, the idle imports, an integrated GPU's textures) was asked.
//
// The hold is Linux's as it was (linux_pressure.h's PressureHold is this, over a Linux sample, and its test pins the
// numbers), with three things more: a sample whose commit figure is its own (Windows' headroom can be under the RAM
// available, with a small fixed page file; Linux's is MemAvailable + SwapFree), Windows' low-memory notification, and an
// entry after `enter_samples` short samples in a row (2 on Windows, where the figure is new and unmeasured on 16 GB PCs;
// 1 on Linux, as before). Nothing of Vulkan or the OS here: tests/test_ram_pressure.py
#pragma once

#include <cstdint>

namespace ram_pressure {

/// Reserves and steps (linux_pressure.h says where each came from):
/// - kDefaultAvailReserve (1536 MB, RX_VK_AVAIL_RESERVE_MB): RAM available without paging, on either OS;
/// - kDefaultCommitReserve (2560 MB, RX_VK_COMMIT_RESERVE_MB): what may still be committed;
/// - kClearMargin (256 MB): how far past both reserves the hold steps back up, and the step;
/// - kBudgetFloor (512 MB): the lowest the hold cuts an integrated GPU's textures to
constexpr uint64_t kDefaultAvailReserve = 1536ull << 20;
constexpr uint64_t kDefaultCommitReserve = 2560ull << 20;
constexpr uint64_t kClearMargin = 256ull << 20;
constexpr uint64_t kBudgetFloor = 512ull << 20;

/// One look at the system's memory
struct Sample {
    uint64_t avail = 0;        // RAM available without paging: Linux MemAvailable, Windows ullAvailPhys
    uint64_t commit_free = 0;  // what may still be committed: Linux MemAvailable + SwapFree, Windows commit_room's headroom
    uint64_t total = 0;        // the PC's RAM: MemTotal, ullTotalPhys (for the lines)
    bool has_commit = false;   // a commit figure to hold to: Linux with swap configured, Windows where it was read
    bool low_note = false;     // Windows: the system's low-memory notification is set
};

/// A Linux sample as /proc/meminfo gives it (linux_pressure::read_meminfo)
constexpr Sample from_meminfo(uint64_t avail, uint64_t swap_free, uint64_t total, bool has_swap) {
    return {avail, avail <= UINT64_MAX - swap_free ? avail + swap_free : UINT64_MAX, total, has_swap, false};
}

/// The RAM available as the hold counts it: while Windows says memory is low and the RAM reserve is on, at least kClearMargin
/// under the reserve (or none, under a reserve smaller than that). The notification's own line is far lower than the reserve
/// (tens of MB), so it is a backstop for a figure that has not caught up yet
constexpr uint64_t held_avail(const Sample& s, uint64_t avail_res) {
    if (!s.low_note || !avail_res) return s.avail;
    const uint64_t under = avail_res > kClearMargin ? avail_res - kClearMargin : 0;
    return s.avail < under ? s.avail : under;
}

/// How many bytes short of the reserves the system is: the larger of the RAM's shortfall (below avail_res) and, with a commit
/// figure, the commit's (below commit_res). 0 when both are met or turned off (0)
constexpr uint64_t shortfall(const Sample& s, uint64_t avail_res = kDefaultAvailReserve,
                             uint64_t commit_res = kDefaultCommitReserve) {
    const uint64_t avail = held_avail(s, avail_res);
    const uint64_t avail_over = avail_res > avail ? avail_res - avail : 0;
    const uint64_t commit_over = s.has_commit && commit_res > s.commit_free ? commit_res - s.commit_free : 0;
    return avail_over > commit_over ? avail_over : commit_over;
}

/// Short samples in a row before the hold enters: 2 on Windows (30 presents or half a second apart, whichever comes first:
/// about 0.2 s at 144 fps; a dip of one sample is not pressure, and the reserve's value there waits for figures from 16 GB
/// PCs), 1 on Linux (as before)
constexpr int enter_samples(bool windows) { return windows ? 2 : 1; }

/// Looks in a row that could not be read before a hold ends (ram_frame): 4, about 2 s at the half-second look. A hold on
/// figures that old would keep the valves and an integrated GPU's cut on what memory was, not what it is
constexpr int kFailedMax = 4;

/// RX_VK_TEST_RAM_AVAIL_MB's cap in bytes: a whole number of MB, 0 up to what bytes can hold. Unset, empty or anything else
/// (text, a sign, a fraction, too large): UINT64_MAX, no cap ("off" was a cap of 0 MB, and a large number wrapped: BeanBot,
/// #3456 L5)
constexpr uint64_t test_cap_bytes(const char* e) {
    if (!e || !*e) return UINT64_MAX;
    uint64_t mb = 0;
    for (; *e; e++) {
        if (*e < '0' || *e > '9') return UINT64_MAX;
        const uint64_t d = (uint64_t)(*e - '0');
        if (mb > ((UINT64_MAX >> 20) - d) / 10) return UINT64_MAX;
        mb = mb * 10 + d;
    }
    return mb << 20;
}

/// Whether a sample is due: 30 presents since the last, as before, or half a second at the frame rates of an area's arrival
/// (1-2 fps there made 30 presents 15-60 s). `sampled`: one was taken before
constexpr bool due(bool sampled, uint64_t present, uint64_t last_present, int64_t now_ms, int64_t last_ms) {
    return !sampled || present - last_present >= 30 || now_ms - last_ms >= 500;
}

/// The hold (texture_frame): what an integrated GPU's textures are held to, and whether the RAM-side valves run (active).
/// - Calm: each short sample counts; after enter_samples of them in a row it enters, with the textures' total at entry as
///   baseline_total and held_budget = max(floor_bytes, baseline_total - shortfall).
/// - Held: a deeper shortfall lowers held_budget the same way; it never rises while short, nor ratchets off a total the
///   compaction is still shrinking.
/// - Stepping up: once both reserves are met by margin_bytes, held_budget rises by margin_bytes a sample and the hold leaves at
///   baseline_total. A short sample there holds again, with no new entry.
struct Hold {
    bool active = false;
    uint64_t baseline_total = 0;
    uint64_t held_budget = UINT64_MAX;
    uint64_t last_over = 0;
    int short_in_a_row = 0;   // (calm: the short samples in a row)
    int failed_in_a_row = 0;  // (looks that could not be read since the last that could)

    constexpr uint64_t step(uint64_t total_bytes, const Sample& s, uint64_t avail_res = kDefaultAvailReserve,
                            uint64_t commit_res = kDefaultCommitReserve, int enter = 1, uint64_t margin_bytes = kClearMargin,
                            uint64_t floor_bytes = kBudgetFloor) {
        const uint64_t over = shortfall(s, avail_res, commit_res);
        failed_in_a_row = 0;
        if (!active) {
            short_in_a_row = over ? short_in_a_row + 1 : 0;
            if (!over || short_in_a_row < enter) {
                last_over = 0;
                return UINT64_MAX;
            }
            active = true;
            baseline_total = total_bytes;
            last_over = over;
            const uint64_t cut = baseline_total > over ? baseline_total - over : 0;
            held_budget = cut > floor_bytes ? cut : floor_bytes;
            return held_budget;
        }
        const uint64_t clear_avail = avail_res ? avail_res + margin_bytes : 0;
        const uint64_t clear_commit = commit_res ? commit_res + margin_bytes : 0;
        if (shortfall(s, clear_avail, clear_commit) == 0) {
            if (margin_bytes && held_budget <= UINT64_MAX - margin_bytes && held_budget + margin_bytes < baseline_total) {
                held_budget += margin_bytes;
                last_over = baseline_total > held_budget ? baseline_total - held_budget : 0;
                return held_budget;
            }
            *this = {};
            return UINT64_MAX;
        }
        if (over > last_over) {
            last_over = over;
            const uint64_t cut = baseline_total > over ? baseline_total - over : 0;
            const uint64_t floored = cut > floor_bytes ? cut : floor_bytes;
            held_budget = held_budget < floored ? held_budget : floored;
        }
        return held_budget;
    }
    /// A look that could not be read: an entry under way starts again (its short looks are no longer in a row), and a hold
    /// left max_failed looks without one ends. true: it ended
    constexpr bool failed(int max_failed = kFailedMax) {
        short_in_a_row = 0;
        if (!active || ++failed_in_a_row < max_failed) return false;
        *this = {};
        return true;
    }
};

} // namespace ram_pressure
