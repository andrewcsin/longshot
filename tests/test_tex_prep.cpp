// tex_prep (gpu/vk/tex_prep.h): which textures the workers prepare and for which route, the storage's hash as the upload makes
// it, an ASTC texture's buffer layout, the prepared ones' room and order, and the first upload's verdict. tests/test_tex_prep.py
#include "../gpu/vk/tex_prep.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

using tex_prep::Kind;

static tex_prep::Format bc1() {
    tex_prep::Format f;
    f.known = true, f.bpb = 8, f.block_w = 4, f.block_h = 4;
    return f;
}
static tex_prep::Format rgba8() {
    tex_prep::Format f;
    f.known = true, f.bpb = 4;
    return f;
}
static tex_prep::Format astc6() {
    tex_prep::Format f;
    f.known = true, f.astc = true, f.bpb = 16, f.block_w = 6, f.block_h = 6;
    return f;
}

int main() {
    // ---- the image's layers and levels, as create() makes them ----
    expect(tex_prep::layers_of(tex_prep::kTarget2D, 7) == 1, "2D: one layer whatever its depth");
    expect(tex_prep::layers_of(tex_prep::kTarget2DArray, 90) == 90, "2D array: its depth");
    expect(tex_prep::layers_of(tex_prep::kTarget2DArray, 0) == 1, "2D array of depth 0: one layer");
    expect(tex_prep::layers_of(tex_prep::kTargetCube, 1) == 6, "cube map: six");
    expect(tex_prep::layers_of(tex_prep::kTargetCubeArray, 3) == 6 && tex_prep::layers_of(tex_prep::kTargetCubeArray, 12) == 12,
           "cube array: its depth, at least six");
    expect(tex_prep::layers_of(0x2 /* 3D */, 4) == 0 && tex_prep::layers_of(0x0 /* 1D */, 1) == 0 &&
               tex_prep::layers_of(0x5 /* 2D MS */, 1) == 0 && tex_prep::layers_of(0x7 /* rectangle */, 1) == 0,
           "3D, 1D, multisampled and rectangles: left alone");
    expect(tex_prep::levels_of(20, 1024, 512) == 11, "levels: at most a full chain (1024: 11)");
    expect(tex_prep::levels_of(0, 64, 64) == 1, "levels: at least one");
    expect(tex_prep::levels_of(5, 1365, 1365) == 5, "levels: the description's when fewer");

    // ---- which textures, which route ----
    const uint64_t gpu = 0x100000000ull;
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0, 0, 1, gpu, 4u << 20, true) == Kind::cpu, "BC1 4 MB: the CPU route");
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0, 0, 1, gpu, 33u << 20, true) == Kind::none, "BC over 32 MB: not");
    expect(tex_prep::kind_of(rgba8(), tex_prep::kTarget2D, 0, 0, 1, gpu, 4u << 20, true) == Kind::cpu,
           "uncompressed 4 MB: the CPU route");
    expect(tex_prep::kind_of(rgba8(), tex_prep::kTarget2D, 0, 0, 1, gpu, 8u << 20, true) == Kind::none,
           "uncompressed from 8 MB: the GPU unswizzle's");
    expect(tex_prep::kind_of(astc6(), tex_prep::kTarget2DArray, 0, 0, 90, gpu, 57u << 20, true) == Kind::astc,
           "ASTC array 57 MB: the decoder's");
    expect(tex_prep::kind_of(astc6(), tex_prep::kTarget2D, 0, 0, 1, gpu, 257u << 20, true) == Kind::none, "ASTC over 256 MB: not");
    tex_prep::Format depth = rgba8();
    depth.depth = true;
    expect(tex_prep::kind_of(depth, tex_prep::kTarget2D, 0, 0, 1, gpu, 1u << 20, true) == Kind::none, "depth: not");
    tex_prep::Format wide = rgba8();
    wide.widened = true;
    expect(tex_prep::kind_of(wide, tex_prep::kTarget2D, 0, 0, 1, gpu, 1u << 20, true) == Kind::none, "widened: not");
    tex_prep::Format unknown;
    expect(tex_prep::kind_of(unknown, tex_prep::kTarget2D, 0, 0, 1, gpu, 1u << 20, true) == Kind::none, "unknown format: not");
    for (int flag : {0x1, 0x2, 0x8, 0x10, 0x20, 0x40, 0x80, 0x100})
        expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, flag, 0, 1, gpu, 1u << 20, true) == Kind::none,
               "a render target's or linear storage flag: not");
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0x4 /* IMAGE */, 0, 1, gpu, 1u << 20, true) == Kind::cpu,
           "the IMAGE flag alone: prepared");
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0, 4, 1, gpu, 1u << 20, true) == Kind::none, "multisampled: not");
    expect(tex_prep::kind_of(bc1(), 0x2, 0, 0, 4, gpu, 1u << 20, true) == Kind::none, "3D: not");
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0, 0, 1, gpu, 1u << 20, false) == Kind::none, "not one run: not");
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0, 0, 1, 1ull << 39, 1u << 20, true) == Kind::none,
           "a virtual pool's storage: not");
    expect(tex_prep::kind_of(bc1(), tex_prep::kTarget2D, 0, 0, 1, 0, 1u << 20, true) == Kind::none, "no storage: not");

    // ---- the hash: the upload's for ASTC reuse (64 MB pieces folded in), whoever reads the bytes ----
    {
        const uint64_t n = (64ull << 20) * 2 + 12345;
        std::vector<uint8_t> a(n);
        for (uint64_t i = 0; i < n; i++) a[i] = (uint8_t)(i * 2654435761u >> 13);
        astc_reuse::Hasher ref;   // (reuse_upload's loop)
        for (uint64_t at = 0; at < n; at += 64ull << 20) {
            const uint64_t k = std::min<uint64_t>(64ull << 20, n - at);
            ref.add(a.data() + at, k);
        }
        const uint64_t h = tex_prep::hash_storage(n, [&](uint64_t at, uint64_t) { return (const uint8_t*)a.data() + at; });
        expect(h == ref.h, "hash_storage is reuse_upload's hash");
        std::vector<uint8_t> scratch;   // (a reader that copies each piece, as guest_bytes does for kept pages)
        const uint64_t h2 = tex_prep::hash_storage(n, [&](uint64_t at, uint64_t k) {
            scratch.assign(a.begin() + (ptrdiff_t)at, a.begin() + (ptrdiff_t)(at + k));
            return (const uint8_t*)scratch.data();
        });
        expect(h2 == h, "the same bytes read another way: the same hash");
        std::vector<uint8_t> b = a;
        b[n - 1] ^= 1;   // (one byte the game wrote since, at the end)
        expect(tex_prep::hash_storage(n, [&](uint64_t at, uint64_t) { return (const uint8_t*)b.data() + at; }) != h,
               "one byte changed: another hash");
        b = a;
        b[(64ull << 20) + 7] ^= 0x80;   // (and in the second piece)
        expect(tex_prep::hash_storage(n, [&](uint64_t at, uint64_t) { return (const uint8_t*)b.data() + at; }) != h,
               "one bit changed in another piece: another hash");
        expect(tex_prep::hash_storage(0, [&](uint64_t, uint64_t) { return (const uint8_t*)nullptr; }) == 0, "nothing: 0");
    }

    // ---- an ASTC texture's buffer: whole layers, a layer every stride bytes ----
    {
        uint64_t stride = 0, bytes = 0;
        expect(tex_prep::astc_layout(90ull * 0xA0000, 90, 0xA0000, 256, &stride, &bytes) && stride == 0xA0000 &&
                   bytes == 90ull * 0xA0000,
               "an array: its layer size, all layers");
        expect(tex_prep::astc_layout(0x2C000, 1, 0x20000, 256, &stride, &bytes) && stride == 0x2C000 && bytes == 0x2C000,
               "one layer: the storage's size where larger than the layer's");
        expect(!tex_prep::astc_layout(3 * 0x1010, 3, 0x1010, 256, &stride, &bytes),
               "a layer size off the binding alignment: not");
        expect(!tex_prep::astc_layout(0, 0, 0, 256, &stride, &bytes), "no layers: not");
        expect(tex_prep::astc_layout(5 * 0x1000 + 64, 5, 0x1000, 256, &stride, &bytes) && bytes == 5 * 0x1000 + 64,
               "storage past the last layer: all of it kept");
        expect(tex_prep::place(0) == 0 && tex_prep::place(1) == 16 && tex_prep::place(32) == 32 && tex_prep::place(33) == 48,
               "pieces placed on 16 bytes");
    }

    // ---- the first upload's verdict ----
    expect(tex_prep::judge(0x1235, 0x1235, false) == tex_prep::Use::take, "the same hash: taken");
    expect(tex_prep::judge(0x1235, 0x1237, false) == tex_prep::Use::differs, "written since: not");
    expect(tex_prep::judge(0x1235, 0x1235, true) == tex_prep::Use::live_read_kept,
           "a part read live where a capture keeps pages: not");
    {
        tex_prep::Sub s;
        s.src_off = 0x1000, s.span = 0x2000;
        expect(!tex_prep::runs_past(s, 0x3000) && tex_prep::runs_past(s, 0x2fff), "a span past the storage's end");
    }

    // ---- the ready ones: by serial, the room, the oldest let go first ----
    {
        using Item = std::unique_ptr<int>;
        tex_prep::Ready<Item> r(100);
        std::vector<Item> out;
        r.add(1, 40, 0, std::make_unique<int>(1), out);
        r.add(2, 40, 10, std::make_unique<int>(2), out);
        expect(out.empty() && r.bytes() == 80 && r.size() == 2, "two in the room");
        r.add(3, 40, 20, std::make_unique<int>(3), out);
        expect(out.size() == 1 && *out[0] == 1 && r.bytes() == 80 && r.dropped_for_room() == 1, "past the room: the oldest goes");
        out.clear();
        Item got;
        expect(!r.take(1, &got), "the one let go is not there");
        expect(r.take(2, &got) && got && *got == 2 && r.bytes() == 40, "taken by its serial");
        expect(!r.take(2, &got), "taken once");
        r.add(4, 500, 30, std::make_unique<int>(4), out);
        expect(out.size() == 1 && *out[0] == 4 && r.size() == 1 && r.dropped_for_room() == 2, "larger than the room: handed back");
        out.clear();
        expect(r.gone(3, out) && out.size() == 1 && *out[0] == 3 && r.size() == 0 && r.bytes() == 0, "finalized: handed back");
        out.clear();
        expect(!r.gone(3, out) && out.empty(), "finalized twice: nothing");
        r.add(5, 10, 100, std::make_unique<int>(5), out);
        r.add(6, 10, 200, std::make_unique<int>(6), out);
        r.add(5, 20, 250, std::make_unique<int>(55), out);   // (prepared again: replaces, the old one handed back)
        expect(out.size() == 1 && *out[0] == 5 && r.bytes() == 30 && r.size() == 2, "a serial prepared again replaces");
        out.clear();
        expect(r.age(400, 250, out) == 0 && r.size() == 2, "none older than the limit");
        expect(r.age(460, 250, out) == 1 && out.size() == 1 && *out[0] == 6 && r.size() == 1, "the old one aged out");
        out.clear();
        expect(r.take(5, &got) && *got == 55, "the newer one stays");
        expect(r.age(100000, 1, out) == 0 && r.size() == 0 && r.bytes() == 0, "empty: nothing ages");
    }

    // ---- workers ----
    expect(tex_prep::workers(0, 4) == 1 && tex_prep::workers(0, 16) == 2 && tex_prep::workers(3, 4) == 3 &&
               tex_prep::workers(40, 4) == 8,
           "workers: one, two from 8 CPUs, or as asked (at most 8)");
    // ---- on or off: unset, on with 8 usable CPUs or fewer; the switch either way ----
    expect(tex_prep::mode(-1, 4) == 1 && tex_prep::mode(-1, 8) == 1 && tex_prep::mode(-1, 9) == 0 && tex_prep::mode(-1, 16) == 0,
           "unset: on with 8 usable CPUs or fewer, off above");
    expect(tex_prep::mode(0, 4) == 0 && tex_prep::mode(1, 16) == 1 && tex_prep::mode(2, 16) == 2 && tex_prep::mode(2, 4) == 2,
           "RX_VK_TEX_PREP=0, 1 or 2 whatever the CPUs");

    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("tex_prep: all passed\n");
    return 0;
}
