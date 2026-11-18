// The emitter lights' rules (gpu/vk/rt_emitters_policy.h, and the Lamps picture's own in gpu/vk/rt_show_policy.h) run on numbers read from the census logs
// (work/rt/runs/emit-*): which unlit draws are lanterns' bulbs and why others are refused, the blend's weight, the light's colour, radius and range worked by
// hand, a game lamp near a bulb, the list (dedupe by place, values carried from frame to frame, the cap, ageing, the area's end, the pick for a camera), the
// share of the passes' list with the game's lamps, the record the passes read and the switches. tests/test_rt_emitters.py builds and runs this. No Vulkan,
// no game.
#include "../gpu/vk/rt_emit_islands.h"
#include "../gpu/vk/rt_emitters_policy.h"
#include "../gpu/vk/rt_emitters_report.h"
#include "../gpu/vk/rt_show_policy.h"

#include "../gpu/vk/rt_emitter_gain.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emitters;
namespace rt = mkwvk::rt;
namespace rl = mkwvk::rt_lights;
namespace rs = mkwvk::rt_show;

namespace {
bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps * std::max(1.0f, std::fabs(b)); }

/// A draw of the census' bulb program: a blended ball of 80 triangles and radius 5 cm at x, y, z, source alpha / one minus source alpha
re::BulbDraw bulb(float r, float g, float b, float x = 0, float y = 0, float z = 0, float alpha = 1.0f) {
    re::BulbDraw d;
    d.rgb[0] = r, d.rgb[1] = g, d.rgb[2] = b, d.alpha = alpha;
    d.exact = d.alpha_exact = d.blended = d.placed = true;
    d.src = re::kBlendSrcAlpha, d.dst = re::kBlendOneMinusSrcAlpha;
    d.centre[0] = x, d.centre[1] = y, d.centre[2] = z, d.radius = 0.05f, d.tris = 80;
    return d;
}

re::Emitter at(float x, float colour, uint64_t seen = 0, uint32_t kind = re::kBulb) {
    re::Emitter e;
    e.kind = kind, e.place[0] = x, e.colour[0] = colour, e.radius = 0.1f, e.range = 5.0f, e.key = re::key_of(e.place, kind);
    e.seen = seen;
    return e;
}

rl::Lamp lamp(uint32_t type, float x, float y = 0, float z = 0) {
    rl::Lamp l;
    l.type = type, l.place[0] = x, l.place[1] = y, l.place[2] = z;
    return l;
}
}  // namespace

