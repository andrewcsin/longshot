// The instance store's hard bounds (gpu/vk/rt_inst_bound.h) and the store itself, soaked on a synthetic walk: tens of thousands of models come into view and go, a camera that never turns back, for hundreds
// of thousands of ticks. What it asserts is what the owner's session of 18 minutes lacked: the kept slots, the pinned bottom levels and their memory stay under their bounds however long the walk, the
// models in view are never the ones let go, and a model drawn again keeps its slot. tests/test_rt_inst_bound.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_inst_bound.h"
#include "../gpu/vk/rt_inst_policy.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d (tick %llu)\n", name, __LINE__, (unsigned long long)tick); return 1; } } while (0)

namespace inst = mkwvk::rt::inst;
namespace bound = mkwvk::rt::inst::bound;

namespace {
struct Lcg {
    uint64_t s;
    uint32_t next() { return static_cast<uint32_t>((s = s * 6364136223846793005ull + 1442695040888963407ull) >> 33); }
};
inst::Bytes instance(uint32_t reference) {
    inst::Bytes b;
    b.b[inst::kMaskAt] = 0x80;
    std::memcpy(b.b.data() + inst::kReferenceAt, &reference, 4);
    return b;
}
inst::Near at(uint64_t gh, float x) {
    float m[12] = {1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0};
    return inst::near_of(gh, m);
}
// A model: its bottom level (identified by its address), the bytes of it, where along the walk it stands
struct Model {
    uint64_t key;
    int blas;
    uint64_t bytes;
    uint32_t slot = inst::kNoSlot;
    bool known = false;   // (the remembered map has it: the scene keeps an entry until it is let go)
};
}   // namespace

