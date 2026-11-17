// The panes of the lights we make, the live words of the control file and the day's rules (gpu/vk/rt_emitters_policy.h, rt_emit_islands.h, rt_light_grid.h), run on invented values.
// tests/test_rt_panes.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_emit_islands.h"
#include "../gpu/vk/rt_emitters_policy.h"
#include "../gpu/vk/rt_light_grid.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emitters;
namespace rg = mkwvk::rt_grid;
namespace rl = mkwvk::rt_lights;

namespace {
bool near_to(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
float len3(const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
/// A rectangle in the plane x = 0 as two triangles, y from y0 to y1 and z from z0 to z1, wound to face -x (the sign does not matter here)
void quad_x(std::vector<float>& w, float y0, float y1, float z0, float z1) {
    const float a[3] = {0, y0, z0}, b[3] = {0, y1, z0}, c[3] = {0, y1, z1}, d[3] = {0, y0, z1};
    for (const float* v : {a, c, b, a, d, c})
        for (int k = 0; k < 3; k++) w.push_back(v[k]);
}
}  // namespace

int main() {
    // the nearest point of a pane
    re::Patch k;
    k.c[0] = 0, k.c[1] = 1, k.c[2] = 0, k.u[1] = 1, k.v[2] = 0.5f, k.area = 4;   // (y from 0 to 2, z from -0.5 to 0.5, in the plane x = 0)
    float out[3];
    float d2 = re::patch_closest(k, std::array<float, 3>{3, 1, 0}.data(), out);
    CHECK("in front of the middle: the middle", near_to(out[0], 0) && near_to(out[1], 1) && near_to(out[2], 0) && near_to(d2, 9));
    d2 = re::patch_closest(k, std::array<float, 3>{1, 5, 0.2f}.data(), out);
    CHECK("beside it: the edge", near_to(out[1], 2) && near_to(out[2], 0.2f) && near_to(d2, 1 + 9));
    d2 = re::patch_closest(k, std::array<float, 3>{0.3f, -4, -9}.data(), out);
    CHECK("past a corner: the corner", near_to(out[1], 0) && near_to(out[2], -0.5f));
    re::Patch flat_point;   // (no extent: its centre)
    flat_point.c[0] = 5;
    re::patch_closest(flat_point, std::array<float, 3>{0, 0, 0}.data(), out);
    CHECK("a point pane is its centre", near_to(out[0], 5) && near_to(out[1], 0));
    // a random pane by area
    re::Patch three[3];
    three[0].area = 1, three[1].area = 2, three[2].area = 1;
    CHECK("pick by area", re::patch_pick(three, 3, 0.0f) == 0 && re::patch_pick(three, 3, 0.24f) == 0 && re::patch_pick(three, 3, 0.26f) == 1 && re::patch_pick(three, 3, 0.74f) == 1 &&
                              re::patch_pick(three, 3, 0.76f) == 2 && re::patch_pick(three, 3, 0.999f) == 2 && re::patch_pick(three, 0, 0.5f) == -1);

    // the islands of a facade: each window a pane of the group
    {
        std::vector<float> w;
        quad_x(w, 0, 2, 0, 1);   // (2 m2)
        quad_x(w, 0, 2, 2, 3);   // (2 m2, a metre away)
        quad_x(w, 0, 1, 5, 6);   // (1 m2)
        const auto shapes = re::island_shapes(w, true, 2.0f);
        CHECK("one shape", shapes.size() == 1);
        const re::PaneDraw& d = shapes[0];
        CHECK("three panes, none dropped", d.n_patches == 3 && d.patches_dropped == 0 && d.pieces == 3);
        CHECK("the largest first, by area", near_to(d.patches[0].area, 2) && near_to(d.patches[1].area, 2) && near_to(d.patches[2].area, 1));
        CHECK("the first is the window at z 0 to 1 (a tie keeps the order)", near_to(d.patches[0].c[2], 0.5f) && near_to(d.patches[0].c[1], 1) && near_to(d.patches[0].c[0], 0));
        CHECK("the second is at z 2 to 3", near_to(d.patches[1].c[2], 2.5f) && near_to(d.patches[2].c[2], 5.5f));
        // (the half-axes: 1 m and 0.5 m in some order, in the plane)
        const float lu = len3(d.patches[0].u), lv = len3(d.patches[0].v);
        CHECK("half-axes", (near_to(lu, 1) && near_to(lv, 0.5f)) || (near_to(lu, 0.5f) && near_to(lv, 1)));
        CHECK("in the plane", near_to(d.patches[0].u[0], 0) && near_to(d.patches[0].v[0], 0));
        // each pane's rectangle covers its triangles: the nearest point to a point inside is that point
        d2 = re::patch_closest(d.patches[1], std::array<float, 3>{0, 1.5f, 2.3f}.data(), out);
        CHECK("a point on the pane is its own nearest", near_to(d2, 0) && near_to(out[2], 2.3f));
    }
    {
        std::vector<float> w;
        for (int i = 0; i < 10; i++) quad_x(w, 0, 1, 1.2f * static_cast<float>(i), 1.2f * static_cast<float>(i) + 1.0f - 0.01f * static_cast<float>(i));
        const auto shapes = re::island_shapes(w, true, 2.0f);
        CHECK("past the cap: the largest eight, the rest counted", shapes.size() == 1 && shapes[0].n_patches == re::kPatchesMax && shapes[0].patches_dropped == 2 && shapes[0].pieces == 10);
        CHECK("the smallest are the ones left out", shapes[0].patches[re::kPatchesMax - 1].area > 0.9f - 0.01f * 9 - 1e-4f);
    }
    {
        std::vector<float> w;   // (no grouping: each window a shape with its own pane)
        quad_x(w, 0, 2, 0, 1), quad_x(w, 0, 2, 4, 5);
        const auto shapes = re::island_shapes(w, true, 0.0f);
        CHECK("gap 0: a shape a window, a pane each", shapes.size() == 2 && shapes[0].n_patches == 1 && shapes[1].n_patches == 1);
    }

    // the most planar pane of a shape (the windows' emission rule judges panes, not the group merged round a corner)
    {
        std::vector<float> w;
        quad_x(w, 0, 2, 0, 1);   // (a plane of 2 m2)
        // (a billowing piece: two triangles folded 60 degrees along a crease, 1 m2 each side, a gap away: |sum|/area under 0.95)
        const float p0[3] = {0, 0, 5}, p1[3] = {0, 1, 5}, p2[3] = {0.5f, 0.5f, 5.5f}, p3[3] = {0, 0, 6}, p4[3] = {-0.5f, 0.5f, 5.5f};
        for (const float* v : {p0, p2, p1, p0, p3, p2}) for (int k = 0; k < 3; k++) w.push_back(v[k]);
        (void)p4;
        const auto shapes = re::island_shapes(w, true, 5.0f);
        CHECK("a group of a plane and a fold is one shape", shapes.size() == 1);
        CHECK("its most planar pane is the plane", near_to(shapes[0].pane_flat, 1.0f, 1e-3f));
        std::vector<float> fold;
        for (const float* v : {p0, p2, p1, p0, p3, p2}) for (int k = 0; k < 3; k++) fold.push_back(v[k]);
        const auto only = re::island_shapes(fold, true, 3.0f);
        CHECK("a fold alone has no plane: under the window rule's 0.95 and still a shape", only.size() == 1 && only[0].pane_flat < re::kWindowFlatMin);
    }

    // a pane made from a group carries its panes and its flatness
    {
        std::vector<float> w;
        quad_x(w, 0, 2, 0, 1), quad_x(w, 0, 2, 2, 3);
        auto shapes = re::island_shapes(w, true, 2.0f);
        re::PaneDraw pd = shapes[0];
        pd.rgb[0] = 0.4f, pd.rgb[1] = 0.2f, pd.rgb[2] = 0.05f, pd.view = true;
        re::Tuning t;
        re::Emitter e;
        CHECK("a pane is made", re::make_pane(pd, t, nullptr, 1, e) == re::kTaken && e.flat);
        CHECK("it carries the panes and how flat it is", e.n_patches == 2 && e.patches_dropped == 0 && near_to(e.flatness, 1.0f) && near_to(e.patches[1].c[2], 2.5f));
        // the grid's words
        rg::Book book;
        std::vector<re::Emitter> in(1, e);
        book.update(in, 1.0f, 0.1);
        book.update(in, 1.0f, 0.6);
        CHECK("the light is in", book.count() == 1);
        const std::vector<uint32_t>& panes = book.panes();
        CHECK("the pane region has a light's worth of words", panes.size() == rg::kPaneLightWords && rg::kPaneLightWords == re::kPatchesMax * re::kPatchWords);
        float first[12];
        std::memcpy(first, panes.data(), sizeof first);
        CHECK("its first pane's words: centre, area, u, v", near_to(first[0], 0) && near_to(first[1], 1) && near_to(first[2], 0.5f) && near_to(first[3], 2) &&
                                                               near_to(len3(first + 4) + len3(first + 8), 1.5f) && first[7] == 0.0f && first[11] == 0.0f);
        rl::GpuLight g;
        std::memcpy(&g, &book.lights()[0], sizeof g);
        uint32_t at, count;
        std::memcpy(&at, &g.cone[0], 4), std::memcpy(&count, &g.cone[1], 4);
        CHECK("the record's cone words say where they are and how many", g.type == rl::kTypeArea && at == 0 && count == 2);
        CHECK("the header says where the region is, after the largest index list", book.grid().head[7] == rg::pane_region_word(book.params()) &&
                                                                                   book.grid().head[7] == rg::kHeadWords + book.params().capacity * rg::kLightWords + rg::kTableMax * rg::kBucketWords + rg::kIndexMax);
        CHECK("the buffer is that much larger", rg::buffer_bytes(book.params()) == (static_cast<uint64_t>(book.grid().head[7]) + static_cast<uint64_t>(book.params().capacity) * rg::kPaneLightWords) * 4 + mkwvk::rt_emissive::region_bytes(book.params().capacity));
        const uint64_t version = book.panes_version();
        book.update(in, 2.0f, 0.1);
        CHECK("a change of the gain is no change of the panes", book.panes_version() == version);
    }

    // the control file's words
    {
        re::Live live;
        CHECK("the defaults are today's", !live.point && live.pane_lights && live.island_gap < 0 && live.relcut == 0 && live.keep < 0 && live.pane_flat == 0 && live.pane_max == 0);
        CHECK("panes=point", re::apply_live_text("panes=point", live) && live.point);
        CHECK("panes=centre", re::apply_live_text("panes=centre", live) && !live.point);
        CHECK("anything else is the centre", re::apply_live_text("panes=point", live) && !re::apply_live_text("panes=point", live) && re::apply_live_text("panes=what", live) && !live.point);
        CHECK("panelights", re::apply_live_text("panelights=0", live) && !live.pane_lights && re::apply_live_text("panelights=1", live) && live.pane_lights);
        CHECK("islandgap", re::apply_live_text("islandgap=1.5", live) && live.island_gap == 1.5f && re::apply_live_text("islandgap=-3", live) && live.island_gap < 0);
        CHECK("relcut", re::apply_live_text("relcut=0.02", live) && live.relcut == 0.02f && re::apply_live_text("relcut=0", live) && live.relcut == 0.0f);
        CHECK("keep", re::apply_live_text("keep=600", live) && live.keep == 600 && re::apply_live_text("keep=0", live) && live.keep == 0 && re::apply_live_text("keep=-2", live) && live.keep < 0);
        CHECK("paneflat and panemax", re::apply_live_text("paneflat=0.95 panemax=5", live) && live.pane_flat == 0.95f && live.pane_max == 5.0f);
        CHECK("the other words of the file are the others'", !re::apply_live_text("off bias=0.1 di=0 dicut=0.05 marks=1 list=3 disize=full\r\n", live));
        CHECK("ours among theirs", re::apply_live_text("marks=1\tpanes=point  di=0\nrelcut=0.01", live) && live.point && live.relcut == 0.01f);
    }

    // the day's rules
    {
        const float sun[3] = {2, 2, 2}, sky[3] = {0.2f, 0.2f, 0.2f}, ground[3] = {0.1f, 0.1f, 0.1f};
        CHECK("the scene's light: the sun's luminance plus the hemisphere's times the scale", near_to(re::scene_light_of(sun, sky, ground, 1.0f), 2.15f, 1e-3f) && near_to(re::scene_light_of(sun, sky, ground, 0.0f), 2.0f, 1e-3f));
        const float zero[3] = {0, 0, 0};
        CHECK("not read: 0, and no relative cutoff", re::scene_light_of(zero, zero, zero, 1.0f) == 0.0f && re::relative_cutoff(0.02f, 0.0f) == 0.0f && re::relative_cutoff(0.0f, 2.0f) == 0.0f);
        CHECK("the relative cutoff is the share of the scene's light", near_to(re::relative_cutoff(0.02f, 2.0f), 0.04f));
        re::Emitter e;
        e.colour[0] = 0.03f;
        CHECK("on under no cutoff, off under a larger one", re::on_relative(e, 0.0f) && re::on_relative(e, 0.03f) && !re::on_relative(e, 0.04f));
        // a bulb's and a pane's range follow the cutoff asked, and are make_bulb's and make_pane's own at the fixed one
        re::Tuning t;
        re::BulbDraw b;
        b.rgb[0] = 4, b.rgb[1] = 2, b.rgb[2] = 0.5f, b.exact = true, b.blended = true, b.src = re::kBlendOne, b.placed = true, b.radius = 0.05f, b.tris = 80;
        re::Emitter bulb;
        CHECK("a bulb", re::make_bulb(b, t, nullptr, 1, bulb) == re::kTaken);
        CHECK("range_for at the fixed cutoff is the range it was made with", near_to(re::range_for(bulb, t), bulb.range, 1e-3f));
        re::Tuning wide = t;
        wide.cutoff = 0.5f;
        CHECK("a larger cutoff shortens it", re::range_for(bulb, wide) < bulb.range && re::range_for(bulb, wide) >= 2 * bulb.radius);
        re::PaneDraw pd;
        pd.surface.add(std::array<float, 3>{0, 0, 0}.data(), std::array<float, 3>{0, 1, 0}.data(), std::array<float, 3>{0, 1, 1}.data());
        pd.surface.add(std::array<float, 3>{0, 0, 0}.data(), std::array<float, 3>{0, 1, 1}.data(), std::array<float, 3>{0, 0, 1}.data());
        pd.surface.finish();
        pd.rgb[0] = 1, pd.rgb[1] = 1, pd.rgb[2] = 1, pd.view = true;
        re::Emitter pane;
        CHECK("a pane", re::make_pane(pd, t, nullptr, 2, pane) == re::kTaken && pane.flat);
        CHECK("its range at the fixed cutoff", near_to(re::range_for(pane, t), pane.range, 1e-3f));
        // apply_range with a relative cutoff
        mkwvk::rt::look::EmitterValues v;
        re::Emitter at_fixed = bulb, relative = bulb;
        re::apply_range(at_fixed, v, t);
        re::apply_range(relative, v, t, 0.0f);
        CHECK("no relative cutoff: today's range", at_fixed.range == relative.range && at_fixed.range == bulb.range);
        re::apply_range(relative, v, t, 0.5f * v.lantern);
        CHECK("a relative cutoff sets the range from the colour the passes get", relative.range <= bulb.range && relative.range >= 2 * bulb.radius);
        // keep
        CHECK("keep: as it is up to the keep", re::keep_fade(0, 600) == 1.0f && re::keep_fade(600, 600) == 1.0f && re::keep_fade(1000, 0) == 1.0f);
        CHECK("keep: a quarter of it to fade", near_to(re::keep_fade(675, 600), 0.5f) && re::keep_fade(750, 600) == 0.0f && re::keep_fade(9999, 600) == 0.0f && re::keep_gone(600) == 751);
        // the panes' rules
        re::Live live;
        pane.flatness = 0.85f, pane.colour[0] = 23.6f;
        CHECK("by default every pane stays", re::pane_allowed(pane, live) && re::pane_allowed(bulb, live));
        live.pane_flat = 0.95f;
        CHECK("paneflat takes a crumpled one and no other kind", !re::pane_allowed(pane, live) && re::pane_allowed(bulb, live));
        live.pane_flat = 0.0f, live.pane_max = 5.0f;
        CHECK("panemax takes a bright one", !re::pane_allowed(pane, live));
        pane.colour[0] = 0.2f;
        CHECK("and not a dim one", re::pane_allowed(pane, live));
        // the list
        re::List list;
        re::Stats stats;
        re::Emitter other = pane;
        other.key = 99, other.kind = re::kBulb, other.flat = false;
        CHECK("held", list.note(1, pane, stats) == re::kTaken && list.note(1, other, stats) == re::kTaken && list.size() == 2);
        CHECK("drop_panes lets the panes go and keeps the others", list.drop_panes() == 1 && list.size() == 1);
        CHECK("age", list.age(1000, 600) == 1 && list.size() == 0);
    }
    std::puts("ok");
    return 0;
}
