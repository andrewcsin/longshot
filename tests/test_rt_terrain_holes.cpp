// A terrain patch's holes (gpu/vk/rt_terrain_holes_math.h, rt_alpha_exact_math.h's make_holes): the game's rule on sample texels, the map's coordinate of a grid triangle's points, the
// four places of a micro-triangle against rt_hit::centre_of, the bake's bit against a reference that tests every micro-triangle's points one by one (a bit is never clear where the map is
// solid at its centre), and the exact test's rule on the same map. tests/test_rt_terrain_holes.py builds and runs this. No Vulkan, no game: every number below is made up.
#include "../gpu/vk/rt_alpha_exact_math.h"
#include "../gpu/vk/rt_hit_math.h"
#include "../gpu/vk/rt_terrain_holes_math.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace {
struct Lcg {
    uint64_t s;
    uint32_t next() { return uint32_t((s = s * 6364136223846793005ull + 1442695040888963407ull) >> 33); }
    float unit() { return float(next() & 0xffffffu) / 16777216.0f; }
};
/// An invented map: size x size texels, red and green bytes
struct Map {
    uint32_t size;
    std::vector<uint8_t> red, green;
    bool hole_at_uv(float u, float v) const {
        const uint32_t x = rt_terrain_holes::texel_of(u, size), y = rt_terrain_holes::texel_of(v, size);
        return rt_terrain_holes::is_hole(red[y * size + x], green[y * size + x]);
    }
};
}   // namespace