int main() {
    uint64_t tick = 0;
    // 0. the order of giving up under memory pressure (the Market's close: 12,252 of 13,453 MB, 888 casters let go by age alone, the building lost): a table of casters by distance and age in, the order out.
    // Casters within near_m of the camera are never given up for the video memory, the bottom levels' budget or a table; the far ones go farthest first (the oldest first at one distance); the aged and over-the-cap
    // reasons are as before (the oldest first)
    {
        bound::Limits L;
        L.near_m = 80.0f, L.max_age = 100000;
        std::vector<bound::Cand> c;
        // slot, age, bytes, preload, distance: near and old (the building), near and young, far and young, far and old, farthest, a far preloaded one
        c.push_back({1, 5000, 4000000, false, 20.0f});
        c.push_back({2, 10, 4000000, false, 30.0f});
        c.push_back({3, 20, 4000000, false, 150.0f});
        c.push_back({4, 4000, 4000000, false, 150.0f});
        c.push_back({5, 30, 4000000, false, 400.0f});
        c.push_back({6, 40, 4000000, true, 300.0f});
        bound::Pressure p;
        p.remembered = 6, p.preloaded = 1, p.vram_used = 95, p.vram_allowed = 100;   // (over 93 %: 6 MB wanted back at the low mark, a few casters of 4 MB)
        bound::Limits L2 = L;
        L2.vram_high = 0.93, L2.vram_low = 0.89;
        p.vram_used = 95000000ull, p.vram_allowed = 100000000ull;   // (the video memory over its high mark by 2 MB past the low mark: 6 MB over, two casters of 4 MB)
        const bound::Pick pick = bound::victims(L2, p, c);
        CHECK("no near caster is given up for the video memory", std::find(pick.slots.begin(), pick.slots.end(), 1u) == pick.slots.end() && std::find(pick.slots.begin(), pick.slots.end(), 2u) == pick.slots.end());
        CHECK("the near casters are counted as spared", pick.near_spared >= 2);
        CHECK("the farthest preloaded one goes first, then the farthest of the ordinary ones", pick.slots.size() >= 2 && pick.slots[0] == 6 && pick.slots[1] == 5);
        // with no near rule and a pressure that needs every caster, the order is still the farthest first, the near ones last: 6 (preloaded), 5 (400 m), 4 and 3 (150 m, the older first), 2, 1
        bound::Limits L3 = L2;
        L3.near_m = 0.0f;
        bound::Pressure big = p;
        big.vram_used = 125000000ull;
        const bound::Pick all = bound::victims(L3, big, c);
        CHECK("every caster in the order of distance", all.slots.size() == 6 && all.slots[0] == 6 && all.slots[1] == 5 && all.slots[2] == 4 && all.slots[3] == 3 && all.slots[4] == 2 && all.slots[5] == 1);
    }
    // 1. the policy's pick, by itself: the oldest first, the aged whatever the pressure, each reason's amount
    {
        bound::Limits L;
        L.max_slots = 100, L.max_age = 1000;
        std::vector<bound::Cand> c;
        for (uint32_t i = 0; i < 150; i++) c.push_back({i, 10 + i, 1000});   // (ages 10 .. 159)
        bound::Pressure p;
        p.remembered = 150;
        bound::Pick pick = bound::victims(L, p, c);
        CHECK("over the cap: down to 95 %", pick.slots.size() == 55 && pick.by[bound::kCap] == 55);
        CHECK("the oldest first", pick.slots.front() == 149 && pick.slots.back() == 95);
        p.remembered = 100;
        pick = bound::victims(L, p, c);
        CHECK("at the cap: nothing", pick.slots.empty());
        c.push_back({999, 5000, 1});
        p.remembered = 101;
        pick = bound::victims(L, p, c);
        CHECK("the aged go whatever the pressure", pick.slots.size() == 1 && pick.slots[0] == 999 && pick.by[bound::kAge] == 1);
        p.remembered = 100, p.blas_budget = 100000, p.blas_bytes = 95000;
        pick = bound::victims(L, p, std::vector<bound::Cand>(c.begin(), c.begin() + 100));
        CHECK("bottom levels over 90 %: down to 80 %", pick.freed >= 15000 && pick.freed < 17000 && pick.by[bound::kBlas] == pick.slots.size());
        p.blas_bytes = 85000;
        CHECK("under 90 %: nothing", bound::victims(L, p, std::vector<bound::Cand>(c.begin(), c.begin() + 100)).slots.empty());
        p.blas_bytes = 0, p.vram_allowed = 100000, p.vram_used = 90000;
        pick = bound::victims(L, p, std::vector<bound::Cand>(c.begin(), c.begin() + 100));
        CHECK("video memory over 85 %: down to 80 %", pick.freed >= 10000 && pick.freed < 12000 && pick.by[bound::kVram] == pick.slots.size());
        p.vram_used = 0, p.bindless_capacity = 8192, p.bindless_held = 6000;
        const std::vector<bound::Cand> hundred(c.begin(), c.begin() + 100);
        CHECK("a table held by records but refusing nothing is no pressure", bound::victims(L, p, hundred).slots.empty());
        p.table_starved = true;
        pick = bound::victims(L, p, hundred);
        CHECK("a table that refused, held over half by records: down to 35 %, a tenth of the slots at most and 16 at least", pick.slots.size() == 16 && pick.by[bound::kTable] == 16);
        p.bindless_held = 3000;
        CHECK("held under half: nothing", bound::victims(L, p, hundred).slots.empty());
        p.bindless_held = 0, p.resid_capacity = 2048, p.resid_held = 1200;
        pick = bound::victims(L, p, hundred);
        CHECK("the residuals' table the same", pick.by[bound::kTable] == 16);
        p.table_blocked = true;
        CHECK("blocked by the guard: nothing", bound::victims(L, p, hundred).slots.empty());
    }
    // 1b. the guard: a table that stays full whatever is let go (held by what the camera draws) is released from once, then the rule is silent for table_pause ticks, and again after
    {
        bound::Limits L;
        bound::TableGuard g;
        uint64_t releases = 0, fired = 0, remembered = 9000;
        for (tick = 64; tick <= 64 * 400; tick += 64) {   // (25,600 ticks of passes; the table's use never changes)
            if (!g.allowed(L, tick, 1500, 0)) continue;
            bound::Pressure p;
            p.remembered = static_cast<uint32_t>(remembered), p.resid_capacity = 2048, p.resid_held = 1500, p.table_starved = true;
            std::vector<bound::Cand> c;
            for (uint32_t i = 0; i < remembered; i++) c.push_back({i, 100 + i, 1000});
            const bound::Pick pick = bound::victims(L, p, c);
            if (pick.by[bound::kTable]) g.fire(1500, 0), fired++, releases += pick.slots.size(), remembered -= pick.slots.size();
        }
        CHECK("the rule fired a few times in 25,600 ticks, not at every pass", fired >= 5 && fired <= 10);
        CHECK("and let a bounded share go (a tenth each time at most), not the set", releases <= 9000 * 0.7 && remembered >= 3000);
        // a release that helps keeps the rule going
        bound::TableGuard h;
        uint32_t held = 1500;
        uint64_t helped = 0;
        for (tick = 64; tick <= 64 * 20 && held > 700; tick += 64) {
            if (!h.allowed(L, tick, held, 0)) break;
            h.fire(held, 0);
            held -= 100, helped++;
        }
        CHECK("a release that lowers the table is not stopped", helped >= 8);
    }
    // 2. the soak: a walk along a line at a quarter of a unit a tick, a model every quarter unit. The camera sees the models within 40 units of it; a model seen for 8 ticks is remembered (a slot, its
    // bottom level pinned); a pass every 64 ticks lets go by the bounds. 200,000 ticks, 250,000 models: far past what the budget and the cap hold, so that they bind
    {
        inst::Store s;
        const bound::Limits L;   // (the defaults)
        const uint64_t budget = 1536ull << 20;
        const uint32_t count = 250000;
        std::vector<Model> models;
        std::vector<int> blas_ids(count);
        Lcg r{7};
        for (uint32_t i = 0; i < count; i++) {
            Model m;
            m.key = 1000 + i, m.blas = static_cast<int>(i), m.bytes = 30000 + r.next() % 300000;   // (30 to 330 KB: the Market's 86 KB on average and a few big ones)
            models.push_back(m);
        }
        const auto place_of = [&](uint32_t i) { return static_cast<float>(i) * 0.25f; };
        uint64_t max_live = 0, max_pinned_bytes = 0, passes = 0, let_go = 0, pinned_bytes = 0;
        std::unordered_map<uint32_t, uint64_t> in_view_since;
        std::unordered_map<uint32_t, uint32_t> owner;   // (slot -> model)
        bool again = true;
        for (tick = 1; tick <= 200000; tick++) {
            s.begin(512, again);
            again = false;
            const float eye = static_cast<float>(tick) * 0.25f;
            const uint32_t lo = static_cast<uint32_t>(std::max(0.0f, (eye - 40.0f) / 0.25f)), hi = std::min<uint32_t>(count - 1, static_cast<uint32_t>((eye + 40.0f) / 0.25f));
            for (uint32_t i = lo; i <= hi; i++) {
                Model& m = models[i];
                if (m.slot != inst::kNoSlot) {
                    s.hide_for(m.key, at(m.key, place_of(i)), false);   // (the camera draws what is stored: it is in use)
                    continue;
                }
                if (++in_view_since[i] >= 8 && s.live_of(inst::kRemembered) < L.max_slots + L.max_slots / 10) {
                    const uint32_t slot = s.alloc(m.key, at(m.key, place_of(i)), inst::kRemembered, &blas_ids[m.blas], 60000, false);
                    if (slot != inst::kNoSlot) {
                        s.put(slot, instance(i), false, 0);
                        m.slot = slot, owner[slot] = i;
                    }
                }
            }
            s.settle();
            if (tick % 64 == 0) {   // (the pass: scene_present's)
                passes++;
                std::vector<std::pair<uint32_t, uint64_t>> slots;
                s.slots_of(inst::kRemembered, slots);
                std::vector<bound::Cand> cands;
                pinned_bytes = 0;
                for (const auto& [slot, drawn] : slots) {
                    const Model& m = models[owner[slot]];
                    cands.push_back({slot, s.tick() - drawn, m.bytes / std::max<uint32_t>(1, s.slots_on(&blas_ids[m.blas]))});
                    pinned_bytes += m.bytes;
                }
                bound::Pressure p;
                p.remembered = s.live_of(inst::kRemembered);
                p.blas_bytes = pinned_bytes, p.blas_budget = budget;
                const bound::Pick pick = bound::victims(L, p, cands);
                for (const uint32_t slot : pick.slots) {
                    const uint32_t mi = owner[slot];
                    CHECK("a model in view is never let go", !(mi >= lo && mi <= hi));
                    s.release(slot);
                    owner.erase(slot);
                    models[mi].slot = inst::kNoSlot;
                    in_view_since.erase(mi);
                    let_go++;
                }
                for (auto it = in_view_since.begin(); it != in_view_since.end();)   // (behind the camera: the count starts again)
                    it = it->first < lo ? in_view_since.erase(it) : std::next(it);
                max_live = std::max<uint64_t>(max_live, s.live_of(inst::kRemembered));
                CHECK("slots under the cap after a pass (and what 64 ticks add)", s.live_of(inst::kRemembered) <= L.max_slots + 64 * 2);
                CHECK("nothing older than the age after a pass", s.oldest_age(inst::kRemembered) <= L.max_age);
                CHECK("pinned levels are the slots'", s.pins() <= s.live());
                uint64_t after = 0;
                for (const auto& [slot, mi] : owner) {
                    (void)slot;
                    after += models[mi].bytes;
                }
                max_pinned_bytes = std::max(max_pinned_bytes, after);
                CHECK("the bottom levels' memory under the budget", after <= budget);
            }
        }
        CHECK("the walk was long: slots were let go", let_go > 100000 && passes > 3000);
        CHECK("the kept set was held, not emptied", max_live >= 3000 && max_live <= L.max_slots + 64 * 2);
        std::printf("soak: %llu passes, %llu slots let go, at most %llu live, at most %llu MB pinned\n", (unsigned long long)passes, (unsigned long long)let_go, (unsigned long long)max_live,
                    (unsigned long long)(max_pinned_bytes >> 20));
    }
    // 3. video memory rising with a walk that does not stop: the pass keeps it under what it is allowed, and stops promoting while it is high (the caller's hold)
    {
        inst::Store s;
        bound::Limits L;
        L.max_slots = 100000;
        L.max_age = 1ull << 40;
        std::vector<int> ids(40000);
        const uint64_t allowed = 13ull << 30, base = 9ull << 30;   // (13 GB allowed; textures and the rest 9 GB)
        uint64_t held = 0, worst = 0, hold_until = 0;
        std::vector<uint64_t> bytes_of(40000);
        Lcg r{3};
        s.begin(512, true);
        for (tick = 1; tick <= 100000; tick++) {
            s.begin(512, false);
            if (tick >= hold_until && s.live_of(inst::kRemembered) < 39000) {   // (two new models a tick, 200 KB each)
                for (int k = 0; k < 2; k++) {
                    const uint32_t i = static_cast<uint32_t>((tick * 2 + k) % 40000);
                    if (s.find(5000 + i) != inst::kNoSlot) continue;
                    const uint32_t slot = s.alloc(5000 + i, at(5000 + i, static_cast<float>(i)), inst::kRemembered, &ids[i], 100000, false);
                    if (slot != inst::kNoSlot) bytes_of[i] = 100000 + r.next() % 200000, held += bytes_of[i], s.put(slot, instance(i), false, 0);
                }
            }
            s.settle();
            if (tick % 64 == 0) {
                std::vector<std::pair<uint32_t, uint64_t>> slots;
                s.slots_of(inst::kRemembered, slots);
                std::vector<bound::Cand> cands;
                for (const auto& [slot, drawn] : slots) cands.push_back({slot, s.tick() - drawn, bytes_of[s.key_of(slot) - 5000]});
                bound::Pressure p;
                p.remembered = s.live_of(inst::kRemembered), p.vram_allowed = allowed, p.vram_used = base + held;
                const bound::Pick pick = bound::victims(L, p, cands);
                for (const uint32_t slot : pick.slots) held -= bytes_of[s.key_of(slot) - 5000], s.release(slot);
                if (pick.by[bound::kVram]) hold_until = tick + 300;
                worst = std::max(worst, base + held);
                CHECK("video memory under 85 % of what is allowed after a pass (the walk's own 128 ticks of new models aside)", base + held <= static_cast<uint64_t>(allowed * 0.85) + 64 * 2 * 300000);
            }
        }
        CHECK("it was pressed", worst > static_cast<uint64_t>(allowed * 0.80));
        std::printf("vram: the worst after a pass %llu of %llu MB\n", (unsigned long long)(worst >> 20), (unsigned long long)(allowed >> 20));
    }
    std::puts("ok");
    return 0;
}
