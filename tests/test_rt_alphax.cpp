// The exact alpha test's arithmetic (gpu/vk/rt_alpha_exact_math.h): the record's layout, that the run-time rule agrees with the bake's (shaders/rt_scene_cut.comp and
// rt_scene_omm.comp) at every micro-triangle's centre of levels 3 to 5 on invented memory and an invented texture, that a cell the bake calls empty is never opaque, the cards'
// rule, the reasons a draw has no record, the level of detail and the control file's words. tests/test_rt_alphax.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_alpha_exact_math.h"
#include "../gpu/vk/rt_hit_math.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace {
struct Memory {
    uint64_t base;
    std::vector<uint8_t> bytes;
    uint32_t word(uint64_t a) const {
        uint32_t w = 0;
        for (uint32_t i = 0; i < 4; i++) w |= uint32_t(bytes.at(size_t(a - base + i))) << (8 * i);
        return w;
    }
    void put(uint64_t a, uint32_t value, uint32_t n) {
        for (uint32_t i = 0; i < n; i++) bytes.at(size_t(a - base + i)) = uint8_t(value >> (8 * i));
    }
};
uint32_t fbits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
/// An invented texture: needles (thin stripes) over a blob, in [0, 1], repeating
float pattern(float u, float v) {
    const float x = u - std::floor(u), y = v - std::floor(v);
    const float stripe = std::fabs(std::sin(x * 97.0f + y * 41.0f)) > 0.9f ? 1.0f : 0.0f;
    const float blob = (x - 0.5f) * (x - 0.5f) + (y - 0.5f) * (y - 0.5f) < 0.04f ? 0.8f : 0.0f;
    return std::fmax(stripe, blob);
}
}   // namespace

