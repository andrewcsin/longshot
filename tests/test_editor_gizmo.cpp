// The map editor's move handle (gpu/vk/vk_editor_gizmo.h) on hand-computed cases.
#include "../gpu/vk/vk_editor_gizmo.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_gizmo;
using mkwvk::editor_geom::V;
namespace eg = mkwvk::editor_geom;

static constexpr float kHalfPi = 1.57079632679490f;
static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }
static bool near(V a, V b, float eps = 1e-4f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

int main() {
    float t;
    // the ray from (0,5,0) straight down comes closest to the x axis (through the origin) at x = 0; from (3,5,2) down, at x = 3
    CHECK("axis param", axis_param({0, 5, 0}, {0, -1, 0}, {0, 0, 0}, {1, 0, 0}, &t) && near(t, 0));
    CHECK("axis param at 3", axis_param({3, 5, 2}, {0, -1, 0}, {0, 0, 0}, {1, 0, 0}, &t) && near(t, 3));
    // (the axis through (1,1,1) along z: a ray from (4,1,-9) along (0,0,1) is parallel to it: no point; one along (1,0,0) from (-3,1,7) meets it at z = 7)
    CHECK("parallel", !axis_param({4, 1, -9}, {0, 0, 1}, {1, 1, 1}, {0, 0, 1}, &t));
    CHECK("crossing", axis_param({-3, 1, 7}, {1, 0, 0}, {1, 1, 1}, {0, 0, 1}, &t) && near(t, 6));   // (P + tA = (1,1,1+t): z = 7 is t = 6)
    CHECK("a longer axis vector scales t", axis_param({3, 5, 2}, {0, -1, 0}, {0, 0, 0}, {2, 0, 0}, &t) && near(t, 1.5f));
    // the segment's distance in pixels
    CHECK("segment distance", near(point_segment_distance(5, 3, 0, 0, 10, 0), 3) && near(point_segment_distance(-3, 4, 0, 0, 10, 0), 5) && near(point_segment_distance(13, 4, 0, 0, 10, 0), 5) &&
                                  near(point_segment_distance(1, 1, 2, 2, 2, 2), std::sqrt(2.0f)));
    // ---- a drag along x: begun at x = 2 (the ray from above), updated at x = 5: moved 3; in fine mode 0.3; the mode changed in mid-drag keeps what was moved ----
    DragSession d;
    float moved;
    CHECK("begin", d.begin({2, 5, 0}, {0, -1, 0}, {0, 0, 0}, {1, 0, 0}, false) && d.active);
    CHECK("moved 3", d.update({5, 5, 0}, {0, -1, 0}, false, &moved) && near(moved, 3));
    CHECK("moved back", d.update({1, 5, 0}, {0, -1, 0}, false, &moved) && near(moved, -1));
    CHECK("fine from here: the 3 so far kept, then a tenth", d.update({5, 5, 0}, {0, -1, 0}, false, &moved) && near(moved, 3) && d.update({5, 5, 0}, {0, -1, 0}, true, &moved) && near(moved, 3) &&
                                                          d.update({9, 5, 0}, {0, -1, 0}, true, &moved) && near(moved, 3.4f));
    CHECK("normal again", d.update({9, 5, 0}, {0, -1, 0}, false, &moved) && near(moved, 3.4f) && d.update({10, 5, 0}, {0, -1, 0}, false, &moved) && near(moved, 4.4f));
    DragSession fine;
    CHECK("fine from the start", fine.begin({2, 5, 0}, {0, -1, 0}, {0, 0, 0}, {1, 0, 0}, true) && fine.update({12, 5, 0}, {0, -1, 0}, true, &moved) && near(moved, 1.0f));
    DragSession bad;
    CHECK("no drag when the ray runs along the axis", !bad.begin({0, 0, -5}, {0, 0, 1}, {0, 0, 0}, {0, 0, 1}, false) && !bad.active && !bad.update({0, 0, 0}, {0, 0, 1}, false, &moved));
    // ---- the fixing frame: an object at (1,2,3) turned 90 degrees about y (x -> -z, z -> x) and scaled 2 along x ----
    eg::Pose pose;
    pose.position[0] = 1, pose.position[1] = 2, pose.position[2] = 3, pose.rotation[1] = kHalfPi, pose.scale[0] = 2;
    const eg::RotationConv rot;
    V axes[3];
    frame_axes(pose, rot, nullptr, axes);
    CHECK("frame axes", near(axes[0], {0, 0, -1}) && near(axes[1], {0, 1, 0}) && near(axes[2], {1, 0, 0}));
    // (a world step of 1 along -z is half a local unit along x, because x is doubled: x = 0.5)
    V local;
    CHECK("local delta", local_delta_for_world(pose, rot, nullptr, {0, 0, -1}, &local) && near(local, {0.5f, 0, 0}));
    CHECK("local delta, up", local_delta_for_world(pose, rot, nullptr, {0, 3, 0}, &local) && near(local, {0, 3, 0}));
    CHECK("local delta, mixed", local_delta_for_world(pose, rot, nullptr, {2, 1, -4}, &local) && near(local, {2, 1, 2}));   // (-4 along -z is 2 local x; 2 along +x is 2 local z)
    // (a bone turned 90 about z (x -> y), through the bone's rest pose first: a world step of 1 up is a local step of 1 along the bone's x... checked through the object's turn)
    const float bone[12] = {0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    eg::Pose plain;
    CHECK("through a bone", local_delta_for_world(plain, rot, bone, {0, 1, 0}, &local) && near(local, {1, 0, 0}) && local_delta_for_world(plain, rot, bone, {1, 0, 0}, &local) && near(local, {0, -1, 0}));
    eg::Pose flat;
    flat.scale[0] = 0;
    CHECK("a flat frame", !local_delta_for_world(flat, rot, nullptr, {1, 0, 0}, &local));
    // the move by the handle lands where the world step says: place_point(local + delta) - place_point(local) == D
    const V start = {0.3f, -0.2f, 0.7f}, D = {0.4f, -1.5f, 2.2f};
    CHECK("world step round trip", local_delta_for_world(pose, rot, bone, D, &local) &&
                                       near(eg::sub(eg::place_point(pose, rot, bone, eg::add(start, local)), eg::place_point(pose, rot, bone, start)), D, 1e-3f));
    // the inverse of place_point: a point picked in the world turned into an offset in the object's frame, and back
    for (V world : {V{1, 2, 3}, V{-4.5f, 0.25f, 9}, V{1, 2, 3}}) {
        V off;
        CHECK("local for a world point", local_for_world_point(pose, rot, bone, world, &off) && near(eg::place_point(pose, rot, bone, off), world, 1e-3f));
        CHECK("local for a world point, no bone", local_for_world_point(pose, rot, nullptr, world, &off) && near(eg::place_point(pose, rot, nullptr, off), world, 1e-3f));
    }
    V origin_off;   // (the object's own position is offset 0 with no bone)
    CHECK("the object's own place", local_for_world_point(pose, rot, nullptr, {1, 2, 3}, &origin_off) && near(origin_off, {0, 0, 0}));
    CHECK("no point in a flat frame", !local_for_world_point(flat, rot, nullptr, {1, 2, 3}, &origin_off));
    // ---- yaw and pitch ----
    float yaw, pitch;
    yaw_pitch_of({0, 0, 1}, &yaw, &pitch);
    CHECK("forward", near(yaw, 0) && near(pitch, 0));
    yaw_pitch_of({1, 0, 0}, &yaw, &pitch);
    CHECK("along x: yaw 90", near(yaw, 90) && near(pitch, 0));
    yaw_pitch_of({0, -1, 0}, &yaw, &pitch);
    CHECK("down: pitch -90", near(pitch, -90) && near(yaw, 0));
    yaw_pitch_of({-1, 1, -1}, &yaw, &pitch);   // (yaw atan2(-1,-1) = -135, pitch asin(1/sqrt3) = 35.264)
    CHECK("diagonal", near(yaw, -135) && near(pitch, 35.2644f, 1e-3f));
    CHECK("direction of 90, 0", near(direction_of_yaw_pitch(90, 0), {1, 0, 0}) && near(direction_of_yaw_pitch(0, 90), {0, 1, 0}) && near(direction_of_yaw_pitch(180, -30), {0, -0.5f, -0.8660254f}));
    for (V v : {V{0.3f, -0.8f, 0.2f}, V{-1, 0.2f, 2}, V{0, 0, -1}, V{5, 1, -3}}) {
        yaw_pitch_of(v, &yaw, &pitch);
        CHECK("round trip", near(direction_of_yaw_pitch(yaw, pitch), eg::normalized(v), 1e-4f));
    }
    std::puts("ok");
    return 0;
}
