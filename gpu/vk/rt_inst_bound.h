// The instance store's hard bounds (docs/ray-tracing.md, Persistent instances, The bounds; vk_rt_scene_inst.inc applies them, tests/test_rt_inst_bound.cpp soaks them). A kept instance pins
// its bottom level, so #727's idle rule (900 frames) and the budget never take it: with nothing else the kept set, the bottom levels and the video memory grow for as long as the camera walks into
// models it has not drawn before (a session of 18 minutes in the Market: 13,700 slots, 25,000 bottom levels, 12.1 of 13.6 GB, the machine stopped). Each rule here picks slots of REMEMBERED
// models to let go (the static shadow map's casters are the area's and go with it), the least recently drawn first; the scene releases them, takes them out of its map of remembered models (they come
// again only when the camera draws them for eight frames) and drops their bottom levels. Nothing of Vulkan or the game here.
//   age         a slot not drawn for max_age ticks goes, whatever the pressure
//   cap         more than max_slots remembered slots: down to 95 % of it
//   bottom levels  over blas_high of the budget: down to blas_low of it (the bytes of each slot's levels, shared ones divided)
//   video memory   over vram_high of what the driver allows: down to vram_low of it
//   bindless table or residuals' table  over table_high full (what the hit records keep in use): 5 % of the remembered slots, at least 16, a pass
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
    double table_high = 0.75;
};

struct Pressure {
    uint32_t remembered = 0;
    uint64_t blas_bytes = 0, blas_budget = 0;
    uint64_t vram_used = 0, vram_allowed = 0;   // (0 allowed: not known)
    uint32_t bindless_used = 0, bindless_capacity = 0, resid_used = 0, resid_capacity = 0;
};

enum Reason : uint8_t { kAge, kCap, kBlas, kVram, kTable, kReasons };
inline const char* name(Reason r) {
    static const char* const n[kReasons] = {"too old", "over the cap", "bottom levels over the budget", "video memory over what is allowed", "a table full of what the records keep"};
    return n[r];
}

struct Cand {
    uint32_t slot;
    uint64_t age;     // (ticks since the camera drew it)
    uint64_t bytes;   // (what letting it go frees: its bottom level's, divided among the slots that hold it)
};

struct Pick {
    std::vector<uint32_t> slots;
    uint32_t by[kReasons]{};
    uint64_t freed = 0;
};

/// The slots to let go now, oldest first
inline Pick victims(const Limits& L, const Pressure& p, std::vector<Cand> cands) {
    Pick out;
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.age != b.age ? a.age > b.age : a.slot < b.slot; });
    // (what is needed besides the old ones: slots, bytes of bottom levels, bytes of video memory, slots for a table)
    int64_t over_slots = 0, over_bytes = 0, over_vram = 0;
    int64_t table_slots = 0;
    uint32_t aged = 0;
    for (const Cand& c : cands) aged += c.age > L.max_age;
    const int64_t kept = static_cast<int64_t>(p.remembered) - aged;
    if (kept > static_cast<int64_t>(L.max_slots)) over_slots = kept - static_cast<int64_t>(L.max_slots * 0.95);
    if (p.blas_budget && static_cast<double>(p.blas_bytes) > L.blas_high * static_cast<double>(p.blas_budget))
        over_bytes = static_cast<int64_t>(p.blas_bytes) - static_cast<int64_t>(L.blas_low * static_cast<double>(p.blas_budget));
    if (p.vram_allowed && static_cast<double>(p.vram_used) > L.vram_high * static_cast<double>(p.vram_allowed))
        over_vram = static_cast<int64_t>(p.vram_used) - static_cast<int64_t>(L.vram_low * static_cast<double>(p.vram_allowed));
    const auto full = [&](uint32_t used, uint32_t capacity) { return capacity && static_cast<double>(used) > L.table_high * capacity; };
    if (full(p.bindless_used, p.bindless_capacity) || full(p.resid_used, p.resid_capacity)) table_slots = std::max<int64_t>(16, p.remembered / 20);
    for (const Cand& c : cands) {
        Reason why;
        if (c.age > L.max_age) why = kAge;
        else if (over_slots > 0) why = kCap;
        else if (over_vram > 0) why = kVram;
        else if (over_bytes > 0) why = kBlas;
        else if (table_slots > 0) why = kTable;
        else break;
        out.slots.push_back(c.slot);
        out.by[why]++;
        out.freed += c.bytes;
        over_slots--, table_slots--;
        over_bytes -= static_cast<int64_t>(c.bytes), over_vram -= static_cast<int64_t>(c.bytes);
    }
    return out;
}

}   // namespace mkwvk::rt::inst::bound
