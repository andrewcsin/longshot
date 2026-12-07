// (longshot) The memory lines at each map load (vk_texture.cpp load_frame). A report of a PC killed going from one map to
// another had no figures from the change itself: the memory lines come every 600 presents, and a kill seconds after the
// change left none. The game's loading flag (MkwVkHost game_load_state, version 101), read once a present, gives a load's
// edges; at each, and every 5 s while it runs, the renderer logs what the process and the system hold, and after it, a line
// for the arrival: the least RAM available, the most memory held and the slowest present of the seconds after the load.
//
// Pure: no Vulkan, no clock and no OS call of its own (load_frame reads them). tests/load_memory_test.cpp drives it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace mkwvk::load_memory {

enum class Edge { none, start, during, end, settled };

// (while a load runs, its figures this often: a process killed in the middle of one leaves figures at most this old)
inline constexpr int64_t kDuringEveryMs = 5000;
inline constexpr uint32_t kDuringMax = 12;   // (and at most this many such lines a load)
// (the arrival: this long after a load's end, where the logs show the peak: the first status block after the map's line)
inline constexpr int64_t kSettleMs = 10000;

/// A load's phases from the flag, one step a present. A load starts when the flag rises and ends when it falls; its arrival's
/// window then runs kSettleMs, and closes early (cut) when the next load starts first.
struct Phase {
    bool loading = false, window = false;
    bool cut = false;      // (the last start closed the arrival's window of the load before: its line is due first)
    bool same_map = false; // (this load's maps, from and to, are one: a reload. load_frame sets it at the start)
    uint32_t n = 0;        // (loads seen: the one running or the last)
    uint32_t during = 0;   // (this load's lines while it runs)
    int64_t start_ms = 0, end_ms = 0, said_ms = 0;

    Edge step(bool flag, int64_t now_ms) {
        cut = false;
        if (flag && !loading) {
            cut = window;
            loading = true, window = false, n++, during = 0, start_ms = said_ms = now_ms;
            return Edge::start;
        }
        if (flag) {
            if (during < kDuringMax && now_ms - said_ms >= kDuringEveryMs) {
                during++, said_ms = now_ms;
                return Edge::during;
            }
            return Edge::none;
        }
        if (loading) {
            loading = false, window = true, end_ms = now_ms;
            return Edge::end;
        }
        if (window && now_ms - end_ms >= kSettleMs) {
            window = false;
            return Edge::settled;
        }
        return Edge::none;
    }
    bool active() const { return loading || window; }
};

/// (longshot, the map-change proposal 03's step 4) Whether the textures' eviction pass (vk_texture.cpp texture_frame) runs at
/// this present for a load, besides its own every 10th (dead_targets::pass_due): at every present while the game loads, whose
/// frames are light, and at every kArrivalPassEvery-th in the arrival's window. Every 10th only, an arrival at 1-2 fps had its
/// passes 5-10 s apart while the new area's textures came in over the old one's: 857 + 588 textures evicted for the budget and
/// a 2.1 s frame in a 780M's first 20 s in the Market. The 3 is a guess, to be measured: ordering ~2,000 textures costs ~0.3 ms
inline constexpr uint64_t kArrivalPassEvery = 3;
/// A load's hand in the renderer's memory (the passes above, the staging arenas and texture blocks kept, the compaction's start
/// held, the release below) ends once it has lasted kActMaxMs: a loading flag stuck on would keep it for good (found by the cold
/// review, 2026-12-07). Its lines go on: acting is what the passes see (load_seen), the lines keep the phase as it is
inline constexpr int64_t kActMaxMs = 60000;
inline Phase acting(Phase p, int64_t now_ms) {
    if (p.loading && now_ms - p.start_ms >= kActMaxMs) p.loading = p.window = false;
    return p;
}
inline bool load_pass_due(const Phase& p, uint64_t present) {
    return p.loading || (p.window && present % kArrivalPassEvery == 0);
}

// ---- the old area let go during the loading screen (the map-change proposal 03's step 5) ----
// The new area's textures came in over the old one's at the arrival, in its slow frames: a Radeon 890M held 2530 -> 3252 MB of
// textures against a 2560 MB budget going into the Market, and hung. While the game loads, the textures it left behind go down to
// a target that leaves the arrival room, in the loading screen's light frames.

