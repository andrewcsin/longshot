// (tests/test_tex_table.py) gpu/vk/tex_table.h: which of the texture table's entries hold what a draw samples, which ones a
// part may not write again (a part not completed filled them with another key), and which part last filled each entry and
// each copy; and what the table asks of a card. Made-up slots, keys, parts and cards
#include "../gpu/vk/tex_table.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace mkwvk;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

constexpr TexClass kAll[] = {TexClass::Tex1D, TexClass::Tex1DArray, TexClass::Tex2D, TexClass::Tex2DArray, TexClass::Tex3D,
                             TexClass::Cube, TexClass::CubeArray};
static_assert(sizeof(kAll) / sizeof(kAll[0]) == (size_t)TexClass::Count);

// (a fresh table: no entry holds anything, none can be in a part's way, and no part filled any copy)
static void fresh() {
    TexTable t(16, 3);
    for (uint32_t copy = 0; copy < 3; copy++) {
        CHECK(t.last_part(copy) == 0);
        for (uint32_t slot = 0; slot < 16; slot++)
            for (TexClass c : kAll)
                for (const TexEntryKey k : {TexEntryKey{0, 0, 0}, TexEntryKey{1, 1, 1}}) {
                    CHECK(!t.current(copy, slot, c, k));
                    CHECK(!t.would_conflict(copy, slot, c, k, 0));
                    CHECK(t.entry_part(copy, slot, c) == 0);
                }
    }
}

// (a filled entry holds that key only: no other key, class, slot or copy)
static void filled() {
    TexTable t(16, 3);
    const TexEntryKey k{7, 3, 2};
    const uint32_t copy = 1;
    t.fill(copy, 5, TexClass::Tex2D, k, 1);
    CHECK(t.current(copy, 5, TexClass::Tex2D, k));
    CHECK(!t.current(copy, 5, TexClass::Tex2D, TexEntryKey{8, 3, 2}));
    CHECK(!t.current(copy, 5, TexClass::Tex2D, TexEntryKey{7, 4, 2}));
    CHECK(!t.current(copy, 5, TexClass::Tex2D, TexEntryKey{7, 3, 3}));
    for (TexClass c : kAll)
        if (c != TexClass::Tex2D) CHECK(!t.current(copy, 5, c, k));
    CHECK(!t.current(copy, 4, TexClass::Tex2D, k) && !t.current(copy, 6, TexClass::Tex2D, k));
    for (uint32_t other = 0; other < 3; other++)
        if (other != copy) CHECK(!t.current(other, 5, TexClass::Tex2D, k));
}

// (every entry of every copy is its own: each filled with its own key, each holds its own and no other's)
static void entries_apart() {
    constexpr uint32_t kSlots = 5, kCopies = 3, kClasses = (uint32_t)TexClass::Count;
    TexTable t(kSlots, kCopies);
    auto key = [](uint32_t copy, uint32_t slot, uint32_t c) { return TexEntryKey{(copy * kSlots + slot) * kClasses + c + 1, 1, 1}; };
    for (uint32_t copy = 0; copy < kCopies; copy++)
        for (uint32_t slot = 0; slot < kSlots; slot++)
            for (uint32_t c = 0; c < kClasses; c++) t.fill(copy, slot, (TexClass)c, key(copy, slot, c), 1);
    for (uint32_t copy = 0; copy < kCopies; copy++)
        for (uint32_t slot = 0; slot < kSlots; slot++)
            for (uint32_t c = 0; c < kClasses; c++) {
                CHECK(t.current(copy, slot, (TexClass)c, key(copy, slot, c)));
                CHECK(!t.current(copy, slot, (TexClass)c, key((copy + 1) % kCopies, slot, c)));
                CHECK(!t.current(copy, slot, (TexClass)c, key(copy, (slot + 1) % kSlots, c)));
                CHECK(!t.current(copy, slot, (TexClass)c, key(copy, slot, (c + 1) % kClasses)));
            }
}

