// The textured ray hits' arithmetic (gpu/vk/rt_hitrec_math.h, rt_bindless_math.h): the record's layout, the five texture coordinate formats decoded
// from invented words, how much of a draw's memory a shader may read (proven by a reader that checks every word it is asked for, over all alignments
// and many counts), a hit's coordinate end to end on an invented memory, the reasons a hit has no texture, and the bindless table's slots (the earlier
// prototype's cases, and a fuzz against a model). tests/test_rt_hitrec.py builds and runs this. No Vulkan, no game: every number below is made up.
#include "../gpu/vk/rt_bindless_math.h"
#include "../gpu/vk/rt_hitrec_math.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace {

struct Lcg {
    uint64_t s;
    uint32_t next() { return uint32_t((s = s * 6364136223846793005ull + 1442695040888963407ull) >> 33); }
    float unit() { return float(next() & 0xffffffu) / 16777216.0f; }
};

/// A memory of bytes at a made-up base address (a multiple of 4), read in words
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

uint32_t float_bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
uint16_t half_bits(float f) {   // (a model of the conversion for values we choose: exact in half)
    const uint32_t u = float_bits(f);
    const uint32_t sign = (u >> 16) & 0x8000u;
    if (f == 0.0f) return uint16_t(sign);
    const int e = int((u >> 23) & 255u) - 127 + 15;
    return uint16_t(sign | uint32_t(e) << 10 | ((u >> 13) & 1023u));
}

}   // namespace