/// Left behind by a load: unused since it began, and made before it (the new area's, prepared ahead, stay)
inline bool left_behind(uint64_t last_frame, uint64_t first_seen, uint64_t start_present) {
    return last_frame < start_present && first_seen < start_present;
}
/// Wanted only where the arrival would press: an integrated GPU, the RAM hold on, VRAM near what the driver allows at the
/// start (the arbiter's level 1 or more), or the last arrival of this run evicted for the budget; and not for a reload of the
/// same map
inline bool release_wanted(bool integrated, bool ram_pressed, int level, bool last_arrival_evicted, bool same_map) {
    return !same_map && (integrated || ram_pressed || level >= 1 || last_arrival_evicted);
}
/// The room an arrival needs: the most texture bytes an arrival of this run has made, half the budget before the first, at most
/// three quarters of it
inline uint64_t arrival_room(uint64_t budget, uint64_t learned) { return std::min(learned ? learned : budget / 2, budget / 4 * 3); }
/// What the old area's textures go down to: the lower of the budget now and the lowest the last arrival saw (the driver's
/// allowance falls at arrivals), less the room; 512 MB at least
inline constexpr uint64_t kReleaseFloor = 512ull << 20;
inline uint64_t release_to(uint64_t budget_now, uint64_t last_arrival_budget, uint64_t room) {
    const uint64_t b = last_arrival_budget ? std::min(budget_now, last_arrival_budget) : budget_now;
    return std::max(b > room ? b - room : 0, kReleaseFloor);
}
/// At most this much chosen for it in one present: half the reaper's cap, and no more than the room its queue has now (past the
/// cap an image is destroyed on the replay thread). The passes run at every present, and a reaper slower than half its cap a
/// present (NVIDIA destroys an image in ~1 ms) would fill the queue with the shares of the presents before (the cold review,
/// 2026-12-07). The dead list hands the chosen over once the GPU is done with them, so the queue's room trails by a few presents
inline uint64_t per_present(uint64_t reap_cap, uint64_t reap_held) {
    return std::min(reap_cap / 2, reap_cap - std::min(reap_cap, reap_held));
}
/// The eviction pass has done what the load asks: no target, the textures chosen so far bring them down to it (or are all of
/// them), or this present's share is chosen
inline bool release_met(uint64_t to, uint64_t total_bytes, uint64_t pending_bytes, uint64_t chosen, uint64_t cap) {
    return !to || pending_bytes >= total_bytes || total_bytes - pending_bytes <= to || chosen >= cap;
}

/// What a run has learned of its arrivals, and the target for the load under way. present() once a present before the pass;
/// saw() with each pass's budget and evicted() with what it evicted for it; target() what the left-behind textures go down to
struct Release {
    uint32_t n = 0;                // (the load it is for)
    bool wanted = false;           // (release_wanted at that load's start)
    uint64_t start_present = 0;    // (its first present: what is unused since is left behind)
    uint64_t made_at_start = 0;    // (the texture bytes made so far, then)
    uint64_t made_now = 0;         // (and at the last present)
    uint64_t learned = 0;          // (the most texture bytes an arrival of this run made, its load and its 10 s)
    uint64_t window_low = 0, last_low = 0;   // (the lowest budget the arrival under way saw; the last arrival's. 0: none)
    uint64_t window_evicted = 0;   // (textures evicted for the budget in the arrival under way)
    bool last_evicted = false;     // (the last arrival evicted for the budget)
    bool was_active = false;
    uint64_t chosen = 0, chosen_bytes = 0;   // (let go for it in this load: the line at its end)
    uint32_t learned_n = 0;        // (the load whose textures learned has counted: once a load)

    void close(uint64_t made) {
        // (a load closes twice when its flag stays on past kActMaxMs: once there, once at the end of the arrival that follows
        // when it falls. The second would count every texture made since the load began, the stuck screen's with them, and
        // learned only grows: found by the cold review, 2026-12-07. The arrival's own budget and eviction still count)
        if (learned_n != n) learned = std::max(learned, made - std::min(made, made_at_start)), learned_n = n;
        last_low = window_low, last_evicted = window_evicted > 0;
        window_low = window_evicted = 0;
    }
    void present(const Phase& p, uint64_t present, uint64_t made, bool integrated, bool ram_pressed, int level) {
        made_now = made;
        if (p.loading && p.n != n) {   // (a start: the last one's arrival, cut short or over, closed first)
            if (was_active) close(made);
            n = p.n, start_present = present, made_at_start = made, chosen = chosen_bytes = 0;
            wanted = release_wanted(integrated, ram_pressed, level, last_evicted, p.same_map);
        } else if (was_active && !p.active()) {
            close(made);
        }
        was_active = p.active();
    }
    void saw(const Phase& p, uint64_t budget) {   // (the arrival's own: the loading screen's budget is not what it meets)
        if (p.window) window_low = window_low ? std::min(window_low, budget) : budget;
    }
    void evicted(const Phase& p, uint64_t n_for_budget) {   // (the arrival's, for the budget: not what this let go)
        if (p.window) window_evicted += n_for_budget;
    }
    /// The room the arrival still wants: arrival_room less what this load has made so far, which the textures hold already (the
    /// cold review, 2026-12-07: counted in both, the loading screen let go of that much more than the arrival needs)
    uint64_t room(uint64_t budget) const {
        const uint64_t r = arrival_room(budget, learned), so_far = made_now - std::min(made_now, made_at_start);
        return r - std::min(r, so_far);
    }
    uint64_t target(const Phase& p, uint64_t budget) const {   // (0: none, in play, in the arrival, or not wanted)
        return p.loading && wanted ? release_to(budget, last_low, room(budget)) : 0;
    }
};