// (the table's capacity: the last entry of the last copy is apart from its neighbours)
static void pool_sized() {
    constexpr uint32_t kSlots = 40960, kCopies = 3;
    TexTable t(kSlots, kCopies);
    const TexEntryKey k{9, 1, 1};
    t.fill(kCopies - 1, kSlots - 1, TexClass::CubeArray, k, 1);
    CHECK(t.current(kCopies - 1, kSlots - 1, TexClass::CubeArray, k));
    CHECK(!t.current(kCopies - 1, kSlots - 1, TexClass::Cube, k));
    CHECK(!t.current(kCopies - 1, kSlots - 2, TexClass::CubeArray, k));
    CHECK(!t.current(kCopies - 2, kSlots - 1, TexClass::CubeArray, k));
    CHECK(!t.current(0, 0, TexClass::Tex1D, k));
}

// (the same key again in the part that filled it: nothing in the way, and it stays current)
static void same_key_again() {
    TexTable t(16, 3);
    const TexEntryKey k{7, 3, 2};
    t.fill(0, 5, TexClass::Cube, k, 1);
    CHECK(!t.would_conflict(0, 5, TexClass::Cube, k, 0));
    t.fill(0, 5, TexClass::Cube, k, 1);
    CHECK(t.current(0, 5, TexClass::Cube, k));
    CHECK(!t.would_conflict(0, 5, TexClass::Cube, k, 0));
}

// (another key for an entry a part not completed filled: a conflict, whichever field differs, whether that part is the one
// being recorded or one the GPU still runs. Not for the entry's neighbours, nor other copies, and not once its part
// completed: the entry is then only stale, and filled again)
static void other_key_running() {
    TexTable t(16, 3);
    const TexEntryKey k{7, 3, 2};
    const uint32_t copy = 1;
    t.fill(copy, 5, TexClass::Tex2DArray, k, 1);
    CHECK(t.entry_part(copy, 5, TexClass::Tex2DArray) == 1);
    for (const TexEntryKey o : {TexEntryKey{8, 3, 2}, TexEntryKey{7, 4, 2}, TexEntryKey{7, 3, 3}}) {
        CHECK(t.would_conflict(copy, 5, TexClass::Tex2DArray, o, 0));
        CHECK(!t.would_conflict(copy, 5, TexClass::Tex2DArray, o, 1));
        CHECK(!t.would_conflict(copy, 4, TexClass::Tex2DArray, o, 0));
        CHECK(!t.would_conflict(copy, 5, TexClass::Tex2D, o, 0));
        for (uint32_t other = 0; other < 3; other++)
            if (other != copy) CHECK(!t.would_conflict(other, 5, TexClass::Tex2DArray, o, 0));
    }
    // (part 1 completed: part 2 fills it with another key, and part 2's key is then in the way until part 2 completes)
    const TexEntryKey o{8, 3, 2};
    CHECK(!t.current(copy, 5, TexClass::Tex2DArray, o));
    t.fill(copy, 5, TexClass::Tex2DArray, o, 2);
    CHECK(t.current(copy, 5, TexClass::Tex2DArray, o) && !t.current(copy, 5, TexClass::Tex2DArray, k));
    CHECK(t.would_conflict(copy, 5, TexClass::Tex2DArray, k, 1));
    // (a later part filling another entry does not move this one's part)
    t.fill(copy, 6, TexClass::Tex2DArray, k, 3);
    CHECK(t.would_conflict(copy, 5, TexClass::Tex2DArray, k, 1) && !t.would_conflict(copy, 5, TexClass::Tex2DArray, k, 2));
    CHECK(t.would_conflict(copy, 6, TexClass::Tex2DArray, o, 2) && !t.would_conflict(copy, 6, TexClass::Tex2DArray, o, 3));
    // (an entry found current by a later part is that part's: in the way until it completes)
    t.fill(copy, 5, TexClass::Tex2DArray, o, 4);
    CHECK(t.entry_part(copy, 5, TexClass::Tex2DArray) == 4 && t.would_conflict(copy, 5, TexClass::Tex2DArray, k, 3));
}

// (each entry keeps its own key: entries one part fills with generations of their own all stay current, each in the way
// of the others' keys while the part runs, and current, in nobody's way, once it completed)
static void keys_per_entry() {
    TexTable t(16, 3);
    const TexEntryKey keys[] = {{1, 1, 0}, {1, 0, 0}, {5, 9, 0}, {5, 2, 7}};
    for (uint32_t i = 0; i < 4; i++) t.fill(2, i + 1, TexClass::Tex2D, keys[i], 1);
    for (uint32_t i = 0; i < 4; i++) {
        CHECK(t.current(2, i + 1, TexClass::Tex2D, keys[i]));
        CHECK(!t.would_conflict(2, i + 1, TexClass::Tex2D, keys[i], 0));
        CHECK(t.would_conflict(2, i + 1, TexClass::Tex2D, keys[(i + 1) % 4], 0));
    }
    for (uint32_t i = 0; i < 4; i++) {
        CHECK(t.current(2, i + 1, TexClass::Tex2D, keys[i]));
        CHECK(!t.would_conflict(2, i + 1, TexClass::Tex2D, keys[(i + 1) % 4], 1));
    }
}