int main() {
    using namespace rt_hitrec;
    // 1. the layout, for tests/test_rt_hitrec.py to compare with the GLSL struct's std430 offsets
    std::printf("size Rec %zu\n", sizeof(Rec));
    std::printf("offset index %zu\noffset vertex %zu\noffset stride %zu\noffset vertices %zu\noffset prims %zu\noffset base_vertex %zu\noffset flags %zu\noffset slot %zu\noffset m %zu\n",
                offsetof(Rec, index), offsetof(Rec, vertex), offsetof(Rec, stride), offsetof(Rec, vertices), offsetof(Rec, prims), offsetof(Rec, base_vertex),
                offsetof(Rec, flags), offsetof(Rec, slot), offsetof(Rec, m));
    std::printf("offset program %zu\noffset xflags %zu\noffset vcol %zu\noffset vcol_stride %zu\noffset vcol_vertices %zu\nxflags %u %u\n", offsetof(Rec, program), offsetof(Rec, xflags),
                offsetof(Rec, vcol), offsetof(Rec, vcol_stride), offsetof(Rec, vcol_vertices), kXVcol, kXMatrix);
    std::printf("format RG8 %u RG16F %u RG16 %u RG16SN %u RG32F %u\n", kRG8, kRG16F, kRG16, kRG16SN, kRG32F);
    std::printf("why %u %u %u %u %u %u %u %u\n", kWhyNoRecord, kWhyTerrain, kWhyMesh, kWhyNoUv, kWhyNoColour, kWhyNoSlot, kWhyAddress, kWhyRange);
    std::printf("kinds %u %u %u noslot %u\n", kKindNone, kKindTextured, kKindUvOnly, kNoSlot);
    // flags round trip
    for (uint32_t kind : {0u, 1u, 2u})
        for (uint32_t format : {kRG8, kRG16F, kRG16, kRG16SN, kRG32F})
            for (uint32_t why = 0; why < kWhys; why++) {
                Rec r{};
                r.flags = flags_of(kind, why & 1, format, why, 1 + why % 4);
                CHECK("flags", kind_of(r) == kind && wide_of(r) == bool(why & 1) && format_of(r) == format && why_of(r) == why && class_of(r) == 1 + why % 4);
            }

    // 2. the formats: raw words, decoded here; the python test decodes the same words by its own means (struct) and compares
    struct Case { uint32_t format, lo, hi; };
    const Case cases[] = {
        {kRG16F, uint32_t(half_bits(0.5f)) | uint32_t(half_bits(-2.0f)) << 16, 0},
        {kRG16F, uint32_t(half_bits(1.0f)) | uint32_t(half_bits(0.25f)) << 16, 0},
        {kRG16F, 0x00010001u, 0},   // (the smallest denormals)
        {kRG16F, 0x7c00u | 0xfc00u << 16, 0},   // (infinities)
        {kRG16, 0x0000ffffu, 0},
        {kRG16, 0x8000'4000u, 0},
        {kRG16SN, 0x00007fffu | 0x8000u << 16, 0},   // (-32768 clamps to -1)
        {kRG16SN, 0x0000c000u | 0x00004000u << 16, 0},
        {kRG32F, float_bits(0.125f), float_bits(-3.5f)},
        {kRG32F, float_bits(1024.0f), float_bits(0.0f)},
        {kRG8, 0xffffff80u, 0},
        {kRG8, 0x00004020u, 0},
    };
    for (const Case& c : cases) {
        const Uv uv = decode_uv(c.format, c.lo, c.hi);
        std::printf("decode %u %u %u %08x %08x\n", c.format, c.lo, c.hi, float_bits(uv.u), float_bits(uv.v));
    }
    CHECK("an unknown format decodes to zero", decode_uv(0x99, 123, 456).u == 0.0f && uv_bytes(0x99) == 0 && !uv_format_ok(0x99));
    CHECK("sizes", uv_bytes(kRG8) == 2 && uv_bytes(kRG16F) == 4 && uv_bytes(kRG16) == 4 && uv_bytes(kRG16SN) == 4 && uv_bytes(kRG32F) == 8);

    // 3. how much may be read: a reader that fails on any word outside [a & ~3, floor_end), over every alignment and many counts
    {
        Lcg rng{7};
        uint64_t reads = 0, checked = 0;
        for (uint32_t trial = 0; trial < 20000; trial++) {
            const uint64_t base = 0x1000'0000ull + (uint64_t(rng.next() % 64) << 12);
            const uint32_t unit = (trial & 1) ? 4u : 2u;
            const uint64_t ia = base + (unit == 2 ? (rng.next() % 2u) * 2u : 0u);   // (an index range is aligned to its unit)
            const uint32_t count = 3u * (1u + rng.next() % 40u);
            static const uint32_t kFormats[5] = {kRG8, kRG16F, kRG16, kRG16SN, kRG32F};
            const uint32_t format = kFormats[rng.next() % 5u];
            const uint32_t elem = uv_bytes(format), offset = rng.next() % 12u, stride = elem + rng.next() % 17u;
            const uint64_t va = base + 0x8000 + rng.next() % 4u;   // (a stream may start at any byte: the checks must hold, not the draw be likely)
            const uint64_t vbytes = offset + elem + (rng.next() % 60u) * stride + rng.next() % 5u;
            Memory mem{base, std::vector<uint8_t>(0x8000 + 0x1000, 0)};
            for (auto& b : mem.bytes) b = uint8_t(rng.next());
            Inputs in;
            in.index_address = ia, in.index_unit = unit, in.count = count, in.vertex_address = va, in.vertex_bytes = vbytes, in.stride = stride, in.offset = offset;
            in.format = format, in.has_uv = true, in.has_colour = true, in.slot = 3;
            const Rec r = make(in);
            if (kind_of(r) == kKindNone) {
                CHECK("a draw too short to read has no prims or vertices", safe_prims(ia, unit, count) == 0 || safe_vertices(va, vbytes, stride, offset, elem) == 0);
                continue;
            }
            CHECK("counts", r.prims == safe_prims(ia, unit, count) && r.vertices == safe_vertices(va, vbytes, stride, offset, elem) && r.prims <= count / 3);
            const uint64_t ilo = ia & ~3ull, ihi = floor_end(ia, uint64_t(count) * unit), vlo = va & ~3ull, vhi = floor_end(va, vbytes);
            // every triangle, with indices that are in range and ones that are not (the vertex check must stop those)
            for (uint32_t prim = 0; prim < r.prims; prim++) {
                for (uint32_t k = 0; k < 3; k++) {
                    const uint32_t v = (rng.next() % 4u == 0) ? rng.next() % (r.vertices + 5u) : rng.next() % r.vertices;
                    mem.put(ia + (uint64_t(prim) * 3 + k) * unit, v, unit);
                }
                Uv out;
                bool bad = false;
                const auto read = [&](uint64_t a) {
                    reads++;
                    const bool in_index = a >= ilo && a + 4 <= ihi, in_vertex = a >= vlo && a + 4 <= vhi;
                    if (a % 4 != 0 || (!in_index && !in_vertex)) bad = true;
                    checked++;
                    return in_index || in_vertex ? mem.word(a) : 0u;
                };
                (void)hit_uv(r, prim, 0.25f, 0.5f, read, &out);
                CHECK("no word outside the ranges", !bad);
            }
            // a triangle past the count is refused without a read
            bool read_any = false;
            Uv out;
            CHECK("prim out of range", !hit_uv(r, r.prims, 0.1f, 0.1f, [&](uint64_t) { read_any = true; return 0u; }, &out) && !read_any);
        }
        std::printf("reads checked %llu\n", static_cast<unsigned long long>(checked));
        CHECK("many reads", reads > 100000);
    }

    // 4. a hit's coordinate end to end, per format, 16 and 32 bit indices, at odd strides and offsets
    {
        for (uint32_t format : {kRG8, kRG16F, kRG16, kRG16SN, kRG32F})
            for (uint32_t unit : {2u, 4u}) {
                Memory mem{0x2000'0000ull, std::vector<uint8_t>(4096, 0)};
                const uint64_t ia = mem.base + 64, va = mem.base + 1000;
                const uint32_t stride = 14, offset = 5, base_vertex = 2;
                // three corners, vertices 2+0, 2+1, 2+3 (indices 0, 1, 3); coordinates chosen so each format holds them exactly
                const float cu[3] = {0.0f, 0.5f, 1.0f}, cv[3] = {0.25f, 0.75f, 0.0f};
                const uint32_t index[6] = {0, 1, 3, 3, 1, 0};
                for (uint32_t i = 0; i < 6; i++) mem.put(ia + uint64_t(i) * unit, index[i], unit);
                for (uint32_t c = 0; c < 3; c++) {
                    const uint64_t a = va + uint64_t(base_vertex + index[c]) * stride + offset;
                    switch (format) {
                    case kRG8: mem.put(a, uint32_t(cu[c] * 255.0f) | uint32_t(cv[c] * 255.0f) << 8, 2); break;
                    case kRG16F: mem.put(a, half_bits(cu[c]) | uint32_t(half_bits(cv[c])) << 16, 4); break;
                    case kRG16: mem.put(a, uint32_t(cu[c] * 65535.0f) | uint32_t(cv[c] * 65535.0f) << 16, 4); break;
                    case kRG16SN: mem.put(a, (uint32_t(uint16_t(int16_t(cu[c] * 32767.0f))) & 0xffffu) | uint32_t(uint16_t(int16_t(cv[c] * 32767.0f))) << 16, 4); break;
                    default: mem.put(a, float_bits(cu[c]), 4), mem.put(a + 4, float_bits(cv[c]), 4); break;
                    }
                }
                Inputs in;
                in.index_address = ia, in.index_unit = unit, in.count = 6, in.base_vertex = base_vertex, in.vertex_address = va, in.vertex_bytes = 400;
                in.stride = stride, in.offset = offset, in.format = format, in.has_uv = true, in.has_colour = true, in.slot = 17;
                in.m[0] = 2.0f, in.m[1] = 0.0f, in.m[2] = 0.0f, in.m[3] = -1.0f, in.m[4] = 0.5f, in.m[5] = 3.0f;   // (u' = 2u + 0.5; v' = -v + 3)
                // (the record keeps the stream's first coordinate: vertex address + offset)
                const Rec r = make(in);
                CHECK("textured", kind_of(r) == kKindTextured && r.slot == 17 && r.base_vertex == base_vertex && wide_of(r) == (unit == 4));
                Uv uv;
                const auto read = [&](uint64_t a) { return mem.word(a); };
                CHECK("a hit", hit_uv(r, 0, 0.25f, 0.5f, read, &uv));
                const float w0 = 1.0f - 0.25f - 0.5f;
                const float pu = w0 * cu[0] + 0.25f * cu[1] + 0.5f * cu[2], pv = w0 * cv[0] + 0.25f * cv[1] + 0.5f * cv[2];
                // (the formats that quantise land within their step)
                const float tol = format == kRG8 ? 1.0f / 100 : format == kRG16F || format == kRG32F ? 1e-6f : 1.0f / 20000;
                CHECK("u", std::fabs(uv.u - (2.0f * pu + 0.5f)) < tol * 3.0f);
                CHECK("v", std::fabs(uv.v - (-pv + 3.0f)) < tol * 3.0f);
                // the second triangle's corners are indices 3, 1, 0
                CHECK("a hit, second triangle", hit_uv(r, 1, 0.0f, 1.0f, read, &uv) && std::fabs(uv.u - (2.0f * cu[0] + 0.5f)) < tol * 3.0f);
                // the same record as the coordinate alone: a hit still has one
                in.slot = kNoSlot;
                const Rec r2 = make(in);
                CHECK("uv only", kind_of(r2) == kKindUvOnly && why_of(r2) == kWhyNoSlot && r2.slot == kNoSlot && hit_uv(r2, 0, 0.25f, 0.5f, read, &uv));
                // out of range: a vertex past the stream's end, a stride that runs off, not finite
                Rec far = r;
                far.base_vertex = 100000;
                CHECK("a vertex out of range is no hit", !hit_uv(far, 0, 0.25f, 0.5f, read, &uv));
                Rec none = r;
                none.flags = flags_of(0, false, format, kWhyTerrain, kTerrain);
                CHECK("kind 0 is no hit", !hit_uv(none, 0, 0.25f, 0.5f, read, &uv));
                CHECK("a point that is not a number is no hit", !hit_uv(r, 0, NAN, 0.5f, read, &uv));
            }
        // a coordinate that is not finite (half precision infinity)
        Memory mem{0x3000'0000ull, std::vector<uint8_t>(256, 0)};
        mem.put(mem.base + 0, 0, 2), mem.put(mem.base + 2, 0, 2), mem.put(mem.base + 4, 0, 2);   // (indices 0, 0, 0)
        mem.put(mem.base + 64, 0x7c00u | 0x3c00u << 16, 4);                                       // (u = inf, v = 1)
        Inputs in;
        in.index_address = mem.base, in.index_unit = 2, in.count = 3, in.vertex_address = mem.base + 64, in.vertex_bytes = 64, in.stride = 4, in.format = kRG16F;
        in.has_uv = true, in.has_colour = true, in.slot = 1;
        Uv uv;
        CHECK("an infinite coordinate is no hit", !hit_uv(make(in), 0, 0.2f, 0.2f, [&](uint64_t a) { return mem.word(a); }, &uv));
    }

    // 4b. the base colour's parts beyond the texture: the program, the vertex colour (a stream of its own, bounded as the coordinate's is) and the matrix
    {
        Memory mem{0x4000'0000ull, std::vector<uint8_t>(1024, 0)};
        const uint64_t ia = mem.base, uva = mem.base + 64, ca = mem.base + 256;
        for (uint32_t i = 0; i < 3; i++) {
            mem.put(ia + i * 2, i, 2), mem.put(ia + 6 + i * 2, i, 2);   // (six indices: the words rule leaves a triangle for a count of 3 only when 4 bytes follow)
            mem.put(uva + i * 8, float_bits(i == 1 ? 1.0f : 0.0f), 4), mem.put(uva + i * 8 + 4, float_bits(i == 2 ? 1.0f : 0.0f), 4);   // (0,0) (1,0) (0,1)
            mem.put(ca + 3 + i * 6, 0xff000000u | 0xffu << (8 * i), 4);                                                              // (red, green, blue; stride 6, offset 3: unaligned words)
        }
        Inputs in;
        in.index_address = ia, in.index_unit = 2, in.count = 6, in.vertex_address = uva, in.vertex_bytes = 24, in.stride = 8, in.format = kRG32F;
        in.has_uv = true, in.has_colour = true, in.slot = 4;
        in.has_vcol = true, in.vcol_address = ca, in.vcol_bytes = 24, in.vcol_stride = 6, in.vcol_offset = 3;
        in.program = 0x1122334455667788ull, in.matrix_from_lit = true;
        const float tile[6] = {7, 0, 0, 7, 0, -6};
        std::memcpy(in.m, tile, sizeof tile);
        const auto read = [&](uint64_t a) { return mem.word(a); };
        Rec r = make(in);
        CHECK("flags", (r.xflags & kXVcol) && (r.xflags & kXMatrix) && r.vcol_vertices == 3 && r.vcol_stride == 6);
        CHECK("program", r.program[0] == 0x55667788u && r.program[1] == 0x11223344u);
        Uv uv;
        Surface extra;
        CHECK("a hit with a colour", hit_uv(r, 0, 0.25f, 0.5f, read, &uv, &extra));
        CHECK("colour", extra.has_vcol && std::fabs(extra.vcol.r - 0.25f) < 1e-6f && std::fabs(extra.vcol.g - 0.25f) < 1e-6f && std::fabs(extra.vcol.b - 0.5f) < 1e-6f);
        CHECK("raw", std::fabs(extra.raw.u - 0.25f) < 1e-6f && std::fabs(extra.raw.v - 0.5f) < 1e-6f);
        CHECK("matrix", std::fabs(uv.u - 1.75f) < 1e-5f && std::fabs(uv.v - (-2.5f)) < 1e-5f);
        CHECK("the same hit without asking for the extras", hit_uv(r, 0, 0.25f, 0.5f, read, &uv) && std::fabs(uv.u - 1.75f) < 1e-5f);
        // the colour's bounds: a stream too short for its vertices has none; a record that names more vertices than the indices' vertex is refused
        Inputs shorter = in;
        shorter.vcol_bytes = 8;   // (room for the first vertex's colour only: the vertices 1 and 2 would run past)
        const Rec r_short = make(shorter);
        CHECK("a short colour stream is cut to what it holds", (r_short.xflags & kXVcol) && r_short.vcol_vertices == 1);
        CHECK("a hit whose corner has no colour is no hit", !hit_uv(r_short, 0, 0.25f, 0.5f, read, &uv, &extra));
        shorter.vcol_bytes = 5;
        CHECK("no room for any colour, no flag", !(make(shorter).xflags & kXVcol));
        Inputs plain = in;
        plain.has_vcol = false, plain.matrix_from_lit = false;
        const Rec r_plain = make(plain);
        CHECK("no colour without the draw's say", r_plain.xflags == 0 && hit_uv(r_plain, 0, 0.25f, 0.5f, read, &uv, &extra) && !extra.has_vcol && extra.vcol.r == 1.0f);
        Rec no_uv = make(Inputs{});
        CHECK("no coordinate: no colour either", kind_of(no_uv) == kKindNone && no_uv.xflags == 0);
        // the vertex colour's decoding, and which matrices are taken
        const Rgb c = decode_rgba8(0xff804020u);
        CHECK("rgba8", std::fabs(c.r - 32.0f / 255.0f) < 1e-7f && std::fabs(c.g - 64.0f / 255.0f) < 1e-7f && std::fabs(c.b - 128.0f / 255.0f) < 1e-7f);
        const float identity[6] = {1, 0, 0, 1, 0, 0}, rotated[6] = {0, -7, 7, 0, 0, 1}, flat[6] = {1, 1, 1, 1, 0, 0}, huge[6] = {5000, 0, 0, 1, 0, 0}, nan[6] = {NAN, 0, 0, 1, 0, 0}, zero[6] = {};
        CHECK("matrices", matrix_usable(identity) && matrix_usable(tile) && matrix_usable(rotated) && !matrix_usable(flat) && !matrix_usable(huge) && !matrix_usable(nan) && !matrix_usable(zero));
        std::printf("base colour: program, vertex colour, matrix ok\n");
    }

    // 5. the reasons, in their order
    {
        Inputs in;
        in.index_address = 0x1000, in.index_unit = 2, in.count = 30, in.vertex_address = 0x2000, in.vertex_bytes = 1000, in.stride = 16, in.format = kRG16F;
        in.has_uv = true, in.has_colour = true, in.slot = 5;
        CHECK("textured", kind_of(make(in)) == kKindTextured);
        Inputs t = in;
        t.cls = kTerrain;
        CHECK("terrain", kind_of(make(t)) == kKindNone && why_of(make(t)) == kWhyTerrain && class_of(make(t)) == kTerrain);
        t.cls = kMesh;
        CHECK("mesh", why_of(make(t)) == kWhyMesh);
        t = in, t.has_uv = false;
        CHECK("no coordinate", why_of(make(t)) == kWhyNoUv && kind_of(make(t)) == kKindNone);
        t = in, t.format = 0x14;
        CHECK("a format we do not read", why_of(make(t)) == kWhyNoUv);
        t = in, t.index_address = 0;
        CHECK("no indices", why_of(make(t)) == kWhyAddress && kind_of(make(t)) == kKindNone);
        t = in, t.vertex_address = 0;
        CHECK("no stream", why_of(make(t)) == kWhyAddress);
        t = in, t.vertex_bytes = 3;
        CHECK("a stream too short", why_of(make(t)) == kWhyAddress);
        t = in, t.index_unit = 3;
        CHECK("an index size that is none", why_of(make(t)) == kWhyAddress);
        t = in, t.count = 2;
        CHECK("less than a triangle", why_of(make(t)) == kWhyAddress);
        t = in, t.has_colour = false;
        CHECK("no colour", kind_of(make(t)) == kKindUvOnly && why_of(make(t)) == kWhyNoColour);
        t = in, t.slot = kNoSlot;
        CHECK("no slot", kind_of(make(t)) == kKindUvOnly && why_of(make(t)) == kWhyNoSlot);
        const Rec none = no_texture(kWhyNoRecord, 0);
        CHECK("no record", kind_of(none) == kKindNone && none.slot == kNoSlot);
    }

    // 5b. the mesh cards' and the ground's records: the soup and the table of materials, as the shader reads them
    {
        std::printf("card words %u ground ids %u words %u scales %u resid words %zu kinds %u %u\n", kCardWords, kGroundIds, kGroundWords, kGroundScales, sizeof(Resid) / 4, kKindCard, kKindGround);
        std::printf("resid offsets op %zu meta %zu smeta %zu m %zu layer %zu\n", offsetof(Resid, op), offsetof(Resid, meta), offsetof(Resid, smeta), offsetof(Resid, m), offsetof(Resid, layer));
        // a card: eight words a triangle, read by the primitive; the barycentrics weigh the corners; a coordinate over the unit square is clamped; invalid records are no hit
        const uint64_t base = 0x4000'0000ull;
        Memory mem{base, std::vector<uint8_t>(3 * kCardWords * 4, 0)};
        const float tri[3][8] = {{0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 2.0f, 1.0f},     // (a triangle of layer 2)
                                 {0.25f, 0.5f, 0.75f, 0.5f, 0.5f, 1.5f, 7.0f, 1.0f},   // (a corner over the unit square)
                                 {0.1f, 0.1f, 0.2f, 0.2f, 0.3f, 0.3f, 1.0f, 0.0f}};   // (the records were not valid)
        for (uint32_t t = 0; t < 3; t++)
            for (uint32_t k = 0; k < 8; k++) mem.put(base + (t * 8 + k) * 4, k == 7 ? uint32_t(tri[t][k]) : float_bits(tri[t][k]), 4);
        Inputs in;
        in.cls = kMesh;
        in.card = {base, 3, 9};
        Rec r = make(in);
        CHECK("a card record", kind_of(r) == kKindCard && class_of(r) == kMesh && r.slot == 9 && r.prims == 3 && (r.index[0] | uint64_t(r.index[1]) << 32) == base && r.resid == kNoResid && !has_residual(r));
        const auto read = [&](uint64_t a) { return mem.word(a); };
        Uv uv;
        float layer = -1;
        CHECK("a card hit at the first corner", hit_card(r, 0, 0.0f, 0.0f, read, &uv, &layer) && uv.u == 0.0f && uv.v == 0.0f && layer == 2.0f);
        CHECK("a card hit at the second", hit_card(r, 0, 1.0f, 0.0f, read, &uv, &layer) && uv.u == 1.0f && uv.v == 0.0f);
        CHECK("a card hit in the middle", hit_card(r, 0, 0.25f, 0.5f, read, &uv, &layer) && std::fabs(uv.u - 0.25f) < 1e-6f && std::fabs(uv.v - 0.5f) < 1e-6f);
        CHECK("a card's coordinate is clamped", hit_card(r, 1, 0.0f, 1.0f, read, &uv, &layer) && uv.v == 1.0f && layer == 7.0f);
        CHECK("records that were not valid are no hit", !hit_card(r, 2, 0.3f, 0.3f, read, &uv, &layer));
        CHECK("a primitive past the soup is no hit", !hit_card(r, 3, 0.3f, 0.3f, read, &uv, &layer));
        in.card.slot = kNoSlot;
        r = make(in);
        CHECK("a card array that cannot be borrowed is no texture, with that reason", kind_of(r) == kKindNone && why_of(r) == kWhyNoSlot && class_of(r) == kMesh);
        in.card = {};
        r = make(in);
        CHECK("a mesh draw that is not cards keeps the old reason", kind_of(r) == kKindNone && why_of(r) == kWhyMesh);
        CHECK("a card record is not read as a coordinate record", !hit_card(r, 0, 0.0f, 0.0f, read, &uv, &layer));

        // the ground: a table of 124 ids' layers and scales packed in the words of an entry; the map's texel names the id
        uint8_t layers[kGroundIds];
        float scales[kGroundIds][2];
        for (uint32_t id = 0; id < kGroundIds; id++) layers[id] = uint8_t(id * 7 + 3), scales[id][0] = 0.01f * float(id + 1), scales[id][1] = 0.02f * float(id + 1);
        uint32_t words[kGroundWords];
        ground_pack(layers, scales, words);
        Resid entry;
        std::memcpy(&entry, words, sizeof entry);
        CHECK("the table packs layers four to a word", (words[0] & 0xffu) == 3u && ((words[0] >> 8) & 0xffu) == 10u && ((words[30] >> 24) & 0xffu) == uint8_t(123 * 7 + 3));
        CHECK("the table packs scales from word 31", words[kGroundScales] == float_bits(0.01f) && words[kGroundScales + 1] == float_bits(0.02f) &&
                                                       words[kGroundScales + 2 * 123 + 1] == float_bits(0.02f * 124.0f) && kGroundScales + 2 * kGroundIds <= kGroundWords);
        Inputs gi;
        gi.cls = kTerrain;
        gi.ground.ok = true, gi.ground.entry = 17, gi.ground.albedo_slot = 5, gi.ground.map_slot = 6;
        const float gm[6] = {0.001f, 0.0f, 0.0f, 0.001f, 0.5f, 0.25f};
        std::memcpy(gi.ground.m, gm, sizeof gm);
        Rec g = make(gi);
        CHECK("a ground record", kind_of(g) == kKindGround && class_of(g) == kTerrain && g.slot == 5 && g.rslot[0] == 6 && g.resid == 17 && g.m[4] == 0.5f && !has_residual(g));
        float asked_u = 0, asked_v = 0;
        uint32_t id_is = 4;
        const auto id_at = [&](float u, float v) { asked_u = u, asked_v = v; return id_is; };
        CHECK("a ground hit", hit_ground(g, words, 1000.0f, 500.0f, id_at, &uv, &layer));
        CHECK("the map is read at the world's x and z through the matrix", std::fabs(asked_u - 1.5f) < 1e-5f && std::fabs(asked_v - 0.75f) < 1e-5f);
        CHECK("its layer and planar coordinate are the id's", layer == float(uint8_t(4 * 7 + 3)) && std::fabs(uv.u - 1000.0f * 0.05f) < 1e-3f && std::fabs(uv.v - 500.0f * 0.10f) < 1e-3f);
        id_is = 123;
        CHECK("the last id", hit_ground(g, words, 2.0f, 3.0f, id_at, &uv, &layer) && layer == float(uint8_t(123 * 7 + 3)));
        id_is = 124;
        CHECK("an id past the table is a hole", !hit_ground(g, words, 2.0f, 3.0f, id_at, &uv, &layer));
        id_is = 255;
        CHECK("an id of a hole (128 and over) too", !hit_ground(g, words, 2.0f, 3.0f, id_at, &uv, &layer));
        gi.ground.map_slot = kNoSlot;
        g = make(gi);
        CHECK("a map that cannot be borrowed is no texture", kind_of(g) == kKindNone && why_of(g) == kWhyNoSlot && class_of(g) == kTerrain);
        gi.ground = {};
        g = make(gi);
        CHECK("a patch of another family keeps the old reason", kind_of(g) == kKindNone && why_of(g) == kWhyTerrain);
        // the recipe of a lit draw is not put over a card's or the ground's record (it would overwrite the entry)
        gi.ground.ok = true, gi.ground.entry = 17, gi.ground.albedo_slot = 5, gi.ground.map_slot = 6;
        gi.has_uv = true, gi.format = kRG16F, gi.recipe.state = kRExact, gi.recipe.resid = 3, gi.recipe.nsamples = 1, gi.recipe.slot[0] = 2;
        g = make(gi);
        CHECK("the recipe does not touch the ground's entry", g.resid == 17 && rstate_of(g) == kRNone && kind_of(g) == kKindGround);
    }
    // 6. the slots: the prototype's cases, adapted (a slot let go is given again at once: the idle frames were its quarantine)
    {
        using namespace rt_bindless;
        SlotTable t(4);
        bool fresh = false;
        CHECK("first", t.slot_for(100, 1, &fresh) == 0 && fresh && t.slot_for(200, 1, &fresh) == 1 && fresh);
        CHECK("a key keeps its slot", t.slot_for(100, 2, &fresh) == 0 && !fresh);
        CHECK("full", t.slot_for(300, 2) == 2 && t.slot_for(400, 2) == 3 && t.slot_for(500, 2) == SlotTable::kFull);
        t.slot_for(100, 9);
        std::vector<uint32_t> freed;
        CHECK("8 frames after its last use is not yet more than 8", t.expire(9, &freed) == 0 && freed.empty() && t.slot_for(500, 9) == SlotTable::kFull);
        CHECK("one let go", t.expire(10, &freed) == 1 && freed.size() == 1 && freed[0] == 1);
        CHECK("its slot is given again", t.used() == 3 && t.slot_for(500, 10, &fresh) == 1 && fresh);
        CHECK("is_held", t.is_held(1) && t.is_held(0) && t.capacity() == 4);
        // (a kept instance's record names a slot and keeps it: touched at 9, the slot of key 100 is not let go at 10 as its idle frames say)
        SlotTable k(4);
        CHECK("touch: a slot nothing holds", !k.touch(0, 5));
        const int a = k.slot_for(100, 0), b = k.slot_for(200, 0);
        CHECK("two slots", a == 0 && b == 1);
        CHECK("touched", k.touch(static_cast<uint32_t>(a), 9));
        CHECK("only the touched one stays", k.expire(10) == 1 && k.is_held(0) && !k.is_held(1));
        CHECK("a let-go slot is not held by a touch", !k.touch(1, 11));
        CHECK("an old frame does not go back", k.touch(0, 3) && k.expire(17) == 0 && k.expire(18) == 1);
        // (the incarnation: a record names a slot and how many times it had been given; the slot let go and given to another key is not its slot)
        SlotTable r(4);
        const int first = r.slot_for(100, 0);
        const uint32_t was = r.given(static_cast<uint32_t>(first));
        CHECK("given once", was == 1 && r.touch(0, 1, was));
        CHECK("let go, and given again to another key: the same number", r.expire(100) == 1 && r.slot_for(200, 100) == first && r.given(0) == 2);
        CHECK("the old record's touch is refused, the new one's is not", !r.touch(0, 100, was) && r.touch(0, 100, 2) && r.touch(0, 100));
        CHECK("all let go", t.expire(1000) == 4 && t.used() == 0 && !t.is_held(1));
        SlotTable small(2);
        CHECK("capacity 2", small.capacity() == 2 && small.slot_for(1, 0) == 0 && small.slot_for(2, 0) == 1 && small.slot_for(3, 0) == SlotTable::kFull);
        SlotTable none(0);
        CHECK("capacity 0", none.slot_for(1, 0) == SlotTable::kFull);
        CHECK("limits: unlimited", slots_for_limits(0xffffffffu, 0xffffffffu, 0xffffffffu) == kMaxSlots);
        CHECK("limits: some", slots_for_limits(1016, 100000, 100000) == 1000 && slots_for_limits(100000, 600, 100000) == 584 && slots_for_limits(100000, 100000, 1000) == 968);
        CHECK("limits: none", slots_for_limits(10, 100000, 100000) == 0 && slots_for_limits(100000, 100000, 20) == 0);
        CHECK("keys differ", key_of(1, 2) != key_of(2, 1) && key_of(1, 2) != key_of(1, 3) && key_of(1, 2) == key_of(1, 2));

        // a fuzz against a model: never two keys on a slot, and a slot is not given to another key within 8 frames of its last use
        Lcg rng{99};
        SlotTable table(32);
        std::map<uint64_t, std::pair<uint32_t, uint64_t>> held;     // (key -> slot, last use)
        std::map<uint32_t, uint64_t> last_use;                      // (slot -> frame it was last used)
        uint64_t checks = 0;
        for (uint64_t frame = 1; frame <= 3000; frame++) {
            for (uint32_t i = 0; i < 12; i++) {
                const uint64_t key = 1 + rng.next() % 80;
                bool is_fresh = false;
                const int slot = table.slot_for(key, frame, &is_fresh);
                const auto it = held.find(key);
                if (slot < 0) {
                    CHECK("full only when 32 are held", it == held.end() && held.size() == 32);
                    continue;
                }
                CHECK("slot in range", uint32_t(slot) < 32);
                if (it != held.end()) {
                    CHECK("a held key keeps its slot", !is_fresh && it->second.first == uint32_t(slot));
                    it->second.second = frame;
                } else {
                    CHECK("a given key is fresh", is_fresh);
                    for (const auto& h : held) CHECK("no two keys on a slot", h.second.first != uint32_t(slot));
                    const auto lu = last_use.find(uint32_t(slot));
                    CHECK("a slot is idle more than 8 frames before it is given again", lu == last_use.end() || frame - lu->second > kIdleFrames);
                    held[key] = {uint32_t(slot), frame};
                }
                last_use[uint32_t(slot)] = frame;
                checks++;
            }
            std::vector<uint32_t> gone;
            const size_t n = table.expire(frame, &gone);
            CHECK("expired as many as the model says", n == gone.size());
            for (auto it = held.begin(); it != held.end();) {
                if (frame - it->second.second > kIdleFrames) it = held.erase(it);
                else ++it;
            }
            CHECK("the model holds what the table holds", held.size() == table.used());
        }
        std::printf("slot fuzz %llu\n", static_cast<unsigned long long>(checks));
    }
    std::printf("ok\n");
    return 0;
}
