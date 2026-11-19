// The see-through surfaces' pick (gpu/vk/vk_editor_seethrough.h): a water plane over a floor takes the first click and the floor the second; with the water class filtered the first click
// takes the floor; a decal on a wall; a see-through hit behind the solid point is ignored; the classes are the host's.
#include "../gpu/vk/vk_editor_seethrough.h"
#include "../gpu/vk/vk_editor_geom.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_seethrough;

int main() {
    // which classes: water 3, decal 4, translucent 5 only
    CHECK("classes", is_seethrough_class(ef::kWater) && is_seethrough_class(ef::kDecal) && is_seethrough_class(ef::kTranslucent) && !is_seethrough_class(ef::kSolid) && !is_seethrough_class(ef::kCutout) &&
                         !is_seethrough_class(ef::kShadowOnly) && !is_seethrough_class(ef::kSpecial));
    // the filters: water switched off is no candidate; the others as before
    ef::Filters f;
    CHECK("water a candidate by default", candidate(f, ef::kScenery, ef::kWater, false));
    f.material[ef::kWater] = false;
    CHECK("water filtered: not a candidate", !candidate(f, ef::kScenery, ef::kWater, false) && candidate(f, ef::kScenery, ef::kTranslucent, false));
    f = ef::Filters();
    f.kind[ef::kScenery] = false;
    CHECK("its object's kind filtered: not a candidate", !candidate(f, ef::kScenery, ef::kWater, false));

    // a water plane (2 m from the eye) over a floor (5 m): the first click takes the water, the second the floor, the third the water again
    const std::vector<float> ts = {2.0f};
    const float floor_t = 5.0f;
    std::vector<int> hits = in_front(ts, floor_t);
    CHECK("the water is in front", hits.size() == 1 && hits[0] == 0);
    Cycle c;
    int step = advance(&c, 400, 300, (int)hits.size());
    CHECK("first click: the water", step == 0 && step < (int)hits.size());
    step = advance(&c, 401, 299, (int)hits.size());
    CHECK("second click at the same place: the floor", step == 1 && step >= (int)hits.size());
    step = advance(&c, 400, 300, (int)hits.size());
    CHECK("third: round again to the water", step == 0);
    step = advance(&c, 900, 300, (int)hits.size());
    CHECK("another place: the first again", step == 0);
    // with the water class filtered there are no candidates: the first click takes the floor
    const std::vector<float> none;
    CHECK("no candidates: the floor at once", in_front(none, floor_t).empty() && advance(&c, 10, 10, 0) == 0 && 0 >= (int)in_front(none, floor_t).size());
    // two panes and the floor: nearest first, then the farther pane, then the floor
    const std::vector<float> two = {3.5f, 2.0f};
    hits = in_front(two, floor_t);
    CHECK("two hits sorted", hits.size() == 2 && hits[0] == 1 && hits[1] == 0);
    Cycle d;
    CHECK("steps 0 1 2 then round", advance(&d, 5, 5, 2) == 0 && advance(&d, 5, 5, 2) == 1 && advance(&d, 5, 5, 2) == 2 && advance(&d, 5, 5, 2) == 0);
    // a decal on a wall: in front by a hair is the decal; at the wall's own depth it is the wall's
    const std::vector<float> decal = {4.98f, 5.005f};
    hits = in_front(decal, 5.0f);
    CHECK("a decal in front of the wall", hits.size() == 1 && hits[0] == 0);
    // a see-through hit behind the solid point is ignored
    const std::vector<float> behind = {6.0f, 9.0f};
    CHECK("behind the solid point: ignored", in_front(behind, 5.0f).empty());
    // the sky: no solid point, every hit counts
    CHECK("the sky: all hits", in_front(behind, -1.0f).size() == 2);
    // the hover shows what the last click there took
    Cycle h;
    advance(&h, 50, 50, 1);
    advance(&h, 50, 50, 1);
    CHECK("the hover shows the click's step at the same place", shown_step(h, 50, 50, 1) == 1 && shown_step(h, 200, 50, 1) == 0 && shown_step(Cycle{}, 50, 50, 1) == 0);
    CHECK("a step beyond the hits is not shown", shown_step(h, 50, 50, 0) == 0);
    // a FLAT scaled plane over a floor (the market canal's water: a 10 x 10 model-space plane with no height, scaled 11.46 x 0.2 x 1.45 at y 102.7): the old rule dropped it (a half height of
    // zero); the usable box, inflated by a margin, is entered by the cursor's ray from above, the plane in front of the canal's bed
    {
        namespace eg = mkwvk::editor_geom;
        eg::Pose pose;
        pose.position[0] = 95.3f, pose.position[1] = 102.7f, pose.position[2] = -47.0f, pose.scale[0] = 11.46f, pose.scale[1] = 0.2f, pose.scale[2] = 1.45f;
        eg::ModelBox shape;
        shape.half = {5.0f, 0.0f, 5.0f};   // (the file's extent: flat)
        const eg::RotationConv conv;
        eg::Obb box = eg::model_box_to_world(pose, conv, shape);
        CHECK("the plane's box is flat", box.half.y == 0.0f && box.half.x > 50.0f && box.half.z > 5.0f);
        CHECK("the old test refused it", !(box.half.x > 1e-4f && box.half.y > 1e-4f && box.half.z > 1e-4f));
        CHECK("the flat box is usable", usable_half(box.half.x, box.half.y, box.half.z) && !usable_half(-1, 0, 0));
        box.half = {box.half.x + kBoxMargin, box.half.y + kBoxMargin, box.half.z + kBoxMargin};
        float t0 = 0, t1 = 0;
        const eg::V eye = {95.3f, 110.0f, -47.0f}, down = {0, -1, 0};   // (a camera above the canal looking straight down)
        CHECK("the ray enters the inflated flat box above the floor", eg::ray_obb(eye, down, box, &t0, &t1) && t0 > 7.0f && t0 < 7.4f);
        const std::vector<float> ts = {t0};
        CHECK("the plane is in front of the canal's bed 4 m below", in_front(ts, 11.3f).size() == 1);
    }
    std::printf("PASS: the see-through surfaces' pick\n");
    return 0;
}
