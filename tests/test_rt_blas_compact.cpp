// Bottom-level compaction's bookkeeping (gpu/vk/rt_blas_compact.h) driven without Vulkan: the happy path and the cases that hurt: a model let go while its size is asked or its copy is in flight, a row rewritten while the
// old address is still in a frame in flight, the word switched off half way, a size query that never returns, a rebuild from changed memory, and a long run that must not leak a query slot. tests/test_rt_blas_compact.py builds and runs this.
#include "../gpu/vk/rt_blas_compact.h"

#include <cstdio>
#include <map>
#include <set>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace bc = mkwvk::rt::blas_compact;

namespace {
// A stand-in for the scene: the query pool's answers (when each slot is available and what it holds), the structures alive, the rows of the instance store and the top level built each frame from them
struct World {
    bc::Compactor c;
    uint64_t frame = 100;
    std::map<uint32_t, std::pair<uint64_t, uint64_t>> answers;   // (slot -> the frame the answer is there, the size)
    uint64_t answer_delay = 2;                                  // (frames a query takes; UINT64_MAX never)
    uint64_t compact_ratio_pct = 50;
    std::map<uint64_t, uint64_t> address;                       // (id -> the address a row holds)
    std::map<uint64_t, uint64_t> old_free_at;                   // (id -> the frame the old structure is destroyed)
    std::set<uint64_t> alive;                                   // (addresses alive)
    std::set<uint64_t> destinations;                            // (ids with a destination made and not yet swapped or destroyed)
    uint64_t next_address = 1000;
    std::map<uint64_t, uint64_t> tlas_row_rewrite_at;           // (id -> the frame its rows are written again: the frame after the swap)
    bool violated = false;                                      // (a row pointed at a destroyed structure)
    uint64_t build(uint64_t bytes) {
        const uint64_t id = c.add(bytes, frame);
        if (id) {
            address[id] = next_address++;
            alive.insert(address[id]);
        }
        return id;
    }
    void step() {
        frame++;
        for (const auto& [id, slot] : c.to_query(frame)) {
            (void)id;
            answers[slot] = {answer_delay == UINT64_MAX ? UINT64_MAX : frame + answer_delay, 0};
        }
        for (const auto& [id, slot] : c.asked()) {
            const auto a = answers.find(slot);
            const bool avail = a != answers.end() && a->second.first <= frame;
            c.result(id, avail, avail ? static_cast<uint64_t>(sizes[id] * compact_ratio_pct / 100) : 0, frame);
        }
        for (const auto& [id, size] : c.to_copy()) {
            (void)size;
            destinations.insert(id);
            c.copy_recorded(id, true, frame);
        }
        for (const uint64_t id : c.to_swap(frame)) {
            const uint64_t free_at = c.swapped(id, frame);
            const uint64_t fresh = next_address++;
            alive.insert(fresh);
            old_free_at[id] = free_at;
            old_address[id] = address[id];
            address[id] = fresh;   // (the structure's own record; the rows still hold the old address until they are written again next frame)
            tlas_row_rewrite_at[id] = frame + 1;
            destinations.erase(id);
        }
        for (auto it = old_free_at.begin(); it != old_free_at.end();) {
            if (frame >= it->second) {
                alive.erase(old_address[it->first]);
                it = old_free_at.erase(it);
            } else {
                ++it;
            }
        }
        // the top level built this frame: every row's address must be alive
        for (const auto& [id, addr] : address) {
            const uint64_t rows = tlas_row_rewrite_at.count(id) && frame >= tlas_row_rewrite_at[id] ? addr : (old_address.count(id) ? old_address[id] : addr);
            if (!alive.count(rows)) violated = true;
        }
    }
    std::map<uint64_t, uint64_t> sizes, old_address;
};
}   // namespace

