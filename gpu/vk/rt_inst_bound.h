// The instance store's hard bounds (docs/ray-tracing.md, Persistent instances, The bounds; vk_rt_scene_inst.inc applies them, tests/test_rt_inst_bound.cpp soaks them). A kept instance pins
// its bottom level, so #727's idle rule (900 frames) and the budget never take it: with nothing else the kept set, the bottom levels and the video memory grow for as long as the camera walks into
// models it has not drawn before (a session of 18 minutes in the Market: 13,700 slots, 25,000 bottom levels, 12.1 of 13.6 GB, the machine stopped). Each rule here picks slots of REMEMBERED
// models to let go (the static shadow map's casters are the area's and go with it), the least recently drawn first; the scene releases them, takes them out of its map of remembered models (they come
// again only when the camera draws them for eight frames) and drops their bottom levels. Nothing of Vulkan or the game here.
//   age         a slot not drawn for max_age ticks goes, whatever the pressure
//   cap         more than max_slots remembered slots: down to 95 % of it
//   bottom levels  over blas_high of the budget: down to blas_low of it (the bytes of each slot's levels, shared ones divided)
//   video memory   over vram_high of what the driver allows: down to vram_low of it
//   tables      the bindless table and the residuals' table: what the hit records keep in use. Only what kept records ALONE hold counts (a slot or an entry no draw asked for in the last 8 or 2 frames:
//               what letting the slots go frees; a table that is "full" of entries a draw or the idle rule can take is not pressure), only while a table refused something since the last pass, only above
//               table_high of the capacity, down to table_low; and never again for table_pause ticks after a pass whose release did not lower what they hold (TableGuard): they are held by what the
//               camera draws, and the remembered set would be eaten for nothing
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace mkwvk::rt::inst::bound {

struct Limits {
    uint32_t max_slots = 9000;      // (remembered slots: the Market's square held 8,283 on the old path in a minute)
    uint64_t max_age = 9000;        // (ticks: 2.5 minutes at 60 frames, 10 at 15, which the 18-minute walk's frame rate was)
    double blas_high = 0.90, blas_low = 0.80;
    double vram_high = 0.85, vram_low = 0.80;
    double table_high = 0.50, table_low = 0.35;
    uint32_t max_preload = 9000;    // (the preload set's own cap: remembered models marked as the area's, keepall=1; they are not aged and do not count in max_slots)
    float near_m = 0;               // (metres: a remembered model nearer the camera than this is never let go for the bottom levels' budget, the video memory or a table; 0: none. The order under pressure, vk_rt_scene_inst.inc: what is not in the ray scene, idle textures, the FAR casters by distance, the near ones never)
    uint64_t table_pause = 3000;    // (ticks the table rule is silent after a pass that did not lower what the records hold)
};

struct Pressure {
    uint32_t remembered = 0;
    uint32_t preloaded = 0;   // (of them, the ones marked as the preload set)
    uint64_t blas_bytes = 0, blas_budget = 0;
    uint64_t vram_used = 0, vram_allowed = 0;   // (0 allowed: not known)
    uint32_t bindless_held = 0, bindless_capacity = 0, resid_held = 0, resid_capacity = 0;   // (held by kept records alone)
    bool table_starved = false;   // (a table refused something since the last pass: a slot or an entry was wanted and none could be had)
    bool table_blocked = false;   // (TableGuard: the last pass's release did not help)
};

enum Reason : uint8_t { kAge, kCap, kBlas, kVram, kTable, kReasons };
inline const char* name(Reason r) {
    static const char* const n[kReasons] = {"too old", "over the cap", "bottom levels over the budget", "video memory over what is allowed", "a table held by what the records keep"};
    return n[r];
}

struct Cand {
    uint32_t slot;
    uint64_t age;     // (ticks since the camera drew it)
    uint64_t bytes;   // (what letting it go frees: its bottom level's, divided among the slots that hold it)
    bool preload = false;   // (of the preload set: not aged, its own cap, the first let go for the memory)
    float dist = 1e9f;      // (metres from the camera: a model whose distance is not known counts as distant)
};

struct Pick {
    std::vector<uint32_t> slots;
    uint32_t by[kReasons]{};
    uint64_t freed = 0;
    uint32_t near_spared = 0;   // (candidates a pressure rule would have taken that are nearer than Limits::near_m: kept)
};

/// The table rule's memory between passes: it fired, and what the records held then; the next pass sees whether the release helped
struct TableGuard {
    bool fired = false;
    uint32_t resid = 0, bindless = 0;
    uint64_t blocked_until = 0;
    /// Before a pass: whether the table rule may fire. A rule that fired at the pass before and left what the records hold the same or more is silenced for L.table_pause ticks
    bool allowed(const Limits& L, uint64_t tick, uint32_t resid_now, uint32_t bindless_now) {
        if (fired) {
            fired = false;
            if (resid_now >= resid && bindless_now >= bindless) blocked_until = tick + L.table_pause;
        }
        return tick >= blocked_until;
    }
    void fire(uint32_t resid_now, uint32_t bindless_now) { fired = true, resid = resid_now, bindless = bindless_now; }
};

/// The slots to let go now, oldest first
inline Pick victims(const Limits& L, const Pressure& p, std::vector<Cand> cands) {
    Pick out;
    const auto older = [](const Cand& a, const Cand& b) { return a.age != b.age ? a.age > b.age : a.slot < b.slot; };
    // (the preload set apart: not aged and not in the ordinary cap; its own cap; and, for the memory the bottom levels, the video memory and the tables, let go before the ordinary ones, the oldest first)
    std::vector<Cand> pre, ord;
    for (const Cand& c : cands) (c.preload ? pre : ord).push_back(c);
    std::sort(pre.begin(), pre.end(), older);
    std::sort(ord.begin(), ord.end(), older);
    // (what is needed besides the old ones: slots, bytes of bottom levels, bytes of video memory, slots for a table)
    int64_t over_slots = 0, over_pre = 0, over_bytes = 0, over_vram = 0;
    int64_t table_slots = 0;
    uint32_t aged = 0;
    for (const Cand& c : ord) aged += c.age > L.max_age;
    const int64_t ordinary = std::max<int64_t>(0, static_cast<int64_t>(p.remembered) - static_cast<int64_t>(p.preloaded));
    const int64_t kept = ordinary - aged;
    if (kept > static_cast<int64_t>(L.max_slots)) over_slots = kept - static_cast<int64_t>(L.max_slots * 0.95);
    if (p.preloaded > L.max_preload) over_pre = static_cast<int64_t>(p.preloaded) - static_cast<int64_t>(L.max_preload * 0.95);
    if (p.blas_budget && static_cast<double>(p.blas_bytes) > L.blas_high * static_cast<double>(p.blas_budget))
        over_bytes = static_cast<int64_t>(p.blas_bytes) - static_cast<int64_t>(L.blas_low * static_cast<double>(p.blas_budget));
    if (p.vram_allowed && static_cast<double>(p.vram_used) > L.vram_high * static_cast<double>(p.vram_allowed))
        over_vram = static_cast<int64_t>(p.vram_used) - static_cast<int64_t>(L.vram_low * static_cast<double>(p.vram_allowed));
    if (p.table_starved && !p.table_blocked) {
        const auto over = [&](uint32_t held, uint32_t capacity) {
            return capacity && static_cast<double>(held) > L.table_high * capacity ? static_cast<int64_t>(held) - static_cast<int64_t>(L.table_low * capacity) : 0;
        };
        table_slots = std::max(over(p.bindless_held, p.bindless_capacity), over(p.resid_held, p.resid_capacity));
        if (table_slots > 0) table_slots = std::clamp<int64_t>(table_slots, 16, std::max<int64_t>(16, p.remembered / 10));
    }
    const auto take = [&](const Cand& c, Reason why) {
        out.slots.push_back(c.slot);
        out.by[why]++;
        out.freed += c.bytes;
        over_bytes -= static_cast<int64_t>(c.bytes), over_vram -= static_cast<int64_t>(c.bytes), table_slots--;
    };
    const auto is_near = [&](const Cand& c) { return L.near_m > 0 && c.dist < L.near_m; };
    for (const Cand& c : pre) {
        Reason why;
        if (over_pre > 0) why = kCap, over_pre--;
        else if (over_vram > 0) why = kVram;
        else if (over_bytes > 0) why = kBlas;
        else if (table_slots > 0) why = kTable;
        else break;
        if (why != kCap && is_near(c)) {   // (a near model is never let go for the memory or a table)
            out.near_spared++;
            continue;
        }
        take(c, why);
    }
    std::vector<Cand> distant;   // (what the memory rules take, the farthest first, the oldest then the biggest first among the same distance (a distance not known: the oldest first, as before): the ones too old and over the cap are the oldest first as before)
    for (const Cand& c : ord) {
        Reason why;
        if (c.age > L.max_age) why = kAge;
        else if (over_slots > 0) why = kCap;
        else {
            if (over_vram > 0 || over_bytes > 0 || table_slots > 0) {
                if (is_near(c)) out.near_spared++;
                else distant.push_back(c);
            }
            continue;
        }
        over_slots--;
        take(c, why);
    }
    std::sort(distant.begin(), distant.end(), [](const Cand& a, const Cand& b) { return a.dist != b.dist ? a.dist > b.dist : a.age != b.age ? a.age > b.age : a.bytes != b.bytes ? a.bytes > b.bytes : a.slot < b.slot; });
    for (const Cand& c : distant) {
        Reason why;
        if (over_vram > 0) why = kVram;
        else if (over_bytes > 0) why = kBlas;
        else if (table_slots > 0) why = kTable;
        else break;
        take(c, why);
    }
    return out;
}

}   // namespace mkwvk::rt::inst::bound
