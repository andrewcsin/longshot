// The map editor's marker and list selection (gpu/vk/vk_editor_logic.h) with invented objects and an invented camera: distance,
// the cap, behind the camera, off the picture, the filter, the letterbox, the calibration's switches, the labels.
#include "../gpu/vk/vk_editor_logic.h"

#include <cstdio>
#include <string>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace el = mkwvk::editor_logic;
namespace me = mkwvk::map_editor;

struct Obj {
    float pos[3];
    std::string actor;
};

static bool near(float a, float b, float eps = 1e-2f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }

// (an OpenGL-style view-projection, row-major: the camera at eye, turned by yaw about +y (0: looking down -z), 60 degrees vertical, 16:9)
static me::Mat4 camera(const float eye[3], float yaw) {
    const double c = std::cos(yaw), s = std::sin(yaw);
    const double view[16] = {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};   // (the world's rotation, then the translation below)
    double v[16];
    std::memcpy(v, view, sizeof v);
    for (int r = 0; r < 3; r++) v[r * 4 + 3] = -(v[r * 4] * eye[0] + v[r * 4 + 1] * eye[1] + v[r * 4 + 2] * eye[2]);
    const double n = 0.1, f = 1000.0, t = 1.0 / std::tan(30.0 * 3.14159265358979 / 180.0), aspect = 16.0 / 9.0;
    const double p[16] = {t / aspect, 0, 0, 0, 0, t, 0, 0, 0, 0, (f + n) / (n - f), 2 * f * n / (n - f), 0, 0, -1, 0};
    me::Mat4 m;
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            double sum = 0;
            for (int j = 0; j < 4; j++) sum += p[r * 4 + j] * v[j * 4 + k];
            m.m[r * 4 + k] = (float)sum;
        }
    return m;
}

static std::vector<el::Marker> select(const std::vector<Obj>& o, const me::Mat4& vp, const me::Vec3& eye, float max_distance,
                                      const el::Calibration& cal, mkwvk::PresentRect rect, const char* filter, size_t cap,
                                      el::MarkerCounts* counts) {
    return el::select_markers(
        o.size(), [&](size_t i) { return o[i].pos; }, [&](size_t i) { return std::string_view(o[i].actor); }, vp, eye, max_distance,
        cal.conv, rect, filter, cap, counts);
}

