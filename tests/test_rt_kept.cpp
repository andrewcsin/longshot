// The kept class (gpu/vk/rt_kept_policy.h) and the preload set's accounting (gpu/vk/rt_inst_bound.h): the words, the mask a remembered or static shadow map caster takes, and the order in which the
// store lets go of the set. tests/test_rt_kept.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_inst_bound.h"
#include "../gpu/vk/rt_kept_policy.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace kept = mkwvk::rt::kept;
namespace bound = mkwvk::rt::inst::bound;

int main() {
    // the words
    kept::Live live;
    int ka = -1;
    CHECK("nothing", !kept::apply_text("", live, &ka) && !live.keptclass && ka == -1);
    CHECK("keptclass=1", kept::apply_text("suncards=visible keptclass=1\n", live, &ka) && live.keptclass && ka == -1);
    CHECK("the same again: no change", !kept::apply_text("keptclass=1", live, &ka));
    CHECK("other words are left alone", !kept::apply_text("suncards=both sungain=2", live, &ka) && live.keptclass);
    CHECK("keepall=1 is an action once", kept::apply_text("keepall=1", live, &ka) && ka == 1 && !kept::apply_text("keepall=1", live, &ka));
    CHECK("keepall=0", kept::apply_text("keepall=0;keptclass=0", live, &ka) && ka == 0 && !live.keptclass);

    CHECK("keptswap=1 is a word", kept::apply_text("keptswap=1", live, &ka) && live.keptswap == 1 && !kept::apply_text("keptswap=1", live, &ka));
    CHECK("keptgone=0 is a word", kept::apply_text("keptgone=0", live, &ka) && live.keptgone == 0 && kept::apply_text("keptgone=1", live, &ka) && live.keptgone == 1);
    CHECK("cloth=0 is a word", kept::apply_text("cloth=0", live, &ka) && live.cloth == 0 && !kept::apply_text("cloth=0", live, &ka));
    CHECK("cloth=1", kept::apply_text("suncards=visible cloth=1", live, &ka) && live.cloth == 1);

    // the mask
    CHECK("a shadow-only geometry stays a blocker", kept::caster_mask(kept::kOpaque, false, true, true, true) == kept::kBlocker);
    CHECK("shown, kept class off: a caster", kept::caster_mask(kept::kOpaque, true, true, false, true) == kept::kCaster);
    CHECK("shown, the older modes: a caster", kept::caster_mask(kept::kOpaque, true, false, true, true) == kept::kCaster);
    CHECK("shown, a cascade's own draw: a caster", kept::caster_mask(kept::kOpaque, true, true, true, false) == kept::kCaster);
    CHECK("shown, kept class, path mode, a remembered or static: opaque", kept::caster_mask(kept::kOpaque, true, true, true, true) == kept::kOpaque);
    CHECK("and a cut-out stays a cut-out", kept::caster_mask(kept::kCutout, true, true, true, true) == kept::kCutout);
    CHECK("the mode's mask 0x17 takes the kept ones and not the casters", (0x17u & kept::kOpaque) && (0x17u & kept::kCutout) && !(0x17u & kept::kCaster) && !(0x17u & kept::kBlocker));
    CHECK("the real ones", kept::real_of(4, true, false) == kept::kKept && kept::real_of(3, true, false) == kept::kKept && kept::real_of(3, false, false) == kept::kShadowOnly &&
                               kept::real_of(0, true, false) == kept::kShadowOnly && kept::real_of(-1, false, true) == kept::kDrawnNow);

    // the preload set in the bounds: not aged, its own cap, the first let go for the memory
    bound::Limits L;
    L.max_slots = 100, L.max_age = 1000, L.max_preload = 50;
    {
        std::vector<bound::Cand> c;
        for (uint32_t i = 0; i < 40; i++) c.push_back({i, 5000, 1000, true});   // (preloaded, far older than max_age)
        for (uint32_t i = 40; i < 60; i++) c.push_back({i, 10, 1000, false});
        bound::Pressure p;
        p.remembered = 60, p.preloaded = 40;
        const bound::Pick pick = bound::victims(L, p, c);
        CHECK("no age for the preload set", pick.slots.empty());
    }
    {
        std::vector<bound::Cand> c;
        for (uint32_t i = 0; i < 80; i++) c.push_back({i, 10 + i, 1000, true});
        for (uint32_t i = 80; i < 100; i++) c.push_back({i, 10, 1000, false});
        bound::Pressure p;
        p.remembered = 100, p.preloaded = 80;
        const bound::Pick pick = bound::victims(L, p, c);
        CHECK("its own cap: down to 95 % of it", pick.slots.size() == 80 - 47 && pick.by[bound::kCap] == 33);
        for (const uint32_t s : pick.slots) CHECK("only preloaded ones", s < 80);
        CHECK("the oldest first", pick.slots[0] == 79);
    }
    {
        std::vector<bound::Cand> c;
        for (uint32_t i = 0; i < 10; i++) c.push_back({i, 10, 1000, true});
        for (uint32_t i = 10; i < 30; i++) c.push_back({i, 5000, 1000, false});   // (ordinary, older than max_age: let go for age)
        for (uint32_t i = 30; i < 40; i++) c.push_back({i, 900, 1000, false});
        bound::Pressure p;
        p.remembered = 40, p.preloaded = 10;
        p.blas_budget = 100000, p.blas_bytes = 95000;   // (over 90 %: down to 80 %: 15,000 bytes: 15 slots of 1,000)
        const bound::Pick pick = bound::victims(L, p, c);
        uint32_t pre = 0, age = 0, blas = 0;
        for (size_t i = 0; i < pick.slots.size(); i++) pre += pick.slots[i] < 10;
        age = pick.by[bound::kAge], blas = pick.by[bound::kBlas];
        CHECK("the memory takes the whole preload set first", pre == 10 && blas >= 5 && age == 20);
        CHECK("then enough of the others: 15 slots of bottom levels in all", pick.freed >= 15000);
    }
    {
        std::vector<bound::Cand> c;
        for (uint32_t i = 0; i < 10; i++) c.push_back({i, 10, 1000, true});
        for (uint32_t i = 10; i < 20; i++) c.push_back({i, 10, 1000, false});
        bound::Pressure p;
        p.remembered = 20, p.preloaded = 10;
        p.blas_budget = 100000, p.blas_bytes = 95000;
        L.max_slots = 9000;
        const bound::Pick pick = bound::victims(L, p, c);
        uint32_t pre = 0;
        for (const uint32_t s : pick.slots) pre += s < 10;
        CHECK("memory pressure: the preload set goes before an ordinary slot", pre == 10 && pick.slots.size() == 15);
    }
    std::puts("ok");
    return 0;
}
