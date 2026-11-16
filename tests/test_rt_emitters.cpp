// The lantern lights' rules (gpu/vk/rt_emitters_policy.h, and the Lamps picture's own in gpu/vk/rt_show_policy.h) run on invented numbers: which draws are
// the lanterns' family and why others are refused, the light's place, colour, radius and range worked by hand, the list (dedupe by place, values carried
// from frame to frame, the cap, ageing, the pick for a camera), the share of the passes' list with the game's lamps, the record the passes read and
// the switches. tests/test_rt_emitters.py builds and runs this. No Vulkan, no game: every number below is made up.
#include "../gpu/vk/rt_emitters_policy.h"
#include "../gpu/vk/rt_show_policy.h"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emitters;
namespace rl = mkwvk::rt_lights;
namespace rs = mkwvk::rt_show;

namespace {
bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps * std::max(1.0f, std::fabs(b)); }

// c5 as a table of words: intensity c5[106], power c5[75], radius c5[72], colour row j at c5[4j+32..34], the point at c5[56..58], k = c5[79], j = c5[78]
struct C5 {
    float w[128]{};
    C5(float intensity, float power, float radius, float r, float g, float b, uint32_t j = 3, uint32_t k = 1) {
        w[106] = intensity, w[75] = power, w[72] = radius, w[78] = static_cast<float>(j), w[79] = static_cast<float>(k);
        w[4 * j + 32] = r, w[4 * j + 33] = g, w[4 * j + 34] = b;
        w[56] = 1.0f, w[57] = 0.0f, w[58] = 0.0f;
    }
    auto word() const { return [this](uint32_t i) { return w[i]; }; }
};
const auto has_mask = [](uint32_t) { return true; };
const float kIdentity2[12] = {2, 0, 0, 10, 0, 2, 0, 20, 0, 0, 2, 30};   // (scale 2, at 10 20 30)

re::Emitter at(float x, float colour, uint64_t seen = 0) {
    re::Emitter e;
    e.place[0] = x, e.colour[0] = colour, e.radius = 0.1f, e.range = 5.0f, e.key = re::key_of(e.place);
    e.seen = seen;
    return e;
}
}  // namespace