// (each copy's newest part: the highest that filled an entry of it, whatever the order of the fills; the other copies' own)
static void last_parts() {
    TexTable t(16, 3);
    t.fill(1, 3, TexClass::Tex2D, TexEntryKey{1, 1, 1}, 5);
    CHECK(t.last_part(1) == 5 && t.last_part(0) == 0 && t.last_part(2) == 0);
    t.fill(1, 4, TexClass::Cube, TexEntryKey{1, 1, 1}, 3);
    CHECK(t.last_part(1) == 5);
    t.fill(1, 4, TexClass::Cube, TexEntryKey{1, 1, 1}, 9);
    t.fill(2, 0, TexClass::Tex1D, TexEntryKey{2, 1, 1}, 6);
    CHECK(t.last_part(1) == 9 && t.last_part(2) == 6 && t.last_part(0) == 0);
}

// (the generations a slot's view was resolved at moved (a texture destroyed, a pack's image come or gone): the entry is
// filled again)
static void generations() {
    TexTable t(16, 3);
    const TexEntryKey k{7, 3, 2};
    const uint32_t copy = 0;
    t.fill(copy, 5, TexClass::Tex2D, k, 1);
    t.fill(copy, 9, TexClass::Tex3D, k, 1);
    for (const TexEntryKey moved : {TexEntryKey{7, 4, 2}, TexEntryKey{7, 3, 3}}) {
        CHECK(!t.current(copy, 5, TexClass::Tex2D, moved));
        CHECK(!t.would_conflict(copy, 5, TexClass::Tex2D, moved, 1));
    }
    // (destroy_gen moved: refilled, and the entry not filled again yet is stale under the new generations too)
    const TexEntryKey destroyed{7, 4, 2};
    t.fill(copy, 5, TexClass::Tex2D, destroyed, 2);
    CHECK(t.current(copy, 5, TexClass::Tex2D, destroyed) && !t.current(copy, 5, TexClass::Tex2D, k));
    CHECK(!t.current(copy, 9, TexClass::Tex3D, destroyed));
    CHECK(!t.would_conflict(copy, 9, TexClass::Tex3D, destroyed, 1));
    t.fill(copy, 9, TexClass::Tex3D, destroyed, 2);
    CHECK(t.current(copy, 9, TexClass::Tex3D, destroyed));
    // (pack_gen moved while part 2 runs: both entries are its, so another key is in their way)
    const TexEntryKey packed{7, 4, 3};
    CHECK(!t.current(copy, 5, TexClass::Tex2D, packed));
    CHECK(t.would_conflict(copy, 5, TexClass::Tex2D, packed, 1));
    CHECK(!t.would_conflict(copy, 5, TexClass::Tex2D, packed, 2));
    t.fill(copy, 5, TexClass::Tex2D, packed, 3);
    CHECK(t.current(copy, 5, TexClass::Tex2D, packed) && !t.current(copy, 5, TexClass::Tex2D, destroyed));
    CHECK(!t.current(copy, 9, TexClass::Tex3D, packed));
    // (the slot's version alone moved: that entry only)
    const TexEntryKey version{8, 4, 3};
    t.fill(copy, 9, TexClass::Tex3D, packed, 3);
    CHECK(!t.current(copy, 5, TexClass::Tex2D, version) && t.current(copy, 9, TexClass::Tex3D, packed));
}

