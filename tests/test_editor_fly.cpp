// The camera flight's pure parts (gpu/vk/vk_editor_fly.h): the framing distance from bounds and field of view, the end pose never inside the box and on the camera's own side, the
// easing reaching its target, the far-from-Link test, F ignored in text fields.
#include "../gpu/vk/vk_editor_fly.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_fly;
namespace eg = mkwvk::editor_geom;

static eg::Obb box(V c, V h) {
    eg::Obb b;
    b.center = c, b.half = h, b.axis[0] = {1, 0, 0}, b.axis[1] = {0, 1, 0}, b.axis[2] = {0, 0, 1};
    return b;
}
static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) <= e * (1.0f + std::fabs(b)); }

int main() {
    // the framing distance: a sphere of radius 1 filling half the height at a 90 degree field (tan 45 = 1) is 2 m away; a narrower field is further
    CHECK("distance 90", near(frame_distance(1.0f, 90.0f, 0.5f), 2.0f));
    CHECK("narrower is further", frame_distance(1.0f, 45.0f, 0.5f) > frame_distance(1.0f, 90.0f, 0.5f));
    CHECK("bigger is further", frame_distance(5.0f, 60.0f, 0.5f) > frame_distance(1.0f, 60.0f, 0.5f));
    // a small thing, close: the minimum distance holds; looking at its centre from the camera's side
    const eg::Obb pane = box({10, 2, 5}, {0.5f, 0.5f, 0.05f});
    const Pose p = end_pose(pane, {10, 2, 20}, 45.0f, 0.5f, 1.5f);
    CHECK("looks at the centre", near(p.target.x, 10) && near(p.target.y, 2) && near(p.target.z, 5));
    CHECK("the camera's side: straight back toward the eye", near(p.eye.x, 10) && near(p.eye.y, 2) && p.eye.z > 5.0f);
    CHECK("close: at least the minimum", eg::length(eg::sub(p.eye, p.target)) >= 1.5f - 1e-3f);
    // a house: further back than a pane
    const eg::Obb house = box({0, 5, 0}, {6, 5, 8});
    const Pose h = end_pose(house, {30, 5, 0}, 45.0f, 0.5f, 1.5f);
    CHECK("a house is further back", eg::length(eg::sub(h.eye, h.target)) > eg::length(eg::sub(p.eye, p.target)) * 3.0f);
    // never inside the box: even from inside it, or from right at its edge, or with the eye at its centre
    const V eyes[] = {{0, 5, 0}, {5.9f, 5, 0}, {0, 5, 7.9f}, {1, 6, 1}};
    for (const V& e : eyes) {
        const Pose q = end_pose(house, e, 45.0f, 0.5f, 1.5f);
        CHECK("outside the box", !eg::point_in_obb(q.eye, house) && eg::distance_to_obb(q.eye, house) >= kClearance - 1e-3f);
    }
    // a long thin thing whose framing sphere is smaller than the box's depth still ends outside it
    const eg::Obb wall = box({0, 2, 0}, {0.1f, 2, 30});
    const Pose w = end_pose(wall, {0.05f, 2, 1}, 45.0f, 0.9f, 0.5f);
    CHECK("outside a long box", !eg::point_in_obb(w.eye, wall) && eg::distance_to_obb(w.eye, wall) >= kClearance - 1e-3f);
    // the easing starts at 0, ends at 1, never passes 1, rises monotonically
    CHECK("ease ends", ease(0) == 0 && ease(1) == 1 && ease(2) == 1 && ease(-1) == 0);
    float last = 0;
    for (int i = 0; i <= 20; i++) { const float e = ease(i / 20.0f); CHECK("monotone", e >= last); last = e; }
    // a flight reaches exactly its end within about a third of a second and is a pose between at the half
    Flight f;
    const Pose a{{0, 0, 0}, {0, 0, -1}}, b{{10, 0, 0}, {10, 0, -1}};
    start(&f, a, b);
    Pose out;
    CHECK("half way", step(&f, kFlightSeconds * 0.5f, &out) && out.eye.x > 3 && out.eye.x < 7 && f.active);
    float elapsed = kFlightSeconds * 0.5f;
    while (step(&f, 1.0f / 60.0f, &out)) elapsed += 1.0f / 60.0f;
    CHECK("arrives exactly", near(out.eye.x, 10) && near(out.target.x, 10) && !f.active && elapsed < kFlightSeconds + 0.1f);
    CHECK("no flight, no step", !step(&f, 1.0f, &out));
    // the far-from-Link line
    float d = 0;
    CHECK("near", !far_from_link({10, 0, 0}, {0, 0, 0}, &d) && near(d, 10));
    CHECK("far", far_from_link({180, 0, 0}, {0, 0, 0}, &d) && near(d, 180));
    // F is ignored in a text field
    CHECK("F in a field", frame_key_allowed(false) && !frame_key_allowed(true));
    std::puts("ok");
    return 0;
}
