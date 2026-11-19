// The map editor's geometry (gpu/vk/vk_editor_geom.h) on hand-computed cases: every candidate of the rotation order and the angles' sign, the
// box of a placed object, a ray against boxes, a rectangle light's outline under both candidates of its extents and its normal, a spot's
// cone, a sphere's circles, and a light placed on an object's bone.
#include "../gpu/vk/vk_editor_geom.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_geom;

static constexpr float kHalfPi = 1.57079632679490f;

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }
static bool near(V a, V b, float eps = 1e-4f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

static int test_rotation_candidates() {
    // (the vector (1, 0, 0) under Rotate = (90 degrees, 90 degrees, 0), by hand for each product: the rotation about z is the identity, so
    // each order is two turns, the first one the right-most factor that is not the identity)
    //   XYZ  Rx Ry Rz: Ry first: (1,0,0) -> (0,0,-1), then Rx: (0,1,0)
    //   XZY  Rx Rz Ry: Ry first: (0,0,-1), then Rx: (0,1,0)
    //   YXZ  Ry Rx Rz: Rx first: (1,0,0), then Ry: (0,0,-1)
    //   YZX  Ry Rz Rx: Rx first: (1,0,0), then Ry: (0,0,-1)
    //   ZXY  Rz Rx Ry: Ry first: (0,0,-1), then Rx: (0,1,0)
    //   ZYX  Rz Ry Rx: Rx first: (1,0,0), then Ry: (0,0,-1)
    const float r[3] = {kHalfPi, kHalfPi, 0};
    const V want[kRotOrders] = {{0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, -1}, {0, 1, 0}, {0, 0, -1}};
    for (int i = 0; i < kRotOrders; i++) {
        RotationConv c;
        c.order = (RotOrder)i;
        CHECK(rot_order_name(c.order), near(rotation_from(r, c).apply({1, 0, 0}), want[i]));
    }
    // (the angles' sign: ZYX with (-90, -90, 0): Rx(-90) leaves (1,0,0); Ry(-90) takes it to (0,0,1))
    const float n[3] = {-kHalfPi, -kHalfPi, 0};
    RotationConv zyx;
    CHECK("negative angles", near(rotation_from(n, zyx).apply({1, 0, 0}), {0, 0, 1}));
    RotationConv negated;
    negated.negate = true;
    CHECK("negate turns the angles over", near(rotation_from(r, negated).apply({1, 0, 0}), {0, 0, 1}));
    // (a single turn is the same in every order: 90 degrees about x takes (0,1,0) to (0,0,1); about y takes (0,0,1) to (1,0,0); about z (1,0,0) to (0,1,0))
    const float x90[3] = {kHalfPi, 0, 0}, y90[3] = {0, kHalfPi, 0}, z90[3] = {0, 0, kHalfPi};
    for (int i = 0; i < kRotOrders; i++) {
        RotationConv c;
        c.order = (RotOrder)i;
        CHECK("about x", near(rotation_from(x90, c).apply({0, 1, 0}), {0, 0, 1}));
        CHECK("about y", near(rotation_from(y90, c).apply({0, 0, 1}), {1, 0, 0}));
        CHECK("about z", near(rotation_from(z90, c).apply({1, 0, 0}), {0, 1, 0}));
    }
    RotOrder o;
    CHECK("names", rot_order_from("YZX", &o) && o == RotOrder::kYZX && !rot_order_from("XXX", &o) && !rot_order_from("", &o));
    return 0;
}

static int test_boxes() {
    Pose p;
    p.position[0] = 10, p.rotation[1] = kHalfPi, p.scale[0] = 2;
    const float bmin[3] = {-1, 0, -1}, bmax[3] = {1, 2, 1};
    // (Ry(90): x -> -z, z -> x, y stays. The model's centre (0,1,0) is on the y axis: the world centre is (10,1,0). The half sizes are the
    // bound's (1,1,1) times the scale's (2,1,1); the axes are R's columns: (0,0,-1), (0,1,0), (1,0,0))
    for (int i = 0; i < kRotOrders; i++) {
        RotationConv c;
        c.order = (RotOrder)i;
        const Obb b = object_obb(p, c, bmin, bmax);
        CHECK("centre", near(b.center, {10, 1, 0}));
        CHECK("half", near(b.half, {2, 1, 1}));
        CHECK("axes", near(b.axis[0], {0, 0, -1}) && near(b.axis[1], {0, 1, 0}) && near(b.axis[2], {1, 0, 0}));
    }
    // (an off-centre bound under a turn about x: bound x 0..2, so the centre is (1,0,0) in the model and (11,0,0) with the position, and the
    // turn leaves it where it is)
    Pose q;
    q.position[0] = 10, q.rotation[0] = kHalfPi;
    const float amin[3] = {0, -1, -1}, amax[3] = {2, 1, 1};
    const Obb b2 = object_obb(q, RotationConv{}, amin, amax);
    CHECK("off-centre", near(b2.center, {11, 0, 0}) && near(b2.axis[1], {0, 0, 1}) && near(b2.axis[2], {0, -1, 0}));
    CHECK("a negative scale counts as its size", near(object_obb([] { Pose s; s.scale[0] = -3; return s; }(), RotationConv{}, bmin, bmax).half, {3, 1, 1}));
    // (the corners of an unrotated unit box at the origin, bit 0 is x, 1 y, 2 z)
    Obb u;
    u.center = {0, 0, 0}, u.axis[0] = {1, 0, 0}, u.axis[1] = {0, 1, 0}, u.axis[2] = {0, 0, 1}, u.half = {1, 2, 3};
    const auto corners = obb_corners(u);
    CHECK("corners", near(corners[0], {-1, -2, -3}) && near(corners[1], {1, -2, -3}) && near(corners[2], {-1, 2, -3}) && near(corners[4], {-1, -2, 3}) && near(corners[7], {1, 2, 3}));
    int edges_of_corner0 = 0;
    for (const auto& e : obb_edges()) edges_of_corner0 += e[0] == 0 || e[1] == 0;
    CHECK("edges", obb_edges().size() == 12 && edges_of_corner0 == 3 && near(obb_volume(u), 48));
    return 0;
}

static Obb box_at(V c, V half) {
    Obb b;
    b.center = c, b.axis[0] = {1, 0, 0}, b.axis[1] = {0, 1, 0}, b.axis[2] = {0, 0, 1}, b.half = half;
    return b;
}

static int test_rays() {
    const Obb unit = box_at({0, 0, 0}, {1, 1, 1});
    float t0, t1;
    CHECK("hit", ray_obb({-5, 0, 0}, {1, 0, 0}, unit, &t0, &t1) && near(t0, 4) && near(t1, 6));
    CHECK("a longer direction scales the distances", ray_obb({-5, 0, 0}, {2, 0, 0}, unit, &t0, &t1) && near(t0, 2) && near(t1, 3));
    CHECK("miss above", !ray_obb({-5, 2, 0}, {1, 0, 0}, unit, &t0, &t1));
    CHECK("parallel inside the slab", ray_obb({-5, 0.5f, 0.5f}, {1, 0, 0}, unit, &t0, &t1));
    CHECK("parallel outside the slab", !ray_obb({-5, 1.5f, 0}, {1, 0, 0}, unit, &t0, &t1));
    CHECK("behind", !ray_obb({5, 0, 0}, {1, 0, 0}, unit, &t0, &t1));
    CHECK("inside", ray_obb({0, 0, 0}, {1, 0, 0}, unit, &t0, &t1) && t0 < 0 && near(t1, 1));
    CHECK("diagonal", ray_obb({-3, -3, 0}, {1, 1, 0}, unit, &t0, &t1) && near(t0, 2) && near(t1, 4));
    // (a turned box: a 45 degree turn about y makes a diamond of a square; the ray along x enters at its corner, 2 - sqrt(2) in front of the
    // box's centre, minus the half diagonal)
    Obb turned = box_at({0, 0, 0}, {1, 1, 1});
    const float s = std::sqrt(0.5f);
    turned.axis[0] = {s, 0, -s}, turned.axis[2] = {s, 0, s};
    CHECK("turned", ray_obb({-5, 0, 0}, {1, 0, 0}, turned, &t0, &t1) && near(t0, 5 - std::sqrt(2.0f)) && near(t1, 5 + std::sqrt(2.0f)));
    // ---- picking the nearest ----
    std::vector<Obb> boxes = {box_at({10, 0, 0}, {1, 1, 1}), box_at({4, 0, 0}, {1, 1, 1}), box_at({-4, 0, 0}, {1, 1, 1}), box_at({20, 5, 0}, {1, 1, 1})};
    auto hit = pick_box({0, 0, 0}, {1, 0, 0}, boxes, 100);
    CHECK("the nearest in front", hit && hit->index == 1 && near(hit->t, 3));
    hit = pick_box({0, 0, 0}, {-1, 0, 0}, boxes, 100);
    CHECK("the other way", hit && hit->index == 2);
    CHECK("too far", !pick_box({0, 0, 0}, {1, 0, 0}, boxes, 2.5f));
    CHECK("nothing", !pick_box({0, 0, 0}, {0, 0, 1}, boxes, 100) && !pick_box({0, 0, 0}, {1, 0, 0}, {}, 100));
    // (two boxes at the same distance: the smaller)
    boxes = {box_at({5, 0, 0}, {1, 3, 3}), box_at({5, 0, 0}, {1, 1, 1})};
    hit = pick_box({0, 0, 0}, {1, 0, 0}, boxes, 100);
    CHECK("tie: the smaller", hit && hit->index == 1);
    // (the origin inside a big box and a small box ahead entered from outside: the small one; inside only: the smaller of those)
    boxes = {box_at({0, 0, 0}, {50, 50, 50}), box_at({4, 0, 0}, {1, 1, 1})};
    hit = pick_box({0, 0, 0}, {1, 0, 0}, boxes, 100);
    CHECK("outside entry beats inside", hit && hit->index == 1);
    boxes = {box_at({0, 0, 0}, {50, 50, 50}), box_at({0, 0, 0}, {5, 5, 5})};
    CHECK("the camera inside every box: nothing", !pick_box({0, 0, 0}, {1, 0, 0}, boxes, 100));
    // (the list: nearest first, the smaller of equals first, the boxes the origin is inside left out)
    boxes = {box_at({10, 0, 0}, {1, 1, 1}), box_at({4, 0, 0}, {1, 1, 1}), box_at({4, 0, 0}, {1, 0.5f, 0.5f}), box_at({0, 0, 0}, {50, 50, 50}), box_at({-8, 0, 0}, {1, 1, 1})};
    const auto all = pick_boxes({0, 0, 0}, {1, 0, 0}, boxes, 100);
    CHECK("the list", all.size() == 3 && all[0].index == 2 && all[1].index == 1 && all[2].index == 0 && near(all[0].t, 3) && near(all[2].t, 9));
    CHECK("the list within a distance", pick_boxes({0, 0, 0}, {1, 0, 0}, boxes, 5).size() == 2);
    // (click-through: the same place steps to the next, then round; another place starts again)
    ClickCycle cc;
    const std::vector<uint64_t> ids = {7, 8, 9};
    CHECK("first click: the nearest", cycle_choice(ids, &cc, 100, 100) == 0);
    CHECK("again: the next", cycle_choice(ids, &cc, 101, 99) == 1 && cycle_choice(ids, &cc, 100, 100) == 2 && cycle_choice(ids, &cc, 100, 100) == 0);
    CHECK("elsewhere: the first", cycle_choice(ids, &cc, 100, 100) == 1 && cycle_choice(ids, &cc, 140, 100) == 0);
    CHECK("the one taken is gone: the first", cycle_choice(ids, &cc, 140, 100) == 1 && cycle_choice({7, 9}, &cc, 140, 100) == 0);
    CHECK("no hits", cycle_choice({}, &cc, 0, 0) == 0 && !cc.has);
    // (inside, and the longest side)
    const Obb room = box_at({0, 0, 0}, {20, 3, 8});
    CHECK("inside a box", point_in_obb({19, 2, -7}, room) && !point_in_obb({21, 0, 0}, room) && near(longest_side(room), 40));
    boxes = {box_at({4, 0, 0}, {0, 1, 1})};
    CHECK("an empty box is skipped", !pick_box({0, 0, 0}, {1, 0, 0}, boxes, 100));
    return 0;
}

static int test_rectangles() {
    const V centre = {1, 2, 3}, u = {1, 0, 0}, v = {0, 0, 1};
    const float extent[2] = {2, 1};
    RectConv half;
    auto c = rect_corners(centre, u, v, extent, half);
    CHECK("half extents", near(c[0], {3, 2, 4}) && near(c[1], {-1, 2, 4}) && near(c[2], {-1, 2, 2}) && near(c[3], {3, 2, 2}));
    RectConv whole;
    whole.whole_extent = true;
    c = rect_corners(centre, u, v, extent, whole);
    CHECK("whole extents", near(c[0], {2, 2, 3.5f}) && near(c[1], {0, 2, 3.5f}) && near(c[2], {0, 2, 2.5f}) && near(c[3], {2, 2, 2.5f}));
    // (an outline in order: each corner is a rectangle's side from the next)
    CHECK("an outline", near(length(sub(c[0], c[1])), 2) && near(length(sub(c[1], c[2])), 1) && near(length(sub(c[2], c[3])), 2) && near(length(sub(c[3], c[0])), 1));
    // (x cross z is -y)
    CHECK("normal", near(rect_normal(u, v, RectConv{}), {0, -1, 0}));
    RectConv flipped;
    flipped.flip_normal = true;
    CHECK("normal flipped", near(rect_normal(u, v, flipped), {0, 1, 0}));
    CHECK("normal of unnormalised axes", near(rect_normal({3, 0, 0}, {0, 0, 5}, RectConv{}), {0, -1, 0}));
    // ---- axes from a normal: at right angles, unit, and u x v is the normal ----
    for (V n : {V{0, -1, 0}, V{1, 0, 0}, V{0, 0, 1}, V{1, 1, 1}, V{0, 1, 0}}) {
        for (float roll : {0.0f, 30.0f, 90.0f, -45.0f}) {
            V a, b;
            rect_axes_from_normal(n, roll, &a, &b);
            const V nn = normalized(n);
            CHECK("unit", near(length(a), 1) && near(length(b), 1));
            CHECK("right angles", near(dot(a, b), 0, 1e-5f) && near(dot(a, nn), 0, 1e-5f) && near(dot(b, nn), 0, 1e-5f));
            CHECK("u x v is the normal", near(cross(a, b), nn));
        }
    }
    // (roll 90 turns u into v: about the normal (0,-1,0) from u = up x n ... checked by the quarter-turn identity)
    V a0, b0, a1, b1;
    rect_axes_from_normal({0, 0, 1}, 0, &a0, &b0), rect_axes_from_normal({0, 0, 1}, 90, &a1, &b1);
    CHECK("a quarter turn", near(a1, b0) && near(b1, mul(a0, -1.0f)));
    return 0;
}

static int test_cone_and_sphere() {
    const auto cone = cone_lines({0, 0, 0}, {0, -1, 0}, 45, 2);
    CHECK("cone parts", cone.size() == 5 && cone[0].points.size() == 2 && !cone[0].closed && cone[4].closed && cone[4].points.size() == 24);
    for (const V& p : cone[4].points) CHECK("rim", near(p.y, -2) && near(std::sqrt(p.x * p.x + p.z * p.z), 2));   // tan 45 = 1: radius 2 at 2 m
    for (int k = 0; k < 4; k++) CHECK("spokes", near(cone[(size_t)k].points[0], {0, 0, 0}) && near(length(cone[(size_t)k].points[1]), 2 * std::sqrt(2.0f)));
    const auto wide = cone_lines({1, 1, 1}, {0, 0, 1}, 120, 3);   // (the angle is held below 90: the rim stays finite)
    for (const V& p : wide[4].points) CHECK("a wide cone's rim is finite", std::isfinite(p.x) && std::isfinite(p.y) && near(p.z, 4));
    const auto narrow = cone_lines({0, 0, 0}, {0, 0, 0}, 30, 1);   // (no axis: it points down)
    CHECK("no axis points down", near(narrow[4].points[0].y, -1));
    const auto circles = sphere_circles({1, 2, 3}, 5);
    CHECK("three circles", circles.size() == 3);
    for (const auto& c : circles) {
        CHECK("closed", c.closed && c.points.size() == 32);
        for (const V& p : c.points) CHECK("on the sphere", near(length(sub(p, {1, 2, 3})), 5));
    }
    CHECK("planes", near(circles[0].points[8].z, 3) && near(circles[1].points[8].x, 1) && near(circles[2].points[8].y, 2));
    return 0;
}

static int test_placing() {
    // a bone 1 up from the model's origin, no turn: a light 1 along x from the bone is at (1,1,0) in the model. The object at (1,2,3) turned
    // 90 degrees about y (x -> -z, z -> x): the model point (1,1,0) goes to (0,1,-1), and the position adds: (1,3,2)
    Pose p;
    p.position[0] = 1, p.position[1] = 2, p.position[2] = 3, p.rotation[1] = kHalfPi;
    const float bone[12] = {1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0};
    for (int i = 0; i < kRotOrders; i++) {
        RotationConv c;
        c.order = (RotOrder)i;
        CHECK("on a bone", near(place_point(p, c, bone, {1, 0, 0}), {1, 3, 2}));
        CHECK("on the object", near(place_point(p, c, nullptr, {1, 0, 0}), {1, 2, 2}));
        CHECK("a direction", near(place_direction(p, c, nullptr, {1, 0, 0}), {0, 0, -1}));
    }
    // (a turned and scaled bone: the direction is turned by the bone's 3x3 without its scale: a bone turned 90 about z (x -> y) scaled by 4)
    const float turned[12] = {0, -4, 0, 5, 4, 0, 0, 6, 0, 0, 4, 7};
    CHECK("a bone's point", near(bone_point(turned, {1, 0, 0}), {5, 10, 7}));
    CHECK("a bone's direction ignores its scale", near(bone_direction(turned, {1, 0, 0}), {0, 1, 0}) && near(length(bone_direction(turned, {0, 1, 0})), 1));
    // (the object's scale applies to the point, not the direction)
    Pose s;
    s.scale[0] = 3;
    CHECK("scale on a point", near(place_point(s, RotationConv{}, nullptr, {1, 1, 1}), {3, 1, 1}) && near(place_direction(s, RotationConv{}, nullptr, {0, 0, 5}), {0, 0, 1}));
    return 0;
}

static int test_shape_boxes() {
    // a shape in the model's own space: the file's centre and half sizes as they are
    const float c[3] = {1, 2, 3}, e[3] = {0.5f, 1, 2};
    ModelBox m = shape_box_in_model(c, e, nullptr);
    CHECK("model space", near(m.center, {1, 2, 3}) && near(m.half, {0.5f, 1, 2}) && near(m.axis[0], {1, 0, 0}));
    // through a bone turned 90 about z (x -> y, y -> -x) and placed at (10, 0, 0): the centre (1,2,3) goes to (10 - 2, 1, 3) = (8, 1, 3); the box's x axis is now
    // the model's y, its y axis the model's -x; a bone scaled by 2 along its x doubles that half size
    const float bone[12] = {0, -2, 0, 10, 2, 0, 0, 0, 0, 0, 1, 0};   // (columns: (0,2,0), (-2,0,0)... as rows: x' = -2y + 10, y' = 2x, z' = z)
    m = shape_box_in_model(c, e, bone);
    CHECK("bone: centre", near(m.center, {6, 2, 3}));   // x' = -2*2 + 10 = 6, y' = 2*1 = 2, z' = 3
    CHECK("bone: axes and half sizes", near(m.axis[0], {0, 1, 0}) && near(m.axis[1], {-1, 0, 0}) && near(m.axis[2], {0, 0, 1}) && near(m.half, {1, 2, 2}));   // (0.5 * 2, 1 * 2, 2 * 1)
    // under a placement: at (100, 0, 0), turned 90 about y (x -> -z, z -> x), scaled 2: the model-space box (1,2,3) half (0.5, 1, 2) becomes: centre = (100,0,0) + R (2, 4, 6) =
    // (100 + 6, 4, -2), axes (0,0,-1), (0,1,0), (1,0,0), half sizes doubled
    Pose p;
    p.position[0] = 100, p.rotation[1] = kHalfPi, p.scale[0] = p.scale[1] = p.scale[2] = 2;
    const Obb w = model_box_to_world(p, RotationConv{}, shape_box_in_model(c, e, nullptr));
    CHECK("world box", near(w.center, {106, 4, -2}) && near(w.axis[0], {0, 0, -1}) && near(w.axis[1], {0, 1, 0}) && near(w.axis[2], {1, 0, 0}) && near(w.half, {1, 2, 4}));
    // distance to a box and the point pick
    Obb unit;
    unit.center = {0, 0, 0}, unit.axis[0] = {1, 0, 0}, unit.axis[1] = {0, 1, 0}, unit.axis[2] = {0, 0, 1}, unit.half = {1, 1, 1};
    CHECK("distance", near(distance_to_obb({0, 0, 0}, unit), 0) && near(distance_to_obb({3, 0, 0}, unit), 2) && near(distance_to_obb({2, 2, 0}, unit), std::sqrt(2.0f)));
    Obb big = unit, small = unit, far_box = unit, flat = unit;
    big.half = {5, 5, 5}, small.half = {0.5f, 0.5f, 0.5f}, far_box.center = {20, 0, 0}, flat.half = {1, 1, 0};
    const std::vector<Obb> boxes = {big, small, far_box, flat};
    PointPick pk = pick_by_point(boxes, {0.2f, 0.2f, 0.2f}, 0.05f, 0.3f);
    CHECK("the smallest box that holds it", pk.found && pk.inside && pk.index == 1);
    pk = pick_by_point(boxes, {0.54f, 0, 0}, 0.05f, 0.3f);   // (0.54 is within the small box's 5 cm slack)
    CHECK("slack", pk.found && pk.inside && pk.index == 1);
    pk = pick_by_point(boxes, {0.7f, 0, 0}, 0.05f, 0.3f);
    CHECK("beyond the slack, only the big one holds it", pk.found && pk.inside && pk.index == 0);
    pk = pick_by_point(boxes, {5.2f, 0, 0}, 0.05f, 0.3f);
    CHECK("outside every box: the nearest within the tolerance", pk.found && !pk.inside && pk.index == 0 && near(pk.distance, 0.2f));
    pk = pick_by_point(boxes, {8, 0, 0}, 0.05f, 0.3f);
    CHECK("too far from all", !pk.found);
    pk = pick_by_point({}, {0, 0, 0}, 0.05f, 0.3f);
    CHECK("no boxes", !pk.found);
    // (a degenerate box, a side of 0, is ignored even when the point is on it)
    pk = pick_by_point({flat}, {0, 0, 0}, 0.05f, 0.3f);
    CHECK("degenerate", !pk.found);
    // (the point in two boxes of equal volume: the lower index)
    pk = pick_by_point({small, small}, {0, 0, 0}, 0.05f, 0.3f);
    CHECK("equal boxes", pk.found && pk.index == 0);
    return 0;
}

int main() {
    if (int r = test_shape_boxes()) return r;
    if (int r = test_rotation_candidates()) return r;
    if (int r = test_boxes()) return r;
    if (int r = test_rays()) return r;
    if (int r = test_rectangles()) return r;
    if (int r = test_cone_and_sphere()) return r;
    if (int r = test_placing()) return r;
    std::puts("ok");
    return 0;
}
