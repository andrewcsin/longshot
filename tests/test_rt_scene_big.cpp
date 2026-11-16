// The scene's biggest instances' rules (gpu/vk/rt_scene_big_policy.h), run on invented values. tests/test_rt_scene_big.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_scene_big_policy.h"

#include <cmath>
#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace big = mkwvk::rt_big;

static big::Entry entry(uint64_t key, float x0, float y0, float z0, float x1, float y1, float z1) {
    big::Entry e;
    e.key = key;
    e.box.lo[0] = x0, e.box.lo[1] = y0, e.box.lo[2] = z0;
    e.box.hi[0] = x1, e.box.hi[1] = y1, e.box.hi[2] = z1;
    return e;
}

int main() {
    // the passes
    CHECK("pass of a static map draw", big::pass_of(true, true, false, false) == big::kStatic);
    CHECK("pass of a cascade", big::pass_of(false, true, false, false) == big::kCascade);
    CHECK("pass of a lit draw", big::pass_of(false, false, true, false) == big::kLit);
    CHECK("pass of a late draw", big::pass_of(false, false, false, true) == big::kLate);
    CHECK("pass of the pre-pass", big::pass_of(false, false, false, false) == big::kPre);
    CHECK("pass names", big::pass_names(big::kPre | big::kCascade) == "pre-pass+cascade" && big::pass_names(0) == "none" && big::pass_names(big::kStatic) == "static map");
    CHECK("mask names", big::mask_names(0x81) == "opaque|caster" && big::mask_names(0x20) == "late" && big::mask_names(0) == "none");

    // a geometry's draws: distinct signatures once, the passes joined, an overflow noted
    big::Rec r;
    big::Sig a;
    a.program = 7, a.pass = big::kPre, a.depth_write = true, a.depth_test = true;
    big::add_draw(r, a, 12, false);
    big::add_draw(r, a, 12, false);
    CHECK("the same draw twice is one signature", r.n == 1 && r.draws == 2 && r.passes == big::kPre && r.indices == 12);
    big::Sig b = a;
    b.pass = big::kLit, b.program = 9, b.blend = true, b.depth_write = false;
    big::add_draw(r, b, 12, false);
    CHECK("a lit draw with blending is another", r.n == 2 && r.passes == (big::kPre | big::kLit) && !r.more);
    for (uint64_t p = 100; p < 110; p++) {
        big::Sig c = a;
        c.program = p;
        big::add_draw(r, c, 12, false);
    }
    CHECK("the signatures are bounded", r.n == big::kSigs && r.more);

    // boxes: a matrix with a scale, a turn and a place; the diagonal; above the eye
    big::Box local;
    const float lo[3] = {-1, 0, -2}, hi[3] = {1, 0.5f, 2};
    CHECK("an empty box is not ok", !local.ok() && big::extent(local) < 0);
    local.add(lo), local.add(hi);
    CHECK("a box is ok", local.ok() && local.lo[2] == -2 && local.hi[1] == 0.5f);
    const float scale10[12] = {10, 0, 0, 100, 0, 10, 0, 50, 0, 0, 10, -5};
    const big::Box w = big::world_box(local, scale10);
    CHECK("scaled and placed", w.lo[0] == 90 && w.hi[0] == 110 && w.lo[1] == 50 && w.hi[1] == 55 && w.lo[2] == -25 && w.hi[2] == 15);
    const float turn[12] = {0, 0, 1, 0, 0, 1, 0, 0, -1, 0, 0, 0};   // (a quarter turn about y: x goes to -z, z to x)
    const big::Box t = big::world_box(local, turn);
    CHECK("turned", std::fabs(t.lo[0] + 2) < 1e-6f && std::fabs(t.hi[0] - 2) < 1e-6f && std::fabs(t.lo[2] + 1) < 1e-6f && std::fabs(t.hi[2] - 1) < 1e-6f);
    CHECK("the diagonal", std::fabs(big::extent(w) - std::sqrt(400.0f + 25.0f + 1600.0f)) < 1e-3f);
    CHECK("an empty local box stays empty", !big::world_box(big::Box{}, scale10).ok());
    CHECK("above: the lowest point higher than the eye", big::above(w, 49.0f) && !big::above(w, 50.0f) && !big::above(w, 60.0f) && !big::above(big::Box{}, -1e9f));

    // the half-float read: 1, -2, 0.5, 65504, the smallest subnormal, infinity
    CHECK("half floats", big::half_to_float(0x3c00) == 1.0f && big::half_to_float(0xc000) == -2.0f && big::half_to_float(0x3800) == 0.5f && big::half_to_float(0x7bff) == 65504.0f &&
                             big::half_to_float(0x0001) > 0.0f && std::isinf(big::half_to_float(0x7c00)));

    // the n largest, and the n largest above the eye
    std::vector<big::Entry> all = {entry(1, 0, 0, 0, 1, 1, 1), entry(2, 0, 100, 0, 500, 101, 500), entry(3, 0, 0, 0, 1000, 1, 1000), entry(4, 0, 90, 0, 600, 91, 600), big::Entry{}, entry(5, 0, 120, 0, 10, 121, 10)};
    const auto top = big::top_n(all, 3, false, 0);
    CHECK("the largest first, an entry with no box is not ranked", top.size() == 3 && top[0] == 2 && top[1] == 3 && top[2] == 1);
    const auto up = big::top_n(all, 10, true, 95.0f);
    CHECK("above the eye only, the larger first", up.size() == 2 && up[0] == 1 && up[1] == 5);
    CHECK("the eye at 85: the one at 90 too", big::top_n(all, 10, true, 85.0f).size() == 3);

    std::vector<big::Entry> un = {entry(1, 0, 0, 0, 1, 1, 1), big::Entry{}, big::Entry{}, big::Entry{}};
    un[1].tris = 50, un[1].key = 2, un[2].tris = 900, un[2].key = 3, un[3].tris = 50, un[3].key = 4;
    const auto fat = big::top_unboxed(un, 2);
    CHECK("the unboxed with the most triangles", fat.size() == 2 && fat[0] == 2 && fat[1] == 1);
    CHECK("all of them when fewer", big::top_unboxed(un, 10).size() == 3 && big::top_unboxed(un, 10)[2] == 3);

    // the leave list: hex, 0x, prog:, bad words counted, spaces and an empty list
    int bad = 0;
    const big::Leave l = big::parse_leave("0123456789abcdef, 0xFF ,prog:77,zz,,0", &bad);
    CHECK("keys and programs", l.geo.size() == 2 && l.geo.count(0x0123456789abcdefull) && l.geo.count(0xff) && l.prog.size() == 1 && l.prog.count(0x77));
    CHECK("what is not a key is counted (a word that is not hex, and 0)", bad == 2);
    CHECK("an empty text is an empty list", big::parse_leave("").empty());

    // the kinds: mesh, nobox, class:<mask>
    const big::Leave k = big::parse_leave("mesh,nobox,class:0x40,class:2,class:0x1ff,class:zz,class:0");
    CHECK("the kinds are read, a class past a byte or not a number is not", k.mesh && k.nobox && k.classes == 0x42 && k.geo.empty() && k.prog.empty());
    CHECK("two more words that are not classes", big::parse_leave("mesh,class:0x1ff,class:zz,class:0", &bad).mesh && bad == 3);
    CHECK("a list of kinds is not empty", !k.empty() && big::Leave{}.empty());
    big::Leave one = big::parse_leave("mesh");
    CHECK("mesh leaves a mesh instance, not another", big::leaves(one, 5, true, false, 1) && !big::leaves(one, 5, false, true, 1));
    one = big::parse_leave("nobox");
    CHECK("nobox leaves what has no box", big::leaves(one, 5, true, false, 1) && big::leaves(one, 5, false, false, 1) && !big::leaves(one, 5, false, true, 1));
    one = big::parse_leave("class:0x80");
    CHECK("class leaves by any bit of the mask", big::leaves(one, 5, false, true, 0x81) && big::leaves(one, 5, false, true, 0x80) && !big::leaves(one, 5, false, true, 0x41));
    one = big::parse_leave("ab");
    CHECK("a key leaves its geometry", big::leaves(one, 0xab, false, true, 1) && !big::leaves(one, 0xac, false, true, 1) && !big::leaves(big::Leave{}, 1, true, false, 0xff));

    // the points: x,y;x,y, in range, eight at most
    const big::Points pts = big::parse_points("0.4,0.3;0.5, 0.75 ;1.5,0.2;x;0.2,0.8;0.8,0.5;0.62,0.7;0,1");
    CHECK("the points in range", pts.n == 6 && pts.p[0][0] == 0.4f && pts.p[1][1] == 0.75f && pts.p[2][0] == 0.2f && pts.p[5][1] == 1.0f);
    big::Points many;
    for (int i = 0; i < 12; i++) many = big::parse_points("0,0;0,0;0,0;0,0;0,0;0,0;0,0;0,0;0.5,0.5;0.5,0.5");
    CHECK("eight at most", many.n == 8 && big::parse_points("").n == 0 && big::parse_points("0.5").n == 0);

    // the control file: leave= replaces, leave= alone clears, who= likewise, other words are not ours
    big::Live live;
    CHECK("a first list", big::apply_text("off\nleave=a1,b2\nbias=0.1", live) && live.leave.geo.size() == 2 && live.who.n == 0);
    CHECK("the same text changes nothing", !big::apply_text("leave=a1,b2", live) && live.leave.geo.size() == 2);
    CHECK("another list replaces it", big::apply_text("bias=1 leave=c3,mesh", live) && live.leave.geo.size() == 1 && live.leave.geo.count(0xc3) && live.leave.mesh);
    CHECK("a file with no leave word leaves the list as it was", !big::apply_text("on\nbias=2", live) && live.leave.geo.size() == 1);
    CHECK("points", big::apply_text("who=0.4,0.3;0.5,0.75", live) && live.who.n == 2 && live.leave.mesh && live.leave.geo.size() == 1);
    CHECK("the points alone changed: the list is as it was said last", !big::apply_text("who=0.4,0.3;0.5,0.75", live));
    CHECK("who= clears the points", big::apply_text("leave=1 who=", live) && live.who.n == 0 && live.leave.geo.size() == 1);
    CHECK("leave= clears", big::apply_text("leave=", live) && live.leave.empty());

    // the lines
    big::Rec lit;
    big::Sig depth;
    depth.program = 11, depth.pass = big::kPre, depth.depth_write = true, depth.depth_test = true;
    big::Sig blendy;
    blendy.program = 12, blendy.pass = big::kLit, blendy.blend = true, blendy.depth_test = true;
    big::add_draw(lit, depth, 6, false);
    big::add_draw(lit, blendy, 6, false);
    big::Entry e = entry(9, 0, 100, 0, 800, 101, 800);
    e.mask = 1, e.tris = 2;
    const std::string line = big::describe(1, e, &lit);
    CHECK("a line with no rank", big::describe(0, e, &lit).find("geo 0000000000000009 prog") == 0);
    CHECK("the line names the geometry, the passes and the draws", line.find("#1 geo 0000000000000009 prog 0000000000000000") == 0 && line.find("mask 0x1 (opaque) tris 2") != std::string::npos &&
                                                                       line.find("passes pre-pass+lit, 2 draws") != std::string::npos && line.find("[pre-pass prog 000000000000000b blend 0 dw 1 dt 1]") != std::string::npos &&
                                                                       line.find("[lit prog 000000000000000c blend 1 dw 0 dt 1]") != std::string::npos && line.find("extent 1131.4") != std::string::npos);
    CHECK("no box, no draws", big::describe(2, big::Entry{}, nullptr).find("box not read") != std::string::npos && big::describe(2, big::Entry{}, nullptr).find("no draw seen") != std::string::npos);
    std::puts("ok");
    return 0;
}