int main() {
    const float eye[3] = {10, 2, 5};
    const me::Vec3 eye_v = {10, 2, 5};
    const me::Mat4 vp = camera(eye, 0.0f);
    const mkwvk::PresentRect full = {0, 0, 1600, 900};
    el::Calibration cal;
    cal.conv.flip_y = true;   // (a GL-style matrix with the usual viewport: NDC +y up, pixels down)

    {   // the eye, from the matrix, in two attitudes
        me::Vec3 e;
        CHECK("eye", el::camera_position(vp, &e) && near(e.x, 10) && near(e.y, 2) && near(e.z, 5));
        const float other[3] = {-30, 7, 12};
        CHECK("eye turned", el::camera_position(camera(other, 1.1f), &e) && near(e.x, -30) && near(e.y, 7) && near(e.z, 12));
        me::Mat4 zero;
        for (float& x : zero.m) x = 0;
        CHECK("no eye from nothing", !el::camera_position(zero, &e));
    }

    std::vector<Obj> objects = {
        {{10, 2, -5}, "Ahead"},         // 10 m in front, on the axis: the middle of the picture
        {{10, 2, 25}, "Behind"},        // 20 m behind
        {{10, 2, -300}, "TooFar"},      // 305 m in front
        {{-400, 2, -10}, "FarLeft"},    // in front but off the picture, 410 m
        {{12, 2, 0}, "Right_Lamp"},     // 5.4 m in front, to the right
        {{10, 40, 4}, "HighAbove"},     // right above the camera's view, 38 m up and 1 m in front: off the picture
    };
    {
        el::MarkerCounts n;
        const auto m = select(objects, vp, eye_v, 60.0f, cal, full, "", 100, &n);
        CHECK("two dots: Ahead and Right_Lamp, nearest first", m.size() == 2 && m[0].index == 4 && m[1].index == 0);
        CHECK("Ahead at the picture's middle", near(m[1].x, 800, 1e-3f) && near(m[1].y, 450, 1e-3f) && near(m[1].distance, 10.0f));
        CHECK("Right_Lamp is right of the middle and level", m[0].x > 800 && near(m[0].y, 450, 1e-3f));
        // (in range of 60 m: Ahead, Behind, Right_Lamp, HighAbove; in front: Ahead, Right_Lamp, HighAbove (off the picture, above))
        CHECK("counts", n.in_range == 4 && n.in_front == 3 && n.inside == 2 && n.drawn == 2);
        // (the ones outside the distance are not counted at all)
        const auto wide = select(objects, vp, eye_v, 500.0f, cal, full, "", 100, &n);
        CHECK("wide range: TooFar (on the axis) joins, FarLeft is off the picture", wide.size() == 3 && n.in_range == 6 && n.inside == 3);
    }
    {   // the letterbox: the picture's rectangle, not the window
        el::MarkerCounts n;
        const mkwvk::PresentRect box = {100, 50, 800, 450};
        const auto m = select(objects, vp, eye_v, 60.0f, cal, box, "", 100, &n);
        CHECK("letterboxed middle", m.size() == 2 && near(m[1].x, 100 + 400, 1e-3f) && near(m[1].y, 50 + 225, 1e-3f));
    }
    {   // the calibration's switches act at once
        el::MarkerCounts n;
        std::vector<Obj> above = {{{10, 4, -5}, "Up"}};   // 2 m above the eye, 10 m ahead: above the middle of the picture
        const auto flipped = select(above, vp, eye_v, 60.0f, cal, full, "", 10, &n);
        el::Calibration plain = cal;
        plain.conv.flip_y = false;
        const auto plain_m = select(above, vp, eye_v, 60.0f, plain, full, "", 10, &n);
        CHECK("flip_y puts the high object above the middle", flipped.size() == 1 && flipped[0].y < 450 && plain_m.size() == 1 && plain_m[0].y > 450);
        CHECK("flip_y mirrors about the middle", near(flipped[0].y + plain_m[0].y, 900, 1e-3f) && near(flipped[0].x, plain_m[0].x));
        // a matrix given as columns reads right with Transpose, and wrong without it
        me::Mat4 cols;
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++) cols.m[r * 4 + k] = vp.m[k * 4 + r];
        el::Calibration t = cal;
        t.transpose = true;
        const auto fixed = select(above, el::calibrated(cols, t), eye_v, 60.0f, t, full, "", 10, &n);
        CHECK("transpose undoes a transposed matrix", fixed.size() == 1 && near(fixed[0].x, flipped[0].x) && near(fixed[0].y, flipped[0].y));
        // (0 to 1 depth over a -1 to 1 matrix: what is nearer than the middle of the depth range counts as behind)
        el::Calibration z01 = cal;
        z01.conv.ndc_z_zero_to_one = true;
        std::vector<Obj> near_obj = {{{10, 2, 4.88f}, "Close"}};   // 0.12 m ahead: NDC z about -0.67 on this matrix, which 0 to 1 reads as before the near plane
        CHECK("-1..1 reads it in front", select(near_obj, vp, eye_v, 60.0f, cal, full, "", 10, &n).size() == 1);
        CHECK("0..1 on a -1..1 matrix puts the close object behind", select(near_obj, vp, eye_v, 60.0f, z01, full, "", 10, &n).empty());
    }
    {   // the filter, in any case
        el::MarkerCounts n;
        const auto m = select(objects, vp, eye_v, 60.0f, cal, full, "LAMP", 100, &n);
        CHECK("filter", m.size() == 1 && m[0].index == 4 && n.in_range == 1);
        CHECK("empty filter matches", el::filter_match("x", ""));
        CHECK("filter longer than the name", !el::filter_match("ab", "abc"));
        CHECK("filter in the middle", el::filter_match("Obj_Torch_01", "torch") && !el::filter_match("Obj_Torch_01", "torcn"));
    }
    {   // the cap: the nearest are kept, the rest counted
        std::vector<Obj> many;
        for (int i = 0; i < 700; i++) many.push_back({{10.0f + (i % 7) * 0.01f, 2.0f, -2.0f - 0.05f * i}, "Rock"});
        el::MarkerCounts n;
        const auto m = select(many, vp, eye_v, 100.0f, cal, full, "", el::kMaxMarkers, &n);
        CHECK("cap", m.size() == el::kMaxMarkers && n.drawn == el::kMaxMarkers && n.inside == 700 && n.in_range == 700);
        bool sorted = true;
        for (size_t i = 1; i < m.size(); i++) sorted = sorted && m[i - 1].distance <= m[i].distance;
        CHECK("sorted nearest first", sorted);
        // (the farthest kept is nearer than every one left out)
        float worst = m.back().distance;
        size_t nearer = 0;
        for (const Obj& o : many) nearer += el::distance_between(eye_v, o.pos) < worst;
        CHECK("the nearest are the ones kept", nearer <= el::kMaxMarkers);
        const auto small = select(many, vp, eye_v, 100.0f, cal, full, "", 5, &n);
        CHECK("a small cap", small.size() == 5 && near(small[0].distance, m[0].distance));
    }
    {   // a matrix that cannot be inverted gives no dots (and no crash)
        me::Mat4 zero;
        for (float& x : zero.m) x = 0;
        el::MarkerCounts n;
        me::Vec3 e;
        CHECK("zero matrix: no eye", !el::camera_position(zero, &e));
        const auto m = select(objects, zero, eye_v, 60.0f, cal, full, "", 10, &n);
        CHECK("zero matrix: no dots", m.empty() && n.inside == 0);
    }
    {   // the labels: near the camera, or near the cursor
        el::Marker a;
        a.x = 100, a.y = 100, a.distance = 3.0f;
        CHECK("label: near the camera", el::wants_label(a, -1, -1));
        a.distance = 30.0f;
        CHECK("no label: far, no cursor", !el::wants_label(a, -1, -1));
        CHECK("label: cursor 20 px away", el::wants_label(a, 112, 116));
        CHECK("no label: cursor 60 px away", !el::wants_label(a, 160, 100));
    }
    {   // the list: nearest first, behind the camera too, filtered, capped
        const auto l = el::list_near(
            objects.size(), [&](size_t i) { return objects[i].pos; }, [&](size_t i) { return std::string_view(objects[i].actor); }, eye_v,
            60.0f, "", 100);
        CHECK("list: in range, nearest first, behind included", l.size() == 4 && l[0].index == 4 && objects[l[2].index].actor == "Behind");
        const auto f = el::list_near(
            objects.size(), [&](size_t i) { return objects[i].pos; }, [&](size_t i) { return std::string_view(objects[i].actor); }, eye_v,
            500.0f, "far", 100);
        CHECK("list: filter", f.size() == 2);
        const auto c = el::list_near(
            objects.size(), [&](size_t i) { return objects[i].pos; }, [&](size_t i) { return std::string_view(objects[i].actor); }, eye_v,
            500.0f, "", 2);
        CHECK("list: cap keeps the nearest", c.size() == 2 && c[0].index == 4);
    }
    {   // HOS_MAP_EDITOR=2: in by itself once, at the first loaded map; 1 or 0 never
        CHECK("2, pending, loaded", el::enters_by_itself(2, true, true));
        CHECK("2, not loaded yet", !el::enters_by_itself(2, true, false));
        CHECK("2, already entered or the key used", !el::enters_by_itself(2, false, true));
        CHECK("1 never", !el::enters_by_itself(1, true, true) && !el::enters_by_itself(0, true, true));
    }
    {   // the panel starts with the flip on (the first run's evidence), the rest off; Reset is the same
        const el::Calibration d = el::default_calibration();
        CHECK("default flip", d.conv.flip_y && !d.conv.reversed && !d.conv.ndc_z_zero_to_one && !d.transpose);
        // (with it, an object above the eye is above the middle of the picture, as the GL matrix above wants)
        el::MarkerCounts n;
        std::vector<Obj> above = {{{10, 4, -5}, "Up"}};
        const auto m = select(above, vp, eye_v, 60.0f, d, full, "", 10, &n);
        CHECK("default flip puts it above the middle", m.size() == 1 && m[0].y < 450);
    }
    {   // a click takes the nearest marker in screen space within the radius; a tie goes to the nearer to the camera; none: -1
        std::vector<el::Marker> ms(3);
        ms[0] = {0, 100, 100, 9.0f}, ms[1] = {1, 110, 100, 5.0f}, ms[2] = {2, 300, 300, 1.0f};
        CHECK("click on the near one", el::pick_marker(ms, 108, 100, 14) == 1);
        CHECK("click on the other", el::pick_marker(ms, 101, 100, 14) == 0);
        CHECK("click in the middle: a tie goes to the nearer to the camera", el::pick_marker(ms, 105, 100, 14) == 1);
        CHECK("click on nothing", el::pick_marker(ms, 200, 200, 14) == -1);
        CHECK("outside the radius", el::pick_marker(ms, 300, 320, 14) == -1 && el::pick_marker(ms, 300, 313, 14) == 2);
        CHECK("an empty list", el::pick_marker({}, 1, 1, 14) == -1);
        CHECK("the radius scales with the picture", el::click_radius(720) == 14.0f && el::click_radius(1440) == 28.0f);
    }
    {   // the record of a map's lists, and its warning
        const std::vector<uint64_t> hashes = {1, 2, 3, 0xAABBCCDD11223344ull};
        const auto rec = el::placement_record(hashes.size(), 3, [&](size_t i) { return hashes[i]; });
        CHECK("record", rec.at("objects") == "4" && rec.at("static") == "3" && rec.at("hash_sum").size() == 16);
        CHECK("same record: no warning", el::record_warning(rec, rec).empty());
        std::vector<uint64_t> other = hashes;
        other[1] = 99;
        const auto rec2 = el::placement_record(other.size(), 3, [&](size_t i) { return other[i]; });
        CHECK("changed hash: warned", el::record_warning(rec, rec2).find("hash_sum") != std::string::npos);
        CHECK("changed count: warned", el::record_warning(rec, el::placement_record(3, 2, [&](size_t i) { return hashes[i]; })).find("objects 4 -> 3") != std::string::npos);
        CHECK("a file with no record: no warning", el::record_warning({}, rec2).empty());
        CHECK("the order matters", el::placement_record(2, 1, [&](size_t i) { return hashes[i]; }) != el::placement_record(2, 1, [&](size_t i) { return hashes[1 - i]; }));
    }
    {   // the scripted actions
        std::vector<el::ScriptAction> a;
        std::string err;
        CHECK("parse", el::parse_script("30:click 885,141; 60:select-name Land_X_01;90:tag light a lamp plant;120:save;150:report", &a, &err) && a.size() == 5);
        CHECK("fields", a[0].at == 30 && a[0].verb == "click" && a[0].args == "885,141" && a[2].verb == "tag" && a[2].args == "light a lamp plant" && a[3].args.empty());
        CHECK("empty is fine", el::parse_script("", &a, &err) && a.empty());
        CHECK("trailing separator", el::parse_script("5:save;", &a, &err) && a.size() == 1);
        CHECK("no time", !el::parse_script("click 1,2", &a, &err) && !err.empty());
        CHECK("bad time", !el::parse_script("x:save", &a, &err));
        CHECK("unknown verb", !el::parse_script("5:jump", &a, &err) && err.find("jump") != std::string::npos);
        CHECK("click needs X,Y", !el::parse_script("5:click 12", &a, &err) && !el::parse_script("5:click a,b", &a, &err) && !el::parse_script("5:click", &a, &err));
        CHECK("the depth verbs", el::parse_script("5:depth 1,2;6:point-tag x", &a, &err) && a.size() == 2 && !el::parse_script("5:depth 1", &a, &err) && !el::parse_script("5:point-tag", &a, &err));
        CHECK("tag needs a label", !el::parse_script("5:tag light", &a, &err));
        CHECK("times may not go back", !el::parse_script("50:save;40:report", &a, &err));
        CHECK("a failed parse leaves the list", (el::parse_script("5:save", &a, &err), !el::parse_script("5:nope", &a, &err) && a.size() == 1));
    }
    std::puts("ok");
    return 0;
}