int main() {
    // the family, as emission_note tells it
    {
        re::Glow g;
        const C5 c(2.0f, 0.5f, 0.1f, 1.0f, 0.5f, 0.25f);
        CHECK("the family is taken", re::classify(65536, c.word(), has_mask, g) == re::kTaken);
        CHECK("its glow's values", g.k == 1 && g.j == 3 && near(g.radius, 0.1f) && near(g.intensity, 2.0f) && near(g.power, 0.5f) && near(g.colour[1], 0.5f) && near(g.point[0], 1.0f));
        CHECK("a stage with a smaller constant buffer 5 is not the family", re::classify(65535, c.word(), has_mask, g) == re::kNotFamily);
        CHECK("no intensity: parameters", re::classify(65536, C5(0, 0.5f, 0.1f, 1, 1, 1).word(), has_mask, g) == re::kParams);
        CHECK("no power: parameters", re::classify(65536, C5(2, 0, 0.1f, 1, 1, 1).word(), has_mask, g) == re::kParams);
        CHECK("a texture index of 7: parameters", re::classify(65536, C5(2, 1, 0.1f, 1, 1, 1, 3, 7).word(), has_mask, g) == re::kParams);
        CHECK("a colour row of 64: parameters", re::classify(65536, C5(2, 1, 0.1f, 1, 1, 1, 64, 1).word(), has_mask, g) == re::kParams);
        CHECK("a black colour", re::classify(65536, C5(2, 1, 0.1f, 0, 0, 0).word(), has_mask, g) == re::kNoColour);
        CHECK("no mask bound", re::classify(65536, c.word(), [](uint32_t) { return false; }, g) == re::kNoMask);
        CHECK("the mask asked for is k's", re::classify(65536, C5(2, 1, 0.1f, 1, 1, 1, 3, 6).word(), [](uint32_t k) { return k == 6; }, g) == re::kTaken && g.k == 6);
        CHECK("the radius is clamped as the game's: 0.01 to 1", re::classify(65536, C5(2, 1, 0.0f, 1, 1, 1).word(), has_mask, g) == re::kTaken && near(g.radius, 0.01f) &&
              re::classify(65536, C5(2, 1, 9.0f, 1, 1, 1).word(), has_mask, g) == re::kTaken && near(g.radius, 1.0f));
        CHECK("the mask's place in c2", re::mask_offset(0) == 0x20 && re::mask_offset(5) == 0x48 && re::mask_offset(6) == 0x68);
    }

    // the light: place, colour, radius, range, worked by hand
    {
        re::Glow g;
        re::classify(65536, C5(2.0f, 0.5f, 0.1f, 1.0f, 0.5f, 0.25f).word(), has_mask, g);
        re::Tuning t;   // (gain 1, cutoff 0.02, range 30, colour_max 100)
        t.colour_max = 1000.0f;
        const float scale727[3] = {0.5f, 0.25f, 0.125f};
        re::Emitter e;
        CHECK("made", re::make(g, kIdentity2, t, 7, scale727, e));
        // (place: the point 1 0 0 scaled by 2 and moved: 12 20 30. J = pi * I * P * C * s^2 = pi * 1 * C * 4 = 12.566 6.283 3.142; the radius 0.1 * 2 =
        // 0.2 is above the floor and above sqrt(12.566 / 1000) = 0.112: colour J / R^2 = 314.16 157.08 78.54, pi * I * P * C / r^2 as before)
        CHECK("place", near(e.place[0], 12.0f) && near(e.place[1], 20.0f) && near(e.place[2], 30.0f));
        CHECK("colour: pi * I * P * C / r^2", near(e.colour[0], 314.159265f) && near(e.colour[1], 157.0796f) && near(e.colour[2], 78.5398f));
        CHECK("radius: the model's times the object's scale", near(e.radius, 0.2f));
        CHECK("the slot and the factor: colour / the emission scale", e.slot == 7 && near(e.factor[0], 314.159265f / 0.5f) && near(e.factor[1], 157.0796f / 0.25f) && near(e.factor[2], 78.5398f / 0.125f));
        // (range: R sqrt(314.159 / 0.02) = 0.2 * 125.33 = 25.066)
        CHECK("range: where the unwindowed irradiance falls to the cutoff", near(e.range, 25.0663f, 2e-3f));
        const float no_scale[3] = {0, 0, 0};
        re::make(g, kIdentity2, t, 7, no_scale, e);
        CHECK("no emission record yet: no factor", e.factor[0] == 0.0f && e.factor[1] == 0.0f);
        // (the default colour_max of 100: R = sqrt(12.566 / 100) = 0.3545 keeps J, colour 100 50 25)
        t.colour_max = 100.0f;
        re::make(g, kIdentity2, t, 7, scale727, e);
        CHECK("a colour over colour_max gets a larger sphere with the same far field", near(e.radius, 0.35449f, 1e-4f) && near(e.colour[0], 100.0f, 1e-4f) &&
              near(e.colour[0] * e.radius * e.radius, 12.566371f, 1e-4f));
        t.colour_max = 1000.0f;
        t.gain = 2.0f;
        re::make(g, kIdentity2, t, 7, scale727, e);
        CHECK("the gain scales J: the colour", near(e.colour[0], 628.3185f) && near(e.radius, 0.2f));
        t.gain = 1.0f, t.range_max = 10.0f;
        re::make(g, kIdentity2, t, 7, scale727, e);
        CHECK("the range is cut at its most", near(e.range, 10.0f));
        t.range_max = 30.0f, t.cutoff = 1e6f;
        re::make(g, kIdentity2, t, 7, scale727, e);
        CHECK("and is two radii at least", near(e.range, 0.4f));
        // (a quarter turn about z, scale 1: the point 1 0 0 goes to 0 1 0, and the origin is in the last column)
        const float turn[12] = {0, -1, 0, 5, 1, 0, 0, 6, 0, 0, 1, 7};
        t = re::Tuning{};
        re::make(g, turn, t, 7, scale727, e);
        CHECK("a rotated object", near(e.place[0], 5.0f) && near(e.place[1], 7.0f) && near(e.place[2], 7.0f));
        // (a degenerate radius: r = 0.01, I = P = C = 1, scale 1: J = pi; the radius is sqrt(pi / 100) = 0.177 and the colour 100, not pi / 1e-4 = 31416)
        re::Glow tiny;
        re::classify(65536, C5(1.0f, 1.0f, 0.01f, 1.0f, 1.0f, 1.0f).word(), has_mask, tiny);
        const float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        re::make(tiny, unit, t, 7, scale727, e);
        CHECK("a tiny radius is no point of 3142: the colour is capped, J kept", near(e.colour[0], 100.0f, 1e-4f) && near(e.radius, 0.17725f, 1e-4f) && e.range < 13.0f);
        // (and a small glow is no smaller than 5 cm)
        re::Glow dim;
        re::classify(65536, C5(0.001f, 0.001f, 0.01f, 1.0f, 1.0f, 1.0f).word(), has_mask, dim);
        re::make(dim, unit, t, 7, scale727, e);
        CHECK("no light is under 5 cm", near(e.radius, 0.05f) && e.colour[0] < 1.0f);
        const float flat[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
        CHECK("a matrix with no scale is no object", !re::make(g, flat, t, 7, scale727, e));
        const float huge[12] = {5e3f, 0, 0, 1, 0, 5e3f, 0, 1, 0, 0, 5e3f, 1};
        CHECK("nor one of a scale of thousands", !re::make(g, huge, t, 7, scale727, e));
        const float nan_m[12] = {1, 0, 0, NAN, 0, 1, 0, 0, 0, 0, 1, 0};
        CHECK("nor one that is not a number", !re::make(g, nan_m, t, 7, scale727, e));
        // (the light on a wall one metre away, as a lamp record: colour * R^2 / d^2 = 314.16 * 0.04 inside the window)
        t.colour_max = 1000.0f;
        re::make(g, kIdentity2, t, 7, scale727, e);
        const rl::GpuLight rec = re::gpu_light(e);
        CHECK("the record: a sphere marked as ours", rec.type == rl::kTypeSphere && rec.origin == rl::kOriginEmitter && near(rec.inv_radius, 5.0f) && near(rec.inv_range, 1.0f / 25.0663f, 1e-5f));
        CHECK("the record carries the slot and the factors", rec.quad[0] == 7.0f && near(rec.direction[0], e.factor[0]) && near(rec.colour[0], e.colour[0]));
        const float wall[3] = {12.0f, 21.0f, 30.0f};
        float to[3];
        CHECK("the attenuation at 1 m is R^2 / d^2 under the window", near(rl::incident(rec, wall, to), 0.04f * (1.0f - std::pow(1.0f / 25.0663f, 4.0f)) * (1.0f - std::pow(1.0f / 25.0663f, 4.0f)), 1e-4f));
        CHECK("and the game's own lamp records are not marked", rl::gpu_light(rl::Lamp{}).origin == rl::kOriginGame);
    }

    // the list
    {
        re::List list;
        re::Stats stats;
        CHECK("a light is new", list.note(10, at(1.0f, 5.0f), stats) == re::kTaken && stats.created == 1 && list.size() == 1);
        CHECK("a second draw of the frame at the same place is one light", list.note(10, at(1.0f, 3.0f), stats) == re::kTaken && list.size() == 1 && stats.merged == 1);
        CHECK("the stronger stands", list.brightest()->colour[0] == 5.0f);
        list.note(10, at(1.0f, 7.0f), stats);
        CHECK("a stronger second draw takes the place", list.brightest()->colour[0] == 7.0f && stats.merged == 2);
        list.note(11, at(1.0f, 2.0f), stats);
        CHECK("the next frame carries its values (the flicker), the weaker too", list.size() == 1 && list.brightest()->colour[0] == 2.0f && list.brightest()->seen == 11 && stats.created == 1);
        list.note(11, at(1.02f, 2.0f), stats);
        CHECK("places within a cell are one light", list.size() == 1);
        list.note(11, at(1.2f, 2.0f), stats);
        CHECK("places a cell apart are two", list.size() == 2 && stats.created == 2);
        // ageing: kept for `keep` frames, gone after
        CHECK("not aged at the limit", list.age(11 + 300, 300) == 0 && list.size() == 2);
        CHECK("aged one frame later", list.age(11 + 301, 300) == 2 && list.size() == 0);
        // the cap
        re::List full;
        re::Stats fs;
        for (uint32_t i = 0; i < re::kCap; i++) CHECK("the cap's room", full.note(1, at(static_cast<float>(i), 1.0f), fs) == re::kTaken);
        CHECK("beyond the cap is refused", full.note(1, at(1000.0f, 1.0f), fs) == re::kCapped && full.size() == re::kCap);
        CHECK("a light that is there still updates", full.note(2, at(5.0f, 9.0f), fs) == re::kTaken && full.size() == re::kCap);
        full.age(400, 300);
        CHECK("and room comes back with ageing", full.size() == 0 && full.note(400, at(1000.0f, 1.0f), fs) == re::kTaken);
    }

    // the pick: the nearest to the camera's reach first
    {
        re::List list;
        re::Stats stats;
        re::Emitter far = at(50.0f, 1.0f), near_big = at(10.0f, 1.0f), near_small = at(4.0f, 1.0f);
        far.range = 1.0f, near_big.range = 20.0f, near_small.range = 1.0f;   // (the eye at 0: 49 outside, 0 inside, 3 outside)
        for (const re::Emitter& e : {far, near_big, near_small}) list.note(1, e, stats);
        const float eye[3] = {0, 0, 0};
        std::vector<re::Emitter> out;
        list.pick(eye, 2, out);
        CHECK("the pick is by reach, then distance", out.size() == 2 && out[0].place[0] == 10.0f && out[1].place[0] == 4.0f);
        list.pick(eye, 10, out);
        CHECK("at most what there is", out.size() == 3 && out[2].place[0] == 50.0f);
        list.pick(eye, 0, out);
        CHECK("no slots, none", out.empty());
    }

    // the passes' list shared with the game's lamps
    {
        const auto p1 = re::plan(3, 10), p2 = re::plan(64, 40), p3 = re::plan(60, 5), p4 = re::plan(10, 100), p5 = re::plan(0, 0), p6 = re::plan(80, 0);
        CHECK("room for both", p1.game == 3 && p1.emitters == 10);
        CHECK("the game's lamps give way to a reserve", p2.game == 48 && p2.emitters == 16);
        CHECK("few lanterns, all of them", p3.emitters == 5 && p3.game == 59);
        CHECK("the lanterns fill what is left", p4.game == 10 && p4.emitters == 54);
        CHECK("nothing", p5.game == 0 && p5.emitters == 0);
        CHECK("no lanterns: the game's lamps as before, 64 of them", p6.game == 64 && p6.emitters == 0);
        std::vector<rl::GpuLight> v(70);
        std::vector<uint8_t> bytes;
        CHECK("the buffer holds 64 records at most", rl::gpu_bytes_of(v, bytes) == 64 && bytes.size() == rl::kGpuHeadBytes + 64 * sizeof(rl::GpuLight));
    }

    // the switches
    {
        CHECK("off without the lamp list", !re::tuning_from(false, nullptr, nullptr, nullptr, nullptr, nullptr).on && !re::tuning_from(false, "1", nullptr, nullptr, nullptr, nullptr).on);
        CHECK("on by default with it", re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr).on && re::tuning_from(true, "", nullptr, nullptr, nullptr, nullptr).on);
        CHECK("RX_VK_RT_EMITTERS=0 and 1", !re::tuning_from(true, "0", nullptr, nullptr, nullptr, nullptr).on && re::tuning_from(true, "1", nullptr, nullptr, nullptr, nullptr).on);
        const re::Tuning t = re::tuning_from(true, nullptr, "2.5", "0.1", "12", "60", "40");
        CHECK("the numbers", near(t.gain, 2.5f) && near(t.cutoff, 0.1f) && near(t.range_max, 12.0f) && t.keep == 60 && near(t.colour_max, 40.0f));
        const re::Tuning bad = re::tuning_from(true, nullptr, "-1", "0", "nan", "x", "0");
        CHECK("bad numbers leave the defaults", near(bad.gain, 1.0f) && near(bad.cutoff, 0.02f) && near(bad.range_max, 30.0f) && bad.keep == 300 && near(bad.colour_max, 100.0f));
        CHECK("RX_VK_RT_SHOW_LAMPS", rs::lamp_filter_from(nullptr) == rs::kShowAll && rs::lamp_filter_from("all") == rs::kShowAll && rs::lamp_filter_from("game") == rs::kShowGame &&
              rs::lamp_filter_from("emitters") == rs::kShowEmitters && rs::lamp_filter_from("Game") == rs::kShowAll && rs::lamp_filter_from("") == rs::kShowAll);
        CHECK("what each filter leaves out", !rs::lamp_skipped(rs::kShowAll, true) && !rs::lamp_skipped(rs::kShowAll, false) && rs::lamp_skipped(rs::kShowGame, true) &&
              !rs::lamp_skipped(rs::kShowGame, false) && !rs::lamp_skipped(rs::kShowEmitters, true) && rs::lamp_skipped(rs::kShowEmitters, false));
        CHECK("the shader's flags", rs::lamp_flags(0, rs::kShowAll) == 0 && rs::lamp_flags(1, rs::kShowAll) == 1 && rs::lamp_flags(0, rs::kShowGame) == 2 && rs::lamp_flags(1, rs::kShowEmitters) == 5);
        CHECK("a lantern light's ray stops at its radius and the margin, the lamp shadows' stop at least", near(rs::emitter_stop(0.15f, 0.2f), 0.3f) && near(rs::emitter_stop(0.15f, 0.01f), 0.15f));
    }

    std::printf("margin %.2f cap %u reserve %u gpu %u\n", static_cast<double>(rs::kEmitterShadowMargin), re::kCap, re::kReserve, rl::kGpuMost);
    std::printf("ok\n");
    return 0;
}
