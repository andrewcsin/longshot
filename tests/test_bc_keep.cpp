// bc_keep (gpu/vk/bc_keep.h): the cap, a BC level's bytes, and the kept copies (found by blocks and shape, least recently
// used out first); and vk_texture.cpp's keep_give_back, cut out by tests/test_bc_keep.py into keep_give_back.inc, with
// stand-ins. tests/test_bc_keep.py
#include "../gpu/vk/bc_keep.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

namespace give_back {   // (keep_give_back's world: the kept copies, and keep_cap counting its calls)
struct KeptBc {
    int id = 0;
};
std::mutex keep_mu;
bc_keep::Kept<KeptBc> kept_bc;
std::vector<KeptBc> keep_dead;
std::atomic<bool> keep_gone{false};
int cap_asked = 0;
uint64_t keep_cap() {
    cap_asked++;
    return keep_gone ? 0 : 256ull << 20;
}
void logf(const char*, ...) {}
#include "keep_give_back.inc"
} // namespace give_back

int main() {
    constexpr uint64_t MB = 1ull << 20, GB = 1ull << 30;
    // (the cap, by the Texture RAM cache setting: 0 Auto, 1 Max, 2 Off; Auto by the RAM in whole GB, HumanBean's scale in
    // #3183, never over a quarter of the memory available, none on an integrated GPU)
    expect(bc_keep::cap_bytes(0, false, 8 * GB, 0) == 0, "Auto, 8 GB of RAM: none");
    expect(bc_keep::cap_bytes(0, false, 11 * GB, 0) == 0, "Auto, 11 GB of RAM: none");
    expect(bc_keep::cap_bytes(0, false, 12 * GB, 0) == 256 * MB, "Auto, 12 GB of RAM: 256 MB");
    expect(bc_keep::cap_bytes(0, false, 16 * GB - 300 * MB, 0) == 512 * MB, "Auto, a 16 GB PC that reports a little under: 512 MB");
    expect(bc_keep::cap_bytes(0, false, 15832 * MB, 0) == 512 * MB, "Auto, a 16 GB laptop that reports 15832 MB: 512 MB");
    expect(bc_keep::cap_bytes(0, false, 12 * GB + MB, 0) == 320 * MB, "Auto, a little over 12 GB: counted as 13");
    expect(bc_keep::cap_bytes(0, false, 24 * GB, 0) == 1024 * MB, "Auto, 24 GB of RAM: 1 GB");
    expect(bc_keep::cap_bytes(0, false, 64 * GB, 0) == 1024 * MB, "Auto, 64 GB of RAM: 1 GB");
    expect(bc_keep::cap_bytes(0, false, 0, 0) == 0, "Auto, RAM unknown: none");
    expect(bc_keep::cap_bytes(0, true, 32 * GB, 0) == 0, "Auto on an integrated GPU: none");
    expect(bc_keep::cap_bytes(0, false, 32 * GB, 2 * GB) == 512 * MB, "Auto, 2 GB available: a quarter of it");
    expect(bc_keep::cap_bytes(0, false, 32 * GB, 200 * MB) == 0, "Auto, 200 MB available: under one 64 MB block, none");
    expect(bc_keep::cap_bytes(1, false, 8 * GB, 200 * MB) == 1024 * MB, "Max: 1 GB whatever the PC");
    expect(bc_keep::cap_bytes(1, true, 32 * GB, 0) == 1024 * MB, "Max even on an integrated GPU");
    expect(bc_keep::cap_bytes(2, false, 32 * GB, 0) == 0, "Off: none");

    // (the copies' memory: the cap's blocks and one to spare; fewer made, the cap is what they hold less that one)
    expect(bc_keep::pool_blocks(1024 * MB, 64 * MB) == 17 && bc_keep::pool_blocks(320 * MB, 64 * MB) == 6,
           "the cap's blocks and one more");
    expect(bc_keep::pool_cap(1024 * MB, 17, 64 * MB) == 1024 * MB, "all 17 blocks made: the whole cap");
    expect(bc_keep::pool_cap(300 * MB, 5, 64 * MB) == 300 * MB, "all made for a cap that is no whole number of blocks: the cap");
    expect(bc_keep::pool_cap(1024 * MB, 8, 64 * MB) == 448 * MB, "Max on a PC with room for 8 blocks: 7 of them, one to spare");
    expect(bc_keep::pool_cap(1024 * MB, 2, 64 * MB) == 64 * MB, "2 blocks made: one");
    expect(bc_keep::pool_cap(1024 * MB, 1, 64 * MB) == 0, "1 block made: none to spare, nothing kept");
    expect(bc_keep::pool_cap(1024 * MB, 0, 64 * MB) == 0, "none made: nothing kept");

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
    {   // (one block of the copies' memory at most: a bigger copy has no buffer to go in, and would empty the cache first)
        bc_keep::Kept<int> big;
        big.set_cap(1024 * MB);
        big.set_largest(64 * MB);
        expect(big.wanted(1, a, 64 * MB), "a copy of one whole block: kept");
        expect(!big.wanted(1, a, 64 * MB + 16), "a copy over one block: not kept, however big the cap");
    }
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

    {   // (memory pressure before the first eviction that could keep one: the cap not decided under it, and nothing kept this
        // run, since that pressure lowers the textures' budget and evicts in the same frame (the review of #3183); after it,
        // every kept copy dropped and nothing kept again)
        using namespace give_back;
        keep_give_back();
        expect(cap_asked == 0 && keep_gone, "pressure before the first eviction: keep_cap asked, or images kept after it");
        keep_gone = false;   // (a run with no pressure before its first eviction)
        kept_bc.set_cap(keep_cap());
        cap_asked = 0;
        std::vector<KeptBc> none;
        kept_bc.put(1, a, 100, KeptBc{7}, none);
        keep_give_back();
        expect(keep_gone && kept_bc.size() == 0 && keep_dead.size() == 1 && keep_dead[0].id == 7,
               "pressure after it: the kept copy dropped, nothing kept again");
    }

    if (failures) return 1;
    std::printf("bc_keep: all checks passed\n");
    return 0;
}
