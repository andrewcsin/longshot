// Window glass that lets rays through (gpu/vk/rt_glass_policy.h, rt_inst_policy.h make_all_urgent), run on invented values. tests/test_rt_glass.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_glass_policy.h"
#include "../gpu/vk/rt_emitters_policy.h"
#include "../gpu/vk/rt_inst_policy.h"

#include <cmath>
#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rg = mkwvk::rt_glass;

int main() {
    CHECK("off by default and for anything unknown", rg::mode_from(nullptr) == rg::Mode::kOff && rg::mode_from("") == rg::Mode::kOff && rg::mode_from("what") == rg::Mode::kOff);
    CHECK("the modes", rg::mode_from("all") == rg::Mode::kAll && rg::mode_from("camera") == rg::Mode::kCamera && rg::mode_from("off") == rg::Mode::kOff);
    CHECK("only all passes glass now: camera is a proposal", rg::passes_under(rg::Mode::kAll) && !rg::passes_under(rg::Mode::kOff) && !rg::passes_under(rg::Mode::kCamera));
    // the words
    rg::Live live;
    CHECK("the start is today's", live.mode == rg::Mode::kOff && live.extra.empty());
    CHECK("glasspass=all", rg::apply_text("glasspass=all", live) && live.mode == rg::Mode::kAll && !rg::apply_text("glasspass=all", live));
    CHECK("glassprog", rg::apply_text("glassprog=7b79f7353d5c033d,6aaa30c5e1ef7654", live) && live.extra.size() == 2 && live.extra[0] == 0x7b79f7353d5c033dull && live.extra[1] == 0x6aaa30c5e1ef7654ull);
    {
        rg::Live c;
        CHECK("glasscensus: 1 is the default window, other values are frames, off is 0", rg::apply_text("glasscensus=1", c) && c.census == rg::kCensusFrames && rg::apply_text("glasscensus=30", c) && c.census == 30 && rg::apply_text("glasscensus=0", c) && c.census == 0 && rg::apply_text("glasscensus=99999", c) && c.census == 6000);
        CHECK("glasspanes: 0, 1 and the trial 2, held to that range", rg::apply_text("glasspanes=2", c) && c.panes == 2 && rg::apply_text("glasspanes=7", c) && c.panes == 3 && rg::apply_text("glasspanes=2", c) && c.panes == 2 && rg::apply_text("glasspanes=1", c) && c.panes == 1 && rg::apply_text("glasspanes=-3", c) && c.panes == 0);
    }
    CHECK("glasspick", rg::apply_text("glasspick=0.25,0.5", live) && live.pick_x == 0.25f && live.pick_y == 0.5f && rg::apply_text("glasspick=off", live) && live.pick_x < 0.0f && !rg::apply_text("glasspick=off", live) && rg::apply_text("glasspick=3,3", live) == false && live.pick_x < 0.0f);
    CHECK("none clears the list", rg::apply_text("glassprog=none", live) && live.extra.empty());
    CHECK("the other words of the file are the others'", !rg::apply_text("off bias=0.1 di=0 panes=point relcut=0.02 keep=600 list=1", live));
    CHECK("ours among theirs", rg::apply_text("marks=1\tglasspass=off  panes=point\nglassprog=ab", live) && live.mode == rg::Mode::kOff && live.extra.size() == 1 && live.extra[0] == 0xab);
    CHECK("the word is the whole name", !rg::apply_text("glasspas=all xglasspass=all", live));
    // the camera rule's rules
    const float inf = INFINITY;
    CHECK("a room and the sky: the room is enclosed", rg::enclosed_side(inf, 30.0f) == rg::Side::kMinus && rg::enclosed_side(30.0f, inf) == rg::Side::kPlus);
    CHECK("the temple's nave (40 m) against far terrain: the nave", rg::enclosed_side(40.0f, 300.0f) == rg::Side::kPlus && rg::enclosed_side(300.0f, 40.0f) == rg::Side::kMinus);
    CHECK("a closed house's wall behind the glass (3 m), a street across (10 m): the house", rg::enclosed_side(3.0f, 10.0f) == rg::Side::kPlus && rg::enclosed_side(10.0f, 3.0f) == rg::Side::kMinus);
    CHECK("both near and alike: undecided", rg::enclosed_side(8.0f, 10.0f) == rg::Side::kUndecided && rg::enclosed_side(5.0f, 5.0f) == rg::Side::kUndecided);
    CHECK("both open: undecided", rg::enclosed_side(inf, inf) == rg::Side::kUndecided && rg::enclosed_side(200.0f, inf) == rg::Side::kUndecided);
    CHECK("the one side meeting something far (past the near limit) is not enclosed: undecided", rg::enclosed_side(inf, 90.0f) == rg::Side::kUndecided);
    const float centre[3] = {0, 10, 0}, normal[3] = {1, 0, 0};
    const float east[3] = {5, 10, 0}, west[3] = {-5, 10, 0};
    CHECK("the camera's side", rg::camera_side(centre, normal, east) == rg::Side::kPlus && rg::camera_side(centre, normal, west) == rg::Side::kMinus);
    CHECK("an opening only while the camera is on the enclosed side", rg::is_opening(rg::Side::kMinus, rg::camera_side(centre, normal, west)) && !rg::is_opening(rg::Side::kMinus, rg::camera_side(centre, normal, east)));
    CHECK("undecided stays opaque", !rg::is_opening(rg::Side::kUndecided, rg::Side::kPlus) && !rg::is_opening(rg::Side::kUndecided, rg::Side::kMinus));
    // the windows' emission records: which programs may be flagged, and the bound
    namespace re = mkwvk::rt_emitters;
    CHECK("a plane with a modest colour may be flagged", re::window_emission_ok(1.0f, 2.4f) && re::window_emission_ok(0.95f, 16.0f));
    CHECK("cloth that billows (0.82 to 0.92) is withheld, however dim", !re::window_emission_ok(0.85f, 0.5f) && !re::window_emission_ok(0.92f, 0.5f));
    CHECK("a folded colour of 47 (7b79f) is withheld, flat or not", !re::window_emission_ok(1.0f, 47.2f) && !re::window_emission_ok(0.85f, 47.2f));
    CHECK("the bound is the folded colour with a margin of a quarter", std::fabs(re::window_bound(2.0f) - 2.5f) < 1e-6f && re::window_bound(-1.0f) == 0.0f && re::window_bound(0.0f) == 0.0f);
    std::puts("ok");
    return 0;
}