/// What one look found. A figure whose `*_known` is false is printed as n/a (a figure the OS or the driver would not give).
struct Figures {
    uint64_t ram_avail = 0, ram_total = 0;   // (physical RAM)
    uint64_t commit_left = 0;                // (Windows: what the system can still commit before its limit)
    uint64_t private_bytes = 0, working_set = 0;
    uint64_t vram_used = 0, vram_allowed = 0;   // (the driver's count and allowance, device-local heaps)
    uint64_t sys_used = 0, sys_budget = 0;      // (the system heaps the GPU reaches: imports, staging)
    uint64_t textures = 0, textures_n = 0, staging = 0, staging_n = 0;
    bool ram_known = false, commit_known = false, process_known = false, vram_known = false, sys_known = false;
};

/// The worst of the looks over a load and its arrival, for the arrival's line.
struct Window {
    uint64_t ram_avail_min = UINT64_MAX, private_max = 0, vram_max = 0, textures_max = 0;
    int64_t slowest_ms = 0;
    uint32_t presents = 0;
    bool ram_seen = false;

    void reset() { *this = Window{}; }
    /// A present's look (figures not known left out) and its time since the present before (negative: none)
    void add(const Figures& f, int64_t present_ms) {
        if (f.ram_known) ram_seen = true, ram_avail_min = std::min(ram_avail_min, f.ram_avail);
        if (f.process_known) private_max = std::max(private_max, f.private_bytes);
        if (f.vram_known) vram_max = std::max(vram_max, f.vram_used);
        textures_max = std::max(textures_max, f.textures);
        if (present_ms >= 0) slowest_ms = std::max(slowest_ms, present_ms);
        presents++;
    }
};

namespace detail {
inline unsigned long long mb(uint64_t b) { return (unsigned long long)(b >> 20); }
// (a figure "<used> of <total> MB" or "n/a"; buf of 48)
inline const char* pair(char* buf, size_t cap, bool known, uint64_t a, uint64_t b) {
    if (known) std::snprintf(buf, cap, "%llu of %llu MB", mb(a), mb(b));
    else std::snprintf(buf, cap, "n/a");
    return buf;
}
inline size_t done(int w, size_t cap) { return w < 0 ? 0 : std::min((size_t)w, cap - 1); }
}  // namespace detail

/// The figures' text: "RAM <avail> of <total> MB available, commit <MB> left; private <MB>, working set <MB>; VRAM <used> of
/// <allowed> MB; system heap <used> of <budget> MB; textures <MB> (<n>); staging <MB> (<n>)". Returns the characters written.
inline size_t format_figures(char* out, size_t cap, const Figures& f) {
    using detail::mb;
    if (!cap) return 0;
    char ram[48], vram[48], sys[48], commit[32], process[64];
    detail::pair(ram, sizeof ram, f.ram_known, f.ram_avail, f.ram_total);
    detail::pair(vram, sizeof vram, f.vram_known, f.vram_used, f.vram_allowed);
    detail::pair(sys, sizeof sys, f.sys_known, f.sys_used, f.sys_budget);
    if (f.commit_known) std::snprintf(commit, sizeof commit, ", commit %llu MB left", mb(f.commit_left));
    else commit[0] = 0;
    if (f.process_known) std::snprintf(process, sizeof process, "private %llu MB, working set %llu MB", mb(f.private_bytes), mb(f.working_set));
    else std::snprintf(process, sizeof process, "private n/a");
    return detail::done(std::snprintf(out, cap, "RAM %s available%s; %s; VRAM %s; system heap %s; textures %llu MB (%llu); staging %llu MB (%llu)",
                                      ram, commit, process, vram, sys, mb(f.textures), (unsigned long long)f.textures_n,
                                      mb(f.staging), (unsigned long long)f.staging_n), cap);
}

