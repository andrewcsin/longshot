// The path mode inside a building (gpu/vk/rt_temple_policy.h): the words, the estimate of being inside with its hysteresis, the mask the rays get, the pane rays' mask, the preload marking. tests/test_rt_temple.py builds and runs this.
#include "../gpu/vk/rt_temple_policy.h"

#include <array>
#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

int main() {
    using namespace mkwvk::rt_temple;
    Live l;
    CHECK("both rules are off by default", !l.shell && !l.roofkeep);
    CHECK("off, the rays' masks are today's", light_ray_mask(l) == 0x9f && ray_mask(0x9f, l.shell, true) == 0x9f && !mark_due(l, true, 500, 0));
    CHECK("words", apply_text("shell=1 other=3 roofkeep=1", l) && l.shell && l.roofkeep);
    CHECK("no change is no change", !apply_text("shell=1;roofkeep=1, nothing=1", l));
    CHECK("back off", apply_text("shell=0\nroofkeep=0", l) && !l.shell && !l.roofkeep);
    l.shell = l.roofkeep = true;

    CHECK("inside: the shadow-only bits go", ray_mask(0x9f, true, true) == 0x17 && ray_mask(0x9f, true, false) == 0x9f && ray_mask(0x9f, false, true) == 0x9f);
    CHECK("only the casters' and cascades' bits", ray_mask(0xff, true, true) == 0x77);
    CHECK("the pane rays' mask", light_ray_mask(l) == 0x17);
    l.shell = false;
    CHECK("shell off: as today", light_ray_mask(l) == 0x9f);
    l.shell = true;

    // a hall: 40 x 20 x 40 m, the eye 1.7 m over its floor
    const Box hall{{0, 0, 0}, {40, 20, 40}};
    const float eye[3] = {20, 1.7f, 20};
    CHECK("the eye is inside the hall's box", eye_inside(hall, eye));
    CHECK("a small model is not a building", !eye_inside(Box{{19, 0, 19}, {21, 3, 21}}, eye));
    CHECK("a wall the eye is beside is not", !eye_inside(Box{{0, 0, 0}, {40, 20, 40}}, std::array<float, 3>{0.5f, 1.7f, 20}.data()));
    CHECK("a tall box the eye stands near the top of is not (a roof above is wanted)", !eye_inside(hall, std::array<float, 3>{20, 18.0f, 20}.data()));
    CHECK("a low wide slab is not", !eye_inside(Box{{0, 0, 0}, {40, 2, 40}}, eye));
    CHECK("a box that does not hold the eye is not", !eye_inside(Box{{100, 0, 0}, {140, 20, 40}}, eye));

    // the roof
    CHECK("a roof over the eye", roof_over(Box{{0, 12, 0}, {40, 14, 40}}, eye) && !roof_over(hall, eye) && !roof_over(Box{{0, 12, 0}, {3, 14, 3}}, eye) && !roof_over(Box{{50, 12, 0}, {90, 14, 40}}, eye));

    // hysteresis: 20 frames to go in, 120 to come out, a flicker is nothing
    Room r;
    for (int i = 0; i < 19; i++) r.add(hall, eye), r.frame();
    CHECK("not yet inside at 19 frames", !r.inside);
    r.add(hall, eye), r.frame();
    CHECK("inside at 20", r.inside);
    for (int i = 0; i < 100; i++) r.frame();
    CHECK("a look at the sky of 100 frames keeps it", r.inside);
    for (int i = 0; i < 30; i++) r.frame();
    CHECK("outside after 120 frames of nothing", !r.inside);
    Room f;
    for (int i = 0; i < 20; i++) f.add(hall, eye), f.frame();
    int flips = 0;
    for (int i = 0; i < 400; i++) {
        if (i % 7 != 0) f.add(hall, eye);   // (a frame in seven the model is not seen)
        const bool before = f.inside;
        f.frame();
        flips += before != f.inside;
    }
    CHECK("a frame now and then without the model does not flicker it", flips == 0 && f.inside);
    Room g;
    g.add(Box{{0, 12, 0}, {40, 14, 40}}, eye), g.frame();
    CHECK("the roof is known the frame it is seen, and not after", g.roof_known);
    g.frame();
    CHECK("and forgotten the frame it is not", !g.roof_known);

    // the preload marking
    Live on;
    on.roofkeep = true;
    CHECK("marked at first, then every 120 frames while inside", mark_due(on, true, 500, 0) && !mark_due(on, true, 600, 500) && mark_due(on, true, 620, 500));
    CHECK("not outside, not with the word off", !mark_due(on, false, 500, 0) && !([&] { Live o = on; o.roofkeep = false; return mark_due(o, true, 500, 0); }()));
    std::printf("ok\n");
    return 0;
}
