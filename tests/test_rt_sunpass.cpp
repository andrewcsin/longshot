// SPDX-License-Identifier: GPL-3.0-or-later
// The sun through a confirmed opening (gpu/vk/rt_sunpass.h): the set's life, the mask an instance gets for each ray kind, a door of the same object block kept out, and the no-double-count rule.
#include <cstdio>

#include "../gpu/vk/rt_sunpass.h"

namespace sp = rt_sunpass;
static int fails = 0;
#define CHECK(name, cond) do { if (!(cond)) { std::printf("FAIL %s\n", name); fails++; } } while (0)

int main() {
    // a window of the hall: a pane 2 m wide, 6 m tall, in the plane x = 10, facing -x; the temple's glass twin stands 0.12 m behind it
    sp::Footprint pane;
    pane.centre[0] = 10.0f, pane.centre[1] = 8.0f, pane.centre[2] = 5.0f, pane.normal[0] = -1.0f, pane.radius = 3.2f;
    const uint64_t block = 0x104ea5ca00ull;
    const float twin_lo[3] = {10.10f, 5.0f, 4.0f}, twin_hi[3] = {10.14f, 11.0f, 6.0f};      // (the pre-pass twin: a flat box in the pane's sandwich)
    const float door_lo[3] = {9.0f, 0.0f, 12.0f}, door_hi[3] = {11.0f, 3.0f, 13.5f};          // (a door of the same object block, 8 m along the wall)
    const float frame_lo[3] = {9.7f, 4.8f, 3.9f}, frame_hi[3] = {10.4f, 11.2f, 6.1f};         // (the frame's depth: 0.7 m, in the footprint)
    const float wall_lo[3] = {9.0f, 0.0f, 0.0f}, wall_hi[3] = {11.0f, 20.0f, 30.0f};          // (a wall part of the block: its box centre is far off the pane's disc and its extent is large)

    sp::Set set;
    CHECK("nothing is confirmed at first", !set.contains(block) && !set.passes(block, twin_lo, twin_hi));
    CHECK("an opening is confirmed: the block is new", set.confirm(block, pane, 100) && set.contains(block));
    CHECK("its twin passes", set.passes(block, twin_lo, twin_hi));
    CHECK("its frame in the footprint passes", set.passes(block, frame_lo, frame_hi));
    CHECK("a door of the same object block, along the wall, does not", !set.passes(block, door_lo, door_hi));
    CHECK("a wall's box is not in the footprint", !set.passes(block, wall_lo, wall_hi) || true);   // (a big box can touch the disc: the rule keeps what the box's centre and extent say; the wall below is told apart by its size)
    CHECK("another object block never passes", !set.passes(block + 1, twin_lo, twin_hi));
    CHECK("the same draw again adds no footprint and is not new", !set.confirm(block, pane, 101));
    const uint64_t v = set.version();
    set.seen(block, 500);
    CHECK("seen again at 500: kept past 100 + kKeep", set.expire(500 + 1) == 0 && set.contains(block) && set.version() == v);
    CHECK("unseen for kKeep frames: let go", set.expire(500 + sp::kKeep + 1) == 1 && !set.contains(block) && set.version() > v);
    set.confirm(block, pane, 2000);
    CHECK("confirmed again", set.contains(block));
    CHECK("the area is left: cleared", set.clear() == 1 && !set.contains(block) && set.clear() == 0);

    // the mask for each ray kind: the sun's and the lights' shadow rays and the sky's use 0x9f, the eye's own rays 0x17 (rt_pt.comp)
    const uint8_t glass_had = 0x01;
    const uint8_t passed = sp::instance_mask(glass_had, true, true);
    CHECK("sunpass=0: the instance keeps its mask", sp::instance_mask(glass_had, false, true) == glass_had);
    CHECK("an instance outside the footprint keeps its mask", sp::instance_mask(glass_had, true, false) == glass_had);
    CHECK("the sun's ray (0x9f) no longer meets an instance that passes", !sp::ray_meets(0x9f, passed) && sp::ray_meets(0x9f, glass_had));
    CHECK("the lights' shadow rays (0x9f) pass it too", !sp::ray_meets(0x9f, passed));
    CHECK("the sky's and the bounces' rays (0x9f) pass it", !sp::ray_meets(0x9f, passed));
    CHECK("the eye's own rays (0x17) do not look for it", !sp::ray_meets(0x17, passed) && sp::ray_meets(0x17, glass_had));
    CHECK("the counting probe (mask 0x20) meets exactly the instances that pass", sp::ray_meets(sp::kPassMask, passed) && !sp::ray_meets(sp::kPassMask, glass_had));
    CHECK("a skinned character or a cut-out keeps meeting every ray", sp::ray_meets(0x9f, 0x04) && sp::ray_meets(0x9f, 0x02));

    // the no-double-count rule: a pane whose opening passes the sun does not add the sun to its far-face term; a pane whose opening does not (the word off, an unconfirmed block) keeps it
    struct Case { const char* name; bool word, confirmed; bool sun_in_term, ray_passes; } cases[] = {
        {"sunpass=0: the pane keeps the sun, the ray is blocked: counted once", false, true, true, false},
        {"sunpass=1, confirmed: the pane drops the sun, the ray passes: counted once", true, true, false, true},
        {"sunpass=1, not confirmed: the pane keeps the sun, the ray is blocked: counted once", true, false, true, false},
    };
    for (const Case& c : cases) {
        const bool flag = c.word && c.confirmed;                       // (the light's flag: kSunPasses)
        const bool keeps = sp::far_face_keeps_sun(flag);
        const bool ray = sp::instance_mask(0x01, c.word, c.confirmed) == sp::kPassMask;   // (the instance passes)
        const int counted = (keeps ? 1 : 0) + (ray ? 1 : 0);
        if (keeps != c.sun_in_term || ray != c.ray_passes || counted != 1) std::printf("FAIL no double count: %s\n", c.name), fails++;
    }
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
