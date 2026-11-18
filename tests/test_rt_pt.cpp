// The path-traced mode's rules (gpu/vk/rt_pt_policy.h), run on invented values. tests/test_rt_pt.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_di_policy.h"
#include "../gpu/vk/rt_pt_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace pt = mkwvk::rt_pt;
namespace gd = mkwvk::rt_guide;

static bool near(float a, float b, float tol = 1e-4f) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }

int main() {
    // the switch: bit 64, left as it is by the lantern lights' gate; the mode
    CHECK("the bit", pt::kBit == 64 && (64 & 32) == 0 && (64 & 4) == 0);
    CHECK("the lantern lights' gate keeps bit 64", mkwvk::rt_di::gate(64, nullptr, nullptr) == 64 && mkwvk::rt_di::gate(64 | 32, nullptr, nullptr) == (64 | 32) && mkwvk::rt_di::gate(64 | 32, "inject", nullptr) == 64);
    CHECK("the mode: sun unless probe or off", pt::mode_from(nullptr) == pt::Mode::kSun && pt::mode_from("probe") == pt::Mode::kProbe && pt::mode_from("off") == pt::Mode::kOff && pt::mode_from("0") == pt::Mode::kOff &&
                                                  pt::mode_from("sun") == pt::Mode::kSun && pt::mode_from("1") == pt::Mode::kSun);
    CHECK("the views", pt::view_from("cover") == pt::View::kCover && pt::view_from("ratio") == pt::View::kRatio && pt::view_from("albedosun") == pt::View::kAlbedoSun && pt::view_from("sky") == pt::View::kSky &&
                           pt::view_from("visible") == pt::View::kVisible && pt::view_from("x") == pt::View::kNone && pt::view_from(nullptr) == pt::View::kNone);

    // the live words
    pt::Live l;
    CHECK("the bounce is on by default, with the hit's colour", l.bounce && l.hit == 1 && l.bounce_gain == -1.0f && pt::bounce_strength(3) == 4.0f && pt::bounce_strength(0) == 1.0f && pt::bounce_strength(5) == 8.0f && l.bounce_ambient == 0.0f);
    CHECK("the defaults", l.mode == pt::Mode::kSun && l.sun == 1.0f && l.sky == 1.0f && l.factor == 0.0f && l.calpct == 0.25f && l.cap == 1024 && l.settle == 2 && l.log_frames == 60 && !l.reset);
    CHECK("the emission guide is on until emitguide=0 switches the mode off ignoring it, live; panetwin is off until asked", l.emit_guide && !l.pane_twin && pt::live_word(l, "emitguide=0") && !l.emit_guide && pt::live_word(l, "emitguide=1") && l.emit_guide && pt::live_word(l, "panetwin=1") && l.pane_twin && pt::live_word(l, "panetwin=0") && !l.pane_twin);
    CHECK("mode words", pt::live_word(l, "probe") && l.mode == pt::Mode::kProbe && pt::live_word(l, "sun") && l.mode == pt::Mode::kSun && pt::live_word(l, "off") && l.mode == pt::Mode::kOff);
    CHECK("numbers", pt::live_word(l, "sungain=2") && l.sun == 2.0f && pt::live_word(l, "sky=0.5") && l.sky == 0.5f && pt::live_word(l, "factor=3.5") && l.factor == 3.5f && pt::live_word(l, "calpct=0.5") && l.calpct == 0.5f &&
                         pt::live_word(l, "skylevel=4") && l.sky_level == 4.0f && pt::live_word(l, "cone=1") && l.cone_deg == 1.0f && pt::live_word(l, "cap=0") && l.cap == 1 && pt::live_word(l, "settle=3") && l.settle == 3 &&
                         pt::live_word(l, "log=5") && l.log_frames == 5);
    CHECK("out of range words keep the value", pt::live_word(l, "sky=-1") && l.sky == 0.5f && pt::live_word(l, "calpct=7") && l.calpct == 0.5f);
    CHECK("the sky colour and the view", pt::live_word(l, "skycolor=0.1,0.2,0.3") && l.sky_color[1] == 0.2f && pt::live_word(l, "view=ratio") && l.view == pt::View::kRatio);
    CHECK("the lights' words", pt::live_word(l, "lights=0") && !l.lights && pt::live_word(l, "lights=1") && l.lights && pt::live_word(l, "cands=99") && l.cands == 8 && pt::live_word(l, "cands=0") && l.cands == 1 &&
                                   pt::live_word(l, "lightgain=3") && l.light_gain == 3.0f);
    CHECK("the signals' views", pt::view_from("diffuse") == pt::View::kDiffuse && pt::view_from("specular") == pt::View::kSpecular && pt::view_from("distance") == pt::View::kDistance &&
                                  pt::view_from("specalbedo") == pt::View::kSpecAlbedo && pt::view_from("diffalbedo") == pt::View::kDiffAlbedo && pt::view_from("nonsense") == pt::View::kNone &&
                                  static_cast<int>(pt::View::kDiffAlbedo) == 10 && pt::view_from("motion") == pt::View::kMotion && pt::view_from("history") == pt::View::kHistory && pt::view_from("fspecular") == pt::View::kFilteredSpecular && pt::kViews == 23 && pt::view_from("volume") == pt::View::kVolume && pt::view_from("reflection") == pt::View::kReflection && pt::view_from("reflhit") == pt::View::kReflHit && pt::view_from("late") == pt::View::kLate && pt::kPlanes == 6 && pt::kPlaneSpecular < pt::kPlanes && pt::kPlaneStampB == pt::kPlanes - 1);
    CHECK("the bounces' words", l.depth == 0 && pt::depth_of(l.depth, 1) == 2 && pt::depth_of(l.depth, 5) == 8 && pt::depth_of(3, 5) == 3 && l.spec && l.rr_min == 0.1f && l.spec_rough == -1.0f && pt::spec_rough_of(l.spec_rough, 0) == 0.2f && pt::spec_rough_of(l.spec_rough, 1) == 0.35f && pt::spec_rough_of(l.spec_rough, 2) == 0.5f && pt::spec_rough_of(l.spec_rough, 3) == 1.0f && pt::spec_rough_of(0.4f, 3) == 0.4f && pt::live_word(l, "depth=99") && l.depth == 8 && pt::live_word(l, "depth=1") && l.depth == 1 &&
                                  pt::live_word(l, "rrmin=0.5") && l.rr_min == 0.5f && pt::live_word(l, "rrmin=0") && l.rr_min == 0.5f && pt::live_word(l, "spec=0") && !l.spec && pt::live_word(l, "specrough=0.2") && l.spec_rough == 0.2f);
    {
        pt::Camera a, b;
        a.width = b.width = 100, a.height = b.height = 100, a.view[0] = b.view[0] = 1.0f;
        b.view[3] = 2.0f;
        CHECK("a camera that moved: a reset, unless the history is carried", pt::camera_moved(a, b) && pt::reset_between(a, b, false) == pt::Reset::kCamera && pt::reset_between(a, b, false, false) == pt::Reset::kNone);
        b.sun[0] = 1.0f;   // (a sun that was not known and is: a jump)
        CHECK("a moved camera does not hide the sun's change", pt::reset_between(a, b, false, false) == pt::Reset::kSun && pt::reset_between(a, b, true, false) == pt::Reset::kAsked);
    }
    {
        // the light that moves: a slow drift is no restart, a jump is, and the memory is held to what the light's change allows
        pt::Camera a, b;
        a.width = b.width = 100, a.height = b.height = 100, a.view[0] = b.view[0] = 1.0f;
        a.sun[1] = b.sun[1] = 1.0f, a.sun_colour[0] = b.sun_colour[0] = 8.131f, a.sun_colour[1] = b.sun_colour[1] = 7.0f, a.sun_colour[2] = b.sun_colour[2] = 6.0f, a.lights = b.lights = 1u | (3u << 1) | (100u << 12);
        b.sun_colour[0] = 8.122f;   // (a minute of the game's clock)
        CHECK("the sun's colour a minute on (8.131 to 8.122) is no restart", pt::reset_between(a, b, false) == pt::Reset::kNone && pt::colour_change(a.sun_colour, b.sun_colour) < 0.002f);
        b.sun[0] = 0.002f, b.sun[1] = 0.999998f;   // (a tenth of a degree)
        CHECK("a tenth of a degree is no restart", pt::sun_angle(a.sun, b.sun) > 0.0015f && pt::sun_angle(a.sun, b.sun) < 0.0025f && pt::reset_between(a, b, false) == pt::Reset::kNone);
        b.sun[0] = 0.0436f, b.sun[1] = 0.99905f;   // (2.5 degrees: under the jump)
        CHECK("2.5 degrees is no restart, 4 degrees is", pt::reset_between(a, b, false) == pt::Reset::kNone);
        b.sun[0] = 0.0698f, b.sun[1] = 0.99756f;
        CHECK("4 degrees is a jump", pt::reset_between(a, b, false) == pt::Reset::kSun && pt::reset_between(a, b, false, false) == pt::Reset::kSun);
        b = a, b.sun_colour[0] = 14.0f;
        CHECK("a colour by a large factor is a jump", pt::reset_between(a, b, false) == pt::Reset::kSun);
        b = a, b.sun_colour[0] = 9.0f;
        CHECK("a tenth of a colour is not", pt::reset_between(a, b, false) == pt::Reset::kNone);
        b = a, b.sun[0] = b.sun[1] = b.sun[2] = 0.0f;
        CHECK("the sun that is not known any more is a jump", pt::reset_between(a, b, false) == pt::Reset::kSun);
        // the lights
        b = a, b.lights = 1u | (4u << 1) | (100u << 12);
        CHECK("a lamp more in the list: small, no restart", pt::lights_change(a.lights, b.lights) == pt::LightsChange::kSmall && pt::reset_between(a, b, false) == pt::Reset::kNone);
        b.lights = 1u | (3u << 1) | (160u << 12);
        CHECK("a grid by over a quarter more: an area change, a restart", pt::lights_change(a.lights, b.lights) == pt::LightsChange::kBig && pt::reset_between(a, b, false) == pt::Reset::kLights);
        b.lights = 1u | (3u << 1);
        CHECK("the grid gone: big", pt::lights_change(a.lights, b.lights) == pt::LightsChange::kBig);
        b.lights = a.lights | (1u << 31);
        CHECK("the bounce switched: big", pt::lights_change(a.lights, b.lights) == pt::LightsChange::kBig);
        b.lights = 2u << 12;
        CHECK("lights that are not on, then on: big", pt::lights_change(0u, a.lights) == pt::LightsChange::kBig && pt::lights_change(a.lights, a.lights) == pt::LightsChange::kSame);
        // the memory the drift allows: all of it where the light stands, less as it moves, never under the floor
        pt::Drift d;
        CHECK("no drift, all the memory", pt::drift_cap(d, 1024) == 1024);
        a.sun[1] = 1.0f, b = a;
        b.sun[0] = 0.00001f;   // (a thousandth of a degree a frame)
        for (int i = 0; i < 200; i++) pt::drift_update(d, a, b);
        const uint32_t held = pt::drift_cap(d, 1024);
        CHECK("a sun that moves 1e-5 radians a frame: the memory is held to about 170 frames", held > 120 && held < 230);
        b.sun[0] = 0.01f;
        for (int i = 0; i < 200; i++) pt::drift_update(d, a, b);
        CHECK("a faster one: the floor", pt::drift_cap(d, 1024) == pt::kDriftFloor && pt::drift_cap(d, 8) == 8);
        pt::Drift c;
        b = a, b.sun_colour[0] = a.sun_colour[0] * 1.0001f;
        for (int i = 0; i < 300; i++) pt::drift_update(c, a, b);
        CHECK("a colour that moves 1e-4 a frame: held to about 100 frames", pt::drift_cap(c, 1024) > 70 && pt::drift_cap(c, 1024) < 140);
    }
    CHECK("the levers: defaults (bits for the bounce and the specular ray, exact for the sun), words", l.bounce_alpha == pt::AlphaMode::kBits && l.spec_alpha == pt::AlphaMode::kBits && l.sun_alpha == 0 && pt::live_word(l, "sunalpha=bits") && l.sun_alpha == 1 && pt::live_word(l, "sunalpha=junk") && l.sun_alpha == 1 && pt::live_word(l, "sunalpha=exact") && l.sun_alpha == 0 && l.flat_from == 0 && pt::live_word(l, "bouncealpha=none") && l.bounce_alpha == pt::AlphaMode::kNone &&
                                                                  pt::live_word(l, "bouncealpha=bits") && l.bounce_alpha == pt::AlphaMode::kBits && pt::live_word(l, "bouncealpha=junk") && l.bounce_alpha == pt::AlphaMode::kBits &&
                                                                  pt::live_word(l, "specalpha=none") && l.spec_alpha == pt::AlphaMode::kNone && pt::live_word(l, "flatfrom=2") && l.flat_from == 2 && pt::live_word(l, "flatfrom=99") && l.flat_from == 8 &&
                                                                  pt::live_word(l, "flatfrom=0") && l.flat_from == 0 && pt::live_word(l, "bouncealpha=exact") && pt::live_word(l, "specalpha=exact"));
    {
        pt::Snapshot q;
        CHECK("no lever off its default: only the sun's cut-outs are said (by the baked bits when the exact test is not in use)", pt::levers_text(q).find("indirect light") == std::string::npos && pt::levers_text(q).find("flat") == std::string::npos && pt::levers_text(q).find("the exact test is not in use") != std::string::npos);
        q.sun_exact = true;
        CHECK("the exact test in use is said", pt::levers_text(q).find("by the game's texture where the exact rows are") != std::string::npos);
        q.sun_exact = false;
        q.sun_alpha = 1;
        {
            pt::Live l;
            CHECK("suncards: both by default, its words", l.sun_cards == 0 && pt::live_word(l, "suncards=cascade") && l.sun_cards == 1 && pt::live_word(l, "suncards=visible") && l.sun_cards == 2 && pt::live_word(l, "suncards=junk") && l.sun_cards == 2 && pt::live_word(l, "suncards=camera") && l.sun_cards == 2 && pt::live_word(l, "suncards=both") && l.sun_cards == 0);
            pt::Snapshot sc;
            CHECK("the default says nothing of the cards", pt::levers_text(sc).find("suncards") == std::string::npos);
            sc.sun_cards = 1;
            CHECK("cascade is said", pt::levers_text(sc).find("(suncards=cascade") != std::string::npos);
            sc.sun_cards = 2;
            sc.cards_left = 12, sc.cards_placed = 40, sc.cards_left_max = 90, sc.cards_placed_max = 400;
            const std::string vt = pt::levers_text(sc);
            CHECK("offscreen has its word and is said", pt::live_word(l, "suncards=offscreen") && l.sun_cards == 3 && [&] { pt::Snapshot o; o.sun_cards = 3; return pt::levers_text(o).find("(suncards=offscreen)") != std::string::npos; }());
            {
                pt::Snapshot o;
                o.sun_cards = 3;
                pt::Counts oc;
                oc.w[pt::kCntOffRays] = 50, oc.w[pt::kCntOffCounted] = 30, oc.w[pt::kCntOffIgnored] = 20;
                CHECK("the second rays are counted in the status", pt::status_line(o, oc).find("suncards=offscreen: 50 second rays of the shadow-only classes traced, 30 hit outside what the camera shows (blocked), 20 inside") != std::string::npos);
            }
            CHECK("visible is said, with what it leaves out", vt.find("(suncards=visible") != std::string::npos && vt.find("leaves out 12 of the 40 instances placed this frame (90 of 400 in the frame that placed the most") != std::string::npos);
        }
        CHECK("sunalpha=bits is said", pt::levers_text(q).find("baked bits alone (sunalpha=bits)") != std::string::npos);
        q.sun_alpha = 0;
        q.bounce_alpha = pt::AlphaMode::kNone, q.flat_from = 2;
        const std::string t = pt::levers_text(q);
        CHECK("the levers off their defaults are named", t.find("bounce's rays: none") != std::string::npos && t.find("from bounce 2") != std::string::npos && t.find("specular") == std::string::npos);
    }
    {
        // the indirect light at a lower resolution
        CHECK("the scale: the word if given, else the row (Full, Half, Quarter)", pt::scale_of(0, 0) == 1 && pt::scale_of(0, 1) == 2 && pt::scale_of(0, 2) == 4 && pt::scale_of(4, 0) == 4 && pt::scale_of(3, 1) == 2 && pt::scale_of(1, 2) == 1);
        CHECK("the scaled size is rounded up", pt::scaled_extent(1280, 2) == 640 && pt::scaled_extent(1707, 2) == 854 && pt::scaled_extent(1707, 4) == 427 && pt::scaled_extent(960, 4) == 240 && pt::scaled_extent(721, 4) == 181 && pt::scaled_extent(7, 1) == 7);
        int off[2];
        pt::sample_offset(2, 5, false, off);
        CHECK("the sample is the block's centre-most pixel", off[0] == 1 && off[1] == 1);
        pt::sample_offset(4, 77, false, off);
        CHECK("the same in a block of four", off[0] == 2 && off[1] == 2);
        pt::sample_offset(1, 3, true, off);
        CHECK("no block, no offset", off[0] == 0 && off[1] == 0);
        int seen[4][4] = {};
        bool inside = true;
        for (uint64_t f = 0; f < 64; f++) {
            pt::sample_offset(4, f, true, off);
            inside = inside && off[0] >= 0 && off[0] < 4 && off[1] >= 0 && off[1] < 4;
            seen[off[1]][off[0]]++;
        }
        int distinct = 0;
        for (auto& r : seen)
            for (int c : r) distinct += c > 0;
        CHECK("jittered, the sample goes through the whole block", inside && distinct >= 14);
        float j[2];
        const int centre[2] = {2, 2}, corner[2] = {0, 3};
        pt::offset_jitter(4, centre, j);
        CHECK("a sample at the block's centre-most pixel is an eighth of a scaled pixel off the centre", near(j[0], 0.125f) && near(j[1], 0.125f));
        pt::offset_jitter(4, corner, j);
        CHECK("the corners are nearer the edge of the scaled pixel's cell", near(j[0], -0.375f) && near(j[1], 0.375f));
        CHECK("the words", pt::live_word(l, "ptscale=4") && l.ptscale == 4 && pt::live_word(l, "ptscale=3") && l.ptscale == 4 && pt::live_word(l, "ptjitter=1") && l.ptjitter && pt::live_word(l, "sunacc=99999") && l.sunacc == 1024 &&
                           pt::live_word(l, "sunacc=0") && l.sunacc == 0 && pt::live_word(l, "ptscale=1") && l.ptscale == 1);
        pt::Snapshot q;
        CHECK("full size, nothing said", pt::levers_text(q).find("indirect light") == std::string::npos);
        q.sun_split = true;
        CHECK("denoise=2 at full scale says the sun is outside the denoiser", pt::levers_text(q).find("sun's direct light at full size, outside the denoiser") != std::string::npos);
        q.sun_split = false;
        q.scale_wanted = 2;
        CHECK("asked for and not in use is said", pt::levers_text(q).find("at full size (1/2 asked for") != std::string::npos);
        q.scale = 2, q.scaled_w = 640, q.scaled_h = 360, q.sample_off[0] = 1, q.sample_off[1] = 1, q.ptjitter = true, q.sunacc = 8;
        const std::string t = pt::levers_text(q);
        CHECK("in use is said, with the size and the sample", t.find("1/2 a side (640x360") != std::string::npos && t.find("moving through it, now at (1, 1)") != std::string::npos && t.find("told the jitter") != std::string::npos && t.find("kept per pixel across frames, through the motion vectors") != std::string::npos);
    }
    CHECK("the lights' words: off by default, the shares bounded", l.light_cut == 0.0f && l.light_floor == 0.0f && pt::live_word(l, "lightcut=0.05") && l.light_cut == 0.05f && pt::live_word(l, "lightcut=9") && l.light_cut == 0.05f &&
                                                                    pt::live_word(l, "lightfloor=0.005") && l.light_floor == 0.005f && pt::live_word(l, "lightfloor=-1") && l.light_floor == 0.005f && pt::live_word(l, "lightcut=0") && l.light_cut == 0.0f);
    {
        pt::Counts big;
        pt::Snapshot q;
        q.lights = true, q.panes_point = true, q.lights_cut_share = 0.02f, q.lights_floor_share = 0.005f;
        big.w[pt::kCntLightPicks] = 700, big.w[pt::kCntLightGave] = 90, big.w[pt::kCntLightFloored] = 400, big.w[pt::kCntLightCut] = 30, big.w[pt::kCntLightPane] = 55;
        const std::string t = pt::status_line(q, big);
        CHECK("the lights' effect is said: pixels that gave, the floor, the cut, the pane rays", t.find("of the 700 pixels with a light kept, 90 gave at least 0.5 %") != std::string::npos && t.find("400 were left out by the floor (lightfloor 0.0050)") != std::string::npos &&
                                                                                              t.find("30 kept lights under the cut") != std::string::npos && t.find("55 shadow rays went to a point of a real pane (panes=point)") != std::string::npos);
        q.lights_floor_share = 0.0f, q.panes_point = false;
        const std::string u = pt::status_line(q, big);
        CHECK("with no floor a hundredth is the measure, and panes are centre", u.find("gave at least 1.0 %") != std::string::npos && u.find("(panes=centre)") != std::string::npos);
    }
    {
        pt::Live m;
        CHECK("the late layers and the probes: off by default, their words", !m.late_keep && m.probe_x < 0.0f && m.late_probe == 0 && pt::live_word(m, "latekeep=1") && m.late_keep && pt::live_word(m, "lateprobe=5") && m.late_probe == 5 &&
                                                                              pt::live_word(m, "lateprobe=99999") && m.late_probe == 1000 && pt::live_word(m, "probepixel=0.5,0.25") && m.probe_x == 0.5f && m.probe_y == 0.25f &&
                                                                              pt::live_word(m, "probepixel=2,2") && m.probe_x < 0.0f && pt::live_word(m, "probepixel=junk") && m.probe_y < 0.0f);
        pt::Counts c;
        pt::Snapshot q;
        q.probe_x = 0.5f, q.probe_y = 0.5f;
        const std::string none = pt::status_line(q, c);
        CHECK("a probe on a pixel that was not drawn says so", none.find("probe pixel (0.500, 0.500): the sky or not drawn this frame") != std::string::npos);
        {
            pt::Snapshot e = q;
            pt::Counts ec;
            ec.w[pt::kCntProbe] = 1u;
            const std::string blind = pt::status_line(e, ec);
            CHECK("a probe pixel whose eye ray met nothing says so, and that the guides keep no program", blind.find("probe pixel sees: the eye's ray met no instance there") != std::string::npos && blind.find("guided draw's program is not kept by the guides") != std::string::npos);
            e.eye_hit = e.eye_known = true, e.eye_instance = 1234, e.eye_slot = 57, e.eye_distance = 12.5f, e.eye_mask = 1, e.eye_triangles = 80, e.eye_kind = 'm', e.eye_program = 0x7b79f7353d5c033dull, e.eye_geometry = 0xabcull;
            const std::string seen = pt::status_line(e, ec);
            CHECK("the instance, mask, class, slot and the program key in the glassprog form", seen.find("probe pixel sees: instance 1234 of the top level at 12.50 m, instance mask 0x1, class static, material slot 57, program 7b79f7353d5c033d (glassprog=7b79f7353d5c033d), geometry 0000000000000abc, 80 triangles") != std::string::npos);
            e.eye_known = false;
            CHECK("an instance the scene does not know yet says so", pt::status_line(e, ec).find("the scene does not know what made it yet") != std::string::npos);
        }
        {
            pt::Snapshot r;
            r.refl_rows = "reflections: bit 8 on; Reflections: max roughness row Max (3)", r.refl_skip = true, r.refl_skipped = 4242;
            pt::Counts rc;
            const std::vector<std::string> lines = pt::status_lines(r, rc);
            CHECK("the reflections' rows come right after the mode's first line, with the skip and its count", lines.size() > 2 && lines[1].find("max roughness row Max (3); reflskip on:") != std::string::npos && lines[1].find("4242 lit draws had theirs skipped") != std::string::npos);
            pt::Live l;
            CHECK("reflskip is on by default and has its word", l.refl_skip && pt::live_word(l, "reflskip=0") && !l.refl_skip && pt::live_word(l, "reflskip=1") && l.refl_skip);
        }
        {
            pt::Snapshot e = q;
            e.emission = true;
            pt::Counts ec;
            ec.w[pt::kCntEyeNone] = 3, ec.w[pt::kCntEyeZero] = 4, ec.w[pt::kCntEyeGlow] = 5, ec.w[pt::kCntEyeWin] = 6, ec.w[pt::kCntEyeBright] = 7, ec.w[pt::kCntHitGlow] = 8, ec.w[pt::kCntHitWin] = 9, ec.w[pt::kCntHitWinZero] = 2;
            ec.w[pt::kCntWinFlagged] = 54, ec.w[pt::kCntWinMeasured] = 11, ec.w[pt::kCntWinHeld] = 20, ec.w[pt::kCntWinMean] = 20 * 51;
            ec.w[pt::kCntEmitHits] = 4, ec.w[pt::kCntEmitSum] = 4 * 51;
            const std::string t = pt::status_line(e, ec);
            CHECK("the eye ray's classes, the hits' kinds and the window slots are told", t.find("covered pixels that were asked (18): no instance 3, a slot with no emission record 4, a glow-family record 5, a window record (alpha 3) 6; 7 pixels the game shows bright") != std::string::npos &&
                                                                                       t.find("8 on a glow-family slot, 9 on a window slot (2 of them with no measured mean") != std::string::npos && t.find("54 flagged alpha 3, 11 measured this frame, 20 hold a mean, their mean luminance 0.0498") != std::string::npos);
            CHECK("a small average is not truncated to nothing", t.find("4 hits carried one, 0.0498 on average") != std::string::npos);
        }
        {
            pt::Live l;
            CHECK("emitsample: on by default with its words", l.emit_sample && l.emit_cands == 8 && l.emit_cut == 0.0f && pt::live_word(l, "emitsample=0") && !l.emit_sample && pt::live_word(l, "emitcands=99") && l.emit_cands == 16 && pt::live_word(l, "emitcands=0") && l.emit_cands == 1 && pt::live_word(l, "emitcut=0.5") && l.emit_cut == 0.5f && l.emit_gain == 0.0f && pt::glow_strength(3) == 4.0f && pt::glow_strength(7) == 16.0f && pt::live_word(l, "emitfull=0") && !l.emit_full && l.emit_acc == 32 && l.emit_hl == 6 && pt::live_word(l, "emitgain=3") && l.emit_gain == 3.0f &&
                                                                                      pt::view_from("emitdirect") == pt::View::kEmitDirect);
            CHECK("emitreuse and histfetch: 20 and bilinear by default, their words", l.emit_reuse == 20 && l.hist_bilinear && pt::live_word(l, "emitreuse=0") && l.emit_reuse == 0 && pt::live_word(l, "histfetch=nearest") && !l.hist_bilinear && pt::live_word(l, "histfetch=bilinear") && l.hist_bilinear);
            CHECK("matocc is on by default with its word", pt::Live{}.mat_occ && [] { pt::Live q; return pt::live_word(q, "matocc=0") && !q.mat_occ; }());
            {
                pt::Snapshot os;
                os.mat_occ = true;
                pt::Counts oc;
                oc.w[pt::kCntOcc] = 100, oc.w[pt::kCntOcc + 1] = 100 * 1024 * 3 / 4;
                CHECK("the occlusion's pixels and mean red are told", pt::status_line(os, oc).find("100 primary surfaces took it, its red 0.750 on average") != std::string::npos);
            }
            CHECK("emitanim is on by default with its word", pt::Live{}.emit_anim && [] { pt::Live q; return pt::live_word(q, "emitanim=0") && !q.emit_anim; }());
            {
                pt::Snapshot as;
                as.emission = true, as.emit_full = true, as.emit_anim = true;
                pt::Counts ac;
                ac.w[pt::kCntEmitAnim] = 40, ac.w[pt::kCntEmitAnim + 1] = 40 * 1024 * 2, ac.w[pt::kCntEmitAnim + 2] = 5, ac.w[pt::kCntEmitAnim + 3] = 900;
                CHECK("the animation's rescaled pixels, their mean ratio and the fallbacks are told", pt::status_line(as, ac).find("of 900 pixels that had the record to compare, 40 were rescaled by the change of the lights' emission (2.000 times on average), 5 fell back to a short history") != std::string::npos);
            }
            {
                pt::Snapshot hs;
                hs.emission = true, hs.emit_full = true, hs.emit_acc = 32, hs.emit_hl = 6, hs.emit_reuse = 20, hs.hist_bilinear = true, hs.camera_moved = false;
                pt::Counts hc;
                hc.w[pt::kCntEmitHist] = 100, hc.w[pt::kCntEmitHist + 1] = 3100, hc.w[pt::kCntEmitHist + 2] = 90, hc.w[pt::kCntEmitHist + 3] = 600, hc.w[pt::kCntEmitHist + 4] = 80, hc.w[pt::kCntEmitHist + 5] = 70, hc.w[pt::kCntEmitHist + 6] = 50, hc.w[pt::kCntEmitHist + 7] = 40;
                const std::string ht = pt::status_line(hs, hc);
                CHECK("the histories' lengths and the cap's share are told", ht.find("(camera standing, histfetch bilinear, diffuse cap 32, highlight cap 6, reuse cap 20): 100 pixels, the diffuse history 31.0 frames long on average with 90.0 % of the pixels at the cap, the highlight's 6.0 with 80.0 % at its cap; the kept light of the frame before was among the candidates of 70 pixels (70.0 %), chosen again by 50, boosted as lit for 40") != std::string::npos);
            }
            pt::Snapshot es;
            es.emission = true, es.emit_sample = true, es.emit_cands = 4;
            pt::Counts ecn;
            ecn.w[pt::kCntEmitSampleReceivers] = 100, ecn.w[pt::kCntEmitSampleCands] = 350, ecn.w[pt::kCntEmitSampleNone] = 10, ecn.w[pt::kCntEmitSampleRays] = 90, ecn.w[pt::kCntEmitSampleLit] = 40, ecn.w[pt::kCntEmitSampleMany] = 60, ecn.w[pt::kCntEmitSampleSum] = 100 * 1024 / 10;
            ecn.w[pt::kCntEmitSrc] = ecn.w[pt::kCntEmitSampleSum] / 2, ecn.w[pt::kCntEmitSrc + 1] = ecn.w[pt::kCntEmitSampleSum] / 4, ecn.w[pt::kCntEmitSrc + 2] = ecn.w[pt::kCntEmitSampleSum] / 8, ecn.w[pt::kCntEmitSrc + 3] = ecn.w[pt::kCntEmitSampleSum] / 8, ecn.w[pt::kCntEmitSrc + 4] = 7, ecn.w[pt::kCntEmitSrc + 5] = 3, ecn.w[pt::kCntEmitSampleBounce] = ecn.w[pt::kCntEmitSampleSum] / 2;
            const std::string et = pt::status_line(es, ecn);
            CHECK("the emissive sampling is told: receivers, candidates, none, the cells with more emitters, rays, light and its sources", et.find("emissive sampling (emitsample on, 4 candidates): 100 receivers asked, 3.5 candidates each with triangles (the cell's emissive list, all of it when it has no more than the candidates), 10 found no candidate in their cell's list although the list holds lights (the cell lists' reach, cut by the picture's level), 60 of them had an emissive list longer than the 4 drawn (60.0 %); 90 shadow rays, 40 reached the point; light added 0.1000 a receiver on average") != std::string::npos &&
                                                                                                                          et.find("50.0 % records with a texture's mean, 25.0 % estimates (records made from the fold, not a texture's mean), 12.5 % bulbs, 12.5 % flames") != std::string::npos && et.find("7 on the emitter's back face, 3 on the receiver's far side") != std::string::npos && et.find("50.0 % at bounce hits") != std::string::npos);
        }
        const float gc[3] = {1.5f, 0.25f, 0.125f};
        std::memcpy(&c.w[pt::kCntProbe + 1], &gc[0], 4), std::memcpy(&c.w[pt::kCntProbe + 2], &gc[1], 4), std::memcpy(&c.w[pt::kCntProbe + 3], &gc[2], 4);
        c.w[pt::kCntProbe] = 1u | (3u << 8) | (128u << 16) | (1u << 24), c.w[pt::kCntProbe + 4] = 0x00ff8000u, c.w[pt::kCntProbe + 5] = 0x000a0a0au;
        const std::string seen = pt::status_line(q, c);
        CHECK("a probe on a covered pixel says what the guides hold and the game's colour", seen.find("flags 3") != std::string::npos && seen.find("roughness 0.502, covered (the mode lights it)") != std::string::npos &&
                                                                                              seen.find("guide albedo 0.000 0.502 1.000") != std::string::npos && seen.find("the game's own colour 1.5 0.25 0.125") != std::string::npos);
        q.late_keep = true;
        CHECK("the late layers are named when on", pt::levers_text(q).find("latekeep=1") != std::string::npos);
    }
    {
        pt::Live m;
        CHECK("latecopy is on by default and has its word", m.late_copy && pt::live_word(m, "latecopy=0") && !m.late_copy && pt::live_word(m, "latecopy=1") && m.late_copy);
        pt::Counts c;
        pt::Snapshot q;
        q.late_copy = true, q.late_copies = 590, q.late_dirty = 3;
        c.w[pt::kCntLateSeen] = 800000, c.w[pt::kCntLateChanged] = 900, c.w[pt::kCntLateRatio] = 600, c.w[pt::kCntLateAdd] = 350;
        const std::string t = pt::status_line(q, c);
        CHECK("the late layers' counters are said", t.find("copied before the first late draw in 590 frames, 3 frames had a guided draw after it") != std::string::npos && t.find("of 800000 covered pixels looked at, 900 changed (600 scaled by final over before, 350 with the difference added)") != std::string::npos);
    }
    {
        pt::Live m;
        CHECK("the emission is on by default, the stand-in lights off, and the words", m.emission && !m.lights && m.emis_clamp == 200.0f && m.emis_gain == 1.0f && m.emis_pattern == 2.0f && pt::live_word(m, "emission=0") && !m.emission && pt::live_word(m, "emisclamp=50") && m.emis_clamp == 50.0f &&
                                                                                          pt::live_word(m, "emisclamp=0") && m.emis_clamp == 50.0f && pt::live_word(m, "emisgain=2") && m.emis_gain == 2.0f && pt::live_word(m, "emispattern=0") && m.emis_pattern == 0.0f && pt::live_word(m, "lights=1") && m.lights);
        pt::Counts c;
        pt::Snapshot q;
        q.emission = true, q.emis_clamp = 200.0f;
        c.w[pt::kCntEmitHits] = 40, c.w[pt::kCntEmitSum] = 40 * 1024 * 3, c.w[pt::kCntEmitMax] = 1024 * 90, c.w[pt::kCntEmitPixels] = 123;
        const std::string t = pt::status_line(q, c);
        CHECK("the status says what the light is made of and the emission's counters", t.find("the light is made of the emission alone, no lights") != std::string::npos && t.find("40 hits carried one, 3.0000 on average (each held to 4 for the average; after the clamp of 200), the largest 90.0000") != std::string::npos &&
                                                                                           t.find("123 covered pixels showed their own") != std::string::npos);
        q.emis_measure = true;
        c.w[pt::kCntEmitCmpN] = 4, c.w[pt::kCntEmitRec] = 4 * 256 * 10, c.w[pt::kCntEmitMeas] = 4 * 256 * 8;
        const std::string mt = pt::status_line(q, c);
        CHECK("the measured emission against #727's record is said", mt.find("4 slots of #727's glow family were measured this frame; their records' mean luminance 10.000, the measured 8.000 (ratio 0.80") != std::string::npos);
        CHECK("emismeasure is on by default and has its word", pt::Live{}.emis_measure);
        q.lights = true;
        CHECK("with the stand-in lights it says so", pt::status_line(q, c).find("the stand-in lights and the emission") != std::string::npos);
    }
    CHECK("the motion's tolerance word", l.motion_dist == 0.03f && pt::live_word(l, "motiondist=0.1") && l.motion_dist == 0.1f);
    CHECK("the per-pixel reset is on, with its words", l.movers && l.move_keep == 8 && pt::live_word(l, "movers=0") && !l.movers && pt::live_word(l, "movekeep=99999") && l.move_keep == 1024 &&
                                                          pt::live_word(l, "moveluma=0.5") && l.move_luma == 0.5f && pt::live_word(l, "movedist=7") && l.move_dist == 0.01f);
    CHECK("the bounce's words", pt::live_word(l, "bounce=1") && l.bounce && pt::live_word(l, "bouncegain=2") && l.bounce_gain == 2.0f && pt::live_word(l, "bounceamb=0.5") && l.bounce_ambient == 0.5f &&
                                    pt::live_word(l, "hit=2") && l.hit == 2 && pt::live_word(l, "hitsteps=500") && l.hit_steps == 128 && pt::live_word(l, "hitlod=-9") && l.hit_lod == 0.0f);
    CHECK("reset is a request", pt::live_word(l, "reset") && l.reset);
    CHECK("others' words are not ours", !pt::live_word(l, "strength=1") && !pt::live_word(l, "hits=1") && !pt::live_word(l, "view") && !pt::live_word(l, ""));

    // the histogram: bins, the middle of a bin, quantiles
    CHECK("the bins' range", pt::bin_of(1.0f) == 64 && pt::bin_of(1e-30f) == 0 && pt::bin_of(1e30f) == pt::kBins - 1 && pt::bin_of(std::exp2(pt::kLo + 0.01f)) == 0);
    CHECK("a bin's middle is in the bin", pt::bin_of(pt::ratio_of_bin(10)) == 10 && pt::bin_of(pt::ratio_of_bin(70)) == 70 && near(pt::ratio_of_bin(64), std::exp2(0.125f)));
    uint32_t h[pt::kBins]{};
    CHECK("an empty histogram has no quantile", pt::quantile(h, 0.5f) == 0.0f);
    h[60] = 50, h[64] = 100, h[70] = 50;
    uint64_t n = 0;
    CHECK("the median and the quartiles", pt::quantile(h, 0.5f, &n) == pt::ratio_of_bin(64) && n == 200 && pt::quantile(h, 0.1f) == pt::ratio_of_bin(60) && pt::quantile(h, 0.9f) == pt::ratio_of_bin(70) &&
                                              pt::quantile(h, 0.25f) == pt::ratio_of_bin(60) && pt::quantile(h, 0.26f) == pt::ratio_of_bin(64) && pt::quantile(h, 1.0f) == pt::ratio_of_bin(70));
    CHECK("the factor is held until there are pixels, and averaged in the logarithm", pt::smoothed(2.0f, 8.0f, 10) == 2.0f && pt::smoothed(0.0f, 8.0f, 5000) == 8.0f && near(pt::smoothed(2.0f, 8.0f, 5000), std::exp2(0.9f * 1.0f + 0.1f * 3.0f)) &&
                                                                          pt::smoothed(2.0f, 0.0f, 5000) == 2.0f);
    CHECK("the guide classes", pt::class_of_flags(gd::kFlagShading | gd::kFlagAlbedo | gd::kFlagF0Fixed) == 0 && pt::class_of_flags(gd::kFlagShading | gd::kFlagAlbedo | gd::kFlagF0Fixed | gd::kFlagOrderGuess) == 1 &&
                                   pt::class_of_flags(gd::kFlagShading | gd::kFlagAlbedo | gd::kFlagF0Read) == 2 && pt::class_of_flags(gd::kFlagShading | gd::kFlagAlbedo) == 3 &&
                                   pt::class_of_flags(gd::kFlagShading) == -1 && pt::class_of_flags(0) == -1);

    // the camera and the resets
    pt::Camera a;
    a.view[0] = a.view[5] = a.view[10] = a.view[15] = 1.0f, a.eye[0] = 100.0f, a.scale[0] = 1.2f, a.scale[1] = 2.1f, a.sun[1] = 1.0f, a.sun_colour[0] = 12.7f, a.width = 1707, a.height = 960;
    pt::Camera b = a;
    CHECK("a camera that stands does not reset", pt::reset_between(a, b, false) == pt::Reset::kNone);
    b.view[3] += 1e-7f;
    CHECK("a float's rounding does not reset", pt::reset_between(a, b, false) == pt::Reset::kNone);
    b = a, b.eye[0] += 0.05f;
    CHECK("a move does", pt::reset_between(a, b, false) == pt::Reset::kCamera);
    b = a, b.view[2] = 0.01f;
    CHECK("a turn does", pt::reset_between(a, b, false) == pt::Reset::kCamera);
    b = a, b.scale[1] = 2.0f;
    CHECK("a zoom does", pt::reset_between(a, b, false) == pt::Reset::kCamera);
    b = a, b.sun[0] = 0.1f;
    CHECK("the sun's turn does", pt::reset_between(a, b, false) == pt::Reset::kSun);
    b = a, b.sun_colour[0] = 30.0f;
    CHECK("the sun's colour by a large factor does", pt::reset_between(a, b, false) == pt::Reset::kSun);
    b = a, b.width = 1280;
    CHECK("a resize does", pt::reset_between(a, b, false) == pt::Reset::kSize && pt::reset_between(a, a, true) == pt::Reset::kAsked);
    b = a, b.lights = 7;
    CHECK("a change of the lights does", pt::reset_between(a, b, false) == pt::Reset::kLights);
    CHECK("the picture shows after the settling frames", !pt::shows(0, 2) && !pt::shows(1, 2) && pt::shows(2, 2) && pt::shows(0, 0));
    CHECK("the running mean's step", pt::step_of(1, 1024) == 1.0f && pt::step_of(4, 1024) == 0.25f && pt::step_of(5000, 1024) == 1.0f / 1024.0f && pt::step_of(0, 8) == 1.0f);

    // the counters' words
    CHECK("the words are apart", pt::kCntSkyHit < pt::kCntFogBefore && pt::kCntFogAfterN < pt::kHistAt && pt::kHistAt + pt::kClasses * pt::kBins <= pt::kCntWords && pt::kReadBehind < pt::kSlots);
    CHECK("the luminance sums' fixed point", pt::kLumaScale == 8.0f && pt::kLumaMax == 16.0f);

    // the status line
    pt::Counts c;
    c.w[pt::kCntPixels] = 1000000, c.w[pt::kCntSky] = 100000, c.w[pt::kCntNone] = 50000, c.w[pt::kCntShading] = 20000, c.w[pt::kCntFull] = 830000, c.w[pt::kCntClass0] = 600000, c.w[pt::kCntClass1] = 130000,
    c.w[pt::kCntClass2] = 80000, c.w[pt::kCntClass3] = 20000, c.w[pt::kCntLit] = 300000, c.w[pt::kCntShadowed] = 60000, c.w[pt::kCntWritten] = 830000, c.w[pt::kCntPaths] = 1660000, c.w[pt::kCntSkyHit] = 90000;
    c.w[pt::kCntFogBefore] = 1000 * 8, c.w[pt::kCntFogBeforeN] = 100, c.w[pt::kCntFogAfter] = 900 * 8, c.w[pt::kCntFogAfterN] = 100;
    c.w[pt::kHistAt + 64] = 300000;
    c.w[pt::kCntLightPicks] = 700000, c.w[pt::kCntLightNone] = 11, c.w[pt::kCntLightRays] = 690000, c.w[pt::kCntEmissive] = 4321, c.w[pt::kCntBounceHit] = 500, c.w[pt::kCntBounceSun] = 400, c.w[pt::kCntBounceLight] = 300,
    c.w[pt::kCntHitRecord] = 7, c.w[pt::kCntHitTexture] = 8, c.w[pt::kCntHitMean] = 9, c.w[pt::kCntGameLuma] = 5 * 8 * 100, c.w[pt::kCntGameN] = 100, c.w[pt::kCntFar3] = 50000, c.w[pt::kCntFar4] = 40000;
    pt::Snapshot s;
    s.frame = 600, s.frames_run = 77, s.mode = pt::Mode::kSun, s.width = 1707, s.height = 960, s.factor_used = 0.0654f, s.accumulated = 40, s.cap = 1024, s.held = 3, s.cube = true, s.sun_known = true;
    s.lights = true, s.cands = 4, s.game_lamps = 3, s.grid_lights = 124, s.grid = true, s.list = true, s.di_aside = 9, s.bounce = true, s.hit_pipe = true, s.ambient_scale = 0.7f;
    s.sun_colour[0] = 12.7f, s.decode[0] = 1.0f, s.decode[1] = 1.0f, s.resets[1] = 1, s.resets[2] = 2;
    const std::string line = pt::status_line(s, c);
    for (const char* word : {"vk: rt path: sun, 1707x960", "frame 600", "10.0 % sky", "5.0 % lit with no guide", "2.0 % normal and roughness only", "83.0 % full guides", "60.0 % F0 0.04", "13.0 % order a guess",
                             "8.0 % a material's F0", "2.0 % a material's F0 not found", "sun read (colour 12.7", "cube found", "300000 sunlit unshadowed full-guide pixels (60000 shadowed)", "factor used 0.0654 (measured)",
                             "mean luminance 10 before the composite, 9 after (ratio 0.9000", "830000 pixels written", "1660000 rays", "90000 sky rays met a surface", "accumulated 40 of at most 1024", "3 frames held back",
                             "first 1, camera 2", "5.0 % over 0.999, 4.0 % over 0.9999", "mean luminance 5 over the covered pixels", "ambient scale 0.7", "lights on (4 candidates, 3 game lamps, 124 in the grid)", "700000 pixels with a light kept",
                             "11 with candidates none of which reached them", "690000 shadow rays", "4321 pixels on an emitter's own surface", "stood aside 9 frames", "bounce on, hits by the game's textures: 500 rays met a surface (400 sun rays, 300 light rays; colour from a residual 7, a texture 8, the mean albedo 9)"})
        CHECK(word, line.find(word) != std::string::npos);
    s.cube = false, s.cube_why = "no lit draw this frame bound a cube", s.factor_knob = true, s.mode = pt::Mode::kProbe;
    const std::string line2 = pt::status_line(s, c);
    CHECK("the cube's reason and the knob", line2.find("cube not found") != std::string::npos && line2.find("no lit draw this frame bound a cube") != std::string::npos && line2.find("(the knob)") != std::string::npos &&
                                                line2.find("vk: rt path: probe,") != std::string::npos);
    {
        // the log cuts a line at about 1,030 characters: every line of the status stays under kLineMost and says whose it is, with the worst values (every counter filled, every part on)
        pt::Counts big;
        for (uint32_t i = 0; i < pt::kCntWords; i++) big.w[i] = 4000000000u;
        s.denoise = true, s.dn_passes = 5, s.camera_moved = true, s.movers = true, s.spec = true, s.depth = 8, s.hit_pipe = false;
        s.hit_why = "the instances' records are made only with RX_VK_RT_HIT=1 and nothing else is wrong with them";
        s.cube = false, s.cube_why = "no lit draw this frame bound a cube, or the texture is not a cube, or the cube could not be viewed as a cube for the frame";
        for (int i = 1; i < 7; i++) s.resets[i] = 4000000000u;
        for (int i = 0; i < 3; i++) s.sun_colour[i] = 123456.789f, s.ambient[i] = 98765.4321f, s.ground[i] = 98765.4321f;
        const std::vector<std::string> lines = pt::status_lines(s, big);
        bool short_enough = lines.size() >= 8, own = true;
        for (const std::string& l : lines) {
            short_enough = short_enough && l.size() < pt::kLineMost;
            own = own && l.compare(0, 13, "vk: rt path: ") == 0;
        }
        CHECK("every line of the status is under the log's cut and starts with its prefix", short_enough && own);
        std::string joined;
        for (const std::string& l : lines) joined += l + "\n";
        CHECK("the lines say the same as the one text", joined == pt::status_line(s, big) + "\n");
    }
    std::printf("ok\n");
    return 0;
}