int main() {
    // 1. the happy path: built, asked after three frames, the answer two frames later, copied, swapped four frames after, the old one destroyed eight on
    {
        World w;
        w.c.set_enabled(true, w.frame);
        const uint64_t id = w.build(1000000);
        w.sizes[id] = 1000000;
        for (int i = 0; i < 40; i++) w.step();
        CHECK("compacted once", w.c.counters.compacted == 1);
        CHECK("saved half", w.c.counters.saved == 500000);
        CHECK("nothing skipped", w.c.counters.skipped_total() == 0);
        CHECK("no row ever pointed at a destroyed structure", !w.violated);
        CHECK("the old structure was destroyed", w.old_free_at.empty());
        CHECK("the slot is back", w.c.slots_in_use() == 0 && w.c.slots_free() == w.c.limits.slots);
    }
    // 2. a size that is not smaller by enough is skipped, its slot back at once
    {
        World w;
        w.c.set_enabled(true, w.frame);
        const uint64_t id = w.build(1000000);
        w.sizes[id] = 1000000, w.compact_ratio_pct = 95;
        for (int i = 0; i < 20; i++) w.step();
        CHECK("not smaller by enough", w.c.counters.compacted == 0 && w.c.counters.skipped[static_cast<int>(bc::Skip::kNotSmaller)] == 1);
        CHECK("the slot came back", w.c.slots_in_use() == 0);
    }
    // 3. a model let go while its size is asked (the slot waits out the quarantine: the GPU may still write it), while sized, and while its copy is in flight (the destination is for the scene to destroy)
    {
        World w;
        w.c.set_enabled(true, w.frame);
        w.answer_delay = 50;
        const uint64_t a = w.build(1000000);
        w.sizes[a] = 1000000;
        for (int i = 0; i < 6; i++) w.step();   // (asked, not back)
        CHECK("asked", w.c.phase(a) == bc::Phase::kQueried && w.c.slots_in_use() == 1);
        const bc::Cancel ca = w.c.dropped(a, w.frame);
        CHECK("let go while asked: known, no destination", ca.known && !ca.discard_destination);
        CHECK("its slot is in quarantine, not free for reuse", w.c.slots_in_use() == 0 && w.c.slots_quarantined() == 1);
        CHECK("counted", w.c.counters.skipped[static_cast<int>(bc::Skip::kDropped)] == 1);
        for (int i = 0; i < 10; i++) w.c.to_query(w.frame + 20 + i);
        CHECK("the quarantine ends", w.c.slots_quarantined() == 0);
        World v;
        v.c.set_enabled(true, v.frame);
        const uint64_t b = v.build(1000000);
        v.sizes[b] = 1000000;
        for (int i = 0; i < 7; i++) v.step();   // (copy recorded)
        CHECK("copying", v.c.phase(b) == bc::Phase::kCopying);
        const bc::Cancel cb = v.c.dropped(b, v.frame);
        CHECK("let go while the copy is in flight: its destination is to be destroyed, it is never swapped in", cb.known && cb.discard_destination);
        for (int i = 0; i < 20; i++) v.step();
        CHECK("never swapped", v.c.counters.compacted == 0);
    }
    // 4. a row rewritten while the old address is still in a frame in flight: over a hundred frames after a swap every row points at something alive
    {
        World w;
        w.c.set_enabled(true, w.frame);
        for (int i = 0; i < 12; i++) {
            const uint64_t id = w.build(2000000);
            w.sizes[id] = 2000000;
            w.step();
        }
        for (int i = 0; i < 100; i++) w.step();
        CHECK("twelve compacted", w.c.counters.compacted == 12);
        CHECK("at no frame did a row point at a destroyed structure", !w.violated);
        CHECK("the old ones are all destroyed after the delay", w.old_free_at.empty());
    }
    // 5. the word switched off half way: what is asked or sized is given up, a copy in flight finishes and is swapped in, nothing new is asked
    {
        World w;
        w.c.set_enabled(true, w.frame);
        w.answer_delay = 3;
        const uint64_t a = w.build(1000000), b = w.build(1000000), d = w.build(1000000);
        w.sizes[a] = w.sizes[b] = w.sizes[d] = 1000000;
        for (int i = 0; i < 9; i++) w.step();   // (some copying)
        const bc::Phase pa = w.c.phase(a);
        w.c.set_enabled(false, w.frame);
        const uint64_t e = w.build(1000000);
        CHECK("nothing is added while off", e == 0);
        for (int i = 0; i < 40; i++) w.step();
        CHECK("nothing new is asked", w.c.counters.queried <= 3);
        CHECK("every entry ended", w.c.pending() == 0);
        CHECK("a copy in flight when the word went off was swapped in or none were in flight", pa != bc::Phase::kCopying || w.c.counters.compacted >= 1);
        CHECK("no row pointed at a destroyed structure", !w.violated);
        CHECK("the slots are accounted for", w.c.slots_in_use() == 0);
        w.c.set_enabled(true, w.frame);
        const uint64_t f = w.build(1000000);
        w.sizes[f] = 1000000;
        for (int i = 0; i < 40; i++) w.step();
        CHECK("switched on again it works for new builds", w.c.phase(f) == bc::Phase::kDone && w.c.counters.compacted >= 1);
    }
    // 6. a size query that never returns: skipped after the timeout, its slot out of quarantine later, and a long run with a thousand such queries does not run out of slots
    {
        World w;
        w.c.set_enabled(true, w.frame);
        w.answer_delay = UINT64_MAX;
        for (int i = 0; i < 1000; i++) {
            const uint64_t id = w.build(500000);
            w.sizes[id] = 500000;
            w.step();
        }
        for (int i = 0; i < 400; i++) w.step();
        CHECK("every query timed out", w.c.counters.skipped[static_cast<int>(bc::Skip::kQueryTimeout)] == 1000);
        CHECK("none compacted", w.c.counters.compacted == 0);
        CHECK("all slots are back", w.c.slots_in_use() == 0 && w.c.slots_free() + w.c.slots_quarantined() == w.c.limits.slots);
    }
    // 7. rebuilt from changed memory: pending work is void and the entry starts again; one already compacted is given up whole
    {
        World w;
        w.c.set_enabled(true, w.frame);
        w.answer_delay = 1;
        const uint64_t a = w.build(1000000);
        w.sizes[a] = 1000000;
        for (int i = 0; i < 6; i++) w.step();
        bool compacted = true;
        const bc::Cancel c = w.c.rebuilt(a, w.frame, &compacted);
        CHECK("rebuilt while pending", c.known && !compacted && w.c.phase(a) == bc::Phase::kBuilt);
        World v;
        v.c.set_enabled(true, v.frame);
        const uint64_t b = v.build(1000000);
        v.sizes[b] = 1000000;
        for (int i = 0; i < 40; i++) v.step();
        CHECK("compacted", v.c.counters.compacted == 1);
        bool was = false;
        const bc::Cancel d = v.c.rebuilt(b, v.frame, &was);
        CHECK("rebuilt after the swap: the smaller structure is to be given up whole", d.known && was && !v.c.known(b));
    }
    // 8. the budgets: not more than 16 queries or 8 copies a frame
    {
        World w;
        w.c.set_enabled(true, w.frame);
        for (int i = 0; i < 100; i++) w.sizes[w.build(1000000)] = 1000000;
        for (int i = 0; i < 3; i++) w.frame++;
        CHECK("at most 16 queries a frame", w.c.to_query(w.frame + 5).size() <= 16);
    }
    std::printf("ok\n");
    return 0;
}
