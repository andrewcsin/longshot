// The remembered copies the game has replaced (gpu/vk/rt_kept_gone.h): a copy wholly in view, nearer than it was last drawn, drawn by neither the pre-pass nor a cascade for a few frames, is let go; a model behind the
// camera, off screen, farther than it was last drawn, beyond the cascades' reach, or still drawn by a cascade (hidden behind a house) is kept. tests/test_rt_kept_gone.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_kept_gone.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace kg = mkwvk::rt::kept_gone;

namespace {
// a camera at the origin looking down +z: x_clip = f x, y_clip = f y, w = z (f = 1: a 90 degree view)
const float kVp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0};
kg::Copy copy(float x, float y, float z, float r, uint64_t seen, uint64_t cascade_seen, float seen_distance, bool known = false) {
    kg::Copy c;
    c.cascade_known = known;
    c.center[0] = x, c.center[1] = y, c.center[2] = z, c.radius = r, c.seen = seen, c.cascade_seen = cascade_seen, c.seen_distance = seen_distance;
    return c;
}
}  // namespace

int main() {
    kg::View v;
    v.vp = kVp, v.frame = 1000, v.cascade_reach = 120.0f, v.frames = 20;

    CHECK("a sphere in the middle of the view is inside", kg::sphere_inside(kVp, copy(0, 0, 20, 2, 0, 0, 0).center, 2));
    CHECK("one on the edge is not wholly inside", !kg::sphere_inside(kVp, copy(18, 0, 20, 3, 0, 0, 0).center, 3));
    CHECK("one behind the camera is not", !kg::sphere_inside(kVp, copy(0, 0, -20, 2, 0, 0, 0).center, 2));
    CHECK("a tall building half out of the picture is not", !kg::sphere_inside(kVp, copy(0, 10, 20, 15, 0, 0, 0).center, 15));

    // the tree's far picture: drawn 600 frames ago at 45 m, the camera now 20 m away, nothing draws it
    CHECK("the replaced far level of detail goes", kg::superseded(v, copy(0, 0, 20, 5, 400, 400, 45)));
    CHECK("a cascade drew it 5 frames ago: a caster hidden behind a house stays", !kg::superseded(v, copy(0, 0, 20, 5, 400, 995, 45)));
    CHECK("the pre-pass drew it 5 frames ago: it is there", !kg::superseded(v, copy(0, 0, 20, 5, 995, 400, 45)));
    CHECK("not yet 20 frames", !kg::superseded(v, copy(0, 0, 20, 5, 985, 985, 45)));
    CHECK("21 frames: gone", kg::superseded(v, copy(0, 0, 20, 5, 979, 979, 45)));
    CHECK("behind the camera: not judged", !kg::superseded(v, copy(0, 0, -20, 5, 400, 400, 45)));
    CHECK("a tall building off screen: not judged", !kg::superseded(v, copy(60, 0, 40, 30, 400, 400, 80)));
    CHECK("farther than it was last drawn: the game may not draw it at that distance", !kg::superseded(v, copy(0, 0, 60, 5, 400, 400, 45)));
    CHECK("beyond the cascades' reach: they would not draw it", !kg::superseded(v, copy(0, 0, 110, 5, 400, 400, 200)));
    kg::View blind = v;
    blind.cascade_reach = 0.0f;
    CHECK("the cascades' reach not known: nothing is judged", !kg::superseded(blind, copy(0, 0, 20, 5, 400, 400, 45)));
    kg::View never = v;
    never.vp = nullptr;
    CHECK("no camera: nothing is judged", !kg::superseded(never, copy(0, 0, 20, 5, 400, 400, 45)));

    // the player looks down at the shadow: the crown (above the picture) is out of view, the cascades prove it is gone
    CHECK("out of view but the cascades drew this geometry and not this copy: gone", kg::superseded(v, copy(0, 30, 20, 8, 400, 400, 45, true)));
    CHECK("the same geometry unknown to the cascades: not judged out of view", !kg::superseded(v, copy(0, 30, 20, 8, 400, 400, 45, false)));
    CHECK("proof: a cascade drew it 5 frames ago: stays", !kg::superseded(v, copy(0, 30, 20, 8, 400, 995, 45, true)));
    CHECK("proof: the camera drew it 5 frames ago: stays", !kg::superseded(v, copy(0, 30, 20, 8, 995, 400, 45, true)));
    CHECK("proof: behind the camera inside the reach, no cascade has drawn it for long: gone (the cascades draw casters behind the camera)", kg::superseded(v, copy(0, 0, -30, 8, 400, 400, 45, true)));
    CHECK("proof: beyond the reach: not proven", !kg::superseded(v, copy(0, 0, 110, 5, 400, 400, 200, true)));
    CHECK("proof: the reach not known: not proven", !kg::superseded(blind, copy(0, 30, 20, 8, 400, 400, 45, true)));
    std::vector<float> few(10, 50.0f), many;
    for (int i = 0; i < 100; i++) many.push_back(static_cast<float>(i));
    CHECK("too few cascade draws to know the reach", kg::percentile(few, 0.9f) == 0.0f);
    CHECK("the 90th share", kg::percentile(many, 0.9f) == 90.0f);
    std::puts("ok");
    return 0;
}
