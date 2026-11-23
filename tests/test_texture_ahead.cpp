// Textures prepared ahead of their first draw (gpu/vk/texture_ahead.h): tests/test_texture_ahead.py compiles and runs this.
#include "../gpu/vk/texture_ahead.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main(int argc, char** argv) {
    using namespace mkwvk::texture_ahead;
    // ---- the signature: a texture's shape and a sample of its storage ----
    std::vector<uint8_t> a(4096), b;
    for (size_t i = 0; i < a.size(); i++) a[i] = (uint8_t)(i * 7 + 3);
    b = a;
    const uint64_t sa = signature(0x4b, 256, 256, 1, 9, a.size(), a.data());
    CHECK(sa != 0);
    CHECK(sa == signature(0x4b, 256, 256, 1, 9, b.size(), b.data()));       // (the same texture in another run)
    CHECK(sa != signature(0x4c, 256, 256, 1, 9, a.size(), a.data()));       // (another format)
    CHECK(sa != signature(0x4b, 128, 256, 1, 9, a.size(), a.data()));       // (another shape)
    CHECK(sa != signature(0x4b, 256, 256, 1, 8, a.size(), a.data()));
    CHECK(sa != signature(0x4b, 256, 256, 1, 9, a.size() - 64, a.data()));  // (another size)
    b[0] ^= 1;                                                              // (its first bytes are in the sample)
    CHECK(sa != signature(0x4b, 256, 256, 1, 9, b.size(), b.data()));
    b = a, b[b.size() - 1] ^= 1;                                            // (and its last)
    CHECK(sa != signature(0x4b, 256, 256, 1, 9, b.size(), b.data()));
    CHECK(signature(0x4b, 256, 256, 1, 9, a.size(), nullptr) == 0);         // (storage not readable: no signature)
    // (a storage under 64 bytes: its shape alone, nothing read)
    CHECK(signature(0x25, 4, 4, 1, 1, 16, a.data()) == signature(0x25, 4, 4, 1, 1, 16, a.data() + 100));
    CHECK(signature(0x25, 4, 4, 1, 1, 16, a.data()) != 0);
    // (exactly 64 bytes: read once from end to end, never past them)
    CHECK(signature(0x25, 4, 4, 1, 1, 64, a.data()) != signature(0x25, 4, 4, 1, 1, 64, a.data() + 1));

    // ---- the allowance: after a light frame only, told by its draws (the same on a slow PC and a fast one) ----
    const int64_t ms = 1000000;
    CHECK(allowance_ns(5, 12 * ms) == 12 * ms);                 // (a loading screen)
    CHECK(allowance_ns(81, 12 * ms) == 12 * ms);                // (the title, a menu)
    CHECK(allowance_ns(kLightDraws - 1, 12 * ms) == 12 * ms);
    CHECK(allowance_ns(kLightDraws, 12 * ms) == 0);
    CHECK(allowance_ns(1188, 12 * ms) == 0);                    // (play)
    CHECK(kLightDraws >= 100 && kLightDraws <= 500);

    // ---- room in the cache: a reserve under its budget stays free ----
    const uint64_t MB = 1ull << 20;
    CHECK(kReserveBytes == 256 * MB);
    CHECK(room(1000 * MB, 2400 * MB));
    CHECK(room(2144 * MB, 2400 * MB));
    CHECK(!room(2145 * MB, 2400 * MB));
    CHECK(!room(3000 * MB, 2400 * MB));
    CHECK(!room(0, 0));                                         // (the budget not known yet)
    // (and once the one looked at is made: the cache is charged when its image is, so a check of the cache alone let the
    // last one prepared take the reserve by its own size)
    CHECK(room(2000 * MB, 2400 * MB, 144 * MB));
    CHECK(!room(2000 * MB, 2400 * MB, 145 * MB));
    CHECK(room(2144 * MB, 2400 * MB, 0) && !room(2144 * MB, 2400 * MB, 1));
    CHECK(!room(0, 0, 0));

    // ---- what a texture's image takes: the bytes of a shape ----
    // (every number below is worked out by hand from the sizes, none by the rules under test)
    const Unit bc1{4, 4, 8}, bc3{4, 4, 16}, astc8{8, 8, 16}, astc4{4, 4, 16};
    // (BC1 256 x 256, 9 levels: 8-byte 4 x 4 blocks, the smallest levels a whole block; and without its top level)
    const Shape s256{256, 256, 1, 1, 9};
    CHECK(bytes_from(s256, 0, bc1) == 8 * (4096 + 1024 + 256 + 64 + 16 + 4 + 1 + 1 + 1));
    CHECK(bytes_from(s256, 1, bc1) == 8 * (1024 + 256 + 64 + 16 + 4 + 1 + 1 + 1));
    CHECK(bytes_from(s256, 9, bc1) == 0);
    CHECK(bytes_from(Shape{64, 64, 1, 6, 1}, 0, bc3) == 6 * 16 * 16 * 16);        // (BC3, a cube's 6 layers, one level)
    CHECK(bytes_from(Shape{1024, 1024, 1, 1, 1}, 0, kRgba8Unit) == 4ull * MB);
    CHECK(bytes_from(Shape{1, 1, 1, 1, 1}, 0, kBcUnit) == 16);                    // (a 1 x 1 level is a whole block)
    // (a 3D image's depth halves with its levels: 16 x 16 x 8, 8 x 8 x 4, 4 x 4 x 2)
    CHECK(bytes_from(Shape{16, 16, 8, 1, 3}, 0, Unit{1, 1, 1}) == 2048 + 256 + 32);
    CHECK(bytes_from(Shape{0, 0, 0, 1, 1}, 0, Unit{0, 0, 1}) == 1);               // (nothing is ever under one texel)
    Shape top = without_top(s256, 2);
    CHECK(top.width == 64 && top.height == 64 && top.levels == 7 && top.layers == 1);
    top = without_top(Shape{5, 3, 1, 1, 3}, 9);                                   // (the last level always stays)
    CHECK(top.width == 1 && top.height == 1 && top.levels == 1);

    // ---- the top levels a huge texture leaves out, and what is kept as BC: create()'s rules, its defaults ----
    const TrimLimits lim{2048, 64 * MB, 1536 * MB};
    const BcRule bc{2048, 1 * MB, false};
    static int asked;
    const auto ready = +[] { return asked++, true; };
    const auto not_ready = +[] { return asked++, false; };
    // (Ocarina's 6144-square ASTC map, 13 levels: 191 MB as RGBA8, so its top level is left out, and one layer with a
    // level left out stays RGBA8: 3072 x 3072 and 11 levels under it, 47 MB. Counted as described it was four times that)
    const Shape map{6144, 6144, 1, 1, 13};
    CHECK(bytes_from(map, 0, kRgba8Unit) == 201326584);
    CHECK(levels_left_out(map, kRgba8Unit, true, lim) == 1);
    CHECK(made_cost(map, astc8, true, false, lim, bc, ready) == 50331640);
    // (its terrain's 1365 x 1365 x 90 arrays, 11 levels: under every limit, kept as BC blocks. 342 x 342 blocks at the top,
    // 171, 86, 43, 22, 11, 6, 3, 2, 1, 1: 214 MB where RGBA8 is 852)
    const Shape terrain{1365, 1365, 1, 90, 11};
    CHECK(levels_left_out(terrain, kRgba8Unit, true, lim) == 0);
    CHECK(made_cost(terrain, astc8, true, false, lim, bc, ready) == 224792640);
    asked = 0;
    CHECK(made_cost(terrain, astc8, true, false, lim, bc, not_ready) == 893912400);   // (BC off: the ASTC as RGBA8 setting)
    CHECK(asked == 1);
    // (RX_VK_UNEVEN_BC=0 resizes one whose blocks do not halve evenly, or leaves it RGBA8: counted as RGBA8, never less)
    CHECK(made_cost(terrain, astc8, true, false, lim, BcRule{2048, 1 * MB, true}, ready) == 893912400);
    CHECK(made_cost(Shape{1024, 1024, 1, 90, 11}, astc8, true, false, lim, BcRule{2048, 1 * MB, true}, ready) ==
          90ull * 16 * (65536 + 16384 + 4096 + 1024 + 256 + 64 + 16 + 4 + 1 + 1 + 1));
    // (create()'s own example, an 8192 x 8192 x 68 ASTC array: 24 GB as described, its two top levels left out, the 2048
    // x 2048 x 68 left kept as BC, 363 MB. A cache of 7000 MB with 1000 used has room for it, and had none as described)
    const Shape huge{8192, 8192, 1, 68, 14};
    CHECK(bytes_from(huge, 0, kRgba8Unit) == 24338147920ull);
    CHECK(levels_left_out(huge, kRgba8Unit, true, lim) == 2);
    CHECK(made_cost(huge, astc8, true, false, lim, bc, ready) == 380285376);
    CHECK(room(1000 * MB, 7000 * MB, made_cost(huge, astc8, true, false, lim, bc, ready)));
    CHECK(!room(1000 * MB, 7000 * MB, bytes_from(huge, 0, kRgba8Unit)));
    // (ASTC of finer blocks is kept as BC from 64 MB as RGBA8 on every card; under that the card's allowance decides, which
    // is not known here: counted as RGBA8)
    CHECK(made_cost(Shape{1024, 1024, 1, 1, 11}, astc4, true, false, lim, bc, ready) == 4 * 1398101);
    CHECK(made_cost(Shape{2048, 2048, 1, 4, 12}, astc4, true, false, lim, bc, ready) == 4ull * 16 * 349527);
    CHECK(made_cost(Shape{1024, 1024, 1, 1, 11}, astc8, true, false, lim, bc, ready) == 16 * 87383);   // (6 x 6 or more: from 1 MB)
    // (where the card decides, the larger of the two: a strip one texel high takes whole BC blocks, 512 for its 2047
    // texels, 800 bytes more than its RGBA8 over 200 layers)
    asked = 0;
    CHECK(made_cost(Shape{2047, 1, 1, 200, 1}, astc4, true, false, lim, bc, ready) == 200ull * 512 * 16);
    CHECK(200ull * 512 * 16 == 200ull * 2047 * 4 + 800);
    CHECK(asked == 0);
    // (under RX_VK_ASTC_BC_MB, a 3D image, one wider than the encoder's scratch that keeps its only level: RGBA8)
    asked = 0;
    CHECK(made_cost(Shape{256, 256, 1, 1, 1}, astc8, true, false, lim, bc, ready) == 4 * 65536);
    Shape volume{64, 64, 64, 1, 1};
    volume.flat = false;
    CHECK(made_cost(volume, astc8, true, false, lim, bc, ready) == 4ull * 64 * 64 * 64);
    CHECK(made_cost(Shape{4096, 4096, 1, 1, 1}, astc8, true, false, lim, bc, ready) == 64 * MB);
    CHECK(asked == 0);   // (the device is asked only for an image create() would ask for)
    // (a block format the GPU samples itself: its own blocks, and levels left out only over RX_VK_TEX_MAX_MB. BC3 4096 x
    // 4096 x 200, 13 levels: 4267 MB, 1067 without its top level. Kept whole as a sparse image: not prepared ahead)
    const Shape big_bc{4096, 4096, 1, 200, 13};
    CHECK(made_cost(big_bc, bc3, false, false, lim, bc, ready) == 1118486400);
    CHECK(made_cost(big_bc, bc3, false, true, lim, bc, ready) == kNotAhead);
    CHECK(!room(0, 1ull << 50, kNotAhead));   // (no cache has room for it: made at its first draw)
    CHECK(made_cost(s256, bc1, false, false, lim, bc, ready) == 8 * 5463);
    CHECK(made_cost(Shape{8192, 8192, 1, 1, 1}, astc8, false, false, lim, bc, ready) == 16ull * 1024 * 1024);   // (ASTC as it is)
    // (Minimum on a card of small video memory: wider than 1024 from 8 MB. tests/test_low_vram_texture_mips.py's two)
    const TrimLimits small{1024, 8 * MB, 1536 * MB};
    CHECK(levels_left_out(Shape{3072, 3072, 1, 1, 12}, kRgba8Unit, true, small) == 2);
    CHECK(levels_left_out(terrain, kRgba8Unit, true, small) == 1);
    CHECK(levels_left_out(Shape{3072, 3072, 1, 1, 1}, kRgba8Unit, true, small) == 0);   // (its only level stays)
    CHECK(levels_left_out(Shape{4096, 4096, 1, 1, 13}, Unit{1, 1, 4}, false, small) == 0);   // (decoded ASTC only by size)

    // ---- the mode: 0 off, 2 every block-compressed texture the game makes, any other the list ----
    CHECK(mode(nullptr) == 0 && mode("0") == 0 && mode("1") == 1 && mode("2") == 2);
    CHECK(!uses_list(0) && uses_list(1) && !uses_list(2) && uses_list(3));

    // ---- the queue: oldest first, a second after it was made ----
    Queue<int> q;
    int got = 0;
    q.made(0x1000, 0, 1);
    q.made(0x2000, 500, 2);
    CHECK(q.waiting() == 2);
    CHECK(!q.take(999, &got));                    // (not settled yet)
    CHECK(q.take(1000, &got) && got == 1);
    CHECK(!q.take(1000, &got));                   // (the next one was made half a second later)
    CHECK(q.take(1500, &got) && got == 2);
    CHECK(q.waiting() == 0 && !q.take(99999, &got));
    // (released, or drawn meanwhile: not handed out)
    q.made(0x1000, 2000, 3);
    q.made(0x2000, 2000, 4);
    q.gone(0x1000);
    CHECK(q.take(3000, &got) && got == 4);
    CHECK(!q.take(3000, &got));
    // (made again at the same place: the new one alone, at its own time)
    q.made(0x3000, 4000, 5);
    q.made(0x3000, 4600, 6);
    CHECK(q.waiting() == 1);
    CHECK(!q.take(5000, &got));
    CHECK(q.take(5600, &got) && got == 6);
    CHECK(!q.take(9000, &got));
    // (gone, then made again at the same place: the new one is there)
    q.made(0x4000, 10000, 7);
    q.gone(0x4000);
    q.made(0x4000, 10100, 8);
    CHECK(q.take(11100, &got) && got == 8);
    // (one nobody could prepare for two minutes is let go: made in play, where no frame is light)
    q.made(0x5000, 20000, 9);
    q.made(0x6000, 139000, 10);
    CHECK(q.trim(140000) == 0 && q.waiting() == 2);
    CHECK(q.trim(140001) == 1 && q.waiting() == 1);
    CHECK(q.take(140001, &got) && got == 10);
    q.made(0x7000, 200000, 11);
    CHECK(!q.take(200000 + kStaleMs + 1, &got) && q.waiting() == 0);   // (take lets them go too)

    // ---- when a texture was made, kept until it is released: what a draw's first upload of it is aged by ----
    Queue<int> m;
    int64_t at = -1;
    CHECK(!m.made_at(0x1000, &at));
    m.made(0x1000, 100, 1);
    CHECK(m.made_at(0x1000, &at) && at == 100);
    CHECK(m.take(1100, &got) && got == 1);
    CHECK(m.made_at(0x1000, &at) && at == 100);     // (looked at already: still known, its first draw may come later)
    m.made(0x1000, 5000, 2);                        // (made again at the same place)
    CHECK(m.made_at(0x1000, &at) && at == 5000);
    m.gone(0x1000);
    CHECK(!m.made_at(0x1000, &at));
    m.made(0x2000, 10000, 3);                       // (one let go for its age is still the game's texture)
    CHECK(m.trim(10000 + kStaleMs + 1) == 1 && m.made_at(0x2000, &at) && at == 10000);

    // ---- what is remembered: a texture first drawn soon after it was made (a load's), not one met later in play ----
    // (a session of an hour and a half tripled the list with textures drawn minutes after their load, and each load then
    // prepared them all: 0.5 to 1 GB more video memory on a Steam Deck)
    CHECK(learnable(1000, 1000));
    CHECK(learnable(1000, 1000 + kLearnMs));
    CHECK(!learnable(1000, 1000 + kLearnMs + 1));
    CHECK(kLearnMs >= 60000);   // (an arrival's textures were made up to a minute before their first draw)

    // ---- what the list holds: a texture where the game put it ----
    // (the game makes the same textures in several zones, at other places, and each zone's first frames draw only some of
    // them: kept by their signature alone, every zone prepared what any zone had drawn. Hyrule Field: 1910 textures
    // prepared for the 770 its first frames draw, 0.8 GB more video memory)
    const uint64_t at_a = place(sa, 0x10a9cca400ull), at_b = place(sa, 0x10aa5e0e00ull);
    CHECK(at_a != 0 && at_a != at_b && at_a != sa);
    CHECK(at_a == place(sa, 0x10a9cca400ull));   // (the same zone loaded again puts it there again)
    CHECK(place(sa + 1, 0x10a9cca400ull) != at_a);
    CHECK(place(0, 0x10a9cca400ull) == 0);       // (no signature: no entry)

    // ---- the list is bounded: full, it starts again with the next new texture ----
    // (a save loaded again puts some of its textures elsewhere, each a new entry: it would grow without end)
    std::unordered_set<uint64_t> list;
    CHECK(remember(&list, 5) && list.size() == 1);
    CHECK(!remember(&list, 5) && list.size() == 1);                       // (one it has)
    for (uint64_t i = 1; list.size() < kDrawnMax; i++) CHECK(remember(&list, i << 8));
    CHECK(!remember(&list, 5) && list.size() == kDrawnMax);               // (full, and one it has: nothing changes)
    CHECK(remember(&list, 7) && list.size() == 1 && list.count(7) == 1);  // (full, and a new one: it starts again)
    CHECK(kDrawnMax >= 8192);

    // ---- the signatures drawn before, kept in a file between runs ----
    if (argc > 1) {
        const std::string path = std::string(argv[1]) + "/drawn.bin";
        std::unordered_set<uint64_t> set{1, 2, 0xfeedfacecafebeefull}, back;
        CHECK(!load_drawn(path.c_str(), &back) && back.empty());   // (no file yet)
        CHECK(save_drawn(path.c_str(), set));
        CHECK(load_drawn(path.c_str(), &back) && back == set);
        set.insert(77);
        CHECK(save_drawn(path.c_str(), set));                      // (over the one there)
        back.clear();
        CHECK(load_drawn(path.c_str(), &back) && back == set);
        // (a file cut short, or not one of these: nothing taken from it)
        std::FILE* f = std::fopen(path.c_str(), "rb+");
        CHECK(f);
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fclose(f);
        f = std::fopen(path.c_str(), "wb");
        std::vector<char> junk((size_t)size - 3, 'x');
        std::fwrite(junk.data(), 1, junk.size(), f);
        std::fclose(f);
        back.clear();
        CHECK(!load_drawn(path.c_str(), &back) && back.empty());
        // (a list from before: version 1 held textures drawn at any time, version 2 signatures without their place: not taken)
        f = std::fopen(path.c_str(), "wb");
        const uint32_t old_head[2] = {kDrawnMagic, 2};
        const uint64_t none = 0;
        std::fwrite(old_head, sizeof old_head, 1, f);
        std::fwrite(&none, sizeof none, 1, f);
        std::fclose(f);
        CHECK(kDrawnVersion == 3 && !load_drawn(path.c_str(), &back) && back.empty());
        // (one that says it holds more than a list ever does: not taken)
        f = std::fopen(path.c_str(), "wb");
        const uint32_t head[2] = {kDrawnMagic, kDrawnVersion};
        const std::vector<uint64_t> many(kDrawnMax + 1, 9);
        const uint64_t count = many.size();
        std::fwrite(head, sizeof head, 1, f);
        std::fwrite(&count, sizeof count, 1, f);
        std::fwrite(many.data(), sizeof(uint64_t), many.size(), f);
        std::fclose(f);
        CHECK(!load_drawn(path.c_str(), &back) && back.empty());
        // (a list seeded on disk: =1 reads it, =2 and off leave the file alone and the list empty)
        const std::unordered_set<uint64_t> seeded{11, 22, 33};
        CHECK(save_drawn(path.c_str(), seeded));
        back.clear();
        CHECK(load_list(1, path.c_str(), &back) && back == seeded);
        back.clear();
        CHECK(!load_list(2, path.c_str(), &back) && back.empty());
        CHECK(!load_list(0, path.c_str(), &back) && back.empty());
        CHECK(load_list(mode("1"), path.c_str(), &back) && back == seeded);
    }
    std::printf("PASS: textures prepared ahead\n");
    return 0;
}