/// A load's line at an edge (start, during or end). from and to: the maps, as the game names them ("" when not read)
inline size_t format_edge(char* out, size_t cap, Edge e, const Phase& p, int64_t now_ms, const char* from, const char* to,
                          const Figures& f) {
    if (!cap) return 0;
    char figures[640];
    format_figures(figures, sizeof figures, f);
    const char* a = from && *from ? from : "?";
    const char* b = to && *to ? to : "?";
    const double s = (double)(now_ms - p.start_ms) / 1000.0;
    int w;
    if (e == Edge::start) w = std::snprintf(out, cap, "vk: memory at load %u start (%s -> %s): %s", p.n, a, b, figures);
    else if (e == Edge::during) w = std::snprintf(out, cap, "vk: memory while load %u runs (%.0f s in): %s", p.n, s, figures);
    else w = std::snprintf(out, cap, "vk: memory at load %u end (in %s after %.1f s): %s", p.n, a, s, figures);
    return detail::done(w, cap);
}

/// The arrival's line: the worst of the looks from the load's start to the window's close. `map` is where it arrived; `cut`:
/// the next load started before the window closed
inline size_t format_arrival(char* out, size_t cap, const Phase& p, uint32_t load, int64_t now_ms, const char* map,
                             const Window& w, bool cut) {
    using detail::mb;
    if (!cap) return 0;
    char ram[48];
    if (w.ram_seen) std::snprintf(ram, sizeof ram, "%llu MB", mb(w.ram_avail_min));
    else std::snprintf(ram, sizeof ram, "n/a");
    return detail::done(std::snprintf(out, cap, "vk: load %u arrival (%s, the %.1f s after its end%s): RAM available at least %s, "
                                      "private memory at most %llu MB, VRAM at most %llu MB, textures at most %llu MB; the slowest "
                                      "present %lld ms of %u", load, map && *map ? map : "?", (double)(now_ms - p.end_ms) / 1000.0,
                                      cut ? ", cut short by the next load" : "", ram, mb(w.private_max), mb(w.vram_max),
                                      mb(w.textures_max), (long long)w.slowest_ms, w.presents), cap);
}

/// The guest memory imports made so far (vk_memory.cpp memory_import_counts: each driver import, by the thread that asked it),
/// and the lookups' waits on an import under way in the background. Taken at a load's start, its end and its arrival's end, so
/// its lines say what each of the two imported, where and at what cost (the map-change proposal 04's B0): an import on the
/// game's thread stalls the game, one on the renderer's a frame, one in the background neither until a lookup waits on it.
struct Imports {
    enum Who { game, renderer, background, kWho };
    int64_t n[kWho] = {}, us[kWho] = {};
    int64_t wait_n = 0, wait_us = 0;
    Imports since(const Imports& before) const {
        Imports d;
        for (int i = 0; i < kWho; i++) d.n[i] = n[i] - before.n[i], d.us[i] = us[i] - before.us[i];
        d.wait_n = wait_n - before.wait_n, d.wait_us = wait_us - before.wait_us;
        return d;
    }
};

/// "vk: imports in load N (the 12.0 s it ran): ..." or "... in load N's arrival (the 10.0 s after its end[, cut short ...]): ..."
inline size_t format_imports(char* out, size_t cap, uint32_t load, bool arrival, double secs, bool cut, const Imports& d) {
    if (!cap) return 0;
    const auto ms = [](int64_t us) { return (double)us / 1000.0; };
    int64_t n = 0, us = 0;
    for (int i = 0; i < Imports::kWho; i++) n += d.n[i], us += d.us[i];
    return detail::done(
        std::snprintf(out, cap, "vk: imports in load %u%s (the %.1f s %s%s): %lld (%.1f ms); on the game's thread %lld (%.1f ms), "
                                "the renderer's %lld (%.1f ms), in the background %lld (%.1f ms); waits on a background import "
                                "%lld (%.1f ms)",
                      load, arrival ? "'s arrival" : "", secs, arrival ? "after its end" : "it ran",
                      cut ? ", cut short by the next load" : "", (long long)n, ms(us), (long long)d.n[Imports::game],
                      ms(d.us[Imports::game]), (long long)d.n[Imports::renderer], ms(d.us[Imports::renderer]),
                      (long long)d.n[Imports::background], ms(d.us[Imports::background]), (long long)d.wait_n, ms(d.wait_us)),
        cap);
}

}  // namespace mkwvk::load_memory
