// The emitter lights' rules (gpu/vk/rt_emitters_policy.h, and the Lamps picture's own in gpu/vk/rt_show_policy.h) run on numbers read from the census logs
// (work/rt/runs/emit-*): which unlit draws are lanterns' bulbs and why others are refused, the blend's weight, the light's colour, radius and range worked by
// hand, a game lamp near a bulb, the list (dedupe by place, values carried from frame to frame, the cap, ageing, the area's end, the pick for a camera), the
// share of the passes' list with the game's lamps, the record the passes read and the switches. tests/test_rt_emitters.py builds and runs this. No Vulkan,
// no game.
#include "../gpu/vk/rt_emitters_policy.h"
#include "../gpu/vk/rt_show_policy.h"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emitters;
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
        CHECK("the gain doubles the colour", re::make_bulb(bulb(1, 0.5f, 0.2f), t, eye, 1, e) == re::kTaken && near(e.colour[0], 2.0f));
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
        CHECK("its radius is the disc of that area", near(e.radius, std::sqrt(1.0f / 3.14159265f), 1e-3f));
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
        CHECK("a surface of a few square centimetres is no window", re::make_pane(tiny, t, eye, 1, e2) == re::kShape);
        CHECK("with no surface (the draw was not an indexed triangle list), none", re::make_pane(re::PaneDraw{}, t, eye, 1, e2) == re::kShape);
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
        CHECK("a closed object is a sphere", re::make_pane(cube, t, eye, 1, e2) == re::kTaken && !e2.flat && re::gpu_light(e2).type == rl::kTypeSphere);
        CHECK("of the same area, colour pi L: the far field C R^2 = L A / 4", near(e2.radius, std::sqrt(6.0f / (4.0f * 3.14159265f)), 1e-3f) && near(e2.colour[0], 3.14159265f * 0.5f, 1e-3f) &&
              near(e2.colour[0] * e2.radius * e2.radius, 0.5f * 6.0f / 4.0f, 1e-3f));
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
        CHECK("beyond the cap is refused", full.note(1, at(1000.0f, 1.0f), fs) == re::kCapped && full.size() == re::kCap);
        CHECK("a light that is there still updates", full.note(2, at(5.0f, 9.0f), fs) == re::kTaken && full.size() == re::kCap);
        full.clear();
        CHECK("room comes back with the area's end", full.note(400, at(1000.0f, 1.0f), fs) == re::kTaken);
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

    // the pick: the nearest to the camera's reach first; the bulbs with a game lamp left out
    {
        re::List list;
        re::Stats stats;
        re::Emitter far = at(50.0f, 1.0f), near_big = at(10.0f, 1.0f), near_small = at(4.0f, 1.0f);
        far.range = 1.0f, near_big.range = 20.0f, near_small.range = 1.0f;   // (the eye at 0: 49 outside, 0 inside, 3 outside)
        for (const re::Emitter& x : {far, near_big, near_small}) list.note(1, x, stats);
        std::vector<re::Emitter> out;
        list.pick(eye, 2, {}, out);
        CHECK("the pick is by reach, then distance", out.size() == 2 && out[0].place[0] == 10.0f && out[1].place[0] == 4.0f);
        list.pick(eye, 10, {}, out);
        CHECK("at most what there is", out.size() == 3 && out[2].place[0] == 50.0f);
        list.pick(eye, 0, {}, out);
        CHECK("no slots, none", out.empty());
        uint32_t lamped = 0;
        list.pick(eye, 10, {lamp(rl::kTypeSpot, 10.2f)}, out, &lamped);
        CHECK("the bulb with a game lamp 0.2 m off is left out and counted", out.size() == 2 && lamped == 1 && out[0].place[0] == 4.0f);
        re::List panes;
        panes.note(1, at(10.0f, 1.0f, 0, re::kPane), stats);
        panes.pick(eye, 10, {lamp(rl::kTypeSpot, 10.2f)}, out, &lamped);
        CHECK("a pane is not left out for a lamp near its centre", out.size() == 1 && lamped == 0);
    }

    // the passes' list shared with the game's lamps
    {
        const auto p1 = re::plan(3, 10), p2 = re::plan(64, 40), p3 = re::plan(60, 5), p4 = re::plan(10, 100), p5 = re::plan(0, 0), p6 = re::plan(80, 0);
        CHECK("room for both", p1.game == 3 && p1.emitters == 10);
        CHECK("the game's lamps give way to a reserve", p2.game == 48 && p2.emitters == 16);
        CHECK("few of ours, all of them", p3.emitters == 5 && p3.game == 59);
        CHECK("ours fill what is left", p4.game == 10 && p4.emitters == 54);
        CHECK("nothing", p5.game == 0 && p5.emitters == 0);
        CHECK("none of ours: the game's lamps as before, 64 of them", p6.game == 64 && p6.emitters == 0);
        std::vector<rl::GpuLight> v(70);
        std::vector<uint8_t> bytes;
        CHECK("the buffer holds 64 records at most", rl::gpu_bytes_of(v, bytes) == 64 && bytes.size() == rl::kGpuHeadBytes + 64 * sizeof(rl::GpuLight));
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
        CHECK("bad numbers leave the defaults", near(bad.gain, 1.0f) && near(bad.cutoff, 0.02f) && near(bad.range_max, 30.0f) && bad.keep == 0 && near(bad.colour_max, 100.0f) &&
              near(bad.bulb_radius, 0.15f));
        CHECK("RX_VK_RT_SHOW_LAMPS", rs::lamp_filter_from(nullptr) == rs::kShowAll && rs::lamp_filter_from("all") == rs::kShowAll && rs::lamp_filter_from("game") == rs::kShowGame &&
              rs::lamp_filter_from("emitters") == rs::kShowEmitters && rs::lamp_filter_from("Game") == rs::kShowAll && rs::lamp_filter_from("") == rs::kShowAll);
        CHECK("what each filter leaves out", !rs::lamp_skipped(rs::kShowAll, true) && !rs::lamp_skipped(rs::kShowAll, false) && rs::lamp_skipped(rs::kShowGame, true) &&
              !rs::lamp_skipped(rs::kShowGame, false) && !rs::lamp_skipped(rs::kShowEmitters, true) && rs::lamp_skipped(rs::kShowEmitters, false));
        CHECK("the shader's flags", rs::lamp_flags(0, rs::kShowAll) == 0 && rs::lamp_flags(1, rs::kShowAll) == 1 && rs::lamp_flags(0, rs::kShowGame) == 2 && rs::lamp_flags(1, rs::kShowEmitters) == 5);
        CHECK("our light's ray stops at its radius and the margin, the lamp shadows' stop at least", near(rs::emitter_stop(0.15f, 0.2f), 0.3f) && near(rs::emitter_stop(0.15f, 0.01f), 0.15f));
    }

    std::printf("margin %.2f cap %u reserve %u gpu %u\n", static_cast<double>(rs::kEmitterShadowMargin), re::kCap, re::kReserve, rl::kGpuMost);
    std::printf("ok\n");
    return 0;
}
