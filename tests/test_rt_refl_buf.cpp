// The reflection buffer's rules (gpu/vk/rt_refl_buf_policy.h), run on invented values, and its lookup module read by #727's linker. tests/test_rt_refl_buf.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_refl_buf_policy.h"
#include "../gpu/vk/rt_refl_spirv.h"
#include "../gpu/vk/shaders/rt_refl_buf_lookup_frag_spv.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rb = mkwvk::rt_refl_buf;

static bool near(float a, float b, float tol = 1e-5f) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }

int main() {
    // the switches
    CHECK("the way: inline unless buffer", rb::way_from(nullptr) == rb::Way::kInline && rb::way_from("inline") == rb::Way::kInline && rb::way_from("buffer") == rb::Way::kBuffer && rb::way_from("") == rb::Way::kInline);
    CHECK("the way's names", !std::strcmp(rb::way_name(rb::Way::kBuffer), "buffer") && !std::strcmp(rb::way_name(rb::Way::kInline), "inline"));
    CHECK("the size: full unless half", rb::size_from(nullptr) == rb::Size::kFull && rb::size_from("full") == rb::Size::kFull && rb::size_from("half") == rb::Size::kHalf);
    CHECK("the size's divisor and extent", rb::size_div(rb::Size::kFull) == 1 && rb::size_div(rb::Size::kHalf) == 2 && rb::size_of(1707, 2) == 854 && rb::size_of(960, 2) == 480 && rb::size_of(7, 1) == 7);
    // the live words: ours are applied, others of #727's control file are left to its own reader
    rb::Live live;
    CHECK("the defaults: virtual position on, search 2, hit on, lights on", live.virtual_on && live.search == 2 && live.hit == 1 && live.hit_lights == 2 && live.hit_bound == 0.0f && live.hit_rays == 1 && live.hit_walk == 12 && live.hit_floor == 0.05f && live.hit_rough == 0.35f && live.vector_deg == 10.0f);
    CHECK("virtual=0", rb::live_word(live, "virtual=0") && !live.virtual_on && rb::live_word(live, "virtual=1") && live.virtual_on);
    CHECK("search is held", rb::live_word(live, "search=9") && live.search == 3 && rb::live_word(live, "search=0") && live.search == 0);
    CHECK("vector=", rb::live_word(live, "vector=25") && live.vector_deg == 25.0f && rb::live_word(live, "vector=0") && live.vector_deg == 10.0f);
    CHECK("the hit's words", rb::live_word(live, "hit=2") && live.hit == 2 && rb::live_word(live, "hit=7") && live.hit == 2 && rb::live_word(live, "hitlights=0") && live.hit_lights == 0 &&
                                 rb::live_word(live, "hitrays=3") && live.hit_rays == 3 && rb::live_word(live, "hitwalk=99") && live.hit_walk == 32 && rb::live_word(live, "hitfloor=0.2") && live.hit_floor == 0.2f && rb::live_word(live, "hitlightrough=2") && live.hit_rough == 1.0f && rb::live_word(live, "hitsteps=500") && live.hit_steps == 128 && rb::live_word(live, "hitlod=-9") && live.hit_lod == -4.0f);
    CHECK("hitpipe", rb::live_word(live, "hitpipe=1") && live.hit_pipe && rb::live_word(live, "hitpipe=0") && !live.hit_pipe);
    CHECK("#727's words are not ours", !rb::live_word(live, "strength=1") && !rb::live_word(live, "rough=0.3") && !rb::live_word(live, "off") && !rb::live_word(live, "view=refl") && !rb::live_word(live, "hitless=1"));
    CHECK("the plane test's footprint allowance", !rb::plane_agrees(0.5f, 10.0f) && rb::plane_agrees(0.5f, 10.0f, 0.1f) && !rb::plane_agrees(0.5f, 10.0f, 0.01f));
    CHECK("the vector tolerance of a rough pixel is its lobe's, held", near(rb::vector_tolerance(0.17f, 0.1f, 1.0f), 0.17f) && near(rb::vector_tolerance(0.17f, 0.5f, 1.0f), 0.5f) && rb::vector_tolerance(0.17f, 0.9f, 1.0f) == 1.0f &&
                                                                          near(rb::vector_tolerance(0.17f, 0.5f, 0.0f), 0.17f));
    CHECK("the plane test", rb::plane_agrees(0.0f, 10.0f) && rb::plane_agrees(0.34f, 10.0f) && !rb::plane_agrees(0.36f, 10.0f) && rb::plane_agrees(-0.05f, 0.0f) && !rb::plane_agrees(0.06f, 0.0f));
    CHECK("the vector tolerance", rb::vector_degrees_from(nullptr) == 10.0f && rb::vector_degrees_from("3") == 3.0f && rb::vector_degrees_from("0") == 10.0f && rb::vector_degrees_from("91") == 10.0f);
    CHECK("the chord of 60 degrees is 1", near(rb::chord_of(60.0f), 1.0f, 1e-5f) && near(rb::chord_of(0.5f), 0.0087265f, 1e-3f));

    // the flags: distinct bits, the classes of draw, the byte kept by an RGBA8 channel
    CHECK("the flags are distinct bits", (rb::kFlagMetal | rb::kFlagBlended | rb::kFlagWater | rb::kFlagDepthWrite | rb::kFlagNormal | rb::kFlagValid) == (1u | 2u | 4u | 8u | 16u | 128u));
    for (uint32_t f = 0; f < 256; f++) CHECK("a flags byte survives the format", rb::flags_of_unorm(rb::flags_to_unorm(f)) == f);
    CHECK("the classes: a draw's three bits are an index 0..7 and back", rb::kClasses == 8);
    for (uint32_t c = 0; c < rb::kClasses; c++) CHECK("class round trip", rb::class_index(rb::class_flags(c)) == c);
    CHECK("a draw's flags", rb::draw_flags(false, false, false) == 0 && rb::draw_flags(true, false, false) == rb::kFlagBlended && rb::draw_flags(true, true, true) == rb::kFlagDraw);
    CHECK("the water programs", rb::is_water(0x51b56e5cab37da1full) && rb::is_water(0x77882e71868293d1ull) && !rb::is_water(0x1a8719e2daaab273ull));
    CHECK("a request's flags are the class's and the program's", (rb::class_flags(5) & ~rb::kFlagDraw) == 0);

    // the octahedral vectors and the packed words
    const rb::Vec3 vs[] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {0, -1, 0}, {0.6f, 0.0f, -0.8f}, {-0.267f, 0.534f, -0.802f}, {0.0f, 0.99f, 0.141f}};
    for (rb::Vec3 v : vs) {
        const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        v = {v.x / l, v.y / l, v.z / l};
        const rb::Vec3 d = rb::oct_decode(rb::oct_encode(v));
        CHECK("oct round trip", near(d.x, v.x, 1e-5f) && near(d.y, v.y, 1e-5f) && near(d.z, v.z, 1e-5f));
        const rb::Vec3 q = rb::oct_decode(rb::unpack_snorm2x16(rb::pack_snorm2x16(rb::oct_encode(v))));
        CHECK("a packed vector is within 0.0001 of the vector", std::fabs(q.x - v.x) < 1e-4f && std::fabs(q.y - v.y) < 1e-4f && std::fabs(q.z - v.z) < 1e-4f);
    }
    CHECK("snorm packing: 1 and -1", rb::pack_snorm2x16({1.0f, -1.0f}) == (0x7fffu | (0x8001u << 16)) && rb::unpack_snorm2x16(0x80018001u).x == -1.0f);

    // what a lookup checks of the buffer's answer
    CHECK("depth agrees within 5 % and 2 cm", rb::depth_agrees(10.0f, 10.4f) && !rb::depth_agrees(10.0f, 11.0f) && rb::depth_agrees(0.0f, 0.02f) && !rb::depth_agrees(0.0f, 0.03f));
    const float tol = rb::chord_of(10.0f);
    CHECK("the vector's weight: 1 up to half the tolerance, 0 at it, between smooth", rb::vector_weight(0.0f, tol) == 1.0f && rb::vector_weight(0.5f * tol, tol) == 1.0f && rb::vector_weight(tol, tol) == 0.0f &&
                                                                                  rb::vector_weight(2.0f * tol, tol) == 0.0f && rb::vector_weight(0.75f * tol, tol) > 0.0f && rb::vector_weight(0.75f * tol, tol) < 1.0f);

    // the counters
    CHECK("the words fit", rb::kOutcomes == 11 && rb::kOutSearched == 9 && rb::kOutPlane == 10 && rb::kOutcomeAt + rb::kOutcomes <= rb::kCntWords && rb::kCntMissed < rb::kOutcomeAt && rb::kSlotAt >= rb::kCntWords && rb::kCounterWords == 256);
    CHECK("the first frame is sampled, then every 600", rb::sampled(5, 0) && !rb::sampled(5, 4) && rb::sampled(600, 4) && rb::sampled(1200, 600) && !rb::sampled(601, 600));
    rb::Counts c;
    c.w[rb::kOutcomeAt + rb::kOutTook] = 40, c.w[rb::kOutcomeAt + rb::kOutGate] = 7, c.w[rb::kOutcomeAt + rb::kOutDepth] = 3;
    c.w[rb::kCntRequests] = 90, c.w[rb::kCntWater] = 30;
    CHECK("the fragments counted are every outcome but none", rb::fragments(c) == 50);
    rb::Draws d;
    d.opaque = 480, d.opaque_depth_write = 2, d.blended = 31, d.water = 3, d.other_target = 3;
    const std::string line = rb::status_line(rb::Size::kFull, 1707, 960, d, 1200, 1638720, c, false, 10.0f);
    for (const char* word : {"vk: rt refl buffer:", "way buffer", "full size (1707x960)", "480 opaque", "2 opaque with depth write", "31 blended", "3 of the water programs", "3 into other targets", "sampled frame 1200",
                             "90 requests in 1638720 pixels", "not on the surface's plane", "from a neighbouring texel's request", "30 by the water programs", "own fragment depth", "counted the requests only", "lookups 50", "40 took", "7 gate", "3 depth disagreed"})
        CHECK(word, line.find(word) != std::string::npos);
    c.slot[1] = 900, c.slot[2] = 50, c.slot[3] = 7000;
    const std::string top = rb::programs_line({0x1111ull, 0x51b56e5cab37da1full, 0x3333ull}, c);
    CHECK("the top programs, most first, the water marked", top.find("0000000000003333 7000") < top.find("0000000000001111 900") && top.find("51b56e5cab37da1f 50 (water)") != std::string::npos);
    c.w[rb::kCntSrc + rb::kSrcExact] = 11, c.w[rb::kCntSrc + rb::kSrcTexture] = 22, c.w[rb::kCntLightRays] = 33, c.w[rb::kCntLightHits] = 44, c.w[rb::kCntLightWalked] = 55, c.w[rb::kCntLightFloored] = 66, c.w[rb::kCntLightHits2] = 77;
    const std::string hit_line = rb::status_line(rb::Size::kFull, 1707, 960, d, 1200, 1, c, true, 10.0f, true);
    for (const char* word : {"11 residual exact", "22 the one texture", "33 shadow rays", "44 hits with a light", "55 lights looked at", "66 of them under the floor", "77 hits took the light walk"}) CHECK(word, hit_line.find(word) != std::string::npos);
    CHECK("a line with no hit pass does not say hits", rb::status_line(rb::Size::kFull, 1707, 960, d, 1200, 1, c, true, 10.0f, false).find("residual exact") == std::string::npos);
    CHECK("the words are apart", rb::kCntSrc + 8 <= rb::kOutcomeAt && rb::kCntLightHits2 < rb::kCntWords && rb::kCntLightWalked > rb::kCntLightHits && rb::kCntLightRays > rb::kOutcomeAt + rb::kOutcomes - 1);
    CHECK("a traced line says the rays", rb::status_line(rb::Size::kHalf, 854, 480, d, 600, 1, c, true, 10.0f).find("ray queries") != std::string::npos);

    // the lookup's module, read by #727's linker: the five names, no gem sphere map, early tests asked for by the build that links it
    const rt_refl_spirv::Lookup lk(RT_REFL_BUF_LOOKUP_FRAG_SPV, sizeof RT_REFL_BUF_LOOKUP_FRAG_SPV / 4, true);
    CHECK("the linker reads the lookup", lk.ok && lk.entry && lk.in_sample && lk.in_dir && lk.in_rough && lk.in_metal && lk.out);
    CHECK("the lookup has no sphere map hook (a gem keeps the game's texel)", !lk.sheen && !lk.in_mean && !lk.in_normal);
    CHECK("early tests", lk.early_tests);
    std::printf("ok\n");
    return 0;
}