int main() {
    re::Tuning t;
    t.on = true;
    const float eye[3] = {0, 0, 0};
    re::Emitter e;

    // a bulb of Kakariko (frame 3300: colour 13.83 6.599 2.115 at -74.74 102.3 83.51, the player at about -70 99 75): the colour as it is, a 15 cm sphere,
    // a range where its irradiance C R^2 / d^2 falls to 0.02: 0.15 * sqrt(13.83 / 0.02) = 3.944 m
    {
        const re::BulbDraw d = bulb(13.83f, 6.599f, 2.115f, -74.74f, 102.3f, 83.51f);
        const float near_eye[3] = {-70, 99, 75};
        CHECK("a bulb is taken", re::make_bulb(d, t, near_eye, 0x38cdd9d8563b16ebull, e) == re::kTaken);
        CHECK("its place is the mesh's centre", near(e.place[0], -74.74f) && near(e.place[1], 102.3f) && near(e.place[2], 83.51f));
        CHECK("its colour is the drawn colour (weight 1, gain 1)", near(e.colour[0], 13.83f) && near(e.colour[1], 6.599f) && near(e.colour[2], 2.115f));
        CHECK("its radius is the constant's, 15 cm", near(e.radius, 0.15f));
        CHECK("its range is where C R^2 / d^2 = cutoff", near(e.range, 0.15f * std::sqrt(13.83f / 0.02f), 1e-3f) && near(e.range, 3.944f, 2e-3f));
        CHECK("it carries its program and its place's key", e.program == 0x38cdd9d8563b16ebull && e.key == re::key_of(e.place));
        CHECK("its record is a sphere of ours with that radius and range", [&] {
            const rl::GpuLight g = re::gpu_light(e);
            return g.type == rl::kTypeSphere && g.origin == rl::kOriginEmitter && near(g.inv_radius, 1.0f / 0.15f) && near(g.inv_range, 1.0f / e.range) && near(g.colour[0], 13.83f);
        }());
    }
    // the Market street's brightest (691.3 330 105.7): over colour_max 100 the sphere grows and keeps its far field C R^2 = 691.3 * 0.15^2
    {
        CHECK("a very bright bulb is taken", re::make_bulb(bulb(691.3f, 330.0f, 105.7f, 25.96f, 106.2f, 17.26f), t, eye, 1, e) == re::kTaken);
        CHECK("its colour is held at colour_max", near(e.colour[0], 100.0f) && near(e.colour[1], 100.0f * 330.0f / 691.3f) && near(e.colour[2], 100.0f * 105.7f / 691.3f));
        CHECK("its radius grows by the square root of the excess", near(e.radius, 0.15f * std::sqrt(6.913f), 1e-3f));
        CHECK("the far field is the drawn colour's at 15 cm", near(e.colour[0] * e.radius * e.radius, 691.3f * 0.15f * 0.15f, 1e-3f));
        CHECK("its range: 27.9 m", near(e.range, e.radius * std::sqrt(100.0f / 0.02f), 1e-3f) && near(e.range, 27.89f, 2e-3f));
        t.range_max = 10.0f;
        re::make_bulb(bulb(691.3f, 330.0f, 105.7f), t, eye, 1, e);
        CHECK("the range is capped by the switch", near(e.range, 10.0f));
        t.range_max = 30.0f;
    }
    // the weight of the blend: alpha for source alpha, 1 for source one, none for another
    {
        CHECK("alpha scales the colour", re::make_bulb(bulb(10, 4, 2, 0, 0, 0, 0.5f), t, eye, 1, e) == re::kTaken && near(e.colour[0], 5.0f) && near(e.colour[2], 1.0f));
        re::BulbDraw d = bulb(10, 4, 2, 0, 0, 0, 0.5f);
        d.src = re::kBlendOne, d.dst = re::kBlendOne;
        CHECK("an additive blend takes the colour whole", re::make_bulb(d, t, eye, 1, e) == re::kTaken && near(e.colour[0], 10.0f));
        d.src = 0x3;
        CHECK("a blend we do not know is no bulb", re::make_bulb(d, t, eye, 1, e) == re::kBlendUnknown);
        d = bulb(10, 4, 2);
        d.blended = false;
        CHECK("an unblended draw is no bulb", re::make_bulb(d, t, eye, 1, e) == re::kNoBlend);
        d = bulb(10, 4, 2);
        d.exact = false;
        CHECK("a colour that is not exact is no bulb", re::make_bulb(d, t, eye, 1, e) == re::kNotExact);
        d = bulb(10, 4, 2);
        d.alpha_exact = false;
        CHECK("an alpha that is not exact is no bulb", re::make_bulb(d, t, eye, 1, e) == re::kNotExact);
        CHECK("the weight function", near(re::blend_weight(re::kBlendSrcAlpha, re::kBlendOneMinusSrcAlpha, 0.25f), 0.25f) && re::blend_weight(0x9, 0x2, 1.0f) < 0.0f);
    }
    // a lantern that is out (Kakariko's far one, 0.0387) is no light; Temple's candles (0.8295) and the gate's by day (0.16) are
    {
        CHECK("a bulb that is out", re::make_bulb(bulb(0.0387f, 0.0144f, 0.0026f), t, eye, 1, e) == re::kDim);
        CHECK("the temple's candle", re::make_bulb(bulb(0.8295f, 0.396f, 0.1269f), t, eye, 1, e) == re::kTaken && near(e.colour[0], 0.8295f));
        CHECK("the gate's lantern by day", re::make_bulb(bulb(0.1609f, 0.07f, 0.02f), t, eye, 1, e) == re::kTaken);
        t.gain = 2.0f;
        CHECK("the switch's gain is the row's start: a light is made without it", re::make_bulb(bulb(1, 0.5f, 0.2f), t, eye, 1, e) == re::kTaken && near(e.colour[0], 1.0f));
        t.gain = 1.0f;
        t.bulb_radius = 0.3f;
        CHECK("the radius switch", re::make_bulb(bulb(1, 0.5f, 0.2f), t, eye, 1, e) == re::kTaken && near(e.radius, 0.3f));
        t.bulb_radius = 0.15f;
    }
    // shape and place: no mesh bounds, a quad of 2 triangles (the census' sprite), a big mesh, a place that is not one (z 2539 with the camera at the origin
    // is within 500 m? no: far), the camera unknown
    {
        re::BulbDraw d = bulb(10, 4, 2);
        d.placed = false;
        CHECK("a draw with no bounds (not an indexed triangle list)", re::make_bulb(d, t, eye, 1, e) == re::kNoPlace);
        d = bulb(10, 4, 2);
        d.tris = 0;
        CHECK("no triangles", re::make_bulb(d, t, eye, 1, e) == re::kShape);
        d = bulb(10, 4, 2);
        d.radius = 3.0f;
        CHECK("a large mesh is no bulb", re::make_bulb(d, t, eye, 1, e) == re::kShape);
        d = bulb(10, 4, 2);
        d.tris = 100000;
        CHECK("a heavy mesh is no bulb", re::make_bulb(d, t, eye, 1, e) == re::kShape);
        d = bulb(10, 4, 2, 6.5f, 102.6f, 2543.0f);
        const float market[3] = {2.63f, 100.08f, 13.26f};
        CHECK("a place 2.5 km away is no place", re::make_bulb(d, t, market, 1, e) == re::kFar);
        CHECK("with no camera, no distance test", re::make_bulb(d, t, nullptr, 1, e) == re::kTaken);
        d = bulb(10, 4, 2);
        d.centre[1] = std::nanf("");
        CHECK("a place that is not a number", re::make_bulb(d, t, eye, 1, e) == re::kNoPlace);
    }

    // the panes: a 1 m x 1 m window of the Market's kind (colour 1 1 1 folded, the texture taken as 1, share 0.5) facing +z
    {
        re::PaneDraw w;
        w.rgb[0] = w.rgb[1] = w.rgb[2] = 1.0f;
        const float q[4][3] = {{3, 102, 18.9f}, {4, 102, 18.9f}, {4, 103, 18.9f}, {3, 103, 18.9f}};   // (counter-clockwise seen from +z)
        w.surface.add(q[0], q[1], q[2]);
        w.surface.add(q[0], q[2], q[3]);
        w.surface.finish();
        CHECK("two triangles make a square metre", near(w.surface.area, 1.0f) && w.surface.tris == 2 && near(w.surface.centre[0], 3.5f) && near(w.surface.centre[1], 102.5f) && near(w.surface.centre[2], 18.9f));
        CHECK("by the counter-clockwise winding it faces +z", near(w.surface.sum[2], 1.0f) && near(w.surface.sum[0], 0.0f));
        re::PaneDraw back = w;
        back.surface = {};
        back.surface.ccw = false;
        back.surface.add(q[0], q[1], q[2]);
        back.surface.add(q[0], q[2], q[3]);
        back.surface.finish();
        CHECK("with clockwise front faces it faces -z", near(back.surface.sum[2], -1.0f));
        CHECK("a pane is taken", re::make_pane(w, t, eye, 0x6632b6fd1c32da37ull, e) == re::kTaken && e.kind == re::kPane && e.flat);
        CHECK("its place is the surface's centroid, its normal +z, its area 1", near(e.place[0], 3.5f) && near(e.place[1], 102.5f) && near(e.normal[2], 1.0f) && near(e.area, 1.0f));
        CHECK("its radiance is the folded colour times the share", near(e.colour[0], 0.5f) && near(e.colour[1], 0.5f));
        CHECK("its radius is the disc of that area", near(e.radius, std::sqrt(1.0f / 3.14159265f), 1e-3f) && near(e.stop, e.radius));
        {
            re::PaneDraw big = w;
            big.bound_radius = 0.75f;
            re::Emitter eb;
            CHECK("a pane's ray stops outside its bounds when they are wider than its disc", re::make_pane(big, t, eye, 1, eb) == re::kTaken && near(eb.stop, 0.75f) && near(eb.radius, e.radius) &&
                  near(re::gpu_light(eb).quad[1], 0.75f) && re::gpu_light(eb).quad[2] == 2.0f);
        }
        {   // (a window: the same pane of a program whose colour depends on the view: an area light facing outward along its own winding normal, whatever the camera)
            re::PaneDraw win = w;
            win.view = true;
            re::Emitter ew;
            const float behind[3] = {3.5f, 102.5f, 12.0f}, front[3] = {3.5f, 102.5f, 25.0f};   // (the camera behind the pane and in front of it)
            CHECK("a view-dependent program's flat pane is a window", re::make_pane(win, t, eye, 0x7b79f7353d5c033dull, ew) == re::kTaken && ew.kind == re::kWindow && ew.flat &&
                  std::string(re::kind_name(ew.kind)) == "window");
            re::Emitter eb, ef;
            CHECK("it is the same light from either side of the pane: the camera is not in it", re::make_pane(win, t, behind, 1, eb) == re::kTaken && re::make_pane(win, t, front, 1, ef) == re::kTaken &&
                  near(eb.normal[2], 1.0f) && near(ef.normal[2], 1.0f) && near(eb.colour[0], ef.colour[0]) && near(eb.range, ef.range) && near(eb.place[2], ef.place[2]) && eb.key == ef.key);
            CHECK("its radiance, range and area are the pane's of the same colour", near(ew.colour[0], e.colour[0]) && near(ew.range, e.range) && near(ew.area, e.area) && near(ew.stop, e.stop));
            CHECK("a window and a pane at one place are two lights (the keys name the kind)", ew.key != e.key);
            const rl::GpuLight gw = re::gpu_light(ew);
            CHECK("its record is an area of ours marked 4 (the Lamps picture's yellow)", gw.type == rl::kTypeArea && near(gw.direction[2], 1.0f) && near(gw.quad[0], 1.0f) && gw.quad[2] == 4.0f && re::marker_kind(ew) == 4);
            CHECK("a window's weight and strength are the pane's", near(re::weight(ew), 1.0f) && near(re::strength(ew), 0.5f) && re::is_pane(ew) && !re::is_pane(re::Emitter{}));
            re::PaneDraw closed_view = win;
            closed_view.surface = {};
            const float cube[8][3] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
            const int tri[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4}, {2, 3, 7}, {2, 7, 6}, {0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5}};
            for (const auto& q : tri) closed_view.surface.add(cube[q[0]], cube[q[1]], cube[q[2]]);
            closed_view.surface.finish();
            re::Emitter ec;
            CHECK("a closed object of a view-dependent program is no window", re::make_pane(closed_view, t, eye, 1, ec) == re::kTaken && ec.kind != re::kWindow);
            re::List list;
            re::Stats stats;
            list.note(1, ew, stats);
            list.note(1, e, stats);
            CHECK("the list counts its windows", list.count_kind(re::kWindow) == 1 && list.count_kind(re::kPane) == 1 && list.size() == 2);
            re::Row row;
            row.e = ew, row.strength = 0.5f;
            const std::string line = re::format_light(2, row);
            CHECK("the list's line says window, with its normal", line.find("kind=window prog=7b79f7353d5c033d") != std::string::npos && line.find("normal=0.00,0.00,1.00") != std::string::npos && line.find("(closed)") == std::string::npos);
            re::ProgramTable table;
            table.add(0x7b79f7353d5c033dull, "window", re::kTaken, true);
            table.add(0x7b79f7353d5c033dull, "window", re::kDim);
            CHECK("the program's row is a window's, with its refusals", re::format_program(table.rows()[0]).find("program 7b79f7353d5c033d (window): 2 draws, 1 gave a light (1 new") != std::string::npos &&
                  re::format_program(table.rows()[0]).find("dim 1") != std::string::npos);
        }
        CHECK("its range is where L A / (d^2 + A) = cutoff: sqrt(0.5 / 0.02 - 1) = 4.9", near(e.range, std::sqrt(24.0f), 1e-3f));
        const rl::GpuLight g = re::gpu_light(e);
        CHECK("its record is an area of ours", g.type == rl::kTypeArea && g.origin == rl::kOriginEmitter && near(g.direction[2], 1.0f) && near(g.quad[0], 1.0f) && near(g.colour[0], 0.5f));
        const float front[3] = {3.5f, 102.5f, 19.9f}, behind[3] = {3.5f, 102.5f, 17.9f}, side[3] = {3.5f + 2.0f, 102.5f, 18.9f};
        float to[3];
        CHECK("1 m in front: L A / (d^2 + A) = 0.25 of the colour's 0.5, windowed", near(rl::incident(g, front, to) * g.colour[0], 0.25f * (1.0f - std::pow(1.0f / e.range, 4.0f)) * (1.0f - std::pow(1.0f / e.range, 4.0f)), 2e-3f));
        CHECK("nothing behind the pane", rl::incident(g, behind, to) == 0.0f);
        CHECK("none edge-on", rl::incident(g, side, to) == 0.0f);
        const float oblique[3] = {3.5f + 1.0f, 102.5f, 18.9f + 1.0f};
        const float cos_e = 1.0f / std::sqrt(2.0f), d2 = 2.0f;
        CHECK("45 degrees off the axis: the cosine at the emitter", near(rl::incident(g, oblique, to), cos_e * 1.0f / (d2 + 1.0f) * std::pow(1.0f - std::pow(std::sqrt(d2) / e.range, 4.0f), 2.0f), 2e-3f));
        const float far10[3] = {3.5f, 102.5f, 28.9f}, far20[3] = {3.5f, 102.5f, 38.9f};
        re::Emitter big = e;
        big.range = 1000.0f;
        const rl::GpuLight h = re::gpu_light(big);
        CHECK("beyond a few times its size it is inverse-square", near(rl::incident(h, far10, to) / rl::incident(h, far20, to), 4.0f, 0.02f));
        CHECK("an area is shown in the Lamps picture", rs::lamp_shown(rl::kTypeArea, 0) && !rs::lamp_shown(201, 0));
        // the two draws of one window (glass and its inner layer) are one place; two windows 3.3 m apart are two
        re::PaneDraw w2 = w;
        for (float& c : w2.surface.centre) c += 0.01f;
        re::Emitter e2;
        CHECK("the layers of a window are one light", re::make_pane(w2, t, eye, 0x73a306738ebf18baull, e2) == re::kTaken && e2.key == e.key);
        w2 = w;
        w2.surface.centre[0] += 3.3f;
        CHECK("windows 3.3 m apart are two", re::make_pane(w2, t, eye, 1, e2) == re::kTaken && e2.key != e.key);
        // a sibling of the stronger by the area's weight
        // by day the draw words give 0: the pane is dim, its place and key are still told so that the light can be dropped
        re::PaneDraw off = w;
        off.rgb[0] = off.rgb[1] = off.rgb[2] = 0.0f;
        CHECK("a window whose words give 0 is dim, with its key", re::make_pane(off, t, eye, 1, e2) == re::kDim && e2.key == e.key);
        re::List list;
        re::Stats stats;
        list.note(5, e, stats);
        CHECK("and drops its light", list.drop(e2.key) && list.size() == 0 && !list.drop(e2.key));
        // size: the fairy's parts and the world's
        re::PaneDraw tiny;
        tiny.rgb[0] = tiny.rgb[1] = tiny.rgb[2] = 1.0f;
        const float t0[3] = {0, 0, 0}, t1[3] = {0.05f, 0, 0}, t2[3] = {0, 0.05f, 0};
        tiny.surface.add(t0, t1, t2);
        tiny.surface.finish();
        CHECK("a surface of a few square centimetres is no window", re::make_pane(tiny, t, eye, 1, e2) == re::kShapeArea);
        CHECK("with no surface (the draw was not an indexed triangle list), none", re::make_pane(re::PaneDraw{}, t, eye, 1, e2) == re::kShapeArea);
        re::PaneDraw far_pane = w;
        for (float& c : far_pane.surface.centre) c += 5000.0f;
        CHECK("a pane 5 km away is no place", re::make_pane(far_pane, t, eye, 1, e2) == re::kFar);
        t.pane_share = 1.0f;
        CHECK("the share switch", re::make_pane(w, t, eye, 1, e2) == re::kTaken && near(e2.colour[0], 1.0f));
        t.pane_share = 0.5f;
        // a closed object (a cube of 1 m: area 6, the normals cancel) is a sphere of the same area with colour pi L
        re::PaneDraw cube;
        cube.rgb[0] = cube.rgb[1] = cube.rgb[2] = 1.0f;
        const float c[8][3] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
        const int f[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
        for (const auto& tri : f) cube.surface.add(c[tri[0]], c[tri[1]], c[tri[2]]);
        cube.surface.finish();
        CHECK("a cube's normals cancel", near(cube.surface.area, 6.0f) && std::fabs(cube.surface.sum[0]) < 1e-4f && std::fabs(cube.surface.sum[2]) < 1e-4f);
        CHECK("a closed object with no bounds known is the sphere of the same area", re::make_pane(cube, t, eye, 1, e2) == re::kTaken && !e2.flat && e2.kind == re::kPane &&
              re::gpu_light(e2).type == rl::kTypeSphere);
        CHECK("of the same area, colour pi L: the far field C R^2 = L A / 4", near(e2.radius, std::sqrt(6.0f / (4.0f * 3.14159265f)), 1e-3f) && near(e2.colour[0], 3.14159265f * 0.5f, 1e-3f) &&
              near(e2.colour[0] * e2.radius * e2.radius, 0.5f * 6.0f / 4.0f, 1e-3f));
        // the glass of a lantern: the same cube, its bounds known (centre 0.5 0.5 0.5, radius 0.866): one sphere at the bounds' centre with the bounds' radius, the far field kept
        re::PaneDraw glass = cube;
        glass.bound_centre[0] = glass.bound_centre[1] = glass.bound_centre[2] = 0.5f, glass.bound_radius = std::sqrt(0.75f);
        CHECK("a closed object with its bounds is a glass", re::make_pane(glass, t, eye, 0x6632b6fd1c32da37ull, e2) == re::kTaken && e2.kind == re::kGlass && !e2.flat &&
              re::gpu_light(e2).type == rl::kTypeSphere);
        CHECK("at the bounds' centre, with the bounds' radius", near(e2.place[0], 0.5f) && near(e2.place[2], 0.5f) && near(e2.radius, std::sqrt(0.75f), 1e-3f) && near(e2.stop, std::sqrt(0.75f), 1e-3f) && near(e2.bound, std::sqrt(0.75f), 1e-3f));
        CHECK("its far field is kept: C R^2 = L A / 4", near(e2.colour[0] * e2.radius * e2.radius, 0.5f * 6.0f / 4.0f, 1e-3f) && e2.colour[0] < 3.14159265f * 0.5f);
        CHECK("its record says glass and its stop", near(re::gpu_light(e2).quad[1], std::sqrt(0.75f), 1e-3f) && re::gpu_light(e2).quad[2] == 3.0f && re::marker_kind(e2) == 3);
        CHECK("the fairy's parts are no glass", re::make_pane(glass, t, eye, 0x2fd8c7ca964e5a1dull, e2) == re::kShapeFairy);
        re::PaneDraw lantern;   // (a lantern's glass of 8 cm radius: area 0.08, under a pane's minimum, over a glass's)
        lantern.rgb[0] = lantern.rgb[1] = lantern.rgb[2] = 2.0f;
        {
            const float h = 0.08f;
            const float v[6][3] = {{h, 0, 0}, {-h, 0, 0}, {0, h, 0}, {0, -h, 0}, {0, 0, h}, {0, 0, -h}};
            const int ft[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};   // (an octahedron: outward by the counter-clockwise winding)
            for (const auto& tri : ft) lantern.surface.add(v[tri[0]], v[tri[1]], v[tri[2]]);
            lantern.surface.finish();
            lantern.bound_radius = h;
        }
        CHECK("an octahedron of 8 cm radius is closed, with area under a pane's", lantern.surface.area < 0.1f && lantern.surface.area > re::kGlassAreaMin &&
              std::sqrt(lantern.surface.sum[0] * lantern.surface.sum[0] + lantern.surface.sum[1] * lantern.surface.sum[1] + lantern.surface.sum[2] * lantern.surface.sum[2]) / lantern.surface.area < re::kFlat);
        CHECK("a small lantern's glass is taken", re::make_pane(lantern, t, eye, 1, e2) == re::kTaken && e2.kind == re::kGlass);
        re::PaneDraw flat_small = w;
        flat_small.surface = {};
        const float f0[3] = {0, 0, 0}, f1[3] = {0.2f, 0, 0}, f2[3] = {0, 0.3f, 0};
        flat_small.surface.add(f0, f1, f2);   // (a flat bit of 0.03 m2)
        flat_small.surface.finish();
        CHECK("a flat surface under 0.04 m2 is no pane", re::make_pane(flat_small, t, eye, 1, e2) == re::kShapeSmallPane);
    }

    // a game lamp near a bulb: the bulb's own light
    {
        const std::vector<rl::Lamp> lamps = {lamp(rl::kTypeSpot, -14.62f, 103.24f, 6.86f), lamp(rl::kTypeFairy, 5, 5, 5), lamp(rl::kTypeSphere, 1.88f, 106.3f, 61.67f)};
        const float a[3] = {-14.62f, 103.5f, 6.86f}, b[3] = {-14.62f, 104.0f, 6.86f}, c[3] = {5.1f, 5, 5}, f[3] = {1.9f, 106.3f, 61.7f};
        float d = 0;
        CHECK("a lamp 0.26 m off is the bulb's", re::has_lamp(a, lamps, &d) && near(d, 0.26f));
        CHECK("a lamp 0.76 m off is not", !re::has_lamp(b, lamps));
        CHECK("the fairy is no lantern's lamp", !re::has_lamp(c, lamps));
        CHECK("the gate's sphere lamp is", re::has_lamp(f, lamps));
        CHECK("no lamps, none", !re::has_lamp(a, {}));
    }

    // the list: dedupe, values carried, the cap, ageing, the area's end
    {
        re::List list;
        re::Stats stats;
        bool fresh = false;
        CHECK("a first light is new", list.note(10, at(1.0f, 5.0f), stats, &fresh) == re::kTaken && fresh && list.size() == 1 && stats.created == 1);
        fresh = false;
        list.note(10, at(1.0f, 7.0f), stats, &fresh);
        CHECK("a second draw of the frame at the place: merged, the stronger stands", !fresh && stats.merged == 1 && list.brightest()->colour[0] == 7.0f && list.size() == 1);
        list.note(10, at(1.0f, 3.0f), stats);
        CHECK("the stronger stands", list.brightest()->colour[0] == 7.0f);
        list.note(11, at(1.0f, 2.0f), stats);
        CHECK("the next frame carries its values (the time of day), the weaker too", list.size() == 1 && list.brightest()->colour[0] == 2.0f && list.brightest()->seen == 11 && stats.created == 1);
        list.note(11, at(1.02f, 2.0f), stats);
        CHECK("places within a cell are one light", list.size() == 1);
        list.note(11, at(1.2f, 2.0f), stats);
        CHECK("places a cell apart are two", list.size() == 2 && stats.created == 2);
        CHECK("a pane at a bulb's place is another light", re::key_of(at(1.0f, 1.0f).place, re::kPane) != re::key_of(at(1.0f, 1.0f).place, re::kBulb));
        CHECK("with no keep set, no light ages out", list.age(1000000, 0) == 0 && list.size() == 2);
        CHECK("not aged at the limit", list.age(11 + 300, 300) == 0 && list.size() == 2);
        CHECK("aged one frame later", list.age(11 + 301, 300) == 2 && list.size() == 0);
        list.note(20, at(3.0f, 1.0f), stats);
        CHECK("another area: all let go", list.clear() == 1 && list.size() == 0);
        re::List full;
        re::Stats fs;
        for (uint32_t i = 0; i < re::kCap; i++) CHECK("the cap's room", full.note(1, at(static_cast<float>(i), 1.0f), fs) == re::kTaken);
        CHECK("beyond the cap is refused", full.note(1, at(100000.0f, 1.0f), fs) == re::kCapped && full.size() == re::kCap);
        CHECK("a light that is there still updates", full.note(2, at(5.0f, 9.0f), fs) == re::kTaken && full.size() == re::kCap);
        full.clear();
        CHECK("room comes back with the area's end", full.note(400, at(100000.0f, 1.0f), fs) == re::kTaken);
    }
    // the area's end: the camera's jump and a loading screen
    {
        const float a[3] = {0, 0, 0}, b[3] = {29, 0, 0}, c[3] = {31, 0, 0};
        CHECK("29 m is the same area", !re::area_changed(b, a, 11, 10));
        CHECK("31 m is another", re::area_changed(c, a, 11, 10));
        CHECK("a gap of 120 frames is the same", !re::area_changed(a, a, 130, 10));
        CHECK("a gap of 121 is a loading screen", re::area_changed(a, a, 131, 10));
        CHECK("the first frame is no change", !re::area_changed(a, a, 5, 0));
        const float nan[3] = {std::nanf(""), 0, 0};
        CHECK("a camera that is not a number is a change", re::area_changed(nan, a, 11, 10));
    }

    // the lights the grid is made of: every held light that has no game lamp and is not merged, whatever the camera; no slots, nothing left out
    {
        re::List list;
        re::Stats stats;
        re::Emitter far = at(50.0f, 1.0f), near_big = at(10.0f, 1.0f), near_small = at(4.0f, 1.0f);
        for (const re::Emitter& x : {far, near_big, near_small}) list.note(1, x, stats);
        std::vector<re::Emitter> out;
        re::Rank info;
        list.eligible({}, out, &info);
        CHECK("all three are entered", out.size() == 3 && info.given == 3 && info.lamped == 0 && info.merged == 0);
        uint32_t lamped = 0;
        list.eligible({lamp(rl::kTypeSpot, 10.2f)}, out, &info);
        lamped = info.lamped;
        CHECK("the bulb with a game lamp 0.2 m off is left out and counted", out.size() == 2 && lamped == 1);
        re::List panes;
        panes.note(1, at(10.0f, 1.0f, 0, re::kPane), stats);
        panes.eligible({lamp(rl::kTypeSpot, 10.2f)}, out, &info);
        CHECK("a pane is not left out for a lamp near its centre", out.size() == 1 && info.lamped == 0);
        re::List small_cap;
        small_cap.cap = 2;
        CHECK("the list holds what its cap says (the grid's capacity)", small_cap.note(1, far, stats) == re::kTaken && small_cap.note(1, near_big, stats) == re::kTaken && small_cap.note(1, near_small, stats) == re::kCapped);
    }
    // the glass and its bulb: one lantern, one light
    {
        re::List list;
        re::Stats stats;
        re::Emitter glass;
        glass.kind = re::kGlass, glass.place[0] = 10.0f, glass.place[1] = 100.0f, glass.place[2] = 20.0f, glass.radius = 0.2f, glass.bound = 0.2f, glass.stop = 0.2f, glass.colour[0] = 3.0f, glass.range = 6.0f;
        glass.textured = true, glass.key = re::key_of(glass.place, re::kGlass);
        re::Emitter bulb_in = at(10.05f, 14.0f), bulb_out = at(12.0f, 14.0f), lonely = at(30.0f, 1.0f, 0, re::kGlass);
        for (re::Emitter* x : {&bulb_in, &bulb_out}) x->place[1] = 100.0f, x->place[2] = 20.0f, x->key = re::key_of(x->place, re::kBulb), x->range = 8.0f;
        lonely.bound = lonely.stop = 0.3f, lonely.place[1] = 100.0f, lonely.key = re::key_of(lonely.place, re::kGlass);
        for (const re::Emitter& x : {glass, bulb_in, bulb_out, lonely}) list.note(1, x, stats);
        std::vector<re::Row> rows;
        const re::Rank r = list.rank({}, rows);
        CHECK("four held, the glass merged into its bulb: three entered", rows.size() == 4 && r.given == 3 && r.merged == 1);
        const re::Row* g = nullptr, *b_in = nullptr, *b_out = nullptr;
        for (const re::Row& row : rows) {
            if (row.e.key == glass.key) g = &row;
            if (row.e.key == bulb_in.key) b_in = &row;
            if (row.e.key == bulb_out.key) b_out = &row;
        }
        CHECK("the glass is merged, into the bulb inside it", g && g->fate == re::Fate::kMerged && g->e.absorbed == bulb_in.key);
        CHECK("the bulb inside stands for the lantern, its ray outside the glass; the other bulb's is its own", b_in && b_in->fate == re::Fate::kGiven && near(b_in->e.stop, 0.2f) && b_out && b_out->e.stop == 0.0f);
        bool alone = false;
        for (const re::Row& row : rows) alone = alone || (row.e.key == lonely.key && row.fate == re::Fate::kGiven);
        CHECK("a glass with no bulb stands alone", alone);
        std::vector<re::Emitter> out;
        list.eligible({}, out);
        CHECK("the eligible lights have no merged glass", out.size() == 3);
        for (const re::Emitter& x : out) CHECK("the lonely glass is given, the merged one is not", x.key != glass.key);
        // the stop reaches the record
        CHECK("the bulb's record carries the stop", near(re::gpu_light(b_in->e).quad[1], 0.2f) && re::gpu_light(b_in->e).quad[2] == 1.0f);
        CHECK("the lamps picture's stop: the radius or the bounds, and the margin", near(rs::emitter_stop(0.15f, 0.15f, 0.2f), 0.3f) && near(rs::emitter_stop(0.15f, 0.3f, 0.2f), 0.4f) && near(rs::emitter_stop(0.15f, 0.01f, 0.0f), 0.15f));
        // two layers of one glass: the stronger stands
        re::List layers;
        re::Emitter l1 = glass, l2 = glass;
        l2.place[0] += 0.01f, l2.colour[0] = 1.0f, l2.key = l2.key + 1;
        layers.note(1, l1, stats), layers.note(1, l2, stats);
        std::vector<re::Row> rr;
        const re::Rank r2 = layers.rank({}, rr);
        CHECK("two glasses of one place are one: the stronger", r2.given == 1 && r2.merged == 1 && rr[0].e.colour[0] == 3.0f);
        // a game lamp inside the glass's reach leaves the glass out
        re::List lamped_list;
        lamped_list.note(1, glass, stats);
        const rl::Lamp near_lamp = lamp(rl::kTypeSpot, 10.5f, 100.0f, 20.0f);   // (0.5 m from the centre: within kLampMatch)
        lamped_list.eligible({near_lamp}, out);
        CHECK("a glass with a game lamp 0.5 m off is left out", out.empty());
    }
    // the log's words
    {
        re::Row row;
        row.e = at(1.0f, 5.0f);
        row.e.program = 0x38cdd9d8563b16ebull, row.strength = 0.25f, row.fate = re::Fate::kGiven;
        const std::string line = re::format_light(7, row);
        CHECK("a light's line", line.find("light 7 kind=bulb prog=38cdd9d8563b16eb place=1.000,0.000,0.000") != std::string::npos && line.find("gpu=yes (in the grid)") != std::string::npos && line.find("src=game") != std::string::npos);
        row.e.kind = re::kGlass, row.e.textured = true, row.e.absorbed = 0xabcull, row.fate = re::Fate::kMerged;
        const std::string g = re::format_light(8, row);
        CHECK("a glass's line", g.find("kind=glass") != std::string::npos && g.find("src=texture-share") != std::string::npos && g.find("gpu=no (merged)") != std::string::npos && g.find("merged-into=0000000000000abc") != std::string::npos);
        re::ProgramTable table;
        table.add(0xaaull, "bulb", re::kTaken, true);
        table.add(0xaaull, "bulb", re::kTaken, false, true);
        table.add(0xaaull, "bulb", re::kDim);
        table.add(0xbbull, "glow", re::kShape);
        table.add(0xbbull, "glow", re::kShape);
        table.add(0xbbull, "glow", re::kPending);
        CHECK("two programs, counted", table.rows().size() == 2 && table.rows()[0].looked == 3 && table.rows()[0].taken == 2 && table.rows()[0].fresh == 1 && table.rows()[0].merged == 1 &&
              table.rows()[1].refused[re::kShape] == 2 && table.rows()[1].refused[re::kPending] == 1);
        const std::string p0 = re::format_program(table.rows()[0]), p1 = re::format_program(table.rows()[1]);
        CHECK("the program's line", p0.find("program 00000000000000aa (bulb): 3 draws, 2 gave a light (1 new, 1 merged") != std::string::npos && p0.find("dim 1") != std::string::npos &&
              p1.find("shape 2") != std::string::npos && p1.find("program not read yet 1") != std::string::npos);
        for (uint64_t k = 0; k < 100; k++) table.add(1000 + k, "glow", re::kShape);
        CHECK("the table is bounded: 48 rows, the 54 draws beyond them counted", table.rows().size() == re::ProgramTable::kRows && table.dropped() == 100 - (re::ProgramTable::kRows - 2));
        CHECK("the list switch", re::list_every_from(nullptr) == 0 && re::list_every_from("") == 0 && re::list_every_from("60") == 60 && re::list_every_from("x") == 0 && re::list_every_from("-3") == 0 &&
              re::list_due(60, 120) && !re::list_due(60, 121) && !re::list_due(0, 120));
        CHECK("RX_VK_RT_GLOW", re::glow_from(nullptr) == 11 && re::glow_from("family") == 8 && re::glow_from("solid") == 1 && re::glow_from("view") == 3 && re::glow_from("residue") == 15 && re::glow_from("none") == 0 && re::glow_from("x") == 11);
        // #727's glow family: slot 203 of the Market at night: intensity 1, power 0.08, radius 0.02, colour (0.9686, 0.7749, 0.05812) in the log is intensity * power / radius^2 * falloff * 0.5 * c
        {
            const float point[3] = {0, 0, 0};
            std::vector<float> pts = {0.01f, 0, 0, 0.04f, 0, 0};   // (one vertex inside the radius: 1; one at twice it: 1/4)
            CHECK("the falloff is the mean of min(1, (r/d)^2)", near(re::glow_falloff(pts, 0.02f, point), 0.625f) && re::glow_falloff({}, 0.02f, point) < 0.0f);
            CHECK("the glow's colour as emission_note has it", near(re::glow_scale(1.0f, 0.08f, 0.02f, 0.01937f, 1.0f), 1.0f * 0.08f / 0.0004f * 0.01937f * 0.5f, 1e-4f) && re::glow_scale(1, 1000, 0.01f, 1, 1) == 1000.0f);
        }
    }
    // islands: a batched draw of three lanterns is three shapes
    {
        std::vector<float> world;
        const auto octa = [&](float cx, float cy, float cz, float h) {
            const float v[6][3] = {{cx + h, cy, cz}, {cx - h, cy, cz}, {cx, cy + h, cz}, {cx, cy - h, cz}, {cx, cy, cz + h}, {cx, cy, cz - h}};
            const int ft[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
            for (const auto& tri : ft)
                for (int k = 0; k < 3; k++) world.insert(world.end(), v[tri[k]], v[tri[k]] + 3);
        };
        octa(0, 100, 0, 0.1f), octa(0.7f, 100, 0, 0.12f), octa(3.0f, 101, 2.0f, 0.1f);
        std::vector<uint32_t> of;
        CHECK("three lanterns, three islands, 8 triangles each", re::split_islands(world, of) == 3 && of.size() == 24 && of[0] == 0 && of[7] == 0 && of[8] == 1 && of[16] == 2 && of[23] == 2);
        const std::vector<re::PaneDraw> shapes = re::island_shapes(world, true);
        CHECK("their bounds: centre and radius", shapes.size() == 3 && near(shapes[0].bound_centre[1], 100.0f) && near(shapes[0].bound_radius, 0.1f) && near(shapes[1].bound_centre[0], 0.7f) &&
              near(shapes[1].bound_radius, 0.12f) && near(shapes[2].bound_centre[2], 2.0f) && shapes[1].surface.tris == 8);
        // touching lanterns (a chain sharing a vertex place) are one island
        std::vector<float> chain;
        world.swap(chain);
        octa(0, 100, 0, 0.1f), octa(0.2f, 100, 0, 0.1f);
        CHECK("lanterns that share a vertex are one island", re::split_islands(world, of) == 1);
        // an island's glass: taken as a glass by make_pane, each with its place
        re::Tuning tu;
        tu.on = true;
        const float eye0[3] = {0, 100, 5};
        re::Emitter ea, eb;
        re::PaneDraw pa = shapes[0], pb = shapes[1];
        for (float* rgb : {pa.rgb, pb.rgb}) rgb[0] = rgb[1] = rgb[2] = 4.0f;
        CHECK("each island is its own glass at its own bounds", re::make_pane(pa, tu, eye0, 0xa1c74226a51fb7ceull, ea) == re::kTaken && re::make_pane(pb, tu, eye0, 0xa1c74226a51fb7ceull, eb) == re::kTaken &&
              ea.kind == re::kGlass && eb.kind == re::kGlass && ea.key != eb.key && near(eb.place[0], 0.7f) && near(eb.stop, 0.12f));
    }
    // a lantern's glass as several flat islands (one a side) is ONE shape when they touch: a cube of 0.2 m made of six separate squares (their corners are not welded: each square has
    // its own vertices a hair apart), a window of two fields in one plane, and a lantern 0.7 m away that stays its own
    {
        std::vector<float> world;
        const auto quad = [&](const float o[3], const float u[3], const float v[3]) {
            const float p[4][3] = {{o[0], o[1], o[2]}, {o[0] + u[0], o[1] + u[1], o[2] + u[2]}, {o[0] + u[0] + v[0], o[1] + u[1] + v[1], o[2] + u[2] + v[2]}, {o[0] + v[0], o[1] + v[1], o[2] + v[2]}};
            for (const int k : {0, 1, 2, 0, 2, 3}) world.insert(world.end(), p[k], p[k] + 3);
        };
        const auto cube = [&](float x, float y, float z, float h) {   // (six sides with outward counter-clockwise windings, 5 mm apart: separate islands)
            const float g = 0.005f, s2 = 2 * h - 2 * g;
            const float ex[3] = {s2, 0, 0}, ey[3] = {0, s2, 0}, ez[3] = {0, 0, s2}, nx[3] = {-s2, 0, 0}, nz[3] = {0, 0, -s2};
            const float o_front[3] = {x - h + g, y - h + g, z + h}, o_back[3] = {x + h - g, y - h + g, z - h}, o_left[3] = {x - h, y - h + g, z - h + g}, o_right[3] = {x + h, y - h + g, z + h - g},
                        o_top[3] = {x - h + g, y + h, z + h - g}, o_bottom[3] = {x - h + g, y - h, z - h + g};
            quad(o_front, ex, ey), quad(o_back, nx, ey), quad(o_left, ez, ey), quad(o_right, nz, ey), quad(o_top, ex, nz), quad(o_bottom, ex, ez);
        };
        cube(0, 100, 0, 0.1f), cube(0.7f, 100, 0, 0.1f);
        std::vector<uint32_t> of;
        CHECK("twelve squares: twelve islands (nothing is welded)", re::split_islands(world, of) == 12);
        const std::vector<re::PaneDraw> none = re::island_shapes(world, true, 0.0f), grouped = re::island_shapes(world, true, 0.5f);
        CHECK("without grouping 12 shapes, with it 2: one a lantern", none.size() == 12 && grouped.size() == 2 && grouped[0].pieces == 6 && grouped[1].pieces == 6);
        CHECK("a group's bounds are the cube's: centre and the corner's distance", near(grouped[0].bound_centre[1], 100.0f) && near(grouped[0].bound_radius, 0.1f * std::sqrt(3.0f), 2e-2f) &&
              near(grouped[1].bound_centre[0], 0.7f, 2e-2f) && grouped[0].surface.tris == 12);
        const float norm = std::sqrt(grouped[0].surface.sum[0] * grouped[0].surface.sum[0] + grouped[0].surface.sum[1] * grouped[0].surface.sum[1] + grouped[0].surface.sum[2] * grouped[0].surface.sum[2]);
        CHECK("its normals cancel: closed", norm / grouped[0].surface.area < 0.05f && grouped[0].surface.area > 0.2f);
        re::Tuning tu;
        tu.on = true;
        const float eye0[3] = {0, 100, 5};
        re::PaneDraw pg = grouped[0];
        pg.rgb[0] = pg.rgb[1] = pg.rgb[2] = 4.0f;
        re::Emitter eg;
        CHECK("the group is ONE glass light at the group's centre with its bounds", re::make_pane(pg, tu, eye0, 1, eg) == re::kTaken && eg.kind == re::kGlass && eg.pieces == 6 && near(eg.place[1], 100.0f) &&
              near(eg.stop, pg.bound_radius));
        // a window of two fields in one plane: one pane over the group's extent
        world.clear();
        const float o1[3] = {0, 100, 0}, o2[3] = {0.62f, 100, 0}, ux[3] = {0.6f, 0, 0}, vy[3] = {0, 0.5f, 0};
        quad(o1, ux, vy), quad(o2, ux, vy);
        const std::vector<re::PaneDraw> win = re::island_shapes(world, true, 0.5f);
        re::Emitter ew;
        re::PaneDraw pw = win.empty() ? re::PaneDraw{} : win[0];
        pw.rgb[0] = pw.rgb[1] = pw.rgb[2] = 4.0f;
        CHECK("two fields of a window are one pane over both", win.size() == 1 && win[0].pieces == 2 && near(win[0].surface.area, 0.6f, 1e-3f) && re::make_pane(pw, tu, eye0, 1, ew) == re::kTaken && ew.flat &&
              ew.kind == re::kPane && near(ew.place[0], 0.61f, 2e-2f));
        // far islands are not grouped
        world.clear();
        quad(o1, ux, vy);
        const float far_o[3] = {5, 100, 0};
        quad(far_o, ux, vy);
        CHECK("islands 5 m apart stay two", re::island_shapes(world, true, 0.5f).size() == 2);
        // the reasons a shape is refused
        re::PaneDraw big = pw;
        big.surface.area = 500.0f;
        re::Emitter er;
        CHECK("an area over 400 m2", re::make_pane(big, tu, eye0, 1, er) == re::kShapeLarge);
        big = pw;
        big.surface.tris = 2000;
        CHECK("over 1024 triangles", re::make_pane(big, tu, eye0, 1, er) == re::kShapeTris);
        re::ProgramTable tab;
        tab.add(0xa1ull, "glow", re::kShapeArea);
        tab.add(0xa1ull, "glow", re::kShapeArea);
        tab.example(0xa1ull, re::kShapeArea, "area 0.0123 m2, bounds radius 0.080 m");
        tab.example(0xa1ull, re::kShapeLarge, "ignored: one example a program");
        const std::string line = re::format_program(tab.rows()[0]);
        CHECK("the table's row names the rule and one example", line.find("shape: area under the glass minimum (0.02 m2) 2") != std::string::npos &&
              line.find("; e.g. shape: area under the glass minimum (0.02 m2): area 0.0123 m2, bounds radius 0.080 m") != std::string::npos && line.find("ignored") == std::string::npos);
        re::Row row;
        row.e.kind = re::kGlass, row.e.shown[0] = 2.5f, row.e.pieces = 6, row.e.groups = 4;
        CHECK("a light's line has its folded colour and islands", re::format_light(1, row).find("shown=2.5,0,0 islands=6/4") != std::string::npos);
        CHECK("RX_VK_RT_ISLAND_GAP", near(re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr).island_gap, 0.5f) &&
              near(re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "1.5").island_gap, 1.5f) &&
              re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0").island_gap == 0.0f);
    }
    // the marks of the Lamps picture
    {
        const float dir[3] = {0, 0, -1}, angle = 0.001f;   // (a pixel of a milliradian)
        const float on_axis[3] = {0, 0, -10}, five[3] = {0.049f, 0, -10}, six[3] = {0.06f, 0, -10}, behind[3] = {0, 0, 10}, at_eye[3] = {0, 0, 0};
        CHECK("a light on the ray is marked", rs::mark_hits(on_axis, dir, angle));
        CHECK("5 pixels off at 10 m is 5 cm: still", rs::mark_hits(five, dir, angle));
        CHECK("6 cm: not", !rs::mark_hits(six, dir, angle));
        CHECK("behind the camera or at it, not", !rs::mark_hits(behind, dir, angle) && !rs::mark_hits(at_eye, dir, angle));
        float c[3];
        rs::mark_colour(3, c);
        CHECK("a glass is magenta, bright", c[0] == rs::kMarkValue && c[1] == 0.0f && c[2] == rs::kMarkValue);
        rs::mark_colour(4, c);
        CHECK("a window is yellow, bright", c[0] == rs::kMarkValue && c[1] == rs::kMarkValue && c[2] == 0.0f);
        rs::mark_colour(9, c);
        CHECK("an unknown kind is white", c[0] == c[1] && c[1] == c[2]);
        CHECK("the shader's flags with marks", rs::lamp_flags(0, rs::kShowAll, true) == 8 && rs::lamp_flags(1, rs::kShowEmitters, true) == 13);
    }

    // the game's lamps' list is the buffer's short global list
    {
        std::vector<rl::GpuLight> v(70);
        std::vector<uint8_t> bytes;
        CHECK("the buffer holds 64 records at most", rl::gpu_bytes_of(v, bytes) == 64 && bytes.size() == rl::kGpuHeadBytes + 64 * sizeof(rl::GpuLight));
    }

    // the live gain (rt_emitter_gain.h): a light is made without it, and the passes get its colour times the gain and nothing else; the same lights are given at any gain
    {
        re::Tuning one, twice;
        twice.gain = 2.0f;   // (the row's start: no light is made with it)
        const re::BulbDraw b = bulb(0.4f, 0.3f, 0.2f);
        re::Emitter made1, made2;
        CHECK("a bulb made", re::make_bulb(b, one, nullptr, 7, made1) == re::kTaken && re::make_bulb(b, twice, nullptr, 7, made2) == re::kTaken);
        CHECK("the switch's gain changes nothing of the making", made1.colour[0] == made2.colour[0] && made1.range == made2.range && made1.radius == made2.radius);
        re::Emitter live = made1;
        re::apply_gain(live, 0.25f);
        CHECK("the colour is the gain's times it", near(live.colour[0], 0.25f * made1.colour[0]) && near(live.colour[2], 0.25f * made1.colour[2]));
        CHECK("range, radius, place and kind stay", live.range == made1.range && live.radius == made1.radius && live.place[0] == made1.place[0] && live.kind == made1.kind);
    }

    // the switches
    {
        const auto tune = [](bool lights, const char* on, const char* gain = nullptr, const char* cutoff = nullptr, const char* range = nullptr, const char* keep = nullptr,
                             const char* max = nullptr, const char* radius = nullptr, const char* share = nullptr, const char* panes = nullptr) {
            return re::tuning_from(lights, on, gain, cutoff, range, keep, max, radius, share, panes);
        };
        CHECK("off without the lamp list", !tune(false, nullptr).on && !tune(false, "1").on);
        CHECK("on by default with it", tune(true, nullptr).on && tune(true, "").on);
        CHECK("RX_VK_RT_EMITTERS=0 and 1", !tune(true, "0").on && tune(true, "1").on);
        CHECK("the panes' switches: on, with half the colour", tune(true, nullptr).panes && near(tune(true, nullptr).pane_share, 0.5f) && !tune(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0").panes &&
              near(tune(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "0.25").pane_share, 0.25f) && near(tune(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "-1").pane_share, 0.5f));
        const re::Tuning u = tune(true, nullptr, "2.5", "0.1", "12", "60", "40", "0.2");
        CHECK("the numbers", near(u.gain, 2.5f) && near(u.cutoff, 0.1f) && near(u.range_max, 12.0f) && u.keep == 60 && near(u.colour_max, 40.0f) && near(u.bulb_radius, 0.2f));
        const re::Tuning bad = tune(true, nullptr, "-1", "0", "nan", "x", "0", "9");
        CHECK("bad numbers leave the defaults", near(bad.gain, rt::gain_of(rt::kGainDefaultStep)) && near(bad.gain, 0.3277f, 1e-3f) && near(bad.cutoff, 0.02f) && near(bad.range_max, 30.0f) && bad.keep == 0 && near(bad.colour_max, 100.0f) &&
              near(bad.bulb_radius, 0.15f));
        CHECK("RX_VK_RT_SHOW_LAMPS", rs::lamp_filter_from(nullptr) == rs::kShowAll && rs::lamp_filter_from("all") == rs::kShowAll && rs::lamp_filter_from("game") == rs::kShowGame &&
              rs::lamp_filter_from("emitters") == rs::kShowEmitters && rs::lamp_filter_from("Game") == rs::kShowAll && rs::lamp_filter_from("") == rs::kShowAll);
        CHECK("what each filter leaves out", !rs::lamp_skipped(rs::kShowAll, true) && !rs::lamp_skipped(rs::kShowAll, false) && rs::lamp_skipped(rs::kShowGame, true) &&
              !rs::lamp_skipped(rs::kShowGame, false) && !rs::lamp_skipped(rs::kShowEmitters, true) && rs::lamp_skipped(rs::kShowEmitters, false));
        CHECK("the shader's flags", rs::lamp_flags(0, rs::kShowAll) == 0 && rs::lamp_flags(1, rs::kShowAll) == 1 && rs::lamp_flags(0, rs::kShowGame) == 2 && rs::lamp_flags(1, rs::kShowEmitters) == 5);
        CHECK("our light's ray stops at its radius and the margin, the lamp shadows' stop at least", near(rs::emitter_stop(0.15f, 0.2f), 0.3f) && near(rs::emitter_stop(0.15f, 0.01f), 0.15f));
    }

    // the particle route: every program of the first torch run's census (play-1117-154616) through the rules, as the run read it
    {
        struct Case {
            const char* name;
            uint64_t program;
            int src, dst;
            uint32_t fragment;   // (0 unlit, 1 unlit but screen-dependent, 2 lit, 3 not read yet, 4 no texture)
            bool layout;
            uint32_t read, live;
            float place[3], spread, scale;
            re::Verdict verdict;
        };
        const float navi[3] = {-10.082f, 80.089f, -5.451f};
        const Case cases[] = {
            {"the torch's heat haze (a2debe06): a refraction of the scene behind it, no emission: not a flame", 0xa2debe06673a442cull, 5, 6, 1, true, 1, 1, {-12.875f, 80.5f, -10.452f}, 0, 1.1f, re::kFlameHaze},
            {"the torch's flip-book puffs (f3d0fe92): the same fragment stage as the stick's flame: four read, two live a few centimetres apart", 0xf3d0fe92d13a5590ull, 5, 6, 1, true, 4, 2, {-12.87f, 80.75f, -10.45f}, 0.05f, 0.15f, re::kTaken},
            {"Navi's trail: alpha, unlit, not the flip-book family: no emission", 0x0948a49a3c3068a8ull, 5, 6, 1, true, 1, 1, {-10.082f, 80.089f, -5.451f}, 0, 0, re::kFlameHaze},
            {"Navi's sparkle: additive, unlit, not the flip-book family", 0x402f575872a22079ull, 5, 2, 1, true, 1, 1, {-10.082f, 80.089f, -5.451f}, 0, 0.13f, re::kFlameHaze},
            {"Navi's body: additive, lit", 0x2b37a33d189014a8ull, 5, 2, 2, true, 1, 1, {-10.082f, 80.089f, -5.451f}, 0, 1.0f, re::kFlameLit},
            {"Navi's glow: additive, lit", 0x763d007f5cfd92e2ull, 5, 2, 2, true, 1, 1, {-10.082f, 80.089f, -5.451f}, 0, 1.0f, re::kFlameLit},
            {"the stick's embers: additive, lit, 300 instances", 0xf237d57dcbf8a629ull, 5, 2, 2, true, 8, 8, {-14.0f, 80.0f, -4.0f}, 2.5f, 0.04f, re::kFlameLit},
            {"dust and smoke: alpha, lit", 0x3cc8ae83f4c5331dull, 5, 6, 2, true, 1, 1, {-16.4f, 77.6f, -11.8f}, 0, 1.0f, re::kFlameLit},
            {"a lit alpha mesh with no instance table (webs, foliage)", 0x6c7aac9866d4e203ull, 5, 6, 2, false, 0, 0, {0, 0, 0}, 0, 0, re::kFlameLit},
            {"unlit, two instance tables: no layout", 0xe31ca431fb51e73bull, 5, 6, 1, false, 0, 0, {0, 0, 0}, 0, 0, re::kFlameLayout},
            {"unlit particles spread over 3.7 m (footsteps' dust)", 0x8fe5591da551b78aull, 5, 6, 1, true, 3, 3, {-15.5f, 79.2f, 2.0f}, 3.7f, 0.1f, re::kFlameSpread},
            {"a program not read yet", 0x042fa7fe5b176dc8ull, 5, 2, 3, true, 0, 0, {0, 0, 0}, 0, 0, re::kPending},
            {"a record slot unused: no live particle", 0xa4a3398ee4462139ull, 5, 6, 1, true, 4, 0, {0, 0, 0}, 0, 0, re::kFlameLive},
        };
        re::Tuning t = re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        const float eye[3] = {-10, 81, -2};
        for (const Case& c : cases) {
            re::ParticleDraw d;
            d.blended = d.depth_test = true, d.depth_write = false, d.src = c.src, d.dst = c.dst, d.fragment = c.fragment, d.layout = c.layout, d.read = c.read, d.live = c.live;
            d.flipbook = c.verdict == re::kTaken || c.verdict == re::kFlameLayout || c.verdict == re::kFlameSpread || c.verdict == re::kFlameLive;
            for (int k = 0; k < 3; k++) d.centre[k] = c.place[k];
            d.spread = c.spread, d.scale = c.scale, d.rgb[0] = 2.0f, d.rgb[1] = 1.2f, d.rgb[2] = 0.6f, d.alpha = 0.9f;
            re::Emitter e;
            const re::Verdict v = re::make_particle_flame(d, t, eye, c.program, 1, e);
            if (v != c.verdict) std::fprintf(stderr, "case %s: got %s\n", c.name, re::verdict_name(v));
            CHECK(c.name, v == c.verdict);
            if (v == re::kTaken) CHECK("a taken particle flame is a flame, a particle, at the live centre, with the coverage", e.flame && e.particle && near(e.place[0], c.place[0]) && e.colour[0] > 0.0f && e.colour[0] <= 2.0f * 0.9f * re::kFlameCoverage + 1e-4f);
        }
        re::ParticleDraw off;
        off.flipbook = true, off.blended = off.depth_test = true, off.depth_write = false, off.src = 5, off.dst = 6, off.fragment = 1, off.layout = true, off.read = off.live = 1, off.rgb[0] = 2, off.rgb[1] = 1, off.rgb[2] = 0.5f;
        re::Emitter e;
        CHECK("flames=0 tells the candidate and does not take it", re::make_particle_flame(off, t, eye, 1, 0, e) == re::kFlameOff && e.particle);
        off.depth_write = true;
        CHECK("a draw that writes depth is no flame", re::make_particle_flame(off, t, eye, 1, 1, e) == re::kFlameDepth);
        off.depth_write = false, off.rgb[0] = 0.5f, off.rgb[1] = 1.0f, off.rgb[2] = 2.0f;
        CHECK("a clearly blue tint is not warm, any hue takes it", re::make_particle_flame(off, t, eye, 1, 1, e) == re::kFlameHue && re::make_particle_flame(off, t, eye, 1, 2, e) == re::kTaken);
        off.rgb[0] = off.rgb[1] = off.rgb[2] = 1.0f;
        CHECK("a white tint (the hue is in the texture) is taken", re::make_particle_flame(off, t, eye, 1, 1, e) == re::kTaken);
        // the fairy's lamp leaves Navi's system out of the lights, the torch stays; the torch's body and embers are one light
        rl::Lamp fairy;
        fairy.type = rl::kTypeFairy, fairy.place[0] = -10.1f, fairy.place[1] = 80.1f, fairy.place[2] = -5.45f;
        re::ParticleDraw nd;
        nd.flipbook = true, nd.blended = nd.depth_test = true, nd.depth_write = false, nd.src = 5, nd.dst = 6, nd.fragment = 1, nd.layout = true, nd.read = nd.live = 1, nd.rgb[0] = 2, nd.rgb[1] = 1, nd.rgb[2] = 0.5f;
        for (int k = 0; k < 3; k++) nd.centre[k] = navi[k];
        re::Emitter nav, body, embers;
        re::make_particle_flame(nd, t, eye, 11, 1, nav);
        for (const Case& c : {cases[0], cases[1]}) {
            re::ParticleDraw d = nd;
            for (int k = 0; k < 3; k++) d.centre[k] = c.place[k];
            d.spread = c.spread, d.scale = c.scale;
            re::make_particle_flame(d, t, eye, c.program, 1, c.program == cases[0].program ? body : embers);
        }
        re::List list;
        re::Stats stats;
        list.note(1, nav, stats), list.note(1, body, stats), list.note(1, embers, stats);
        std::vector<re::Emitter> out;
        re::Rank rank;
        list.eligible({fairy}, out, &rank);
        CHECK("Navi's system is left out (her lamp is there), the torch's two systems are two lights: nothing is merged", out.size() == 2 && rank.lamped == 1 && rank.merged == 0);
        list.eligible({}, out, &rank);
        CHECK("with no fairy's lamp Navi's system would be a light: the rule is the lamp's, and told", out.size() == 3);
    }
    // the flip-book family: a refraction program is no flame, a quad of a few centimetres is a spark
    {
        re::Tuning t = re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        const float eye[3] = {0, 1, 3};
        re::ParticleDraw d;
        d.blended = d.depth_test = true, d.depth_write = false, d.src = 5, d.dst = 6, d.fragment = 1, d.layout = true, d.read = d.live = 1, d.rgb[0] = 2, d.rgb[1] = 1, d.rgb[2] = 0.5f, d.alpha = 1.0f;
        re::Emitter e;
        CHECK("a fragment stage that is not the family's: haze", re::make_particle_flame(d, t, eye, 1, 1, e) == re::kFlameHaze);
        d.flipbook = true;
        CHECK("the family's, with no size known: a flame", re::make_particle_flame(d, t, eye, 1, 1, e) == re::kTaken);
        d.quad = 0.02f;
        CHECK("quads of 2 cm: sparks, no light", re::make_particle_flame(d, t, eye, 1, 1, e) == re::kFlameSpark);
        d.quad = 0.3f;
        CHECK("quads of 30 cm: a flame", re::make_particle_flame(d, t, eye, 1, 1, e) == re::kTaken);
        CHECK("the family's code is one hash", re::kFlipbookHash == 0x8a601bfcc63d8730ull && std::string(re::verdict_name(re::kFlameHaze)).find("scene behind it") != std::string::npos);
    }
    // a flame exists only while its draw is made: it fades and is let go, a lamp's presence confirms it, embers add nothing of their own, and no two lights stand for one emitter
    {
        re::Tuning t = re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        const float eye[3] = {0, 1, 3};
        const auto flame_at = [&](float x, uint64_t program, bool ember) {
            re::ParticleDraw d;
            d.flipbook = true, d.blended = d.depth_test = true, d.depth_write = false, d.src = 5, d.dst = 6, d.fragment = 1, d.layout = true, d.read = d.live = 1, d.centre[0] = x, d.centre[1] = 1.0f, d.displaced = ember;
            d.rgb[0] = 2.0f, d.rgb[1] = 1.0f, d.rgb[2] = 0.5f, d.alpha = 1.0f, d.scale = 1.1f;
            re::Emitter e;
            re::make_particle_flame(d, t, eye, program, 1, e);
            return e;
        };
        re::Emitter body = flame_at(0.0f, 7, false);
        CHECK("a body is no ember, its proxy gain is the intensity-keeping one", !body.ember && body.proxy_gain > 0.5f && body.proxy_gain < 5.0f && flame_at(0.0f, 8, true).ember);
        re::List list;
        re::Stats stats;
        list.note(10, body, stats);
        std::vector<rl::Lamp> none;
        const auto held = [&](uint64_t frame, const std::vector<rl::Lamp>& lamps) {
            list.age_flames(frame, lamps, stats);
            std::vector<re::Emitter> out;
            list.eligible(lamps, out);
            return out;
        };
        auto out = held(12, none);
        CHECK("drawn two frames ago: whole (a draw skipped for a frame or two does not blink it)", out.size() == 1 && near(out[0].colour[0], body.colour[0]));
        out = held(10 + re::kFlameGrace + 3, none);
        CHECK("not drawn for the grace and three more frames: fading", out.size() == 1 && out[0].colour[0] < body.colour[0] && out[0].colour[0] > 0.0f && near(out[0].colour[0], body.colour[0] * 0.5f, 1e-2f));
        out = held(10 + re::kFlameGrace + re::kFlameFade, none);
        CHECK("gone when the fade is over, and counted", out.empty() && list.size() == 0 && stats.flames_gone == 1);
        // drawn again every third frame: never blinks
        re::List steady;
        re::Stats s2;
        bool whole = true;
        for (uint64_t f = 1; f <= 60; f++) {
            if (f % 3 == 1) steady.note(f, body, s2);
            steady.age_flames(f, none, s2);
            std::vector<re::Emitter> o;
            steady.eligible(none, o);
            whole = whole && o.size() == 1 && near(o[0].colour[0], f == 1 ? body.colour[0] : o[0].colour[0]);
            whole = whole && o[0].colour[0] >= body.colour[0] * 0.99f;
        }
        CHECK("a flame drawn every third frame keeps its whole light", whole && s2.flames_gone == 0);
        // a game lamp where it stood confirms it: kept, never faded, while its draw is out of view; the fairy's lamp does not
        rl::Lamp lamp;
        lamp.type = 0, lamp.place[0] = 0.3f, lamp.place[1] = 1.0f;
        re::List torch;
        re::Stats s3;
        torch.note(1, body, s3);
        torch.flames_beside_lamps = true;   // (the path mode: the game's lamps are not used, a flame beside one is kept)
        out.clear();
        torch.age_flames(500, {lamp}, s3);
        torch.eligible({lamp}, out);
        CHECK("a lamp within a metre keeps a flame not drawn for 500 frames, whole", out.size() == 1 && near(out[0].colour[0], body.colour[0]) && s3.flames_gone == 0);
        rl::Lamp fairy = lamp;
        fairy.type = rl::kTypeFairy;
        torch.age_flames(500, {fairy}, s3);
        CHECK("a fairy's lamp confirms nothing", torch.size() == 0 && s3.flames_gone == 1);
        // (no merge of flames, no easing: each lane of a flame is its own light with its own value; docs: The flame as drawn this frame)
        re::Emitter lane_a = flame_at(0.0f, 7, false), lane_b = flame_at(0.1f, 7, false);
        lane_a.sprite = lane_b.sprite = true, lane_a.key = 101, lane_b.key = 102;
        lane_b.colour[0] = 5.0f;
        re::List lanes;
        re::Stats s4;
        lanes.note(1, lane_a, s4), lanes.note(1, lane_b, s4);
        std::vector<re::Emitter> o2;
        re::Rank rk;
        lanes.eligible({}, o2, &rk);
        CHECK("two lanes 10 cm apart are two lights: nothing is merged", o2.size() == 2 && rk.merged == 0);
        re::Emitter lane_c = lane_a;
        lane_c.colour[0] = 0.3f;
        lanes.note(2, lane_c, s4);
        std::vector<re::Emitter> o3;
        lanes.eligible({}, o3, &rk);
        float held_c = 0;
        for (const re::Emitter& h : o3)
            if (h.key == 101) held_c = h.colour[0];
        CHECK("a value that changes is the new value at once: no easing", near(held_c, 0.3f));
        // the same program within 0.75 m is one flame that moved, even when its draw skipped frames in between (follow)
        re::List moving;
        re::Stats s5;
        moving.note(1, flame_at(0.0f, 7, false), s5);
        moving.note(4, flame_at(0.6f, 7, false), s5);
        CHECK("a flame that moved 0.6 m between two draws is still one light", moving.size() == 1 && s5.flame_follows == 1);
    }
    std::printf("margin %.2f cap %u gpu %u\n", static_cast<double>(rs::kEmitterShadowMargin), re::kCap, rl::kGpuMost);
    std::printf("ok\n");
    // flames: textured unlit additive draws that test depth and do not write it
    {
        const auto flame = [](float r, float g, float b, float x) {
            re::BulbDraw d = bulb(r, g, b, x, 1.0f, 0.0f);
            d.exact = d.alpha_exact = false, d.flame = true, d.depth_test = true, d.depth_write = false, d.mesh = 77;
            d.src = re::kBlendOne, d.dst = re::kBlendOne, d.radius = 0.2f, d.tris = 8;
            return d;
        };
        re::Tuning t = re::tuning_from(true, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        re::Emitter e;
        const float eye[3] = {0, 1, 3};
        CHECK("a warm additive sprite that tests depth is a flame", re::make_flame(flame(8, 4, 1, 0), t, eye, 5, 1, e) == re::kTaken && e.flame && e.kind == re::kBulb && e.mesh == 77 &&
                                                                  near(e.colour[0], 8 * re::kFlameCoverage) && near(e.drawn_radius, 0.2f) && near(e.width, 0.1f) && near(e.height, 0.2f));
        CHECK("off: the candidate is told, not taken", re::make_flame(flame(8, 4, 1, 0), t, eye, 5, 0, e) == re::kFlameOff && e.flame);
        re::BulbDraw d = flame(8, 4, 1, 0);
        d.depth_write = true;
        CHECK("a sprite that writes depth is no flame", re::make_flame(d, t, eye, 5, 1, e) == re::kFlameDepth);
        d = flame(8, 4, 1, 0), d.depth_test = false;
        CHECK("nor one with no depth test (the screen's)", re::make_flame(d, t, eye, 5, 1, e) == re::kFlameDepth);
        d = flame(8, 4, 1, 0), d.src = re::kBlendSrcAlpha, d.dst = re::kBlendOneMinusSrcAlpha;
        CHECK("smoke and dust blend by the inverse of the alpha: no flame", re::make_flame(d, t, eye, 5, 1, e) == re::kFlameBlend);
        CHECK("a blue glow is no flame by warm, any hue takes it", re::make_flame(flame(1, 3, 8, 0), t, eye, 5, 1, e) == re::kFlameHue && re::make_flame(flame(1, 3, 8, 0), t, eye, 5, 2, e) == re::kTaken);
        CHECK("a white glow is no warm flame", re::make_flame(flame(8, 8, 8, 0), t, eye, 5, 1, e) == re::kFlameHue);
        d = flame(8, 4, 1, 0), d.radius = 0.01f;
        CHECK("a spark is too small", re::make_flame(d, t, eye, 5, 1, e) == re::kFlameSize);
        d = flame(8, 4, 1, 0), d.radius = 1.5f;
        CHECK("a halo is too large", re::make_flame(d, t, eye, 5, 1, e) == re::kFlameSize);
        d = flame(8, 4, 1, 0), d.tris = 400;
        CHECK("a mesh of hundreds of triangles is no flame", re::make_flame(d, t, eye, 5, 1, e) == re::kFlameSize);
        CHECK("the verdicts are named", std::string(re::verdict_name(re::kFlameOff)).find("flames=0") != std::string::npos && std::string(re::verdict_name(re::kFlameSize)).find("size") != std::string::npos);

        // the list: a flame that moves keeps its key, and its colour is smoothed
        re::List list;
        re::Stats stats;
        re::Emitter a, b2;
        re::make_flame(flame(10, 5, 1, 0), t, eye, 5, 1, a);
        CHECK("the first draw is new", list.note(1, a, stats) == re::kTaken && list.size() == 1);
        re::make_flame(flame(10, 5, 1, 0.3f), t, eye, 5, 1, b2);
        list.note(2, b2, stats);
        CHECK("moved 30 cm: the same flame", list.size() == 1 && stats.flame_follows == 1 && stats.created == 1);
        re::Emitter far_one;
        re::make_flame(flame(10, 5, 1, 5.0f), t, eye, 5, 1, far_one);
        list.note(2, far_one, stats);
        CHECK("another torch of the same mesh 5 m away is another light", list.size() == 2);
        uint32_t moving = 0;
        CHECK("the status counts the flames and those that moved", list.count_flames(&moving) == 2 && moving == 1);
        std::vector<re::List::FlameRow> rows;
        list.flame_rows(rows);
        CHECK("by program: one row, two flames, one moving, a power", rows.size() == 1 && rows[0].n == 2 && rows[0].moving == 1 && rows[0].power > 0.0f);

        // a flame next to a game lamp: left out as a bulb is, kept for the path mode
        rl::Lamp lamp;
        lamp.place[0] = 0.2f, lamp.place[1] = 1.0f, lamp.place[2] = 0.0f;
        std::vector<rl::Lamp> lamps = {lamp};
        re::List lit;
        re::Stats s3;
        re::Emitter core;
        re::make_flame(flame(10, 5, 1, 0), t, eye, 5, 1, core);
        lit.note(1, core, s3);
        std::vector<re::Emitter> kept;
        lit.eligible(lamps, kept);
        CHECK("by a game lamp (0.2 m): the flame is left out as a bulb is", kept.empty());
        lit.flames_beside_lamps = true;
        lit.eligible(lamps, kept);
        CHECK("with the lamps unused (the path mode): the flame is kept", kept.size() == 1);
        // sprites are lit only while drawn: a bulb drawn in fewer than kAnchorFrames distinct frames has no light when its draw ends; an anchored bulb (a lantern's, drawn in every frame) is kept while unseen
        {
            re::List sprites;
            re::Stats st;
            re::Emitter ember, lantern;
            ember.kind = lantern.kind = re::kBulb;
            lantern.key = 777, lantern.colour[0] = 1.0f;
            for (uint64_t frame = 1; frame <= 100; frame++) {   // (the lantern is drawn all 100 frames; each frame a new ember, at a new place: a new key)
                ember = re::Emitter{};
                ember.kind = re::kBulb, ember.key = 1000 + frame, ember.colour[0] = 3.0f, ember.place[0] = static_cast<float>(frame) * 0.2f;
                sprites.note(frame, ember, st), sprites.note(frame, lantern, st);
                sprites.drop_sprites(frame, st);
                CHECK("while the ember is drawn its light exists, and the lantern's", sprites.size() == 2 || frame == 1 ? sprites.size() >= 1 : sprites.size() == 2);
            }
            CHECK("100 frames of embers: each was dropped with its draw (99 of them: the last is drawn now)", st.sprites_dropped == 99 && sprites.size() == 2);
            sprites.drop_sprites(101, st);   // (the last ember's draw has ended)
            CHECK("the last ember is gone, the lantern is kept", sprites.size() == 1 && st.sprites_dropped == 100);
            CHECK("the lantern, drawn in 100 frames, is anchored: kept while unseen for good", [&] { sprites.drop_sprites(1000, st); return sprites.size() == 1; }());
            re::List brief;
            re::Stats st2;
            lantern.key = 888;
            for (uint64_t frame = 1; frame <= 10; frame++) brief.note(frame, lantern, st2);
            brief.drop_sprites(20, st2);
            CHECK("a bulb drawn in only ten frames is a sprite's: no light when its draw ends", brief.size() == 0 && st2.sprites_dropped == 1);
        }
        // the control file's words
        re::Live live;
        CHECK("flames is not asked until written (-1: the path mode's default, 1, else 0)", live.flames == -1 && !live.flame_lamp);
        CHECK("the words are the lights'", re::apply_live_text("flames=1 flamelamp=1", live) && live.flames == 1 && live.flame_lamp);
        re::apply_live_text("flames=2", live);
        CHECK("flames=2: every hue", live.flames == 2);
        re::apply_live_text("flames=9", live);
        CHECK("a bad value is off", live.flames == 0);
    }
    return 0;
}