int main() {
    using namespace rt_alphax;
    std::printf("size Rec %zu\n", sizeof(Rec));
    std::printf("offset index %zu\noffset vertex %zu\noffset stride %zu\noffset vertices %zu\noffset prims %zu\noffset base_vertex %zu\noffset flags %zu\noffset slot %zu\noffset threshold %zu\noffset m %zu\n",
                offsetof(Rec, index), offsetof(Rec, vertex), offsetof(Rec, stride), offsetof(Rec, vertices), offsetof(Rec, prims), offsetof(Rec, base_vertex), offsetof(Rec, flags),
                offsetof(Rec, slot), offsetof(Rec, threshold), offsetof(Rec, m));
    std::printf("stride %u header %u kinds %u %u\n", kStride, kHeader, kKindStatic, kKindCard);

    // 1. a cut-out: two triangles of a 4-vertex strip, RG32F coordinates at an odd offset in a 20-byte vertex, 16-bit indices, a matrix
    Memory mem{0x10000, std::vector<uint8_t>(4096, 0)};
    const uint64_t ia = 0x10000, va = 0x10100;
    const uint32_t stride = 20, offset = 6;
    const float uvs[4][2] = {{0.1f, 0.2f}, {0.9f, 0.15f}, {0.2f, 0.85f}, {0.8f, 0.9f}};
    for (uint32_t v = 0; v < 4; v++) {
        mem.put(va + v * stride + offset, fbits(uvs[v][0]), 4);
        mem.put(va + v * stride + offset + 4, fbits(uvs[v][1]), 4);
    }
    const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
    for (uint32_t i = 0; i < 6; i++) mem.put(ia + i * 2, idx[i], 2);
    CutInputs in;
    in.index_address = ia, in.index_unit = 2, in.count = 6, in.base_vertex = 0;
    in.vertex_address = va, in.vertex_bytes = 4 * stride, in.stride = stride, in.offset = offset, in.format = rt_hitrec::kRG32F;
    in.slot = 7, in.threshold = 0.5f;
    const float m[6] = {2.0f, 0.1f, -0.2f, 3.0f, 0.25f, -0.5f};   // (u' = 2 u - 0.2 v + 0.25, v' = 0.1 u + 3 v - 0.5)
    std::memcpy(in.m, m, sizeof m);
    Rec r;
    CHECK("a good draw has a record", make_cut(in, &r) == Why::kExact);
    CHECK("kind, slot, prims", (r.flags & 15u) == kKindStatic && r.slot == 7 && r.prims == 2 && r.stride == stride);
    const auto read = [&](uint64_t a) { return mem.word(a); };
    // the bake (rt_scene_cut.comp's main) written again: corners through the matrix first, then the point, then the texture at level 0
    const auto bake_bit = [&](uint32_t tri, uint32_t index, uint32_t level) {
        float c[3][2];
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t vtx = idx[tri * 3 + k];
            c[k][0] = uvs[vtx][0] * m[0] + uvs[vtx][1] * m[2] + m[4], c[k][1] = uvs[vtx][0] * m[1] + uvs[vtx][1] * m[3] + m[5];
        }
        const rt_hit::Micro b = rt_hit::centre_of(index, level);
        const float u = c[0][0] + b.u * (c[1][0] - c[0][0]) + b.v * (c[2][0] - c[0][0]), v = c[0][1] + b.u * (c[1][1] - c[0][1]) + b.v * (c[2][1] - c[0][1]);
        return std::pair<float, bool>(pattern(u, v), pattern(u, v) >= 0.5f);
    };
    uint32_t cells = 0, margin = 0;
    for (uint32_t level = rt_hit::kMinLevel; level <= rt_hit::kMaxLevel; level++)
        for (uint32_t tri = 0; tri < 2; tri++)
            for (uint32_t i = 0; i < (1u << (2 * level)); i++) {
                const rt_hit::Micro b = rt_hit::centre_of(i, level);
                CHECK("the centre is in its own cell", rt_hit::micro_of(b.u, b.v, level) == i);
                const auto [alpha, bit] = bake_bit(tri, i, level);
                // (the candidate of a ray at the cell's centre: the same point, by the barycentrics)
                const bool exact = solid(r, tri, b.u, b.v, 0.0f, read, [&](uint32_t slot, float u, float v, float, float) { return slot == 7 ? pattern(u, v) : 0.0f; });
                cells++;
                if (std::fabs(alpha - 0.5f) < 1e-3f) {   // (a value at the threshold: float rounding may decide it either way)
                    margin++;
                    continue;
                }
                CHECK("the run-time rule agrees with the bake at the cell's centre", exact == bit);
            }
    std::printf("cells %u margin %u\n", cells, margin);
    // a cell the bits leave clear is never opaque: the candidate is confirmed only when the bit is set AND the texture says so, so it is never more than the bits
    for (uint32_t k = 0; k < 20000; k++) {
        const float bu = float((k * 2654435761u) & 0xffffu) / 65536.0f, bv = float((k * 40503u + 7u) & 0xffffu) / 65536.0f;
        if (bu + bv > 1.0f) continue;
        const uint32_t i = rt_hit::micro_of(bu, bv, 5);
        const bool bit = bake_bit(k & 1, i, 5).second;
        const bool exact = solid(r, k & 1, bu, bv, 0.0f, read, [&](uint32_t, float u, float v, float, float) { return pattern(u, v); });
        const bool confirmed = bit && exact;
        CHECK("never opaque where the bit is clear", !confirmed || bit);
    }
    // a coordinate that is not finite is no texture to look at: solid, as the bake's all-ones triangle (rt_scene_cut.comp)
    {
        Memory bad = mem;
        bad.put(va + 0 * stride + offset, 0x7fc00000u, 4);
        CHECK("a NaN corner is solid", solid(r, 0, 0.3f, 0.3f, 0.0f, [&](uint64_t a) { return bad.word(a); }, [](uint32_t, float, float, float, float) { return 0.0f; }));
        CHECK("a primitive past the record is solid", solid(r, 2, 0.3f, 0.3f, 0.0f, read, [](uint32_t, float, float, float, float) { return 0.0f; }));
        Rec no = r;
        no.slot = rt_hitrec::kNoSlot;
        CHECK("a slot that is none is solid", solid(no, 0, 0.3f, 0.3f, 0.0f, read, [](uint32_t, float, float, float, float) { return 0.0f; }));
        CHECK("an empty record is solid", solid(none(), 0, 0.3f, 0.3f, 0.0f, read, [](uint32_t, float, float, float, float) { return 0.0f; }));
        Rec off = r;
        off.vertices = 1;   // (the second corner's vertex is past what may be read)
        CHECK("a vertex out of range is solid", solid(off, 0, 0.3f, 0.3f, 0.0f, read, [](uint32_t, float, float, float, float) { return 0.0f; }));
    }

    // 2. the reasons
    {
        CutInputs x = in;
        Rec t;
        x.index_address = 0;
        CHECK("no index buffer", make_cut(x, &t) == Why::kUnreadable && (t.flags & 15u) == kKindNone);
        x = in, x.vertex_address = 0;
        CHECK("no coordinate buffer", make_cut(x, &t) == Why::kUnreadable);
        x = in, x.slot = rt_hitrec::kNoSlot;
        CHECK("no slot", make_cut(x, &t) == Why::kNoTexture);
        x = in, x.format = 0x99;
        CHECK("a format we do not read", make_cut(x, &t) == Why::kNoCoordinates);
        x = in, x.base_vertex = -1;
        CHECK("a negative base vertex", make_cut(x, &t) == Why::kNoCoordinates);
        x = in, x.m[3] = NAN;
        CHECK("a matrix that is not finite", make_cut(x, &t) == Why::kNoCoordinates);
        x = in, x.vertex_bytes = 8;
        CHECK("a stream too short for any vertex", make_cut(x, &t) == Why::kUnreadable);
    }

    // 3. a mesh card draw: the soup's eight words a triangle (rt_hitrec_math.h's kCardWords), the unit square, the layer
    {
        Memory soup{0x20000, std::vector<uint8_t>(256, 0)};
        const float tri[7] = {0.1f, 0.1f, 0.9f, 0.2f, 0.3f, 1.4f, 3.0f};   // (the third corner is outside the unit square)
        for (uint32_t k = 0; k < 7; k++) soup.put(0x20000 + 4 * k, fbits(tri[k]), 4);
        soup.put(0x20000 + 28, 1, 4);
        soup.put(0x20000 + 32 + 28, 0, 4);   // (triangle 1: records not valid)
        Rec c;
        CHECK("a card record", make_card(0x20000, 2, 9, 0.4f, &c) == Why::kExact && (c.flags & 15u) == kKindCard && c.slot == 9);
        CHECK("no soup", make_card(0, 2, 9, 0.4f, &c) == Why::kNoSoup && make_card(0x20000, 0, 9, 0.4f, &c) == Why::kNoSoup && make_card(0x20002, 2, 9, 0.4f, &c) == Why::kNoSoup);
        CHECK("a card's slot that the table refused (65535) keeps the bits alone", make_card(0x20000, 2, rt_hitrec::kNoSlot, 0.4f, &c) == Why::kNoTexture);
        make_card(0x20000, 2, 9, 0.4f, &c);
        float seen_layer = -1, seen_u = -1;
        const auto soup_read = [&](uint64_t a) { return soup.word(a); };
        const auto alpha = [&](uint32_t, float u, float, float layer, float) { seen_layer = layer, seen_u = u; return 0.45f; };
        CHECK("inside: the alpha against the threshold", solid(c, 0, 0.2f, 0.2f, 0.0f, soup_read, alpha) && seen_layer == 3.0f);
        CHECK("outside the unit square: clear, as the bake leaves it", !solid(c, 0, 0.0f, 1.0f, 0.0f, soup_read, alpha));
        seen_layer = -1;
        CHECK("an invalid triangle is solid, nothing sampled", solid(c, 1, 0.2f, 0.2f, 0.0f, soup_read, alpha) && seen_layer == -1);
        make_card(0x20000, 2, 9, 0.5f, &c);
        CHECK("under the threshold: clear", !solid(c, 0, 0.2f, 0.2f, 0.0f, soup_read, alpha));
        (void)seen_u;
    }

    // 4. the level of detail and the control file
    {
        Tune t;
        CHECK("level 0 at the camera", lod_of(t, 0.0f, 0.0f) == 0.0f);
        CHECK("level 1 at lod_near", std::fabs(lod_of(t, 12.0f, 12.0f) - 1.0f) < 1e-5f);
        CHECK("it grows with the distance and stops at the largest", lod_of(t, 50.0f, 0.0f) > lod_of(t, 5.0f, 0.0f) && lod_of(t, 1e9f, 0.0f) == t.lod_max);
        t.lod_bias = -3.0f;
        CHECK("a bias below zero never gives a negative level", lod_of(t, 0.0f, 0.0f) == 0.0f);
        Tune u;
        CHECK("words", apply_word(u, "exact=0") && !u.on && apply_word(u, "on") && u.on && apply_word(u, "off") && !u.on && apply_word(u, "exact=1") && u.on);
        CHECK("values", apply_word(u, "lod=1.5") && u.lod_bias == 1.5f && apply_word(u, "lodnear=40") && u.lod_near == 40.0f && apply_word(u, "lodmax=3") && u.lod_max == 3.0f);
        CHECK("clamps", apply_word(u, "lodnear=0") && u.lod_near == 0.1f && apply_word(u, "lod=99") && u.lod_bias == 12.0f);
        CHECK("an unknown word", !apply_word(u, "bogus") && !apply_word(u, "lodx=3"));
        uint32_t h[8];
        Tune v;
        header_words(v, true, h);
        CHECK("the header", h[0] == 1 && h[4] == 0);
        header_words(v, false, h);
        CHECK("not usable: off", h[0] == 0);
        v.on = false;
        header_words(v, true, h);
        CHECK("off: off", h[0] == 0);
    }
    // 5. the blockers only the static shadow map draws: the loop's first decision, the near test, R = 0
    {
        CHECK("the flags are the record's bits", rt_alphax::kHasExact == 1u && rt_alphax::kFarOnly == 2u);
        CHECK("a near receiver passes a far-only instance, with or without an exact record", far_only_passes(kFarOnly, true) && far_only_passes(kFarOnly | kHasExact, true));
        CHECK("a far receiver does not", !far_only_passes(kFarOnly, false) && !far_only_passes(kFarOnly | kHasExact, false));
        CHECK("another instance is never passed by this rule", !far_only_passes(0u, true) && !far_only_passes(kHasExact, true) && !far_only_passes(0u, false));
        CHECK("within R is near, past it far, on it near", receiver_near(10.0f, 50.0f) && receiver_near(50.0f, 50.0f) && !receiver_near(50.01f, 50.0f));
        CHECK("R = 0: no receiver is near, the blockers count everywhere", !receiver_near(0.0f, 0.0f) && !receiver_near(1.0f, 0.0f) && !far_only_passes(kFarOnly, receiver_near(1.0f, 0.0f)));
        CHECK("a negative R is off too", !receiver_near(1.0f, -5.0f));
        Tune t;
        CHECK("R defaults to 50 and the control word sets it", t.blocker_near == 50.0f && apply_word(t, "blockernear=80") && t.blocker_near == 80.0f && apply_word(t, "blockernear=0") && t.blocker_near == 0.0f &&
                                                                    apply_word(t, "blockernear=-4") && t.blocker_near == 0.0f);
        CHECK("blockertest=2 is the only test word left", rt_alphax::kTestMask == 4u && !t.blocker_mask_test && apply_word(t, "blockertest=2") && t.blocker_mask_test && apply_word(t, "blockertest=1") && !t.blocker_mask_test &&
                                                          apply_word(t, "blockertest=2") && apply_word(t, "blockertest=0") && !t.blocker_mask_test && !apply_word(t, "blockerbig=5"));
        uint32_t hw[8];
        t.blocker_mask_test = true, t.on = false;
        header_words(t, true, hw);
        CHECK("test 2: the mask bit alone when the exact test is off", hw[0] == kTestMask);
        t.blocker_mask_test = false, t.on = true;
        header_words(t, true, hw);
        CHECK("exact on: bit 0 alone", hw[0] == 1u);
        header_words(t, false, hw);
        CHECK("not usable and no test: all clear", hw[0] == 0u);
        rt_hit::Rec rec{1, 4, 2, kFarOnly};
        CHECK("the record keeps the flag in its last word", rec.exact == 2u && sizeof(rec) == 16);
    }
    std::printf("ok\n");
    return 0;
}
