// The emission census's pure part (gpu/vk/rt_emit_policy.h), run on invented data: the switch, a line's key=value words, an emitter told once a
// read frame, the limit on lines (the counting goes on), the summary's words. tests/test_rt_emit.py builds and runs this. No Vulkan, no game: every
// number is made up.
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
    std::puts("ok");
    return 0;
}
