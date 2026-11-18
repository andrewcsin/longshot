// The two rules about what a ray is offered (gpu/vk/rt_cut_rules.h): the hull of a cut-out object and the cascades' mesh cards. tests/test_rt_cut_rules.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_cut_rules.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace cr = mkwvk::rt::cut_rules;

int main() {
    // #6099 of probe-tree3.txt: 36 triangles, program ffb53ed102dd9908 (a constant white fragment stage: plain), a camera draw (opaque class). Whether its object block is a lit cut-out draw's is what the run's
    // candidate line says: both answers here
    {
        cr::HullFacts f;
        f.plain = f.opaque = f.has_object = true;
        f.object_has_cutout = true;
        f.frames_seen = 100;
        CHECK("#6099 where its object block belongs to a lit cut-out draw is a hull", cr::hull_verdict(f) == cr::Hull::kHull);
        f.object_has_cutout = false;
        CHECK("#6099 where it does not is not", cr::hull_verdict(f) == cr::Hull::kObjectHasNoCutout);
        f.has_object = false;
        CHECK("with no object block read it is not", cr::hull_verdict(f) == cr::Hull::kNoObject);
    }
    // a wall: drawn by the pre-pass and by a textured lit draw, which gave its geometry a material slot: never a hull, whatever its object block is
    {
        cr::HullFacts wall;
        wall.plain = wall.opaque = wall.has_object = wall.object_has_cutout = wall.has_lit_slot = true;
        CHECK("a wall with a lit slot is never a hull", cr::hull_verdict(wall) == cr::Hull::kHasLitSlot);
        // the bug of full5/full6 (zero hulls in two sessions): the geometry's material ENTRY exists for every draw into the scene's colour, the pre-pass's too, so "no entry" never held; the slot is what tells
        cr::HullFacts pre_only = wall;
        pre_only.has_lit_slot = false;
        pre_only.frames_seen = 100;
        CHECK("a pre-pass-only geometry (an entry with slot 0) sharing a cut-out's object block is the hull", cr::hull_verdict(pre_only) == cr::Hull::kHull);
    }
    {   // the 1,626 of full7: a model's first frames look like a hull (its lit draw and its slot come after its pre-pass), and a flat-coloured model's slot stays 0 for good
        cr::HullFacts f;
        f.plain = f.opaque = f.has_object = f.object_has_cutout = true;
        f.frames_seen = 5;
        CHECK("a geometry the pre-pass drew for five frames is too young to be called a hull", cr::hull_verdict(f) == cr::Hull::kTooYoung);
        f.frames_seen = 100;
        CHECK("after 30 frames with no lit draw it is", cr::hull_verdict(f) == cr::Hull::kHull);
        f.lit_drawn = true;
        CHECK("a flat-coloured model (a lit draw, slot 0) is never a hull", cr::hull_verdict(f) == cr::Hull::kLitDrawn);
    }
    {
        cr::HullFacts f;
        f.opaque = f.has_object = f.object_has_cutout = true;
        CHECK("a draw whose fragment stage has a texture or a discard is not plain", cr::hull_verdict(f) == cr::Hull::kNotPlain);
        f.plain = true, f.opaque = false;
        CHECK("a cut-out, skinned or terrain note is not opaque", cr::hull_verdict(f) == cr::Hull::kNotOpaque);
    }
    // the cascade's mesh draw
    CHECK("not a cascade's", cr::cascade_verdict(false, false, true, true) == cr::Cascade::kNotCascade);
    CHECK("cards with a baked cut stay as they are", cr::cascade_verdict(true, true, true, true) == cr::Cascade::kCardsCut);
    CHECK("a program that does not cut out is solid geometry (trunks)", cr::cascade_verdict(true, false, false, true) == cr::Cascade::kProgramDoesNotCut);
    CHECK("a program that cuts out with the cut not baked is a blocker where the rule is on", cr::cascade_verdict(true, false, true, true) == cr::Cascade::kBlocker);
    CHECK("and stays a caster where it is off", cr::cascade_verdict(true, false, true, false) == cr::Cascade::kOff);
    std::printf("ok\n");
    return 0;
}
