// SPDX-License-Identifier: GPL-3.0-or-later
// The opening evidence's table (gpu/vk/rt_emit_evidence.h) fed the hall's draws: full6's census said 49,458 lit draws asked in 300 frames over 651 geometries, 30,536 of them for want of a lane. Here: a stream of that
// size, the windows LAST in the draw order (the worst case: glass is drawn late), must cost one lookup a draw once it has been seen, search at most kAsks new geometries a frame, give every window-sized
// geometry its lane, and ask a geometry that was not the sky's again only after kRefuse frames.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../gpu/vk/rt_emit_evidence.h"

namespace ev = rt_evidence;
static int fails = 0;
#define CHECK(name, cond) do { if (!(cond)) { std::printf("FAIL %s\n", name); fails++; } } while (0)

struct Geometry {
    uint64_t key;
    uint32_t indices;
    bool window;      // (a flat window-sized island)
    bool sky;         // (the colour behind it is the sky's)
};

int main() {
    std::vector<Geometry> world;
    uint64_t k = 1000;
    for (int i = 0; i < 30; i++) world.push_back({k++, 3 * 9000, false, false});     // (a hall's stone: thousands of triangles)
    for (int i = 0; i < 560; i++) world.push_back({k++, 3 * 400, false, false});     // (mid-size models, no flat window-sized island)
    for (int i = 0; i < 49; i++) world.push_back({k++, 3 * 24, false, false});       // (flat walls and floors: islands over 6 m2)
    for (int i = 0; i < 4; i++) world.push_back({k++, 3 * 54, true, true});          // (the windows, the sky behind them)
    for (int i = 0; i < 8; i++) world.push_back({k++, 3 * 288, true, false});        // (window-sized flat islands with stone behind)
    CHECK("651 geometries", world.size() == 651);

    ev::Table t;
    std::vector<int> measured_at(world.size(), -1);   // (the frame a window-sized geometry got its lane and was measured)
    std::vector<int> verdict_at(world.size(), -1);
    uint64_t lookups = 0;
    size_t max_lanes = 0;
    uint64_t searched_before_late = 0, late_searches = 0;
    for (uint64_t frame = 0; frame < 300; frame++) {
        uint32_t searched_now = 0;
        if (frame == 40) searched_before_late = t.counts().searched;
        // (165 draws a frame, as the census had: every geometry drawn about 76 times in the 300 frames; the windows come last)
        for (size_t n = 0; n < 165; n++) {
            const size_t g = (n * 4 + (frame * 7) % 4) % world.size();   // (a walk over the geometries that covers them all in 4 frames' draws)
            Geometry& geo = world[g];
            lookups++;
            const ev::Ask a = t.ask(geo.key, geo.indices, frame);
            if (a == ev::Ask::kSearch) {
                searched_now++;
                if (geo.window) t.window(geo.key);
                else t.no_window(geo.key);
            }
            if (a == ev::Ask::kKnown || (a == ev::Ask::kSearch && geo.window)) {
                if (t.lane(geo.key, frame)) {
                    if (measured_at[g] < 0) measured_at[g] = static_cast<int>(frame);
                    if (frame >= static_cast<uint64_t>(measured_at[g]) + 3 && verdict_at[g] < 0) {   // (a result three frames after its first)
                        verdict_at[g] = static_cast<int>(frame);
                        if (!geo.sky) t.not_sky(geo.key, frame);
                    }
                }
            }
        }
        CHECK("at most kAsks new geometries a frame", searched_now <= ev::kAsks);
        max_lanes = t.lanes() > max_lanes ? t.lanes() : max_lanes;
    }
    const ev::Counts& c = t.counts();
    late_searches = c.searched - searched_before_late;
    CHECK("the lanes never pass the cap", max_lanes <= ev::kLanes);
    int unmeasured = 0, unjudged = 0;
    for (size_t g = 0; g < world.size(); g++) {
        if (!world[g].window) continue;
        unmeasured += measured_at[g] < 0, unjudged += verdict_at[g] < 0;
    }
    CHECK("every window-sized geometry was measured though the windows came last", unmeasured == 0);
    CHECK("and judged", unjudged == 0);
    CHECK("30 too-big geometries never entered the table: the table holds no more than the 628 small ones", t.known() + t.skipped() <= 621);
    CHECK("every geometry is searched once (the 621 of a size a window can be) and no more", c.searched == 621);
    CHECK("a draw of a geometry already seen is answered by the lookup alone after the 14th frame: no search later", late_searches == 0);
    CHECK("the too-big and the skipped draws are nearly all of the rest", c.too_big + c.skipped + c.known + c.deferred + c.searched == lookups);
    std::printf("draws %llu: too big %llu, skipped %llu, known %llu, deferred %llu, searched %llu; lanes at most %zu\n", static_cast<unsigned long long>(lookups), static_cast<unsigned long long>(c.too_big), static_cast<unsigned long long>(c.skipped),
                static_cast<unsigned long long>(c.known), static_cast<unsigned long long>(c.deferred), static_cast<unsigned long long>(c.searched), max_lanes);

    // a geometry that was not the sky's: left alone kRefuse frames, then asked again
    {
        ev::Table u;
        CHECK("new: searched", u.ask(7, 300, 10) == ev::Ask::kSearch);
        u.window(7);
        CHECK("then known", u.ask(7, 300, 11) == ev::Ask::kKnown);
        u.not_sky(7, 20);
        CHECK("not the sky: skipped", u.ask(7, 300, 21) == ev::Ask::kSkipped);
        CHECK("still skipped just before the end", u.ask(7, 300, 20 + ev::kRefuse - 1) == ev::Ask::kSkipped);
        CHECK("asked again after kRefuse frames", u.ask(7, 300, 20 + ev::kRefuse) == ev::Ask::kSearch);
        u.no_window(8);
        CHECK("no window-sized island: skipped for good", u.ask(8, 300, 1000000) == ev::Ask::kSkipped);
        u.clear();
        CHECK("the area or the glass set changed: asked again", u.ask(8, 300, 1000001) == ev::Ask::kSearch);
        CHECK("a draw of over 1200 triangles is never a candidate", u.ask(9, 3 * 1201, 0) == ev::Ask::kTooBig);
    }
    // the pick comes after a miss: a geometry the table skipped is asked again once the glass set's epoch cleared the table (pane_draw clears it with the islands)
    {
        ev::Table u;
        u.ask(5, 90, 1);
        u.no_window(5);
        CHECK("before the pick: skipped", u.ask(5, 90, 2) == ev::Ask::kSkipped);
        u.clear();   // (glass::epoch() moved: the pick)
        CHECK("after the pick: searched again", u.ask(5, 90, 3) == ev::Ask::kSearch);
    }
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