// (what the table asks of a card: tex_table_fits refuses a card without any one feature, and one under any one limit by a
// single descriptor, naming it with the card's value; a card at every limit holds the table, and so does one far over)
static void card() {
    // (the sizes: 7 view classes of 40960 slots, one array of 2 x 4096 samplers after them (each sampler id's, then its one-level
    // one), 3 copies, the set after the per-draw set, and room for 1024 of the per-draw set's descriptors beside the table in a
    // program's pipeline layout)
    static_assert(kTexTableSlots == 40960 && kTexTableSamplers == 4096 && kTexTableCopies == 3 && kTexTableSet == 1);
    static_assert(kTexTableSamplerBinding == 7 && tex_table_sampler_index(5, false) == 5 && tex_table_sampler_index(5, true) == 4101);
    static_assert(kTexTableImages == 7 * 40960 && kTexTableSamplerDescs == 2 * 4096 && kTexTablePerDrawRoom == 1024);
    TexTableCaps at{};
    at.dynamic_indexing = at.runtime_array = at.partially_bound = at.sampled_image_update_after_bind = true;
    at.update_unused_while_pending = true;
    at.stage_images = at.set_images = 7 * 40960 + 1024;
    at.stage_samplers = at.set_samplers = 2 * 4096 + 1024;
    at.stage_resources = 7 * 40960 + 2 * 4096 + 1024;
    at.all_pools = 3 * (7 * 40960 + 2 * 4096);
    char why[160] = "x";
    CHECK(tex_table_fits(at, why, sizeof why) && !why[0]);
    CHECK(tex_table_fits(at));
    const struct {
        bool TexTableCaps::*has;
        const char* name;
    } features[] = {
        {&TexTableCaps::dynamic_indexing, "shaderSampledImageArrayDynamicIndexing"},
        {&TexTableCaps::runtime_array, "runtimeDescriptorArray"},
        {&TexTableCaps::partially_bound, "descriptorBindingPartiallyBound"},
        {&TexTableCaps::sampled_image_update_after_bind, "descriptorBindingSampledImageUpdateAfterBind"},
        {&TexTableCaps::update_unused_while_pending, "descriptorBindingUpdateUnusedWhilePending"},
    };
    for (const auto& f : features) {
        TexTableCaps c = at;
        c.*f.has = false;
        CHECK(!tex_table_fits(c));
        CHECK(!tex_table_fits(c, why, sizeof why) && std::string(why) == std::string("no ") + f.name);
    }
    const struct {
        uint32_t TexTableCaps::*have;
        const char* name;
    } limits[] = {
        {&TexTableCaps::stage_images, "maxPerStageDescriptorUpdateAfterBindSampledImages"},
        {&TexTableCaps::set_images, "maxDescriptorSetUpdateAfterBindSampledImages"},
        {&TexTableCaps::stage_samplers, "maxPerStageDescriptorUpdateAfterBindSamplers"},
        {&TexTableCaps::set_samplers, "maxDescriptorSetUpdateAfterBindSamplers"},
        {&TexTableCaps::stage_resources, "maxPerStageUpdateAfterBindResources"},
        {&TexTableCaps::all_pools, "maxUpdateAfterBindDescriptorsInAllPools"},
    };
    for (const auto& l : limits) {
        TexTableCaps c = at;
        c.*l.have -= 1;
        char want[160];
        std::snprintf(want, sizeof want, "%s is %u, under %u", l.name, (unsigned)(c.*l.have), (unsigned)(c.*l.have + 1));
        CHECK(!tex_table_fits(c));
        CHECK(!tex_table_fits(c, why, sizeof why) && !std::strcmp(why, want));
        c.*l.have = 0;
        CHECK(!tex_table_fits(c));
    }
    // (a card with nothing: the first feature named; and the log's buffer is never overrun)
    CHECK(!tex_table_fits(TexTableCaps{}, why, sizeof why) && !std::strcmp(why, "no shaderSampledImageArrayDynamicIndexing"));
    TexTableCaps low = at;
    low.all_pools = 7;
    char tiny[12];
    CHECK(!tex_table_fits(low, tiny, sizeof tiny) && std::strlen(tiny) == sizeof tiny - 1);
    // (a card far over every limit, as NVIDIA's and RADV's: it holds the table)
    TexTableCaps big = at;
    big.stage_images = big.set_images = big.stage_samplers = big.set_samplers = big.stage_resources = big.all_pools = ~0u;
    CHECK(tex_table_fits(big, why, sizeof why) && !why[0]);
}

int main() {
    fresh();
    filled();
    entries_apart();
    pool_sized();
    same_key_again();
    other_key_running();
    keys_per_entry();
    last_parts();
    generations();
    card();
    std::puts("PASS: the texture table's entries hold one key each, an entry a part not completed filled is not written "
              "again with another, each copy knows its newest part, and a card without any one of the table's needs is "
              "refused with the one it lacks");
    return 0;
}
