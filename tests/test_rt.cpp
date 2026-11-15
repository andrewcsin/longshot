// The ray-traced ambient occlusion's rules (gpu/vk/rt_policy.h), run: the switches' values, the frame ring, the extraction's
// dispatch size, the matrix order the shaders take, the R11G11B10 packing the AO pass writes the scene through, and the
// vertex draws' capture: a vertex module made to capture its position, a draw's part of the capture, the eye and the reach,
// the triangles a structure is built over, and the quality steps (the occlusion's size, rays, history and build cadence).
// tests/test_rt.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_policy.h"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rp = mkwvk::rt_policy;

int main() {
    // the switches: defaults, then each clamped
    const rp::Settings d = rp::settings_from(nullptr, nullptr, nullptr, nullptr, nullptr);
    CHECK("defaults", d.radius == 1.5f && d.strength == 1.0f && d.bias == 0.02f && d.triangles == 1048576 && d.debug == 0);
    const rp::Settings s = rp::settings_from("0.001", "7", "-1", "10", "99");
    CHECK("clamped", s.radius == 0.05f && s.strength == 1.0f && s.bias == 0.0f && s.triangles == 1024 && s.debug == 63);
    const rp::Settings n = rp::settings_from("nan", "0.5", "", "4096", "33");
    CHECK("a NaN radius is the floor, an empty bias the default", n.radius == 0.05f && n.strength == 0.5f && n.bias == 0.02f &&
                                                                     n.triangles == 4096 && n.debug == 33);

    // the opt-in: the menu's row says whether and at which step; the switch, when set, says on or off for the run
    CHECK("off by default", rp::option_step(nullptr, 0) == 0 && rp::option_step("", 0) == 0);
    CHECK("the row's step", rp::option_step(nullptr, 1) == 1 && rp::option_step(nullptr, 4) == 4 && rp::option_step(nullptr, 9) == 4 &&
                                rp::option_step(nullptr, -3) == 0);
    CHECK("the switch on for a run", rp::option_step("1", 0) == 2 && rp::option_step("1", 3) == 3 && rp::option_step("7", 1) == 1);
    CHECK("the switch off for a run", rp::option_step("0", 3) == 0 && rp::option_step("0", 0) == 0 && rp::option_step("x", 4) == 0);

    // the sun's shadows: the row or the switch; the switches' values; the sun's direction from a shadow map's camera block
    CHECK("the shadows' row and switch", !rp::shadows_from(nullptr, 0) && rp::shadows_from(nullptr, 1) && rp::shadows_from("1", 0) &&
                                             !rp::shadows_from("0", 1) && !rp::shadows_from("", 0) && rp::shadows_from("", 1));
    const rp::Sun sun = rp::sun_from(nullptr, nullptr, nullptr, nullptr, nullptr);
    CHECK("the sun's defaults", std::fabs(sun.tangent - 0.0174551f) < 1e-6f && sun.reach == 300.0f && sun.bias == 0.03f && sun.strength == 1.0f &&
                                    sun.channel == 1);
    const rp::Sun wide = rp::sun_from("45", "0", "-1", "3", "9");
    CHECK("the sun's switches clamped", std::fabs(wide.tangent - std::tan(10.0f * 0.01745329252f)) < 1e-6f && wide.reach == 1.0f &&
                                            wide.bias == 0.0f && wide.strength == 1.0f && wide.channel == 3);
    CHECK("a point sun", rp::sun_from("0", nullptr, nullptr, nullptr, "0").tangent == 0.0f && rp::sun_from("0", nullptr, nullptr, nullptr, "0").channel == 0);
    {   // a camera block: the view-projection at 0x30, the projection at 0x70, row major
        float block[0x230 / 4] = {};
        float* vp = block + 0x30 / 4;
        float* proj = block + 0x70 / 4;
        proj[0] = 0.01f, proj[5] = 0.01f, proj[10] = -0.118f, proj[11] = 10.5f, proj[15] = 1.0f;   // orthographic
        vp[8] = 0.0381274f, vp[9] = -0.105825f, vp[10] = -0.0381274f, vp[11] = 10.5667f, vp[15] = 1.0f;
        float d[3];
        CHECK("the sun's light goes along the depth", rp::light_direction(block, d) && std::fabs(d[0] - 0.3210f) < 1e-3f &&
                                                          std::fabs(d[1] + 0.8910f) < 1e-3f && std::fabs(d[2] + 0.3210f) < 1e-3f);
        proj[14] = -1.0f, proj[15] = 0.0f;   // a perspective camera: a lamp's map, or the scene's own
        CHECK("not a perspective camera", !rp::light_direction(block, d));
        proj[14] = 0.0f, proj[15] = 1.0f, vp[15] = 0.0f;
        CHECK("not a view-projection that is no orthographic one", !rp::light_direction(block, d));
        vp[15] = 1.0f, vp[8] = vp[9] = vp[10] = 0.0f;
        CHECK("not without a direction", !rp::light_direction(block, d));
        const float zero[0x230 / 4] = {};
        CHECK("not an empty block", !rp::light_direction(zero, d));
    }
    const float a[3] = {0.3210f, -0.8910f, -0.3210f}, b[3] = {0.3211f, -0.8909f, -0.3211f}, diag[3] = {-0.5774f, -0.5773f, -0.5773f};
    CHECK("one light's maps", rp::same_light(a, b) && !rp::same_light(a, diag));
    CHECK("the sun has the most maps", rp::more_sun(6, 300, 1, 1545) && !rp::more_sun(1, 1545, 6, 300));
    CHECK("then the most draws", rp::more_sun(2, 400, 2, 300) && !rp::more_sun(2, 300, 2, 300));
    // the lamps' shadows: off unless asked; the game's list of lamps, and which of its records are lamps
    {
        const rp::LampSet off = rp::lampset_from(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        const rp::LampSet on = rp::lampset_from("1", "0", "600", "500", "-1", "9");
        const rp::LampSet with_fairy = rp::lampset_from("1", "1", nullptr, nullptr, nullptr, nullptr);
        CHECK("no lamp shadows unless asked", !off.on && !off.fairy && off.check == 0 && off.channel == 2 && off.reach == 3.0f && off.housing == 0.6f &&
                                               !rp::lamps_now(off, 5) && !rp::lampset_from("0", nullptr, nullptr, nullptr, nullptr, nullptr).on);
        CHECK("the lamps' switches", on.on && !on.fairy && with_fairy.fairy && on.check == 600 && on.reach == 10.0f && on.housing == 0.0f && on.channel == 3 &&
                                     rp::lampset_from("1", nullptr, nullptr, "0.1", nullptr, nullptr).reach == 0.25f);
        CHECK("off and on in turns", !rp::lamps_now(on, 0) && !rp::lamps_now(on, 599) && rp::lamps_now(on, 600) && !rp::lamps_now(on, 1200) &&
                                     rp::lamps_now(rp::lampset_from("1", nullptr, nullptr, nullptr, nullptr, nullptr), 0));
        const uint32_t list[4] = {27, 0, 1024, 0}, full[4] = {1024, 0, 1024, 0}, over[4] = {1025, 0, 1024, 0}, other[4] = {27, 0, 512, 0};
        CHECK("the list by its size and header", rp::lamp_records(list, 98368) == 27 && rp::lamp_records(full, 98368) == rp::kLampsRead &&
                                                 rp::lamp_records(over, 98368) == 0 && rp::lamp_records(other, 98368) == 0 &&
                                                 rp::lamp_records(list, 192) == 0 && rp::lamp_records(list, 98369) == 0 && rp::lamp_records(list, 64) == 0);
        const auto record = [](uint32_t number, float r, float g, float b, float x, float y, float z, float eleven, float cone, float dx, float dy,
                               float dz, float kind, float seventh = 0.175f) {
            std::vector<uint32_t> w(rp::kLampWords, 0);
            const float f[rp::kLampWords] = {0, 0, 0, 0, r, g, b, seventh, x, y, z, eleven, 0, 0, 1, cone, dx, dy, dz, kind, 0, 2.5f, 0, 0};
            __builtin_memcpy(w.data(), f, sizeof f);
            w[0] = number, w[1] = 0xffffffffu;
            return w;
        };
        rp::Lamp l{};
        const auto lantern = record(1, 16.5f, 7.9f, 2.5f, -14.6f, 103.2f, 6.9f, 0.985f, 0.906f, 0.0f, -1.0f, 0.0f, 2.0f);
        CHECK("a lantern: it points, and lights that side; its shadows reach three times the range its record gives",
              rp::lamp_of(lantern.data(), off, l) && l.place[0] == -14.6f && l.place[1] == 103.2f && std::fabs(l.reach - 3.0f / 0.175f) < 1e-4f &&
                  l.sided == 1.0f && l.way[1] == -1.0f && std::fabs(l.housing - rp::kLampHousing / 0.175f) < 1e-4f &&
                  std::fabs(l.bright - rp::kLampFaint / (0.175f * 0.175f)) < 1e-3f && l.strength == 1.0f && l.number == 1);
        const rp::LampSet half = rp::lampset_from("1", nullptr, nullptr, "0.5", nullptr, nullptr);
        const auto bright_one = record(1, 36.0f, 28.4f, 22.6f, 115.8f, 117.6f, -32.4f, 1.0f, 0.966f, 0.0f, -1.0f, 0.0f, 2.0f, 0.04f);
        CHECK("a reach within its bounds whatever is asked, the brightness the range's alone",
              rp::lamp_of(lantern.data(), half, l) && l.reach == rp::kLampLeast && std::fabs(l.bright - rp::kLampFaint / (0.175f * 0.175f)) < 1e-3f &&
                  rp::lamp_of(bright_one.data(), off, l) && l.reach == rp::kLampFar && std::fabs(l.bright - rp::kLampFaint * 625.0f) < 1e-2f &&
                  std::fabs(l.housing - 11.25f) < 1e-4f);
        const auto fairy = record(rp::kFairyNumber, 1.36f, 1.72f, 1.81f, 0.3f, 102.5f, -9.1f, 20.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.4725f);
        CHECK("the fairy's glow casts none unless asked", !rp::lamp_of(fairy.data(), off, l) && !rp::lamp_of(fairy.data(), on, l));
        CHECK("and when asked: all round, no farther than her own range, a smaller housing",
              rp::lamp_of(fairy.data(), with_fairy, l) && std::fabs(l.reach - 1.0f / 0.4725f) < 1e-4f && l.sided == 0.0f && l.way[0] == 0.0f &&
                  l.housing == 0.3f && l.number == rp::kFairyNumber);
        // (a brazier's fire and an effect's glow as the game lists them: bright colours, ranges of a unit and less)
        const auto brazier = record(2, 58.4f, 14.4f, 0.4f, 1.9f, 106.3f, 61.7f, 10.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0756f);
        CHECK("a fire: its shadows reach into its room, its brightness is its small range's, not its colour's",
              rp::lamp_of(brazier.data(), off, l) && l.reach == rp::kLampLeast && l.sided == 0.0f && l.bright < 0.3f && l.bright > 0.2f &&
                  l.housing == 0.6f);
        CHECK("an effect's glow is no lamp, however bright its colour; nor a record with no range",
              !rp::lamp_of(record(2, 335.0f, 20.0f, 505.0f, 24.4f, 101.9f, 8.0f, 100.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 4.2f).data(), off, l) &&
                  !rp::lamp_of(record(1, 16.5f, 7.9f, 2.5f, 1.0f, 2.0f, 3.0f, 0.985f, 0.906f, 0.0f, -1.0f, 0.0f, 2.0f, 0.0f).data(), off, l) &&
                  !rp::lamp_of(record(1, 16.5f, 7.9f, 2.5f, 1.0f, 2.0f, 3.0f, 0.985f, 0.906f, 0.0f, -1.0f, 0.0f, 2.0f, -0.2f).data(), off, l));
        {   // a lamp the game's list gains or drops: kept while it is only out of view; in view, its shadows come and go over
            // kLampFadeFrames frames
            const float ahead[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0};   // from the origin along +z, a right angle wide
            const float aside[16] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};   // and along +x
            const float none[16] = {};
            const float eye[3] = {0.0f, 0.0f, 0.0f}, far_eye[3] = {500.0f, 0.0f, 0.0f};
            const float in_front[3] = {0.0f, 0.0f, 10.0f}, to_the_side[3] = {20.0f, 0.0f, 2.0f}, behind[3] = {0.0f, 0.0f, -5.0f};
            CHECK("how far outside the view a place is",
                  std::fabs(rp::view_outside(ahead, in_front) + 7.0711f) < 1e-3f && std::fabs(rp::view_outside(ahead, to_the_side) - 12.728f) < 1e-3f &&
                      rp::view_outside(ahead, behind) > 3.0f && rp::view_outside(aside, to_the_side) < -10.0f && rp::view_outside(none, behind) < -1e20f);
            rp::Lamp a{}, b{}, c{}, navi{};
            a.place[0] = 1.0f, a.place[2] = 10.0f, a.number = 1, a.bright = 5.0f, a.range = 5.0f, a.reach = 15.0f;
            b.place[0] = -3.0f, b.place[2] = 10.0f, b.number = 1, b.range = 5.0f, b.reach = 15.0f;
            c.place[0] = 20.0f, c.place[2] = 2.0f, c.number = 2, c.range = 1.0f, c.reach = 12.0f;   // (a torch, off to the side)
            navi.place[2] = 5.0f, navi.number = rp::kFairyNumber, navi.range = 2.0f, navi.reach = 2.0f;
            std::vector<rp::Lamp> kept;
            rp::lamps_follow(kept, {a, b, c}, ~0ull, ahead, eye);
            CHECK("the first list is taken as it is", kept.size() == 3 && kept[0].strength == 1.0f && kept[1].strength == 1.0f && kept[2].strength == 1.0f);
            rp::Lamp a2 = a;
            a2.bright = 6.0f, a2.place[0] = 1.1f;
            rp::lamps_follow(kept, {a2}, 3, ahead, eye);
            CHECK("dropped from the list in view: it goes down; out of view: kept as it was; still listed: brought up to date",
                  kept.size() == 3 && kept[0].bright == 6.0f && kept[0].strength == 1.0f && std::fabs(kept[1].strength - 0.9f) < 1e-5f &&
                      kept[1].place[0] == -3.0f && kept[2].strength == 1.0f && kept[2].place[0] == 20.0f);
            rp::lamps_follow(kept, {a2, b}, 3, ahead, eye);
            CHECK("and comes up again when it is back", kept.size() == 3 && kept[1].strength == 1.0f);
            for (int i = 0; i < 9; i++) rp::lamps_follow(kept, {a2}, 3, ahead, eye);
            CHECK("down to a tenth after nine tenths of the frames, the one out of view as it was",
                  kept.size() == 3 && std::fabs(kept[1].strength - 0.1f) < 1e-4f && kept[2].strength == 1.0f);
            rp::lamps_follow(kept, {a2}, 3, ahead, eye);
            CHECK("then forgotten", kept.size() == 2 && kept[0].place[0] == 1.1f && kept[1].place[0] == 20.0f);
            rp::lamps_follow(kept, {}, 3, aside, eye);
            CHECK("the view turns to the kept one and the list has it not: it has gone out, and goes down; the other is kept now",
                  kept.size() == 2 && kept[0].strength == 1.0f && std::fabs(kept[1].strength - 0.9f) < 1e-5f);
            rp::lamps_follow(kept, {a2, b, navi}, 6, ahead, eye);
            CHECK("a new lamp comes up from nothing",
                  kept.size() == 4 && std::fabs(kept[1].strength - 0.9f) < 1e-5f && std::fabs(kept[2].strength - 0.2f) < 1e-5f && std::fabs(kept[3].strength - 0.2f) < 1e-5f);
            rp::Lamp moved = navi;
            moved.place[0] = 30.0f, moved.place[2] = 0.0f;
            rp::lamps_follow(kept, {a2, b, moved}, 6, ahead, eye);
            CHECK("the fairy is one lamp wherever she is", kept.size() == 4 && kept[3].place[0] == 30.0f && std::fabs(kept[3].strength - 0.4f) < 1e-5f);
            rp::lamps_follow(kept, {a2, b}, 6, ahead, eye);
            CHECK("and is never kept out of view: she moves", kept.size() == 4 && std::fabs(kept[3].strength - 0.2f) < 1e-5f);
            rp::lamps_follow(kept, {a2, b}, 1, ahead, far_eye);
            CHECK("an unlisted lamp far from the eye is forgotten", kept.size() == 2 && kept[0].place[0] == 1.1f && kept[1].place[0] == -3.0f);
            rp::lamps_follow(kept, {a2, b, c}, 15, ahead, eye);
            rp::lamps_follow(kept, {a2, b}, 3, none, eye);
            CHECK("with no camera nothing is kept as it was", kept.size() == 3 && std::fabs(kept[2].strength - 0.4f) < 1e-5f);
            rp::lamps_follow(kept, {b}, 31, ahead, eye);
            CHECK("after a gap the list is taken as it is", kept.size() == 1 && kept[0].place[0] == -3.0f && kept[0].strength == 1.0f);
            // never more than kLampsKept: the unlisted ones make room
            std::vector<rp::Lamp> many, fresh;
            for (size_t i = 0; i < rp::kLampsKept; i++) {
                rp::Lamp l = c;
                l.place[1] = (float)i;
                many.push_back(l);
            }
            kept.clear();
            rp::lamps_follow(kept, many, ~0ull, ahead, eye);
            for (int i = 0; i < 10; i++) {
                rp::Lamp l = a;
                l.place[1] = (float)i * 2.0f;
                fresh.push_back(l);
            }
            rp::lamps_follow(kept, fresh, 1, ahead, eye);
            CHECK("the lamps kept have a most", kept.size() == rp::kLampsKept && kept.back().place[0] == 1.0f && kept[0].place[1] == 10.0f);
        }
        std::vector<rp::Lamp> all(3);
        all[0].place[0] = 50.0f, all[0].reach = 12.0f, all[0].bright = 1.0f;
        all[1].place[0] = 5.0f, all[1].reach = 12.0f, all[1].bright = 2.0f, all[1].sided = 1.0f;
        all[2].place[0] = 500.0f, all[2].reach = 12.0f, all[2].bright = 3.0f;
        const float eye[3] = {0.0f, 0.0f, 0.0f};
        float near_ones[4][12];
        CHECK("the lamps near the eye, nearest first", rp::nearest_lamps(all, eye, near_ones, 4) == 2 && near_ones[0][0] == 5.0f && near_ones[0][7] == 1.0f &&
                                                       near_ones[0][8] == 2.0f && near_ones[0][10] == 1.0f && near_ones[1][0] == 50.0f && rp::nearest_lamps(all, eye, near_ones, 1) == 1);
    }
    CHECK("the sun of a frame ago", rp::sun_known(100, 100) && rp::sun_known(70, 100) && !rp::sun_known(69, 100) && !rp::sun_known(~0ull, 100) &&
                                        !rp::sun_known(101, 100));

    // RX_VK_RT_BLANK: a lighting input named by its format and size, cleared to see what its light was
    // a cutout: a fragment stage that can discard
    {
        const std::vector<uint32_t> head = {0x07230203u, 0x00010600u, 0u, 8u, 0u};
        std::vector<uint32_t> plain = head, kill = head, ends = head, demotes = head, broken = head;
        plain.insert(plain.end(), {(2u << 16) | 17u, 1u, (1u << 16) | 253u});   // (OpCapability Shader, OpReturn)
        kill.insert(kill.end(), {(2u << 16) | 17u, 1u, (1u << 16) | 252u});     // (OpKill)
        ends.insert(ends.end(), {(1u << 16) | 4416u});                           // (OpTerminateInvocation)
        demotes.insert(demotes.end(), {(1u << 16) | 5380u});                     // (OpDemoteToHelperInvocation)
        broken.insert(broken.end(), {(9u << 16) | 17u, 1u, (1u << 16) | 252u});  // (an instruction longer than the module)
        CHECK("a stage that only returns is no cutout", !rp::spirv_discards(plain) && !rp::spirv_discards(head));
        CHECK("a stage that discards is one", rp::spirv_discards(kill) && rp::spirv_discards(ends) && rp::spirv_discards(demotes));
        CHECK("not a broken or foreign module", !rp::spirv_discards(broken) && !rp::spirv_discards({1u, 2u, 3u, 4u, 5u, (1u << 16) | 252u}) &&
                                                    !rp::spirv_discards({}));
        CHECK("cutouts are kept only when asked", !rp::cutouts_kept(nullptr) && !rp::cutouts_kept("") && !rp::cutouts_kept("0") &&
                                                      rp::cutouts_kept("1"));
        CHECK("the cutouts' check", rp::cutouts_check(nullptr) == 0 && rp::cutouts_check("600") == 600 && rp::cutouts_check("-5") == 0);
        CHECK("kept and left out in turns", !rp::cutouts_kept_now(false, 0, 123) && rp::cutouts_kept_now(true, 0, 123) &&
                                                rp::cutouts_kept_now(false, 600, 0) && rp::cutouts_kept_now(false, 600, 599) &&
                                                !rp::cutouts_kept_now(false, 600, 600) && !rp::cutouts_kept_now(false, 600, 1199) &&
                                                rp::cutouts_kept_now(false, 600, 1200) && rp::cutouts_kept_now(true, 600, 600));
        // what blocks a ray toward the sun: the game's casters, from its shadow maps (square depth-only targets)
        CHECK("a shadow map is square", rp::shadow_map_target(12288, 12288) && rp::shadow_map_target(1600, 1600) && rp::shadow_map_target(785, 785) &&
                                        !rp::shadow_map_target(2560, 1440) && !rp::shadow_map_target(1280, 720) && !rp::shadow_map_target(0, 0));
        CHECK("the casters are followed unless told not to", rp::casters_followed(nullptr) && rp::casters_followed("") && rp::casters_followed("1") &&
                                                                 !rp::casters_followed("0"));
        CHECK("the side's room", rp::side_triangles(1u << 20) == (1u << 17) && rp::side_triangles(1024) == 1024 && rp::side_triangles(4096) == 1024 &&
                                 rp::side_triangles(1u << 22) == (1u << 19));
        CHECK("the casters known are the scene's", rp::casters_trusted(552, 255694) && rp::casters_trusted(18267, 329896) && rp::casters_trusted(50, 100) &&
                                                    !rp::casters_trusted(51, 100) && !rp::casters_trusted(255694, 255694) && !rp::casters_trusted(0, 0));
        // (steady: the Deku Tree's basement, where the share went about a half as the camera turned; given at a half, taken
        // back past three quarters, and a frame that captured nothing leaves it)
        CHECK("the casters' say is steady", rp::casters_trusted(33875, 66775, true) && !rp::casters_trusted(33875, 66775, false) &&
                                             rp::casters_trusted(31892, 64792, false) && rp::casters_trusted(75, 100, true) &&
                                             !rp::casters_trusted(76, 100, true) && !rp::casters_trusted(255694, 255694, true) &&
                                             rp::casters_trusted(0, 0, true) && !rp::casters_trusted(0, 0, false) && rp::kCastersGap == 30);
        // (the opaque part is the casters' in every frame: the side holds what is no caster's while they are trusted, the
        // casters while they are not, so a lamp's rays meet the casters alone in both; no parts when the rule is off)
        CHECK("the side holds the smaller part", !rp::casters_in_side(true, true) && rp::casters_in_side(true, false) &&
                                                 !rp::casters_in_side(false, true) && !rp::casters_in_side(false, false));
        CHECK("a draw's part", rp::goes_to_side(false, false) && !rp::goes_to_side(true, false) && rp::goes_to_side(true, true) &&
                               !rp::goes_to_side(false, true));
        CHECK("the sun's flag is its own bit", rp::kSunMeetsAll == 128 && (rp::kSunMeetsAll & 127) == 0);
        // RX_VK_RTAO_SCAN: a group of the draws alone, in turns
        const rp::Scan none = rp::scan_from(nullptr), eight = rp::scan_from("8:400:0:16"), one = rp::scan_from("1:300:104"), all = rp::scan_from("116:300:0:1");
        CHECK("no scan unless asked", none.size == 0 && rp::scan_keeps(none, 0, 0) && rp::scan_keeps(none, 123456, 999));
        CHECK("the scan's numbers", eight.size == 8 && eight.frames == 400 && eight.first == 0 && eight.groups == 16 && one.size == 1 &&
                                    one.frames == 300 && one.first == 104 && one.groups == 64 && rp::scan_from("4").frames == 300);
        CHECK("a group a turn", rp::scan_keeps(eight, 0, 0) && rp::scan_keeps(eight, 399, 7) && !rp::scan_keeps(eight, 399, 8) &&
                                !rp::scan_keeps(eight, 400, 7) && rp::scan_keeps(eight, 400, 8) && rp::scan_keeps(eight, 400, 15) &&
                                rp::scan_keeps(eight, 16 * 400, 0) && rp::scan_first(eight, 15 * 400) == 120);
        CHECK("one draw a turn, from a first", rp::scan_keeps(one, 0, 104) && !rp::scan_keeps(one, 0, 103) && !rp::scan_keeps(one, 0, 105) &&
                                               rp::scan_keeps(one, 300, 105) && rp::scan_keeps(all, 99999, 115) && !rp::scan_keeps(all, 99999, 116));
    }
    // the bounce light: off unless asked, by the run over the row; its switches' values and bounds
    const rp::Bounce no_bounce = rp::bounce_from(nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    CHECK("no bounce unasked", !no_bounce.on && no_bounce.gain == rp::kGain && rp::kGain == 1.0f && no_bounce.reach == 40.0f && no_bounce.most == 6.0f &&
                                   no_bounce.unseen == rp::kUnseen && rp::kUnseen == 0.3f && no_bounce.history == 32 && !no_bounce.view && !no_bounce.check);
    CHECK("the row turns it on, the run goes over the row", rp::bounce_from(nullptr, 1, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr).on &&
                                                                !rp::bounce_from("0", 1, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr).on &&
                                                                rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr).on);
    const rp::Bounce wide_bounce = rp::bounce_from("1", 0, "99", "0", "1e9", "7", "500", "5", "600");
    // (the bounce's pictures: half the scene's size each way unless asked, and never larger than the occlusion's)
    const rp::Bounce full_bounce = rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "1");
    CHECK("the bounce's pictures are half size unless asked", no_bounce.scale == 2 && full_bounce.scale == 1 &&
                                                              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "9").scale == 2 &&
                                                              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0").scale == 1);
    // (a surface's colour is taken whole against the place's look unless the run says how far)
    // (the most a surface is taken to reflect: the constant, unless the run says, and never under the least)
    CHECK("the most a surface reflects", no_bounce.reflects == rp::kReflectsMost &&
              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0.5").reflects == 0.5f &&
              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0").reflects == 0.08f &&
              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "3").reflects == 1.0f);
    CHECK("the bounce's surface colour against the place's", no_bounce.tint == 1.0f && rp::kTint == 1.0f &&
              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0").tint == 0.0f &&
              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0.5").tint == 0.5f &&
              rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "7").tint == 1.0f);
    CHECK("the bounce's size by the occlusion's", rp::bounce_scale(no_bounce, 1) == 2 && rp::bounce_scale(no_bounce, 2) == 2 &&
                                                  rp::bounce_scale(full_bounce, 1) == 1 && rp::bounce_scale(full_bounce, 2) == 2);
    CHECK("the bounce's switches are bounded", wide_bounce.gain == 8.0f && wide_bounce.reach == 1.0f && wide_bounce.most == 1000.0f &&
                                                   wide_bounce.unseen == 1.0f && wide_bounce.history == 64 && wide_bounce.view == 2 &&
                                                   wide_bounce.check == 600);
    CHECK("the check's turns", rp::bounce_turn(0, 5) && !rp::bounce_turn(600, 599) && rp::bounce_turn(600, 600) && !rp::bounce_turn(600, 1200));
    // the lit passes' lighting block: read where its numbers are a light's
    {
        std::vector<uint8_t> block(rp::kLightingHead + 16, 0);
        const float colour[3] = {7.691f, 6.515f, 5.803f}, way[3] = {0.321f, -0.891f, -0.321f}, ambient = 1.0f;
        std::memcpy(block.data() + rp::kSunColourAt, colour, 12), std::memcpy(block.data() + rp::kSunWayAt, way, 12);
        std::memcpy(block.data() + rp::kAmbientScaleAt, &ambient, 4);
        rp::Lighting l;
        CHECK("the lighting block is read", rp::lighting_block(block.data(), block.size(), l) && l.sun_colour[1] == 6.515f && l.sun_way[1] == -0.891f &&
                                                l.ambient == 1.0f);
        CHECK("not a shorter buffer", !rp::lighting_block(block.data(), rp::kLightingHead - 1, l) && !rp::lighting_block(nullptr, block.size(), l));
        const float bent[3] = {0.5f, 0.5f, 0.1f};
        std::memcpy(block.data() + rp::kSunWayAt, bent, 12);
        CHECK("not one whose sun's way is no direction", !rp::lighting_block(block.data(), block.size(), l));
        const float nowhere[3] = {0.0f, 0.0f, 0.0f};
        std::memcpy(block.data() + rp::kSunWayAt, nowhere, 12);
        CHECK("a place without a sun", rp::lighting_block(block.data(), block.size(), l));
        const float bad = NAN;
        std::memcpy(block.data() + rp::kSunColourAt, &bad, 4);
        CHECK("not one whose colour is no number", !rp::lighting_block(block.data(), block.size(), l));
        CHECK("the block serves a few frames", rp::lighting_known(100, 100) && rp::lighting_known(100, 130) && !rp::lighting_known(100, 131) &&
                                                   !rp::lighting_known(~0ull, 5) && !rp::lighting_known(100, 99));
    }
    // what the lit scene's sunlit and shaded pixels look like: the counts' means, blended, and not kept past a frame without them
    {
        rp::Looks looks;
        CHECK("no cap to speak of before a count", rp::bounce_cap(6.0f, looks) == 1.0e4f);
        // (0.357 0.263 0.219, and 0.039; the shaded pixels' colour 0.049 0.039 0.024)
        const uint32_t market[rp::kLooksWords] = {1000, 1000 * 1463, 1000 * 1078, 1000 * 899, 2000, 2000 * 161, 1500, 2000 * 200, 2000 * 160, 2000 * 100};
        rp::looks_blend(looks, market);
        CHECK("the first count is the look", looks.has_sunlit && looks.has_shade && std::fabs(looks.sunlit[0] - 0.3572f) < 1e-3f &&
                                                 std::fabs(looks.sunlit[2] - 0.2195f) < 1e-3f && std::fabs(looks.shade - 0.0393f) < 1e-3f);
        CHECK("the cap is in the sunlit look", std::fabs(rp::bounce_cap(6.0f, looks) - 6.0f * rp::looks_brightness(looks.sunlit)) < 1e-5f);
        CHECK("the shaded pixels' colour too", std::fabs(looks.shade_colour[0] - 200.0f / 4096.0f) < 1e-4f && std::fabs(looks.shade_colour[1] - 160.0f / 4096.0f) < 1e-4f &&
                                               std::fabs(looks.shade_colour[2] - 100.0f / 4096.0f) < 1e-4f);
        const uint32_t brighter[rp::kLooksWords] = {1000, 1000 * 2926, 1000 * 1078, 1000 * 899, 2000, 2000 * 161, 1500, 2000 * 400, 2000 * 160, 2000 * 100};
        rp::looks_blend(looks, brighter);
        CHECK("a reading moves it a tenth of the way", std::fabs(looks.sunlit[0] - (0.3572f + 0.1f * 0.3572f)) < 1e-3f &&
                                                       std::fabs(looks.shade_colour[0] - 220.0f / 4096.0f) < 1e-4f);
        const uint32_t indoors[rp::kLooksWords] = {10, 10 * 4096, 0, 0, 5000, 5000 * 85, 700, 5000 * 120, 5000 * 80, 5000 * 30};
        rp::looks_blend(looks, indoors);
        CHECK("too few sunlit pixels: no sunlit look, the last one's not kept", !looks.has_sunlit && looks.has_shade);
        CHECK("the count's pixels are kept", looks.n_sunlit == 10 && looks.n_shaded == 5000 && looks.n_faced == 700);
        CHECK("the cap is then in the shaded look", std::fabs(rp::bounce_cap(6.0f, looks) - 6.0f * looks.shade) < 1e-5f);
        const uint32_t full[rp::kLooksWords] = {129600, 4294836225u, 0, 0, 0, 0, 129600, 0, 0, 0};   // (every sampled pixel of a 3840x2160 scene at the most a sample counts for)
        rp::Looks top;
        rp::looks_blend(top, full);
        CHECK("the sums hold a whole scene", top.has_sunlit && !top.has_shade && top.sunlit[0] > 8.0f);
    }
    // how enclosed the place is, by how little brighter its sunlit pixels look than the others; the indoor strength
    {
        const auto looks = [](float r, float g, float b, float shade, uint32_t sunlit, uint32_t shaded, uint32_t faced) {
            rp::Looks l;
            l.has_sunlit = sunlit >= rp::kLooksLeast, l.has_shade = shaded >= rp::kLooksLeast;
            l.sunlit[0] = r, l.sunlit[1] = g, l.sunlit[2] = b, l.shade = shade;
            l.n_sunlit = sunlit, l.n_shaded = shaded, l.n_faced = faced;
            return l;
        };
        const rp::Looks none;
        const rp::Looks market = looks(0.3604f, 0.2613f, 0.2163f, 0.0397f, 34435, 31254, 50000);
        const rp::Looks temple = looks(0.0327f, 0.0290f, 0.0315f, 0.0234f, 23217, 43338, 30000);
        const rp::Looks field = looks(0.2298f, 0.2393f, 0.1061f, 0.0993f, 61934, 31666, 70000);
        const rp::Looks night = looks(0.0289f, 0.0569f, 0.0412f, 0.0218f, 37162, 77644, 50000);
        const rp::Looks hall = looks(0.0594f, 0.0398f, 0.0372f, 0.0239f, 10364, 51764, 20000);
        const rp::Looks gallery = looks(0.0f, 0.0f, 0.0f, 0.0458f, 0, 72561, 20000);   // (every ray toward the sun blocked)
        const rp::Looks wall = looks(0.0f, 0.0f, 0.0f, 0.0458f, 0, 72561, 300);        // (a view turned from the sun)
        const rp::Looks few = looks(0.1454f, 0.0986f, 0.0537f, 0.0321f, 942, 126005, 1500);   // (the Deku Tree: 942 sunlit pixels)
        uint32_t claims = 0;
        CHECK("no claim before a count", rp::enclosed_of(none, true) < 0.0f && rp::enclosed_blend(0.3f, claims, none, true) == 0.3f && claims == 0);
        CHECK("the market is open", rp::enclosed_of(market, true) == 0.0f);
        CHECK("the temple's corridor is enclosed", rp::enclosed_of(temple, true) == 1.0f);
        CHECK("an open field is open, by day and by night", rp::enclosed_of(field, true) == 0.0f && rp::enclosed_of(night, true) == 0.0f);
        CHECK("a hall with shafts of light is partly enclosed", rp::enclosed_of(hall, true) > 0.4f && rp::enclosed_of(hall, true) < 0.7f);
        CHECK("no sun: enclosed", rp::enclosed_of(market, false) == 1.0f);
        CHECK("every ray toward the sun blocked: enclosed by what is in view", rp::enclosed_of(gallery, true) == 1.0f);
        CHECK("a view turned from the sun says nothing", rp::enclosed_of(wall, true) < 0.0f);
        CHECK("a handful of sunlit pixels says nothing", rp::enclosed_of(few, true) < 0.0f);
        rp::Looks half = market;
        half.shade = rp::looks_brightness(market.sunlit) / 1.85f;
        CHECK("smoothly between", std::fabs(rp::enclosed_of(half, true) - 0.5f) < 1e-3f);
        // the first readings' mean, then slowly
        float e = rp::enclosed_blend(0.0f, claims, temple, true);
        CHECK("the first reading is the measure", e == 1.0f && claims == 1);
        e = rp::enclosed_blend(e, claims, market, true);
        CHECK("then the mean of the readings", std::fabs(e - 0.5f) < 1e-6f && claims == 2);
        claims = 100000;
        CHECK("and at length a five-hundredth of the way a frame", std::fabs(rp::enclosed_blend(0.0f, claims, temple, true) - rp::kEnclosedRate) < 1e-7f);
        CHECK("the indoor strength", rp::bounce_gain(1.0f, 4.0f, 0.0f) == 1.0f && rp::bounce_gain(1.0f, 4.0f, 1.0f) == 4.0f &&
                                         rp::bounce_gain(0.5f, 4.0f, 0.5f) == 1.25f && rp::bounce_gain(1.0f, 1.0f, 1.0f) == 1.0f &&
                                         rp::bounce_gain(2.0f, 0.0f, 1.0f) == 0.0f);
        CHECK("what is fed back", rp::kept_gain(0.5f) == 0.5f && rp::kept_gain(1.0f) == 1.0f && rp::kept_gain(4.0f) == 1.0f);
        const rp::Bounce strong = rp::bounce_from("1", 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "99");
        CHECK("the indoor strength's bounds", strong.indoor == 16.0f && no_bounce.indoor == rp::kIndoor && rp::kIndoor == 2.0f);
    }
    CHECK("the bounce's past", rp::bounce_past(true, 10, 11) && rp::bounce_past(true, 10, 18) && !rp::bounce_past(true, 10, 19) &&
                                   !rp::bounce_past(false, 10, 11) && !rp::bounce_past(true, ~0ull, 11));
    {
        int32_t step[2];
        rp::bounce_step(0, step);
        const bool across = step[0] == 1 && step[1] == 0;
        rp::bounce_step(1, step);
        const bool down = step[0] == 0 && step[1] == 1;
        rp::bounce_step(2, step);
        const bool wide_across = step[0] == 3 && step[1] == 0;
        rp::bounce_step(3, step);
        CHECK("the bounce's smoothing", across && down && wide_across && step[0] == 0 && step[1] == 3 && rp::kBounceSmoothings == 4);
    }
    const rp::Blank unasked = rp::blank_from(nullptr), cube = rp::blank_from("122:128x128x6"), half = rp::blank_from("64:512x512x64=0.5");
    CHECK("no blank unasked", !unasked.format && !rp::blank_from("").format && !rp::blank_is(unasked, 122, 128, 128, 1, 6));
    CHECK("a blank's texture", cube.format == 122 && cube.width == 128 && cube.height == 128 && cube.layers == 6 && cube.value == 0.0f);
    CHECK("its value", half.format == 64 && half.layers == 64 && half.value == 0.5f);
    CHECK("by layers or by depth", rp::blank_is(cube, 122, 128, 128, 1, 6) && rp::blank_is(half, 64, 512, 512, 64, 1) &&
                                       !rp::blank_is(cube, 122, 128, 128, 1, 1) && !rp::blank_is(cube, 109, 128, 128, 1, 6) &&
                                       !rp::blank_is(cube, 122, 256, 128, 1, 6));
    CHECK("not a malformed one", !rp::blank_from("122").format && !rp::blank_from("122:128").format && !rp::blank_from("122:128x128").format &&
                                     !rp::blank_from("0:1x1x1").format && !rp::blank_from("122:128x128x6;").format && !rp::blank_from("x").format);

    // the quality steps: what the rays cost and how their noise is taken out; each switch changes one thing of the step
    const auto shape = [](const char* q, const char* rays = nullptr, const char* scale = nullptr, const char* denoise = nullptr,
                          const char* history = nullptr, const char* every = nullptr) {
        return rp::shape_from(q, rays, scale, denoise, history, every);
    };
    const rp::Shape medium = shape(nullptr);
    CHECK("medium by default", medium.scale == 2 && medium.rays == 2 && medium.denoise && medium.history == 16 && medium.every == 2);
    CHECK("medium by name, and anything unknown", shape("medium").rays == 2 && shape("2").scale == 2 && shape("zzz").rays == 2 && shape("").every == 2);
    CHECK("low", shape("low").scale == 2 && shape("low").rays == 1 && shape("low").every == 2 && shape("LOW").every == 2 && shape("1").rays == 1);
    CHECK("high", shape("high").scale == 1 && shape("high").rays == 2 && shape("high").every == 2 && shape("3").scale == 1);
    CHECK("ultra", shape("ultra").scale == 1 && shape("ultra").rays == 4 && shape("Ultra").rays == 4 && shape("4").rays == 4);
    // (the structure is built every second frame on every step, unless the run says otherwise)
    CHECK("a build every second frame on every step", shape("ultra").every == 2 && shape("medium").every == 2 && shape("low").every == 2 &&
                                                      shape("ultra", nullptr, nullptr, nullptr, nullptr, "1").every == 1);
    CHECK("the rays alone", shape("low", "8").rays == 8 && shape("low", "8").scale == 2 && shape(nullptr, "0").rays == 1 && shape(nullptr, "999").rays == 64);
    CHECK("the scale alone", shape("ultra", nullptr, "2").scale == 2 && shape("low", nullptr, "1").scale == 1 && shape(nullptr, nullptr, "7").scale == 2);
    CHECK("the denoiser alone", !shape(nullptr, nullptr, nullptr, "0").denoise && shape(nullptr, nullptr, nullptr, "1").denoise);
    CHECK("the history alone", shape(nullptr, nullptr, nullptr, nullptr, "40").history == 40 && shape(nullptr, nullptr, nullptr, nullptr, "0").history == 1 &&
                                   shape(nullptr, nullptr, nullptr, nullptr, "500").history == 64);
    CHECK("the builds alone", shape("ultra", nullptr, nullptr, nullptr, nullptr, "3").every == 3 && shape("low", nullptr, nullptr, nullptr, nullptr, "1").every == 1 &&
                                  shape(nullptr, nullptr, nullptr, nullptr, nullptr, "9").every == 4);
    CHECK("the occlusion's picture", rp::occlusion_size(2880, 1) == 2880 && rp::occlusion_size(2880, 2) == 1440 && rp::occlusion_size(1621, 2) == 811 &&
                                         rp::occlusion_size(1, 2) == 1);
    // the history: this view's when it was written in the last few frames, for the same picture, with the denoiser
    CHECK("the last frame's history", rp::history_usable(true, true, 99, 100) && rp::history_usable(true, true, 92, 100));
    CHECK("not an old one, another picture's, none, or without the denoiser",
          !rp::history_usable(true, true, 91, 100) && !rp::history_usable(true, false, 99, 100) && !rp::history_usable(true, true, ~0ull, 100) &&
              !rp::history_usable(false, true, 99, 100) && !rp::history_usable(true, true, 101, 100));
    // the game's own occlusion is left out once the ray-traced one was written into its image in the last two frames, and
    // made again when that stops: the image the lighting reads holds one of the two
    CHECK("the game's occlusion program", rp::kGameAoProgram == 0x171c34b219c9c1a5ull);
    CHECK("the game's own until ours is there", !rp::game_ao_replaced(~0ull, 100) && !rp::game_ao_replaced(~0ull, 0));
    CHECK("ours once it was written", rp::game_ao_replaced(99, 100) && rp::game_ao_replaced(98, 100) && rp::game_ao_replaced(100, 100));
    CHECK("the game's own again when ours stops", !rp::game_ao_replaced(97, 100) && !rp::game_ao_replaced(101, 100));
    // a structure traced again: only by the step that builds every second frame or less, and only one built that recently
    CHECK("a build every frame", !rp::structure_reused(1, 99, 100) && !rp::structure_reused(1, ~0ull, 100));
    CHECK("every second frame", rp::structure_reused(2, 99, 100) && !rp::structure_reused(2, 98, 100) && !rp::structure_reused(2, 100, 100) &&
                                    !rp::structure_reused(2, ~0ull, 100));
    CHECK("every fourth", rp::structure_reused(4, 97, 100) && !rp::structure_reused(4, 96, 100));

    // the frame ring and the extraction's dispatch
    CHECK("three slots", rp::kSlots == 3 && rp::slot(0) == 0 && rp::slot(4) == 1 && rp::slot(11) == 2);
    CHECK("one workgroup for a small draw, 64 at most", rp::extraction_groups(0) == 1 && rp::extraction_groups(256) == 1 &&
                                                            rp::extraction_groups(257) == 2 && rp::extraction_groups(1 << 20) == 64);

    // the matrix order: a row-major clip = M * p becomes the column-major mat4 GLSL multiplies the same way
    const float m[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    float cm[16];
    rp::column_major(m, cm);
    CHECK("columns contiguous", cm[0] == 1 && cm[1] == 5 && cm[2] == 9 && cm[3] == 13 && cm[4] == 2 && cm[15] == 16);

    // R11G11B10: round trips within the formats' precision, negatives and NaN to 0, the channels in their bits
    const float values[] = {0.0f, 0.001f, 0.25f, 1.0f, 1.5f, 3.75f, 100.0f, 2000.0f};
    for (float v : values) {
        float rgb[3];
        rp::unpack_r11g11b10(rp::pack_r11g11b10(v, v * 0.5f, v * 0.25f), rgb);
        CHECK("red within 1/64", std::fabs(rgb[0] - v) <= v / 64.0f + 1e-6f);
        CHECK("green within 1/64", std::fabs(rgb[1] - v * 0.5f) <= v * 0.5f / 64.0f + 1e-6f);
        CHECK("blue within 1/32", std::fabs(rgb[2] - v * 0.25f) <= v * 0.25f / 32.0f + 1e-6f);
    }
    float rgb[3];
    rp::unpack_r11g11b10(rp::pack_r11g11b10(-1.0f, NAN, 1.0f), rgb);
    CHECK("negative and NaN are 0", rgb[0] == 0.0f && rgb[1] == 0.0f && rgb[2] == 1.0f);
    CHECK("red in the low bits, blue in the high", (rp::pack_r11g11b10(1.0f, 0, 0) & ~0x7ffu) == 0 && (rp::pack_r11g11b10(0, 0, 1.0f) & 0x3fffffu) == 0);
    CHECK("1.0 is the half 0x3c00 shortened", rp::pack_r11g11b10(1.0f, 0, 0) == (0x3c00u >> 4) && rp::pack_r11g11b10(0, 0, 1.0f) == ((0x3c00u >> 5) << 22));

    // the vertex draws' capture. A vertex module as Eden lays one out: capabilities, the memory model, one vertex entry point,
    // the position's decoration, then its Output variable
    const uint32_t kMagic = 0x07230203u;
    const auto op = [](uint32_t code, uint32_t words) { return (words << 16) | code; };
    const std::vector<uint32_t> module = {kMagic, 0x00010600u, 0, 20, 0,
                                          op(17, 2), 1,                 // OpCapability Shader
                                          op(14, 3), 0, 1,              // OpMemoryModel Logical GLSL450
                                          op(15, 5), 0, 4, 0x6e69616du, 9,   // OpEntryPoint Vertex %4 "main" %9
                                          op(71, 4), 9, 11, 0,          // OpDecorate %9 BuiltIn Position
                                          op(71, 4), 12, 30, 0,         // OpDecorate %12 Location 0
                                          op(59, 4), 8, 9, 3,           // %9 = OpVariable %8 Output
                                          op(59, 4), 8, 12, 3};
    std::vector<uint32_t> captured = module;
    CHECK("a vertex module captures", rp::capture_position(captured) && captured.size() == module.size() + 2 + 3 + 12);
    CHECK("the capability after the capabilities", captured[7] == op(17, 2) && captured[8] == 53);
    CHECK("the entry point's execution mode after it", captured[17] == op(16, 3) && captured[18] == 4 && captured[19] == 11);
    CHECK("the position's buffer, stride and offset after its decoration",
          captured[24] == op(71, 4) && captured[25] == 9 && captured[26] == 36 && captured[27] == 0 && captured[28] == op(71, 4) &&
              captured[30] == 37 && captured[31] == rp::kCaptureBytes && captured[32] == op(71, 4) && captured[34] == 35 && captured[35] == 0);
    CHECK("the rest as it was", captured[36] == op(71, 4) && captured[37] == 12 && captured.back() == 3);
    std::vector<uint32_t> twice = captured;
    CHECK("not twice", !rp::capture_position(twice) && twice == captured);
    std::vector<uint32_t> fragment = module;
    fragment[11] = 4;   // (the Fragment execution model)
    const std::vector<uint32_t> fragment_was = fragment;
    CHECK("not a fragment module", !rp::capture_position(fragment) && fragment == fragment_was);
    std::vector<uint32_t> input = module;
    input[input.size() - 5] = 1;   // (the position's variable an Input)
    const std::vector<uint32_t> input_was = input;
    CHECK("not an input position", !rp::capture_position(input) && input == input_was);
    std::vector<uint32_t> none(module.begin(), module.begin() + 15);
    CHECK("not without a position", !rp::capture_position(none));
    std::vector<uint32_t> cut = module;
    cut.pop_back();
    CHECK("not a module cut short", !rp::capture_position(cut) && cut.size() == module.size() - 1);
    std::vector<uint32_t> empty;
    CHECK("not nothing", !rp::capture_position(empty));

    // a draw's part of the capture: lists, strips and fans, every instance; nothing for points and lines
    CHECK("triangle topologies", !rp::captured_topology(0) && !rp::captured_topology(1) && !rp::captured_topology(2) && rp::captured_topology(3) &&
                                     rp::captured_topology(4) && rp::captured_topology(5) && !rp::captured_topology(6));
    CHECK("a list's triangles", rp::captured_triangles(3, 9, 1) == 3 && rp::captured_triangles(3, 11, 1) == 3 && rp::captured_triangles(3, 2, 1) == 0);
    CHECK("a strip's and a fan's", rp::captured_triangles(4, 9, 1) == 7 && rp::captured_triangles(5, 9, 1) == 7 && rp::captured_triangles(4, 2, 1) == 0);
    CHECK("every instance", rp::captured_triangles(3, 9, 4) == 12 && rp::captured_triangles(3, 9, 0) == 0);
    CHECK("no lines, and no overflow", rp::captured_triangles(1, 9, 1) == 0 && rp::captured_triangles(3, 0xffffffffu, 0xffffffffu) == 0xffffffffu);
    CHECK("the unprojection's workgroups", rp::capture_groups(0) == 1 && rp::capture_groups(257) == 2 && rp::capture_groups(1 << 22) == 4096);
    CHECK("the vertex draws by default", rp::vertex_capture_from(nullptr) && rp::vertex_capture_from("") && rp::vertex_capture_from("1") &&
                                             !rp::vertex_capture_from("0"));

    // the reach, and the eye from an inverted view-projection (row major): the clip point (0, 0, 1, 0)
    CHECK("the reach", rp::reach_from(nullptr) == 1000.0f && rp::reach_from("50") == 50.0f && rp::reach_from("1") == 10.0f &&
                           rp::reach_from("1e9") == 100000.0f);
    float inv[16] = {1, 0, 6, 0, 0, 1, -4, 0, 0, 0, 10, 0, 0, 0, 2, 1}, eye[3];
    CHECK("the eye", rp::eye_of(inv, eye) && eye[0] == 3.0f && eye[1] == -2.0f && eye[2] == 5.0f);
    inv[14] = 0.0f;
    CHECK("no eye for an orthographic camera", !rp::eye_of(inv, eye));

    // a triangle's place from its clip x, y and w (exact_unprojection): a camera far from the world's middle, looking down a
    // slanted way, its projection shifted a little as a temporal upscaler's is; the view-projection in floats, as a block holds
    // it, and the points projected in floats, as a vertex stage does
    {
        const double eye_at[3] = {1200.0, 80.0, -900.0}, fwd[3] = {0.6, -0.2, 0.7745966692414834};
        const double rl = std::sqrt(fwd[2] * fwd[2] + fwd[0] * fwd[0]);
        const double right[3] = {-fwd[2] / rl, 0.0, fwd[0] / rl};   // (forward x up, up being y)
        const double up[3] = {right[1] * fwd[2] - right[2] * fwd[1], right[2] * fwd[0] - right[0] * fwd[2], right[0] * fwd[1] - right[1] * fwd[0]};
        const double view[4][4] = {{right[0], right[1], right[2], -(right[0] * eye_at[0] + right[1] * eye_at[1] + right[2] * eye_at[2])},
                                   {up[0], up[1], up[2], -(up[0] * eye_at[0] + up[1] * eye_at[1] + up[2] * eye_at[2])},
                                   {-fwd[0], -fwd[1], -fwd[2], fwd[0] * eye_at[0] + fwd[1] * eye_at[1] + fwd[2] * eye_at[2]},
                                   {0, 0, 0, 1}};
        const double tan_half = std::tan(0.45), near = 0.1, far = 20000.0;
        const double proj[4][4] = {{1.0 / (tan_half * 16.0 / 9.0), 0, 0.0007, 0}, {0, 1.0 / tan_half, -0.0004, 0},
                                   {0, 0, far / (near - far), near * far / (near - far)}, {0, 0, -1, 0}};
        float vp[16], exact[16];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) {
                double v = 0.0;
                for (int k = 0; k < 4; k++) v += proj[r][k] * view[k][c];
                vp[r * 4 + c] = (float)v;
            }
        CHECK("a perspective camera has one", rp::exact_unprojection(vp, exact));
        CHECK("its last row", exact[3] == 0.0f && exact[7] == 0.0f && exact[11] == 0.0f && exact[15] == 1.0f);
        float worst = 0.0f;
        for (const double d : {5.0, 60.0, 400.0, 950.0}) {
            float p[3];
            for (int a = 0; a < 3; a++) p[a] = (float)(eye_at[a] + fwd[a] * d + right[a] * 0.3 * d - up[a] * 0.1 * d);
            const float x = vp[0] * p[0] + vp[1] * p[1] + vp[2] * p[2] + vp[3], y = vp[4] * p[0] + vp[5] * p[1] + vp[6] * p[2] + vp[7];
            const float w = vp[12] * p[0] + vp[13] * p[1] + vp[14] * p[2] + vp[15];
            for (int a = 0; a < 3; a++) {   // (column major: the shader's mat4 times (x, y, w, 1))
                const float back = exact[a] * x + exact[4 + a] * y + exact[8 + a] * w + exact[12 + a];
                worst = std::fabs(back - p[a]) > worst ? std::fabs(back - p[a]) : worst;
            }
        }
        CHECK("a point 950 units away comes back within a hundredth of a unit", worst < 0.01f);
        float flat[16] = {0.01f, 0, 0, 0, 0, 0.02f, 0, 0, 0, 0, 0.001f, 0.5f, 0, 0, 0, 1};
        CHECK("an orthographic camera has none", !rp::exact_unprojection(flat, exact));
        CHECK("exact unless told not to", rp::exact_from(nullptr) && rp::exact_from("") && rp::exact_from("1") && !rp::exact_from("0"));
        CHECK("in turns for a check", rp::exact_check(nullptr) == 0 && rp::exact_check("600") == 600 && rp::exact_now(true, 0, 5) &&
                                       !rp::exact_now(false, 0, 5) && !rp::exact_now(true, 600, 599) && rp::exact_now(true, 600, 600) &&
                                       rp::exact_now(true, 600, 1199) && !rp::exact_now(true, 600, 1200) && !rp::exact_now(false, 600, 600));
    }
    // the kept world, measured: its switch, a piece's name, a box's corners through the shader's atomics, the log's bands
    CHECK("not measured unless asked", rp::keep_from(nullptr) == 0 && rp::keep_from("") == 0 && rp::keep_from("0") == 0 &&
                                        rp::keep_from("measure") == 1 && rp::keep_from("1") == 1);
    CHECK("the pool's triangles", rp::keep_triangles(nullptr) == (1u << 21) && rp::keep_triangles("100") == (1u << 16) &&
                                  rp::keep_triangles("99999999") == (1u << 23) && rp::keep_triangles("4000000") == 4000000u);
    const uint64_t thing = rp::piece_identity(0x1000, 0x2000, 30, 600, 0, 1, 0xabcdefull);
    CHECK("a piece is what it draws", thing == rp::piece_identity(0x1000, 0x2000, 30, 600, 0, 1, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1001, 0x2000, 30, 600, 0, 1, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1000, 0x2001, 30, 600, 0, 1, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1000, 0x2000, 31, 600, 0, 1, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1000, 0x2000, 30, 601, 0, 1, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1000, 0x2000, 30, 600, 1, 1, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1000, 0x2000, 30, 600, 0, 2, 0xabcdefull) &&
                                      thing != rp::piece_identity(0x1000, 0x2000, 30, 600, 0, 1, 0xabcdeeull));
    CHECK("and which draw of it", rp::piece_key(thing, 0) != rp::piece_key(thing, 1) && rp::piece_key(thing, 0) == rp::piece_key(thing, 0) &&
                                  rp::piece_key(rp::keep_mix(thing, 0x5000), 0) != rp::piece_key(rp::keep_mix(thing, 0x5100), 0));
    {
        const float order[] = {-1.0e6f, -3.5f, -0.0f, 0.0f, 1.0e-20f, 2.0f, 1.0e6f};
        bool sorted = true, back = true;
        for (size_t i = 0; i < sizeof order / sizeof *order; i++) {
            if (i && order[i] != order[i - 1]) sorted = sorted && rp::ordered_bits(order[i - 1]) < rp::ordered_bits(order[i]);
            back = back && rp::from_ordered_bits(rp::ordered_bits(order[i])) == order[i];
        }
        CHECK("a float's ordered word sorts as it does, and comes back", sorted && back);
    }
    CHECK("the bands", rp::keep_band(0.0f) == 0 && rp::keep_band(0.001f) == 0 && rp::keep_band(0.005f) == 1 && rp::keep_band(0.05f) == 2 &&
                       rp::keep_band(1.0f) == 3 && rp::keep_band(40.0f) == 4);
    {
        const float vp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, -0.2f, 0, 0, -1, 0};   // (looking down -z from the origin)
        const float ahead[3] = {0.5f, -0.5f, -2.0f}, behind[3] = {0, 0, 2.0f}, aside[3] = {5.0f, 0, -2.0f};
        CHECK("what is in view", rp::in_view(vp, ahead) && !rp::in_view(vp, behind) && !rp::in_view(vp, aside));
    }
    // what a structure is built over: the capture's triangles, the mesh draws' last count and half again, the capacity at most
    CHECK("the capacity until a count was read", rp::build_triangles(1000000, 5000, 0xFFFFFFFFu) == 1000000);
    CHECK("the capture, the mesh draws' and room", rp::build_triangles(1000000, 300000, 20000) == 300000 + 30000 + 8192);
    CHECK("never past the capacity", rp::build_triangles(100000, 90000, 20000) == 100000 && rp::build_triangles(1000, 0, 0) == 1000);

    std::puts("rt: ok");
    return 0;
}
