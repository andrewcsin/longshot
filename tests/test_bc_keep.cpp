// bc_keep (gpu/vk/bc_keep.h): the cap, a BC level's bytes, and the kept copies (found by blocks and shape, least recently
// used out first). tests/test_bc_keep.py
#include "../gpu/vk/bc_keep.h"

#include <cstdio>
#include <vector>

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

int main() {
    constexpr uint64_t MB = 1ull << 20, GB = 1ull << 30;
    // (the cap: none unless the switch is set; its MB; auto: none on an integrated GPU, else RAM / 16 up to 1 GB)
    expect(bc_keep::cap_bytes(nullptr, false, 32 * GB) == 0, "unset: none");
    expect(bc_keep::cap_bytes("", false, 32 * GB) == 0, "set empty: none");
    expect(bc_keep::cap_bytes("auto", false, 32 * GB) == 1024 * MB, "auto, 32 GB of RAM: 1 GB");
    expect(bc_keep::cap_bytes("auto", false, 8 * GB) == 512 * MB, "auto, 8 GB of RAM: 512 MB");
    expect(bc_keep::cap_bytes("auto", false, 0) == 0, "auto, RAM unknown: none");
    expect(bc_keep::cap_bytes("auto", true, 32 * GB) == 0, "auto on an integrated GPU: none");
    expect(bc_keep::cap_bytes("0", false, 32 * GB) == 0, "RX_VK_BC_KEEP_MB=0: none");
    expect(bc_keep::cap_bytes("256", true, 32 * GB) == 256 * MB, "RX_VK_BC_KEEP_MB=256 even on an integrated GPU");

    // (16-byte blocks of 4 x 4, partial blocks counted whole)
    expect(bc_keep::level_bytes(1024, 1024, 1) == 1024 * 1024, "1024 x 1024: a byte a texel");
    expect(bc_keep::level_bytes(1, 1, 1) == 16, "1 x 1: one block");
    expect(bc_keep::level_bytes(6, 5, 3) == 2 * 2 * 16 * 3, "6 x 5, 3 layers: 2 x 2 blocks a layer");

    astc_reuse::Shape a{137, 1024, 1024, 1, 11, 1, 0, 0x2a, 1, true, false};
    astc_reuse::Shape b = a;
    b.layers = 2;
    bc_keep::Kept<int> k;
    std::vector<int> dropped;
    expect(!k.wanted(1, a, 100), "no cap: nothing kept");
    k.set_cap(300);
    expect(k.wanted(1, a, 100), "under the cap: kept");
    expect(!k.wanted(1, a, 301), "one over the whole cap: not kept");
    k.set_quarter(true);
    expect(k.wanted(1, a, 75) && !k.wanted(1, a, 76), "RX_VK_BC_KEEP_QUARTER: none over a quarter of the cap");
    k.set_quarter(false);
    expect(!k.wanted(1, a, 0), "nothing to keep");
    k.put(1, a, 100, 10, dropped);
    expect(!k.wanted(1, a, 100), "the same blocks and shape kept already");
    expect(k.wanted(1, b, 100), "the same blocks, another shape: another copy");
    k.put(1, b, 100, 11, dropped);
    k.put(2, a, 100, 20, dropped);
    expect(k.size() == 3 && k.bytes() == 300 && dropped.empty(), "three fit in 300 bytes");
    expect(k.find(3, a) == nullptr, "other blocks: none");
    expect(k.find(1, a) && *k.find(1, a) == 10, "found by blocks and shape");
    expect(k.find(1, b) && *k.find(1, b) == 11, "the other shape found too");
    // (the least recently used is now (2, a): found last before neither of the others)
    k.put(3, a, 150, 30, dropped);
    expect(dropped.size() == 2 && dropped[0] == 20 && dropped[1] == 10, "room made: least recently used first");
    expect(k.size() == 2 && k.bytes() == 250, "two left");
    expect(!k.find(2, a) && !k.find(1, a), "the dropped ones are gone");
    expect(k.find(1, b) && k.find(3, a), "the others stay");
    *k.find(3, a) = 31;   // (what find gives is the kept one: its submission value is updated there)
    expect(*k.find(3, a) == 31, "find gives the kept copy itself");
    dropped.clear();
    k.make_room(150, dropped);   // (250 held of 300: 150 more drop the least recent, (1, b); (3, a), found last, stays)
    expect(dropped.size() == 1 && dropped[0] == 11 && k.size() == 1 && k.bytes() == 150 && k.find(3, a),
           "make_room drops until it fits");
    dropped.clear();
    k.make_room(10, dropped);
    expect(dropped.empty(), "make_room drops nothing when it fits");
    k.clear(dropped);
    expect(k.size() == 0 && k.bytes() == 0 && dropped.size() == 1 && dropped[0] == 31, "clear gives every copy back");

    // (the bytes a present copies: none unless the switch is set; each present starts from nothing)
    expect(bc_keep::present_bytes(nullptr) == 0 && bc_keep::present_bytes("") == 0, "budget unset: no limit");
    expect(bc_keep::present_bytes("8") == 8 * MB, "RX_VK_BC_KEEP_PRESENT_MB=8: 8 MB");
    bc_keep::PresentBudget p;
    expect(p.fits(1, 100 * MB), "no budget: anything fits");
    p.set(8 * MB);
    expect(p.fits(2, 5 * MB), "present 2: 5 MB of 8 fits");
    p.spend(5 * MB);
    expect(p.fits(2, 3 * MB), "present 2: 3 MB more, exactly 8, fits");
    expect(!p.fits(2, 3 * MB + 1), "present 2: a byte more does not");
    p.spend(3 * MB);
    expect(!p.fits(2, 1), "present 2: full");
    expect(p.fits(3, 8 * MB), "present 3 starts from nothing");
    expect(!p.fits(3, 9 * MB), "one image over the whole budget is never kept");
    p.spend(MB);
    expect(p.presents_copying() == 2 && p.most_bytes() == 8 * MB, "two presents copied, 8 MB at most");

    if (failures) return 1;
    std::printf("bc_keep: all checks passed\n");
    return 0;
}
