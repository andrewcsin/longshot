// The helper drawing of the ray tracing values (gpu/vk/vk_editor_rt_geom.h) on hand-computed cases: the emitting face of a box, a beam's
// direction in every mode, the lines of a bundle and the angle they open by, and a light source's outline.
#include "../gpu/vk/vk_editor_rt_geom.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_geom;
namespace me = mkwvk::map_editor;

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }
static bool near(V a, V b, float eps = 1e-4f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

static Obb axis_box(V centre, V half) {
    Obb b;
    b.center = centre, b.half = half;
    b.axis[0] = {1, 0, 0}, b.axis[1] = {0, 1, 0}, b.axis[2] = {0, 0, 1};
    return b;
}

static int test_face() {
    // a pane 2 wide (x), 1 high (y) and 0.1 thick (z): half sizes (1, 0.5, 0.05): the face is the x-y plane, its normal +z
    const EmitFace f = emit_face(axis_box({1, 2, 3}, {1, 0.5f, 0.05f}));
    CHECK("pane normal", near(f.normal, {0, 0, 1}) && near(f.u, {1, 0, 0}) && near(f.v, {0, 1, 0}) && near(f.hu, 1) && near(f.hv, 0.5f) && near(f.centre, {1, 2, 3}));
    CHECK("pane is no guess", !f.near_square && !f.cube_like);
    // a sign 0.1 thick along x: half sizes (0.05, 1, 2): the face is y-z, the normal +x
    const EmitFace g = emit_face(axis_box({0, 0, 0}, {0.05f, 1, 2}));
    CHECK("sign normal", near(g.normal, {1, 0, 0}) && near(g.u, {0, 1, 0}) && near(g.v, {0, 0, 1}) && near(g.hu, 1) && near(g.hv, 2));
    // the flipped face looks the other way
    CHECK("flipped", near(flipped(f).normal, {0, 0, -1}) && near(flipped(f).u, f.u));
    // a round bulb in a box: three alike sides: the choice is a guess, and the face says so
    const EmitFace bulb = emit_face(axis_box({0, 0, 0}, {0.1f, 0.1f, 0.1f}));
    CHECK("bulb is a guess", bulb.cube_like && bulb.near_square);
    // a thin box that is nearly square on its largest face
    const EmitFace sq = emit_face(axis_box({0, 0, 0}, {1, 0.95f, 0.05f}));
    CHECK("near square", sq.near_square && !sq.cube_like);
    return 0;
}

static int test_direction() {
    const EmitFace f = emit_face(axis_box({0, 0, 0}, {1, 0.5f, 0.05f}));   // n = +z, u = +x, v = +y
    const float zero[2] = {0, 0};
    CHECK("normal", near(beam_direction(f, me::EmitMode::kNormal, zero, nullptr).dir, {0, 0, 1}));
    // tilted 90 toward u is the u axis; 90 toward v the v axis
    const float a[2] = {90, 0}, b[2] = {0, 90}, c[2] = {30, 0}, d[2] = {0, -45};
    CHECK("tilt 90 u", near(beam_direction(f, me::EmitMode::kTilted, a, nullptr).dir, {1, 0, 0}));
    CHECK("tilt 90 v", near(beam_direction(f, me::EmitMode::kTilted, b, nullptr).dir, {0, 1, 0}));
    // 30 degrees toward u: (sin 30, 0, cos 30)
    CHECK("tilt 30", near(beam_direction(f, me::EmitMode::kTilted, c, nullptr).dir, {0.5f, 0, 0.8660254f}));
    // -45 toward v: (0, -sin 45, cos 45)
    CHECK("tilt -45", near(beam_direction(f, me::EmitMode::kTilted, d, nullptr).dir, {0, -0.70710678f, 0.70710678f}));
    // a tilt of both is a unit vector
    const float e[2] = {40, 25};
    CHECK("unit", near(length(beam_direction(f, me::EmitMode::kTilted, e, nullptr).dir), 1.0f));
    // the sun: its direction when the scene has one, else the normal and a flag
    const V sun = {0, -2, 0};
    const BeamDirection s = beam_direction(f, me::EmitMode::kSun, zero, &sun);
    CHECK("sun", near(s.dir, {0, -1, 0}) && !s.sun_missing);
    const BeamDirection m = beam_direction(f, me::EmitMode::kSun, zero, nullptr);
    CHECK("no sun", near(m.dir, {0, 0, 1}) && m.sun_missing);
    // the back side: the flipped face's tilt is measured from the reversed normal
    CHECK("back tilt", near(beam_direction(flipped(f), me::EmitMode::kTilted, c, nullptr).dir, {0.5f, 0, -0.8660254f}));
    return 0;
}

static int test_bundle() {
    const EmitFace f = emit_face(axis_box({0, 0, 0}, {1, 0.5f, 0.05f}));
    // a straight beam: four corner lines and the centre line, no ring; each 5 m long along z
    const auto straight = beam_lines(f, {0, 0, 1}, 0, 5);
    CHECK("straight count", straight.size() == 5);
    CHECK("corner start", near(straight[0].points[0], {-1, -0.5f, 0}) && near(straight[0].points[1], {-1, -0.5f, 5}));
    CHECK("centre line", near(straight[4].points[0], {0, 0, 0}) && near(straight[4].points[1], {0, 0, 5}));
    // a spread of 30 degrees: eight more lines from the centre, each 30 degrees from the axis and as long
    const auto open = beam_lines(f, {0, 0, 1}, 30, 5);
    CHECK("open count", open.size() == 13);
    for (size_t k = 5; k < open.size(); k++) {
        const V d = sub(open[k].points[1], open[k].points[0]);
        CHECK("ring length", near(length(d), 5.0f));
        CHECK("ring angle", near(dot(normalized(d), {0, 0, 1}), std::cos(30.0f * kDegrees)));
    }
    // 90 degrees: the ring lies across the face's plane (no component along the axis)
    const auto all = beam_lines(f, {0, 0, 1}, 90, 2);
    CHECK("ring at 90", near(all[5].points[1].z, 0.0f, 1e-3f) && near(length(all[5].points[1]), 2.0f));
    // a spread above 90 is held there; below 0 is a straight beam
    CHECK("clamped", beam_lines(f, {0, 0, 1}, 200, 1).size() == 13 && beam_lines(f, {0, 0, 1}, -5, 1).size() == 5);
    CHECK("length", near(beam_length(0), 5.0f) && near(beam_length(3.5f), 3.5f));
    return 0;
}

static int test_source() {
    CHECK("a point has no outline", source_outline(me::LightKind::kPoint, {0, 0, 0}, {0, -1, 0}, 0).empty());
    const auto sphere = source_outline(me::LightKind::kPoint, {1, 2, 3}, {0, -1, 0}, 0.5f, 16);
    CHECK("sphere", sphere.size() == 3);
    for (const Polyline& c : sphere)
        for (const V& p : c.points) CHECK("on the sphere", near(length(sub(p, {1, 2, 3})), 0.5f));
    const auto disc = source_outline(me::LightKind::kSpot, {0, 0, 0}, {0, -1, 0}, 2, 16);
    CHECK("disc", disc.size() == 1 && disc[0].closed);
    for (const V& p : disc[0].points) CHECK("disc in its plane", near(p.y, 0.0f) && near(length(p), 2.0f));
    return 0;
}

int main() {
    if (int r = test_face()) return r;
    if (int r = test_direction()) return r;
    if (int r = test_bundle()) return r;
    if (int r = test_source()) return r;
    std::puts("ok");
    return 0;
}