int main() {
    using namespace rt_terrain_holes;
    // 1. the rule on sample texels: the bytes 128 and over of red or green are holes, 127 and under are not (0.501860797 lies between 127/255 and 128/255)
    CHECK("127 is solid", !is_hole(127, 0) && !is_hole(0, 127) && !is_hole(127, 127) && !is_hole(0, 0));
    CHECK("128 is a hole", is_hole(128, 0) && is_hole(0, 128) && is_hole(128, 128) && is_hole(255, 0) && is_hole(0, 255));
    CHECK("the threshold is between the two", 127.0f / 255.0f < kThreshold && kThreshold < 128.0f / 255.0f);
    std::printf("threshold %08x\n", [] { uint32_t u; const float f = kThreshold; std::memcpy(&u, &f, 4); return u; }());
    // 2. the map's coordinate: the matrix of holes_note (u = x a + e, v = z a + f, a = c9[20] c9[32]) applied to a world place; and a texel's index
    const float a = 0.00196923f, m[6] = {a, 0.0f, 0.0f, a, 0.992308f, 0.00769222f};
    const Uv uv = map_uv(m, -51.6f, 85.0f);
    CHECK("map_uv", std::fabs(uv.u - (a * -51.6f + 0.992308f)) < 1e-6f && std::fabs(uv.v - (a * 85.0f + 0.00769222f)) < 1e-6f);
    CHECK("texel_of", texel_of(0.0f, 512) == 0 && texel_of(0.4999f, 512) == 255 && texel_of(0.5f, 512) == 256 && texel_of(1.0f, 512) == 511 && texel_of(-0.3f, 512) == 0 && texel_of(7.0f, 512) == 511);
    // 3. the coordinate of a grid triangle's point is the matrix applied to the point: the world place of a barycentric point of a triangle through the map equals the corners' map coordinates
    // interpolated the same way (the matrix is affine, the patch's vertices are world places)
    {
        Lcg rng{11};
        for (uint32_t trial = 0; trial < 20000; trial++) {
            float c[3][2];
            for (auto& p : c) p[0] = rng.unit() * 800.0f - 400.0f, p[1] = rng.unit() * 800.0f - 400.0f;
            const float b1 = rng.unit(), b2 = rng.unit() * (1.0f - b1), w0 = 1.0f - b1 - b2;
            const float x = w0 * c[0][0] + b1 * c[1][0] + b2 * c[2][0], z = w0 * c[0][1] + b1 * c[1][1] + b2 * c[2][1];
            const Uv p = map_uv(m, x, z), q0 = map_uv(m, c[0][0], c[0][1]), q1 = map_uv(m, c[1][0], c[1][1]), q2 = map_uv(m, c[2][0], c[2][1]);
            CHECK("affine", std::fabs(p.u - (w0 * q0.u + b1 * q1.u + b2 * q2.u)) < 2e-5f && std::fabs(p.v - (w0 * q0.v + b1 * q1.v + b2 * q2.v)) < 2e-5f);
        }
    }
    // 4. the four places of a micro-triangle: the centre is rt_hit::centre_of's, the corners are in the triangle and make the centre by their mean, at every level
    for (uint32_t level = 3; level <= 5; level++)
        for (uint32_t index = 0; index < (1u << (2 * level)); index++) {
            const rt_hit::Micro mi = rt_hit::centre_of(index, level);
            const Samples s = samples_of(mi.cx, mi.cy, mi.upright, level);
            CHECK("centre", std::fabs(s.u[0] - mi.u) < 1e-6f && std::fabs(s.v[0] - mi.v) < 1e-6f);
            for (uint32_t k = 0; k < 4; k++) CHECK("inside", s.u[k] >= -1e-6f && s.v[k] >= -1e-6f && s.u[k] + s.v[k] <= 1.0f + 1e-6f);
            CHECK("mean", std::fabs((s.u[1] + s.u[2] + s.u[3]) / 3.0f - s.u[0]) < 1e-6f && std::fabs((s.v[1] + s.v[2] + s.v[3]) / 3.0f - s.v[0]) < 1e-6f);
        }
    // 5. the bake: over invented maps (a round hole, a strip, a checkerboard of texels, noise) and triangles, a bit is set wherever the map is solid at the micro-triangle's centre, and
    // clear only where all four of its places are holes; and the exact rule (the texel at the point) is never "solid" where the map is a hole
    {
        Lcg rng{5};
        uint64_t bits = 0, set = 0, edge = 0, exact_checks = 0;
        for (uint32_t kind = 0; kind < 4; kind++) {
            Map map{64, std::vector<uint8_t>(64 * 64), std::vector<uint8_t>(64 * 64)};
            for (uint32_t y = 0; y < 64; y++)
                for (uint32_t x = 0; x < 64; x++) {
                    bool hole = false;
                    if (kind == 0) hole = (x - 32.0f) * (x - 32.0f) + (y - 32.0f) * (y - 32.0f) < 15.0f * 15.0f;
                    if (kind == 1) hole = x >= 20 && x < 30;
                    if (kind == 2) hole = (x + y) % 2 == 0;
                    if (kind == 3) hole = rng.next() % 3 == 0;
                    map.red[y * 64 + x] = hole ? 200 : 20 + uint8_t(rng.next() % 100), map.green[y * 64 + x] = (kind == 3 && rng.next() % 5 == 0) ? 255 : 0;
                    if (map.green[y * 64 + x] == 255) map.red[y * 64 + x] = 20;
                }
            const float mm[6] = {1.0f / 64.0f, 0, 0, 1.0f / 64.0f, 0, 0};   // (one world unit a texel)
            for (uint32_t trial = 0; trial < 40; trial++) {
                float c[3][2];
                for (auto& p : c) p[0] = rng.unit() * 64.0f, p[1] = rng.unit() * 64.0f;
                const uint32_t level = 3 + trial % 3;
                for (uint32_t index = 0; index < (1u << (2 * level)); index++) {
                    const rt_hit::Micro mi = rt_hit::centre_of(index, level);
                    const Samples s = samples_of(mi.cx, mi.cy, mi.upright, level);
                    const auto solid_at = [&](float x, float z) {
                        const Uv q = map_uv(mm, x, z);
                        return !map.hole_at_uv(q.u, q.v);
                    };
                    const bool bit = bit_of(c, s, solid_at);
                    bool any = false, centre = false;
                    for (uint32_t k = 0; k < 4; k++) {
                        const float w0 = 1.0f - s.u[k] - s.v[k];
                        const bool sol = solid_at(w0 * c[0][0] + s.u[k] * c[1][0] + s.v[k] * c[2][0], w0 * c[0][1] + s.u[k] * c[1][1] + s.v[k] * c[2][1]);
                        any = any || sol;
                        if (k == 0) centre = sol;
                    }
                    CHECK("the bit is any of the four", bit == any);
                    CHECK("never clear where the centre is solid", !centre || bit);
                    // a point inside the micro-triangle: where the exact rule says solid the bit is set (the exact test runs only in covered cells; an uncovered cell must have no solid point
                    // among its four places, which is what the bit says; a point elsewhere in it can still be solid: the bake's error, which the bits err the other way at the edge)
                    bits++, set += bit, edge += bit && !centre;
                    const float pu = 0.5f * (s.u[0] + s.u[1]), pv = 0.5f * (s.v[0] + s.v[1]);
                    const float w0 = 1.0f - pu - pv;
                    const bool exact_solid = solid_at(w0 * c[0][0] + pu * c[1][0] + pv * c[2][0], w0 * c[0][1] + pu * c[1][1] + pv * c[2][1]);
                    const Uv q = map_uv(mm, w0 * c[0][0] + pu * c[1][0] + pv * c[2][0], w0 * c[0][1] + pu * c[1][1] + pv * c[2][1]);
                    CHECK("the exact rule is the texel's", exact_solid == !map.hole_at_uv(q.u, q.v));
                    exact_checks++;
                }
            }
        }
        std::printf("bake %llu bits, %llu set, %llu set by a corner alone, %llu exact\n", static_cast<unsigned long long>(bits), static_cast<unsigned long long>(set), static_cast<unsigned long long>(edge),
                    static_cast<unsigned long long>(exact_checks));
        CHECK("some bits are set by a corner alone (the map has edges) and some are clear (it has holes)", edge > 0 && set > 0 && set < bits);
    }
    // 6. the exact record: kind 4, the map's slot, the threshold, the matrix and the triangles; a slot that cannot be borrowed has none
    {
        rt_alphax::Rec r;
        CHECK("a record", rt_alphax::make_holes(7, 938, kThreshold, m, &r) == rt_alphax::Why::kExact && (r.flags & 15u) == rt_alphax::kKindHoles && r.slot == 7 && r.prims == 938);
        float th;
        std::memcpy(&th, &r.threshold, 4);
        CHECK("its threshold and matrix", th == kThreshold && r.m[0] == m[0] && r.m[3] == m[3] && r.m[4] == m[4] && r.m[5] == m[5]);
        CHECK("no slot, no record", rt_alphax::make_holes(rt_hitrec::kNoSlot, 938, kThreshold, m, &r) == rt_alphax::Why::kNoTexture && r.slot == rt_hitrec::kNoSlot && (r.flags & 15u) == 0);
        float bad[6] = {1, 0, 0, 1, NAN, 0};
        CHECK("a matrix that is not finite has none", rt_alphax::make_holes(7, 938, kThreshold, bad, &r) == rt_alphax::Why::kNoCoordinates);
        std::printf("rec kind %u offsets m %zu threshold %zu slot %zu prims %zu\n", rt_alphax::kKindHoles, offsetof(rt_alphax::Rec, m), offsetof(rt_alphax::Rec, threshold), offsetof(rt_alphax::Rec, slot),
                    offsetof(rt_alphax::Rec, prims));
        rt_alphax::Tune t;
        CHECK("the control word", t.holes && rt_alphax::apply_word(t, "holes=0") && !t.holes && rt_alphax::apply_word(t, "holes=1") && t.holes && !rt_alphax::apply_word(t, "holesx=1"));
    }
    std::printf("ok\n");
    return 0;
}
