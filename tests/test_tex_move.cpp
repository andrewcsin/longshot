// tex_move (gpu/vk/tex_move.h): what makes a texture the game made again a move of one it finalized, the bytes' samples, the
// moves noted, their confirmation at the registration, the first draw's whole compare and verdict. tests/test_tex_move.py
#define _Static_assert static_assert   // (rx_nvn.h's C11 asserts, which g++ does not take in C++)
#include "../gpu/vk/tex_move.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

static nvn_tex texture(uint64_t gpu, uint64_t serial) {
    nvn_tex t;
    std::memset(&t, 0, sizeof t);
    t.magic = NVN_MAGIC('T', 'E', 'X', 0);
    t.d.target = 1, t.d.format = 0x79, t.d.width = 512, t.d.height = 256, t.d.depth = 1, t.d.levels = 10;
    t.L.size = 0x2c000, t.L.layer_size = 0x2c000, t.L.align = 512, t.L.layers = 1, t.L.bpb = 16, t.L.tileH = 4;
    t.gpu = gpu, t.pool = (const nvn_pool*)0x1000, t.off = (int64_t)(gpu - 0x80000000ull), t.serial = serial;
    return t;
}

int main() {
    // ---- the same texture over another storage ----
    const nvn_tex was = texture(0x90000000ull, 7);
    nvn_tex now = texture(0x98000000ull, 8);
    expect(tex_move::same_texture(was, now), "the same description, pool and size at another storage: a move");
    nvn_tex x = now;
    x.gpu = was.gpu;
    expect(!tex_move::same_texture(was, x), "the same storage: made again in place, not a move");
    x = now, x.d.format = 0x7a;
    expect(!tex_move::same_texture(was, x), "another format");
    x = now, x.d.flags = 0x4;
    nvn_tex y = was;
    y.d.flags = 0x4;
    expect(tex_move::same_texture(was, x) && tex_move::same_texture(y, now), "IMAGE (0x4) alone differs: the game's re-make drops it");
    x = now, x.d.flags = 0x10;
    expect(!tex_move::same_texture(was, x), "LINEAR differs: another storage layout");
    x = now, x.d.flags = 0x40 | 0x4;
    expect(!tex_move::same_texture(was, x), "LINEAR_RENDER_TARGET differs");
    x = now, x.d.levels = 9;
    expect(!tex_move::same_texture(was, x), "another level count");
    x = now, x.d.swizzle_g = 3;
    expect(!tex_move::same_texture(was, x), "another swizzle");
    x = now, x.d.pkg_block_h = 3;
    expect(!tex_move::same_texture(was, x), "another packaged block height");
    x = now, x.has_layout = 1;
    expect(!tex_move::same_texture(was, x), "a packaged layout on one only");
    x = now, x.L.tileH = 3;
    expect(!tex_move::same_texture(was, x), "another block height");
    x = now, x.pool = (const nvn_pool*)0x2000;
    expect(!tex_move::same_texture(was, x), "another pool");
    x = now, x.gpu = was.gpu + 0x1000;
    expect(!tex_move::same_texture(was, x), "a storage overlapping the old one");
    x = now, x.gpu = was.gpu + was.L.size;
    expect(tex_move::same_texture(was, x), "right after the old one: apart");
    x = now, x.gpu = 1ull << 40;
    expect(!tex_move::same_texture(was, x), "a virtual pool's storage");
    x = now, x.gpu = 0;
    expect(!tex_move::same_texture(was, x), "no storage");
    x = now, x.serial = was.serial;
    expect(!tex_move::same_texture(was, x), "the same initialization");
    nvn_tex empty = was, empty2 = now;
    empty.L.size = empty2.L.size = 0;
    expect(!tex_move::same_texture(empty, empty2), "no bytes");

    // ---- the bytes, sampled ----
    std::vector<uint8_t> a(1 << 20), b;
    for (size_t i = 0; i < a.size(); i++) a[i] = (uint8_t)(i * 2654435761u >> 13);
    b = a;
    expect(tex_move::samples_match(a.data(), b.data(), a.size()), "a copy matches");
    b[0] ^= 1;
    expect(!tex_move::samples_match(a.data(), b.data(), a.size()), "the first byte differs");
    b = a, b[a.size() - 1] ^= 1;
    expect(!tex_move::samples_match(a.data(), b.data(), a.size()), "the last byte differs");
    b = a;
    std::memset(b.data() + 4096, 0, a.size() - 8192);   // (a copy of the edges alone: the middle never copied)
    expect(!tex_move::samples_match(a.data(), b.data(), a.size()), "only the edges copied");
    {   // (where a piece is: its middle, the step's multiple from the first 4 KB; one byte there differs)
        const uint64_t n = a.size(), step = (n - 8192) / 33;
        std::vector<uint8_t> c = a;
        c[4096 + 5 * step] ^= 0x80;
        expect(!tex_move::samples_match(a.data(), c.data(), n), "a sampled piece differs");
    }
    std::vector<uint8_t> s1(6000, 3), s2(6000, 3);
    expect(tex_move::samples_match(s1.data(), s2.data(), s1.size()), "a small storage: compared whole");
    s2[3000] = 4;
    expect(!tex_move::samples_match(s1.data(), s2.data(), s1.size()), "a small storage differing anywhere");
    std::vector<uint8_t> m1(9000, 1), m2(9000, 1);
    m2[4500] = 2;
    expect(!tex_move::samples_match(m1.data(), m2.data(), m1.size()), "too short for pieces: the middle compared whole");
    expect(!tex_move::samples_match(nullptr, m2.data(), m2.size()), "unreadable");

    // ---- noted, confirmed at the registration, judged at the first draw ----
    tex_move::Hints hints(4);
    hints.add(8, was.gpu, 7);
    expect(hints.find(8) && hints.find(8)->from_gpu == was.gpu && !hints.find(8)->state, "a move noted");
    expect(!hints.find(7), "the old texture is not one");
    tex_move::Image none;
    tex_move::Image img{true, 42, 1000};
    expect(tex_move::confirm(hints, 9, 7, img) == tex_move::Confirm::none, "no move noted for it: nothing");
    expect(tex_move::confirm(hints, 8, 5, img) == tex_move::Confirm::wrong_slot, "the slot held another texture: refused");
    expect(hints.find(8)->state == -1, "refused for good");
    expect(tex_move::confirm(hints, 8, 7, img) == tex_move::Confirm::none, "asked again: nothing changes");
    hints.add(8, was.gpu, 7);
    expect(tex_move::confirm(hints, 8, 7, img) == tex_move::Confirm::confirmed, "the slot held the finalized one: confirmed");
    const tex_move::Hint* h = hints.find(8);
    expect(h->state == 1 && h->src_gpu == was.gpu && h->src_id == 42 && h->src_gen == 1000, "the image noted");
    // (a move of a texture not drawn at its in-between storage: the image of the move before it)
    hints.add(9, now.gpu, 8);
    expect(tex_move::confirm(hints, 9, 8, none) == tex_move::Confirm::chained, "no image there: the move before's");
    expect(hints.find(9)->src_gpu == was.gpu && hints.find(9)->src_id == 42, "the move before's image");
    hints.add(11, 0xa0000000ull, 10);
    expect(tex_move::confirm(hints, 11, 10, none) == tex_move::Confirm::no_image, "no image and no move before: refused");

    tex_move::Source s;
    s.found = true, s.id = 42, s.upload_gen = 1000, s.uploaded = true;
    const auto clean = [] { return false; };
    const auto dirty = [] { return true; };
    const auto same = [] { return false; };   // (the whole compare at the first draw: no byte differs)
    expect(tex_move::judge(nullptr, s, clean, same) == tex_move::Verdict::no_hint, "no move: as before");
    expect(tex_move::judge(hints.find(11), s, clean, same) == tex_move::Verdict::not_confirmed, "refused at the registration");
    tex_move::Hint seen;
    expect(tex_move::judge(&seen, s, clean, same) == tex_move::Verdict::not_confirmed, "not registered yet");
    expect(tex_move::judge(h, s, clean, same) == tex_move::Verdict::take, "everything holds: the image is taken");
    tex_move::Source t = s;
    t.found = false;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::gone, "the image is gone");
    t = s, t.id = 43;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::gone, "another image at that storage");
    t = s, t.upload_gen = 1001;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::changed, "uploaded again since (another texture's bytes)");
    t = s, t.gpu_written = true;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::not_plain, "the GPU drew into it");
    t = s, t.sparse = true;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::not_plain, "a sparse image");
    t = s, t.uploaded = false;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::not_plain, "never filled");
    t = s, t.retrying = true;
    expect(tex_move::judge(h, t, clean, same) == tex_move::Verdict::not_plain, "its upload failed");
    expect(tex_move::judge(h, s, dirty, same) == tex_move::Verdict::written, "its old storage written since its upload");
    expect(tex_move::judge(h, s, clean, [] { return true; }) == tex_move::Verdict::differs,
           "a byte of the new storage differs from the old one's: made as before");
    bool asked = false, compared = false;
    tex_move::judge(h, t, [&] { return asked = true; }, [&] { return compared = true; });
    expect(!asked && !compared, "the page generations and the bytes are read only when everything else holds");
    tex_move::judge(h, s, dirty, [&] { return compared = true; });
    expect(!compared, "written since: the bytes are not compared");

    // ---- the whole compare (storages_equal), in pieces ----
    {
        // (guest memory: two storages of 2.5 MB plus a bit, not a whole number of pieces)
        const uint64_t n = (5ull << 19) + 777, A = 0x100000, B = 0x900000;
        std::vector<uint8_t> mem(0x1000000);
        for (uint64_t i = 0; i < n; i++) mem[A + i] = mem[B + i] = (uint8_t)(i * 2654435761u >> 11);
        const auto read = [&](int, uint64_t gpu, uint64_t len) -> const uint8_t* {
            return gpu + len <= mem.size() ? mem.data() + gpu : nullptr;
        };
        expect(tex_move::storages_equal(A, B, n, read), "the same bytes: equal");
        mem[B + n - 1] ^= 1;
        expect(!tex_move::storages_equal(A, B, n, read), "the last byte (in the last, short piece) differs");
        mem[B + n - 1] ^= 1;
        mem[B + (1ull << 20)] ^= 0x10;
        expect(!tex_move::storages_equal(A, B, n, read), "the first byte of the second piece differs");
        mem[B + (1ull << 20)] ^= 0x10;
        expect(!tex_move::storages_equal(A, mem.size() - 100, n, read), "unreadable: not the same");
        expect(!tex_move::storages_equal(A, B, 0, read), "no bytes: not the same");
        // (two buffers: b's piece read into the other one leaves a's as it was)
        std::vector<uint8_t> buf[2];
        const auto copied = [&](int which, uint64_t gpu, uint64_t len) -> const uint8_t* {
            buf[which].assign(mem.begin() + (ptrdiff_t)gpu, mem.begin() + (ptrdiff_t)(gpu + len));
            return buf[which].data();
        };
        expect(tex_move::storages_equal(A, B, n, copied), "read into two buffers: equal");
        mem[B + 3] ^= 1;
        expect(!tex_move::storages_equal(A, B, n, copied), "read into two buffers: a difference found");
        mem[B + 3] ^= 1;
    }

    // ---- a move's whole life, the game's memory simulated: the game's thread, the registration, the first draw ----
    {
        // (a texture of 1 MB at A, its image uploaded from there at generation 2000; the game copies it to B and makes it again)
        const uint64_t n = 1 << 20, A = 0x200000, B = 0xa00000;
        std::vector<uint8_t> mem(0x1000000);
        for (uint64_t i = 0; i < n; i++) mem[A + i] = (uint8_t)(i * 40503u >> 7);
        const auto read = [&](int, uint64_t gpu, uint64_t) -> const uint8_t* { return mem.data() + gpu; };
        const auto life = [&](auto between) {
            std::memcpy(mem.data() + B, mem.data() + A, n);                      // (the game's copy)
            between(0);                                                           // (before Initialize)
            tex_move::Hints hs;
            if (tex_move::samples_match(mem.data() + A, mem.data() + B, n)) hs.add(31, A, 30);   // (Initialize: the filter)
            between(1);                                                           // (between Initialize and the first draw)
            tex_move::confirm(hs, 31, 30, tex_move::Image{true, 77, 2000});      // (the registration)
            tex_move::Source src;
            src.found = true, src.id = 77, src.upload_gen = 2000, src.uploaded = true;
            // (the old storage is not written: the page generations say nothing; the bytes are compared as read now)
            return tex_move::judge(hs.find(31), src, [] { return false; },
                                   [&] { return !tex_move::storages_equal(A, B, n, read); });
        };
        expect(life([](int) {}) == tex_move::Verdict::take, "a move nothing wrote after: the image taken");
        // (review of #1810: the CPU writes the NEW storage after Initialize compared it and before the first draw. Only the old
        // storage's writes were asked: the image (the old bytes) was taken, under a generation that already had that write)
        expect(life([&](int when) { if (when == 1) mem[B + 4096 + 3] ^= 0x5a; }) == tex_move::Verdict::differs,
               "the new storage written between Initialize and the first draw: made as before");
        expect(life([&](int when) { if (when == 1) std::memset(mem.data() + B + n / 2, 0, 64 << 10); }) ==
                   tex_move::Verdict::differs,
               "64 KB of the new storage cleared after Initialize: made as before");
        // (review of #1810: a difference outside the sampled places, made before Initialize: the samples match, so the game's
        // thread notes the move; the samples are a filter only, and the whole compare at the first draw refuses it)
        const uint64_t step = (n - 8192) / 33, off = 4096 + 3 * step + step / 2;   // (half way between two pieces)
        expect(off > 4096 + 3 * step + 128 && off + 128 < 4096 + 4 * step - 128, "the fixture's byte is outside the samples");
        {
            std::memcpy(mem.data() + B, mem.data() + A, n);
            mem[B + off] ^= 1;
            expect(tex_move::samples_match(mem.data() + A, mem.data() + B, n), "the samples miss a difference between them");
        }
        expect(life([&](int when) { if (when == 0) mem[B + off] ^= 1; }) == tex_move::Verdict::differs,
               "a difference outside the samples: made as before");
    }

    // ---- the oldest go past the cap ----
    tex_move::Hints few(2);
    few.add(1, 0x1000, 100), few.add(2, 0x2000, 101), few.add(3, 0x3000, 102);
    expect(!few.find(1) && few.find(2) && few.find(3) && few.size() == 2, "past the cap the oldest goes");
    few.erase(2);
    expect(!few.find(2) && few.size() == 1, "taken: gone");
    few.add(4, 0x4000, 103), few.add(5, 0x5000, 104);
    expect(few.size() <= 2 && few.find(5), "bounded after an erase too");

    if (failures) return 1;
    std::printf("tex_move: all passed\n");
    return 0;
}
