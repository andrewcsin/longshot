// The emission census's pure part (gpu/vk/rt_emit_policy.h), run on invented data: the switch, a line's key=value words, an emitter told once a
// read frame, the limit on lines (the counting goes on), the summary's words. tests/test_rt_emit.py builds and runs this. No Vulkan, no game: every
// number is made up.
#include "../gpu/vk/rt_emit_near.h"
#include "../gpu/vk/rt_emit_policy.h"

#include <cstdio>
#include <string>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emit;

namespace {
bool has(const std::string& text, const char* word) { return text.find(word) != std::string::npos; }
const char* const kNames[6] = {"refused", "none", "literal", "emits", "unlit", "unread"};
}  // namespace

int main() {
    CHECK("off by default", re::every_from(nullptr) == 0 && re::every_from("") == 0 && re::every_from("0") == 0 && re::every_from("x") == 0 && re::every_from("-3") == 0);
    CHECK("every n-th frame", re::every_from("1") == 1 && re::every_from("120") == 120 && re::every_from("99999") == 99999 && re::every_from("100000") == 0);

    // a line: every word key=value, a place and a point when they are known
    re::Line l;
    l.frame = 480, l.prog = 0xc012b5595725b5f1ull, l.shape = 0x1234ull, l.family = "pixel:tbl+vtx+m4+x1+point+gate", l.dep = "screen", l.gate = "5:106+5:75";
    l.col[0] = 12.5f, l.col[1] = 3.0f, l.col[2] = 0.25f, l.assumed[0] = 4, l.has_pos = true, l.pos[0] = 10.5f, l.pos[1] = -2.0f, l.pos[2] = 300.0f, l.radius = 1.25f, l.tris = 96;
    l.has_point = true, l.point[0] = 1, l.point[1] = 2, l.point[2] = 3;
    const std::string line = re::format_line(l);
    CHECK("line prefix", line.rfind("vk: rt emit: frame=480 kind=lit prog=c012b5595725b5f1 fam=pixel:tbl+vtx+m4+x1+point+gate ", 0) == 0);
    CHECK("line words", has(line, "dep=screen col=12.5,3,0.25 exact=0 assumed=4,0,0 gate=5:106+5:75 pos=10.5,-2,300 radius=1.25 tris=96 point=1,2,3"));
    CHECK("a lit line has no blend words", !has(line, "blend="));
    re::Line u;
    u.kind = "unlit", u.blend = 1, u.src = 5, u.dst = 6, u.eq = 0, u.hdr = true, u.target = 122;
    const std::string uline = re::format_line(u);
    CHECK("no place, no point", has(uline, "pos=- radius=-") && has(uline, "point=-"));
    CHECK("an unlit line has its blend state and whether it exceeds 1", has(uline, "kind=unlit") && has(uline, "blend=1 src=5 dst=6 eq=0 hdr=1 target=122"));
    CHECK("a line says particle only when it is one", !has(uline, "particle=") && (u.particle = true, has(re::format_line(u), "target=122 particle=1")));
    // (parsable: every word after the prefix is key=value)
    std::string rest = line.substr(std::string("vk: rt emit: ").size());
    size_t at = 0;
    bool every_word = true;
    while (at < rest.size()) {
        const size_t sp = rest.find(' ', at), end = sp == std::string::npos ? rest.size() : sp;
        every_word = every_word && rest.substr(at, end - at).find('=') != std::string::npos;
        at = end + 1;
    }
    CHECK("every word is key=value", every_word);

    // a report: an emitter once, the cap on lines, the counts go on
    re::Report r;
    r.start(960);
    bool tell = false;
    CHECK("a new emitter is told", r.add(1, "solid:m1+gate", true, &tell) && tell);
    CHECK("the same again is not", !r.add(1, "solid:m1+gate", true, &tell) && !tell && r.draws == 2 && r.emitters == 1);
    CHECK("another place is another emitter", r.add(2, "pixel:point", false, &tell) && tell && r.emitters == 2 && r.solid == 1);
    for (uint64_t k = 10; k < 10 + re::kLinesPerReport + 50; k++) r.add(k, "solid:c1+gate", true, &tell);
    CHECK("lines are capped", r.told == re::kLinesPerReport && r.capped && r.emitters == 2 + re::kLinesPerReport + 50);
    CHECK("an emitter past the cap is counted, not told", r.by_family["solid:c1+gate"] == re::kLinesPerReport + 50);
    r.programs = 7, r.verdicts[3] = 4, r.verdicts[1] = 3;
    const std::string sum = re::format_summary(r, kNames);
    CHECK("summary", sum.rfind("vk: rt emit: summary frame=960 programs=7 refused=0 none=3 literal=0 emits=4 unlit=0 unread=0 draws=", 0) == 0 && has(sum, "capped=1 fams=pixel:point:1,solid:c1+gate:") &&
                         has(sum, "told=400"));
    re::Report empty;
    empty.start(1);
    CHECK("an empty report's families", has(re::format_summary(empty, kNames), "fams=-"));
    CHECK("keys differ by any part", re::mix_key(1, 2, 3) != re::mix_key(1, 2, 4) && re::mix_key(1, 2, 3) != re::mix_key(2, 1, 3) && re::mix_key(5) == re::mix_key(5));
    // a window's program: `screen` only by the front-facing flag is the view's, when it is gated by the intensity and the frame's emission scale; any other screen leaf keeps it screen, and a lantern's point is the family's
    CHECK("front-facing alone, gated by the scaled emission", re::front_only_screen(true, true, false, false, false, false, false, true));
    CHECK("not screen at all, or no flag: not this rule", !re::front_only_screen(false, true, false, false, false, false, false, true) && !re::front_only_screen(true, false, false, false, false, false, false, true));
    CHECK("any other screen leaf, or a point of its own, refuses it", !re::front_only_screen(true, true, true, false, false, false, false, true) && !re::front_only_screen(true, true, false, true, false, false, false, true) &&
          !re::front_only_screen(true, true, false, false, true, false, false, true) && !re::front_only_screen(true, true, false, false, false, true, false, true) && !re::front_only_screen(true, true, false, false, false, false, true, true));
    CHECK("a program with no scaled gate (any other word) is not a window by this rule", !re::front_only_screen(true, true, false, false, false, false, false, false));
    // the draws near the camera that the analysis cannot use: near ones only, a bounded number a read frame and a program, one for a place
    {
        const float zero[3] = {0, 0, 0};
        CHECK("near is 15 m; with no place or no camera, near", re::is_near(nullptr, nullptr) && re::is_near(nullptr, zero) && re::is_near(zero, nullptr));
        const float eye[3] = {0, 100, 0}, close[3] = {3, 100, 4}, edge[3] = {15, 100, 0}, far[3] = {15.1f, 100, 0};
        CHECK("within 15 m", re::is_near(close, eye) && re::is_near(edge, eye) && !re::is_near(far, eye));
        CHECK("RX_VK_RT_EMIT_NEAR: the distance told, 1 to 1000 m", re::near_from(nullptr) == 15.0f && re::near_from("") == 15.0f && re::near_from("60") == 60.0f && re::near_from("0.5") == 15.0f &&
                                                                       re::near_from("5000") == 15.0f && re::near_from("x") == 15.0f && re::is_near(far, eye, re::near_from("40")));
        re::NearBudget b;
        b.begin(60);
        uint32_t told = 0;
        for (uint64_t k = 0; k < 10; k++) told += b.take(0xaa, 100 + k, true) ? 1u : 0u;
        CHECK("a program's placed draws: 4 a frame", told == re::kNearProgramPlaced);
        CHECK("the same place again is not told", b.take(0xbb, 5, true) && !b.take(0xbb, 5, true));
        told = 0;
        for (uint64_t k = 0; k < 10; k++) told += b.take(0xcc, 200 + k, false) ? 1u : 0u;
        CHECK("and its draws with no place: 2", told == re::kNearProgramUnplaced);
        for (uint64_t p = 0; p < 300; p++) b.take(1000 + p, 5000 + p, true);
        CHECK("a frame's lines are capped", b.lines() == re::kNearFrameLines);
        b.begin(60);
        CHECK("the same frame keeps its budget", b.lines() == re::kNearFrameLines);
        b.begin(120);
        CHECK("a new read frame starts again", b.lines() == 0 && b.take(0xaa, 100, true));
        CHECK("records: once a program, 8 programs a frame", b.take_record(1) && !b.take_record(1) && b.take_record(2) && b.take_record(3) && b.take_record(4) && b.take_record(5) && b.take_record(6) && b.take_record(7) && b.take_record(8) && !b.take_record(9));
        // the picture points and what lies under them
        const auto pts = re::probes_from("960,540;1000,500;x,3;7,8");
        CHECK("points parsed up to the first bad one", pts.size() == 2 && pts[0].x == 960 && pts[0].y == 540 && !pts[0].fraction && pts[1].x == 1000 && pts[1].y == 500);
        const auto fr = re::probes_from("0.16,0.165;0.472,0.165;1.5,0.2;0.1,0.1");
        CHECK("fractions of the scene's size, as RX_VK_RT_HIT_PROBES has them (up to the first out of range)", fr.size() == 3 && fr[0].fraction && fr[0].px(1920) > 307.1f && fr[0].px(1920) < 307.3f && fr[0].py(1080) > 178.1f && fr[0].py(1080) < 178.3f && fr[1].fraction);
        CHECK("a pixel is a pixel at any size", pts[0].px(100) == 960 && pts[0].py(7) == 540);
        CHECK("none, none", re::probes_from(nullptr).empty() && re::probes_from("").empty() && re::probes_from("12").empty() && re::probes_from("-3,4").empty());
        CHECK("a point alone", re::probes_from("5,6").size() == 1);
        // a triangle covering the screen's centre of a 100 x 100 picture: clip corners (-0.5,-0.5), (0.5,-0.5), (0,0.5) at w 2, z/w 0.25, 0.5, 0.75
        const float c0[4] = {-1, -1, 0.5f, 2}, c1[4] = {1, -1, 1.0f, 2}, c2[4] = {0, 1, 1.5f, 2};
        float z = 0;
        CHECK("the middle of the picture is in it, its depth between the corners'", re::probe_hits(c0, c1, c2, 49.5f, 49.5f, 100, 100, &z) && z > 0.25f && z < 0.75f);
        CHECK("a corner of the picture is not", !re::probe_hits(c0, c1, c2, 1, 1, 100, 100, &z) && !re::probe_hits(c0, c1, c2, 99, 99, 100, 100, &z));
        const float behind[4] = {-1, -1, 0.5f, -2};
        CHECK("a corner behind the camera is no hit", !re::probe_hits(behind, c1, c2, 49.5f, 49.5f, 100, 100, &z));
        re::NearLine n;
        n.frame = 6000, n.prog = 0x6632b6fd1c32da37ull, n.verdict = "refused", n.why = "an instruction the lifting does not know", n.detail = 89, n.has_pos = true, n.dist = 4.5f;
        n.pos[0] = 3.2f, n.pos[1] = 102.4f, n.pos[2] = 18.9f, n.radius = 0.3f, n.tris = 278, n.instances = 1, n.blend = 1, n.src = 5, n.dst = 6, n.eq = 1, n.depth_write = 0;
        n.textures = "[c2+0x20 @1234 128x128/8 n40]", n.storage = "c5=424 cmask=3c";
        const std::string text = re::format_near(n);
        CHECK("a near line", text.rfind("vk: rt emit: near frame=6000 prog=6632b6fd1c32da37 verdict=refused why=an instruction the lifting does not know detail=89 dist=4.5 pos=3.2,102.4,18.9 radius=0.3 tris=278 inst=1", 0) == 0 &&
                             has(text, "blend=1 src=5 dst=6 eq=1 dw=0 tex=[c2+0x20 @1234 128x128/8 n40] sb=c5=424 cmask=3c"));
        n.has_pos = false;
        CHECK("with no place", has(re::format_near(n), "dist=- pos=- radius=-"));
        CHECK("a particle system's draw says so", !has(re::format_near(n), "particle=1") && (n.particle = true, has(re::format_near(n), "sb=c5=424 cmask=3c particle=1")));
        const uint32_t words[4] = {0x3f800000u, 0, 0xdeadbeefu, 7};
        CHECK("a record line", re::format_record(6000, 0xedd50455bcaa915dull, 2, 31, words, 4) == "vk: rt emit: record frame=6000 prog=edd50455bcaa915d instance=2 index=31 words=3f800000,0,deadbeef,7");
    }
    std::puts("ok");
    return 0;
}
