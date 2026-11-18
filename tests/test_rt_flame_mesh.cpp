// A flame drawn as a mesh (gpu/vk/rt_flame_mesh.h): the mesh the draw's vertex stage puts in the world, the checks it passes before it is a light, and the reduction that measures its colour from the picture
// (the same numbers as shaders/rt_flame_measure.comp). No game, no Vulkan.
#include "../gpu/vk/rt_emitters_policy.h"
#include "../gpu/vk/rt_flame_mesh.h"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace fm = mkwvk::rt_flame_mesh;

namespace {
// a tetrahedron-like flame of four triangles around (0, 1, 0), 0.3 m wide, as a list of 12 places
std::vector<float> flame() {
    const float apex[3] = {0, 1.5f, 0}, b[4][3] = {{-0.15f, 1.0f, -0.15f}, {0.15f, 1.0f, -0.15f}, {0.15f, 1.0f, 0.15f}, {-0.15f, 1.0f, 0.15f}};
    std::vector<float> v;
    for (int k = 0; k < 4; k++) {
        const float* p = b[k];
        const float* q = b[(k + 1) % 4];
        for (const float* a : {p, q, apex})
            for (int c = 0; c < 3; c++) v.push_back(a[c]);
    }
    return v;
}
}  // namespace

int main() {
    fm::Mesh m;
    CHECK("a flame is a mesh", fm::build(flame(), 12, false, m) == fm::Why::kOk && m.used == 4 && m.tris.size() == 36 && m.area > 0.3f && m.area < 0.6f);
    CHECK("its centre is inside it", std::fabs(m.centre[0]) < 0.01f && m.centre[1] > 1.0f && m.centre[1] < 1.5f && m.extent > 0.45f && m.extent < 0.55f);

    // the stage collapses the mesh to its centre when the camera is within a metre of it: no triangle has an area, no light that frame
    std::vector<float> collapsed(36, 0.0f);
    for (size_t i = 0; i < collapsed.size(); i++) collapsed[i] = (i % 3 == 1) ? 1.2f : 0.0f;
    CHECK("a collapsed mesh is no light", fm::build(collapsed, 12, false, m) == fm::Why::kNoTriangle);
    // a place that is wrong makes the whole reading wrong
    std::vector<float> bad = flame();
    bad[7] = NAN;
    CHECK("a NaN is no reading", fm::build(bad, 12, false, m) == fm::Why::kNotFinite);
    bad = flame(), bad[4] = 2.0e5f;
    CHECK("a place beyond 100 km is no reading", fm::build(bad, 12, false, m) == fm::Why::kFarPlace);
    bad = flame(), bad[0] = 9.0f;
    CHECK("a mesh larger than 5 m is no flame", fm::build(bad, 12, false, m) == fm::Why::kTooLarge);
    CHECK("too few vertices", fm::build(flame(), 2, false, m) == fm::Why::kNoVertices && fm::build({}, 0, false, m) == fm::Why::kNoVertices);
    // a strip of a quad is two triangles
    const std::vector<float> quad = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    CHECK("a strip", fm::build(quad, 4, true, m) == fm::Why::kOk && m.used == 2 && std::fabs(m.area - 1.0f) < 1e-5f);
    // the cap of triangles
    std::vector<float> many;
    for (int t = 0; t < 100; t++)
        for (int k = 0; k < 3; k++) many.push_back(static_cast<float>(t % 7) * 0.05f + (k == 1 ? 0.2f : 0.0f)), many.push_back(k == 2 ? 0.2f : 0.0f), many.push_back(0.1f * static_cast<float>(k));
    CHECK("the cap", fm::build(many, 300, false, m) == fm::Why::kOk && m.used == fm::kTrisMax && m.dropped == 100 - fm::kTrisMax);

    // the reduction: a flame adds 0.8 0.2 0.05 over 100 pixels of a dark picture; the rest of the picture does not change
    fm::Sums sums;
    for (int i = 0; i < 5000; i++) {
        const float before[3] = {0.009f, 0.008f, 0.006f};
        const bool flame_pixel = i < 100;
        const float after[3] = {before[0] + (flame_pixel ? 0.8f : 0.0f), before[1] + (flame_pixel ? 0.2f : 0.0f), before[2] + (flame_pixel ? 0.05f : 0.0f)};
        fm::add_pixel(sums, before, after);
    }
    float rgb[3];
    CHECK("the mean of the rise", fm::mean_of(sums, rgb) && sums.s[3] == 100 && std::fabs(rgb[0] - 0.8f) < 0.01f && std::fabs(rgb[1] - 0.2f) < 0.01f && std::fabs(rgb[2] - 0.05f) < 0.01f);
    // a pixel that got darker adds nothing, one that rose beyond the clamp adds the clamp
    fm::Sums dark;
    const float a[3] = {1, 1, 1}, b[3] = {0.5f, 0.5f, 0.5f};
    for (int i = 0; i < 8; i++) fm::add_pixel(dark, a, b);
    CHECK("a darker pixel is not the draw's", dark.s[3] == 0 && !fm::mean_of(dark, rgb));
    fm::Sums big;
    const float z[3] = {0, 0, 0}, huge[3] = {1000, 0, 0};
    for (int i = 0; i < 10; i++) fm::add_pixel(big, z, huge);
    CHECK("the clamp", fm::mean_of(big, rgb) && std::fabs(rgb[0] - fm::kClamp) < 0.01f);
    // too few pixels: the flame is not in the picture
    fm::Sums few;
    for (int i = 0; i < 3; i++) fm::add_pixel(few, z, a);
    CHECK("too few pixels", !fm::mean_of(few, rgb) && rgb[0] == 0.0f);
    // the sums cannot overflow at the clamp over a whole 1280 x 720 picture
    CHECK("no overflow", static_cast<double>(fm::kClamp) * fm::kScale * 1280.0 * 720.0 < 4294967295.0);
    // the words of the flames' light and the holding rule
    {
        mkwvk::rt_emitters::Live live;
        CHECK("flamehold and flamegain", mkwvk::rt_emitters::apply_live_text("flamehold=0 flamegain=2.5", live) && live.flame_hold == 0 && live.flame_gain == 2.5f && mkwvk::rt_emitters::apply_live_text("flamehold=1 flamegain=0", live) && live.flame_hold == 1 && live.flame_gain == 0.0f);
        CHECK("flamecensus=2 and glasspanes alone are applied", mkwvk::rt_emitters::apply_live_text("flamecensus=1", live) && mkwvk::rt_emitters::apply_live_text("flamecensus=2", live) && live.flame_census_all && mkwvk::rt_emitters::apply_live_text("glasspanes=2", live) && live.glass_panes == 2 && mkwvk::rt_emitters::apply_live_text("windowshare=0.7", live) && live.window_share > 0.69f);
        mkwvk::rt_emitters::List list;
        mkwvk::rt_emitters::Stats stats;
        mkwvk::rt_emitters::Emitter e;
        e.key = 7, e.flame = e.sprite = true, e.hold = true, e.place[1] = 1.0f;
        list.note(100, e, stats);
        const auto in_view = [](const float*) { return true; };
        const auto out_of_view = [](const float*) { return false; };
        const auto never = [](const float*) { return false; };
        const auto always = [](const float*) { return true; };
        for (uint64_t f = 101; f < 101 + 500; f++) list.release_held(f, out_of_view, never, stats);   // (out of view: held however long)
        uint32_t held = 0;
        list.held_keys([&](uint64_t) { held++; });
        CHECK("held out of view", held == 1 && stats.hold_released == 0 && stats.hold_unseen > 400);
        for (uint64_t f = 700; f < 700 + mkwvk::rt_emitters::kHoldAbsent + 2; f++) list.release_held(f, in_view, never, stats);   // (in view, no draw, no lamp: let go)
        held = 0;
        list.held_keys([&](uint64_t) { held++; });
        CHECK("let go when seen empty", held == 0 && stats.hold_released == 1);
        e.key = 9, list.note(2000, e, stats);   // (in view with no draw, but a game lamp stands where it stood: kept however long)
        for (uint64_t f = 2002; f < 2002 + 500; f++) list.release_held(f, in_view, always, stats);
        held = 0;
        list.held_keys([&](uint64_t) { held++; });
        CHECK("a lamp keeps a held flame", held == 1 && stats.hold_lamp > 400);
        {   // (stacked copies of one flame: a new anchor each time it was seen again, kept by a lamp: claimed into one)
            mkwvk::rt_emitters::List stack;
            mkwvk::rt_emitters::Stats st2;
            mkwvk::rt_emitters::Emitter f;
            f.flame = f.sprite = f.hold = true, f.program = 77;
            for (uint64_t k = 1; k <= 5; k++) {
                f.key = k, f.place[0] = -12.9f + 0.05f * static_cast<float>(k), f.place[1] = 80.5f, f.place[2] = -10.4f;
                stack.note(100 + k, f, st2);
            }
            f.key = 99, f.program = 77, f.place[0] = 5.0f;   // (another torch, far away)
            stack.note(105, f, st2);
            const float here[3] = {-12.8f, 80.5f, -10.4f};
            uint64_t key = 0;
            uint32_t merged = 0;
            CHECK("the nearest, most recent copy is claimed", stack.claim_held(77, here, 0.8f, &key, &merged) && key == 5 && merged == 4);
            uint32_t n = 0;
            stack.held_keys([&](uint64_t) { n++; });
            CHECK("the copies are one and the far torch stays", n == 2);
            const float nowhere[3] = {50.0f, 0.0f, 0.0f};
            CHECK("no flame near is none", !stack.claim_held(77, nowhere, 0.8f, &key, &merged));
        }
        {   // (the projected area, and the share of a fully seen flame a frame must show)
            const float vp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1};   // (clip w = z + 1)
            const std::vector<float> tri = {-1, -1, 4, 1, -1, 4, -1, 1, 4};           // (a triangle with legs of 2 m at 4 m: w = 5, ndc +-0.2: 200 px legs on a 1000 px picture: 20000 px2)
            const float a = fm::projected_area_px(tri, vp, 1000.0f, 1000.0f);
            CHECK("the projected area", std::fabs(a - 20000.0f) < 200.0f);
            CHECK("behind the camera is none", fm::projected_area_px(std::vector<float>{-1, -1, -4, 1, -1, -4, -1, 1, -4}, vp, 1000.0f, 1000.0f) == 0.0f);
            CHECK("the share", mkwvk::rt_emitters::kPartial > 0.4f && mkwvk::rt_emitters::kPartial < 0.9f);
        }
        e.key = 8, list.note(1000, e, stats);
        for (uint64_t f = 1001; f < 1001 + 100; f++) {   // (drawn every other frame, the draw after the hook: never let go)
            if (f % 2) list.note(f, e, stats);
            list.release_held(f, in_view, never, stats);
        }
        held = 0;
        list.held_keys([&](uint64_t) { held++; });
        CHECK("a drawn flame stays (and the lamp-kept one)", held == 2);
    }
    // the batch: the rectangles of the measured draws of a run, grouped by overlap
    {
        const std::vector<float> tri_a = {0.2f, 0.2f, 0, 0.3f, 0.2f, 0, 0.2f, 0.3f, 0};   // (not through a matrix: the identity would put clip w at 1: use a matrix that keeps x and y)
        const float vp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};             // (x and y as they are, w 1)
        fm::Rect ra = fm::screen_rect(tri_a, vp, 0.0f);
        CHECK("a rectangle in fractions, y down", !ra.empty() && std::fabs(ra.x0 - 0.6f) < 1e-4f && std::fabs(ra.x1 - 0.65f) < 1e-4f && std::fabs(ra.y0 - 0.35f) < 1e-4f && std::fabs(ra.y1 - 0.4f) < 1e-4f);
        fm::Job jobs[4];
        jobs[0].rect = {0.10f, 0.10f, 0.30f, 0.30f}, jobs[0].area = 100, jobs[0].need = 10;   // (a flame's body)
        jobs[1].rect = {0.20f, 0.20f, 0.40f, 0.40f}, jobs[1].area = 300, jobs[1].need = 30;   // (its glow, overlapping it)
        jobs[2].rect = {0.70f, 0.70f, 0.80f, 0.80f}, jobs[2].area = 50, jobs[2].need = 5;     // (another torch)
        jobs[3].rect = {0.35f, 0.35f, 0.50f, 0.50f}, jobs[3].area = 100, jobs[3].need = 10;   // (touches the glow's rectangle: joins their group)
        const fm::Groups g = fm::group_jobs(jobs, 4);
        CHECK("overlapping rectangles are one group, the others apart", g.count == 2 && g.group_of[0] == g.group_of[1] && g.group_of[1] == g.group_of[3] && g.group_of[2] != g.group_of[0]);
        CHECK("a group's need and area are the sums, its rectangle the union", g.need[g.group_of[0]] == 50 && std::fabs(g.area[g.group_of[0]] - 500.0f) < 1e-3f && g.rect[g.group_of[0]].x0 == 0.10f && g.rect[g.group_of[0]].x1 == 0.50f);
        CHECK("the shares of a group add up to 1 by their areas", std::fabs(g.share[0] + g.share[1] + g.share[3] - 1.0f) < 1e-4f && std::fabs(g.share[1] - 0.6f) < 1e-4f && std::fabs(g.share[2] - 1.0f) < 1e-4f);
        bool disjoint = true;
        for (uint32_t i = 0; i < g.count; i++)
            for (uint32_t j = i + 1; j < g.count; j++) disjoint = disjoint && !fm::overlap(g.rect[i], g.rect[j]);
        CHECK("the groups' rectangles are disjoint", disjoint);
    }
    std::puts("ok");
    return 0;
}
