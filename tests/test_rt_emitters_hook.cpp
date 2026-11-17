// The emitters' draw hook's order (gpu/vk/rt_emitters_policy.h draw_plan and blend_kind, which vk_rt_emitters.cpp's `draw` and `bulb_draw` take their first decisions from): one draw of each kind goes through it, with
// the flames on and off, and what each becomes is asserted. A fault that sends every draw down the flame branch, or past the bulb, glass, pane and window paths, fails here. No game, no Vulkan.
#include "../gpu/vk/rt_emitters_policy.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emitters;

namespace {
struct Kind {
    const char* name;
    bool skinned, blended;
    bool plain_unlit, reads_storage, depth_test, depth_write, additive, flipbook;
};
}  // namespace

int main() {
    // (the draws of the Market and the Deku Tree: a lantern's bulb, a glass, a window pane, a glow-family lit draw, a flame sprite, a haze draw, Link, a textured additive sprite with no storage block)
    const Kind bulb = {"a bulb", false, true, true, false, true, false, false, false};
    const Kind glass = {"a lantern's glass (lit, not blended)", false, false, false, false, true, true, false, false};
    const Kind window = {"a window pane (lit)", false, false, false, false, true, true, false, false};
    const Kind glow = {"a glow-family lit draw", false, false, false, false, true, true, false, false};
    const Kind flame = {"a flame sprite (flip-book, blended, storage)", false, true, false, true, true, false, false, true};
    const Kind haze = {"a haze draw (storage, not the family's)", false, true, false, true, true, false, false, false};
    const Kind link = {"a skinned character", true, false, false, false, true, true, false, false};
    const Kind spark_sprite = {"a textured additive sprite with no storage", false, true, false, false, true, false, true, false};
    for (const int flames : {0, 1, 2}) {
        for (const bool panes : {true, false}) {
            const auto plan = [&](const Kind& k) { return re::draw_plan(k.skinned, k.blended, panes); };
            const auto blend = [&](const Kind& k) { return re::blend_kind(k.plain_unlit, k.reads_storage, k.depth_test, k.depth_write, k.additive, k.flipbook, flames); };
            // a bulb: the blended path, a bulb; the pane path beside it when the panes are on
            CHECK("a bulb takes the blended path", plan(bulb).blend_paths && !plan(bulb).nothing && blend(bulb) == re::BlendKind::kBulb);
            CHECK("a bulb is a bulb whatever the flames", blend(bulb) == re::BlendKind::kBulb);
            // the lit draws: glass, window, glow family: the pane paths, no blended path, and the flames change nothing for them
            for (const Kind* k : {&glass, &window, &glow}) {
                CHECK(k->name, plan(*k).pane_paths == panes && !plan(*k).blend_paths && !plan(*k).nothing);
                CHECK("a lit draw is nothing to the blended branch", blend(*k) == re::BlendKind::kNothing);
            }
            // the flame sprite: a particle flame with the flames on, a particle that is no light with them off; either way it also takes the pane paths and is not a bulb
            CHECK("a flame sprite takes the blended path", plan(flame).blend_paths && !plan(flame).nothing);
            CHECK("a flame sprite is a flame with the flames on, no light with them off", blend(flame) == (flames != 0 ? re::BlendKind::kParticleFlame : re::BlendKind::kParticleNoLight));
            // the haze: a particle that is no light, flames on or off
            CHECK("a haze draw is a particle looked at and no flame", plan(haze).blend_paths && blend(haze) == (flames != 0 ? re::BlendKind::kParticleNoLight : re::BlendKind::kParticleNoLight));
            CHECK("a haze draw is not a flame even with the family flag unset", blend(haze) != re::BlendKind::kParticleFlame);
            // Link: nothing at all
            CHECK("a skinned draw is nothing", plan(link).nothing && !plan(link).blend_paths && !plan(link).pane_paths);
            // the textured additive sprite with no storage block: counted
            CHECK("a textured additive sprite is counted and no light", blend(spark_sprite) == re::BlendKind::kSpriteCounted);
        }
        // the fault this test is for: with the flames on or off, no kind of draw may end in another kind's branch: the lit draws never reach the particle branch, and the bulb never does
        CHECK("flames off leaves the others as they are", re::blend_kind(true, false, true, false, false, false, 0) == re::BlendKind::kBulb && re::draw_plan(false, false, true).pane_paths);
    }
    // a draw that is not blended and not a pane is nothing
    CHECK("panes off and not blended: nothing to look at", !re::draw_plan(false, false, false).blend_paths && !re::draw_plan(false, false, false).pane_paths && !re::draw_plan(false, false, false).nothing);
    std::puts("ok");
    return 0;
}
