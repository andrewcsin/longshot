// The ray tracing census's pure part (gpu/vk/rt_census_policy.h), run on invented data: the vertex formats, which attribute is the texture
// coordinate under each rule, the sRGB formats, the switch, a program told once and its wait for the geometry's colour, the limit on lines,
// the totals by class and the summary's words. tests/test_rt_census.py builds and runs this. No Vulkan, no game: every number is made up.
#include "../gpu/vk/rt_census_policy.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rc = mkwvk::rt_census;

namespace {
rc::Facts facts(uint64_t key, int cls = rc::kStatic) {
    rc::Facts f;
    f.key = key, f.cls = cls, f.mask = 1;
    return f;
}
bool has(const std::vector<std::string>& lines, const char* text) {
    for (const std::string& l : lines)
        if (l.find(text) != std::string::npos) return true;
    return false;
}
}  // namespace

int main() {
    // formats: the groups of twelve, the integers, the odd ones
    CHECK("R8 one component", rc::components(0x01) == 1 && rc::components(0x0C) == 1);
    CHECK("RG two", rc::components(0x0D) == 2 && rc::components(rc::fmt::RG16F) == 2 && rc::components(0x18) == 2);
    CHECK("RGB three, RGBA four", rc::components(rc::fmt::RGB32F) == 3 && rc::components(rc::fmt::RGBA16F) == 4 && rc::components(0x30) == 4);
    CHECK("packed and converted formats", rc::components(0x3D) == 4 && rc::components(0x3F) == 3 && rc::components(0x57) == 2 && rc::components(0x68) == 4);
    CHECK("no vertex format", rc::components(0) == 0 && rc::components(0x31) == 0 && rc::components(0x44) == 0 && rc::components(0x200) == 0);
    CHECK("integers", rc::is_integer(0x03) && rc::is_integer(0x0F) && rc::is_integer(0x14) && rc::is_integer(0x27) && rc::is_integer(0x30));
    CHECK("not integers", !rc::is_integer(rc::fmt::RG16F) && !rc::is_integer(rc::fmt::RG8) && !rc::is_integer(rc::fmt::RGBA16F) &&
                              !rc::is_integer(0x57) && !rc::is_integer(0));
    CHECK("names", rc::format_name(0x11) == "RG16F" && rc::format_name(0x01) == "R8" && rc::format_name(0x27) == "RGBA8UI" &&
                       rc::format_name(0x22) == "RGB32F" && rc::format_name(0x3D) == "0x3d");
    CHECK("the cut family", rc::cut_family_format(0x11) && rc::cut_family_format(0x12) && rc::cut_family_format(0x13) && rc::cut_family_format(0x16) &&
                                rc::cut_family_format(0x0D) && !rc::cut_family_format(0x14) && !rc::cut_family_format(0x29));

    // the coordinate under each rule: position, normal, then a coordinate at 2 in a static model
    {
        const rc::Attr a[4] = {{0x22, 0, 0}, {0x2B, 12, 0}, {0x11, 20, 0}, {0x25, 24, 0}};
        const rc::Uv u = rc::classify(a, 4, 0x0F);
        CHECK("first2 and read2 find attribute 2", u.first2 == 2 && u.read2 == 2 && u.read2_count == 1);
        CHECK("attr8 finds nothing in four attributes", u.attr8 == -1);
        CHECK("read2 needs the vertex stage to read it", rc::classify(a, 4, 0x0B).read2 == -1 && rc::classify(a, 4, 0x0B).first2 == 2);
    }
    {
        // a cut-out card: the family's attribute 8 and a joint pair at 6 that a rule must not take as a coordinate
        rc::Attr a[10];
        for (auto& x : a) x = {0x25, 0, 0};
        a[0] = {rc::fmt::RGB32F, 0, 0};
        a[6] = {0x0F, 40, 0};   // RG8UI
        a[8] = {rc::fmt::RG16F, 44, 0};
        const rc::Uv u = rc::classify(a, 10, 0x1FF);
        CHECK("attr8", u.attr8 == 8);
        CHECK("first2 takes the joints (the literal rule)", u.first2 == 6);
        CHECK("read2 skips integers", u.read2 == 8 && u.read2_count == 1);
        a[8].fmt = 0x14;   // RG16UI: not the family's
        CHECK("attr8 needs the family's format", rc::classify(a, 10, 0x1FF).attr8 == -1);
    }
    {
        rc::Attr a[3] = {{0x22, 0, 0}, {0x11, 12, 0}, {0x16, 16, 0}};
        CHECK("two coordinates are ambiguous", rc::classify(a, 3, 7).read2_count == 2 && rc::classify(a, 3, 7).read2 == 1);
        CHECK("the position is never a coordinate", rc::classify(a, 1, 1).first2 == -1 && rc::classify(nullptr, 0, 0).first2 == -1);
    }

    // sRGB
    CHECK("sRGB formats", rc::srgb_vk_format(43) && rc::srgb_vk_format(50) && rc::srgb_vk_format(132) && rc::srgb_vk_format(146) && rc::srgb_vk_format(158) &&
                              rc::srgb_vk_format(184));
    CHECK("not sRGB", !rc::srgb_vk_format(37) && !rc::srgb_vk_format(145) && !rc::srgb_vk_format(157) && !rc::srgb_vk_format(159) && !rc::srgb_vk_format(0));

    // the switch
    CHECK("off", rc::every_from(nullptr) == 0 && rc::every_from("") == 0 && rc::every_from("0") == 0 && rc::every_from("x") == 0 && rc::every_from("-3") == 0);
    CHECK("every n-th frame", rc::every_from("1") == 1 && rc::every_from("30") == 30 && rc::every_from("99999999") == 0);

    // a program is analysed once; one whose colour is not known yet waits a few census frames
    {
        rc::Census c;
        CHECK("ready: analysed at once", c.observe(7, 100, true) == rc::Seen::Analyse);
        CHECK("then never again", c.observe(7, 101, true) == rc::Seen::Again && c.observe(7, 102, false) == rc::Seen::Again);
        CHECK("not ready: waits", c.observe(8, 100, false) == rc::Seen::Pending && c.observe(8, 100, false) == rc::Seen::Pending);
        CHECK("a second frame is still waiting", c.observe(8, 130, false) == rc::Seen::Pending);
        CHECK("the third census frame analyses it", c.observe(8, 160, false) == rc::Seen::Analyse && c.observe(8, 190, false) == rc::Seen::Again);
        CHECK("or the colour arriving", c.observe(9, 100, false) == rc::Seen::Pending && c.observe(9, 130, true) == rc::Seen::Analyse);
    }

    // the totals and the line limit
    {
        rc::Census c;
        rc::Facts f = facts(1);
        f.mask = 0x02, f.uv.attr8 = 8, f.uv.first2 = 2, f.uv.read2 = 8, f.uv.read2_count = 1, f.textures = 2, f.textures_found = 2, f.views_array_tried = 1,
        f.views_array_ok = 1, f.colour = f.colour_srgb = f.colour_rt = true, f.alpha = f.alpha_is_colour = true, f.srgb_2d = 2;
        CHECK("a line is told", c.add(f));
        rc::Facts g = facts(1);   // (the same program again, another mask: not another program)
        g.mask = 0x01;
        c.add(g);
        rc::Facts m = facts(2, rc::kMesh);
        m.attrs = false, m.cards = true;
        c.add(m);
        const rc::ClassTotals& t = c.totals(rc::kStatic);
        CHECK("programs counted once, rows each", t.programs == 1 && t.rows == 2 && c.totals(rc::kMesh).programs == 1);
        CHECK("masks", t.by_mask[1] == 1 && t.by_mask[0] == 1);
        CHECK("rules", t.attr8 == 1 && t.first2 == 1 && t.read2 == 1 && t.read2_many == 0 && t.none == 1);   // (g has no coordinate: none)
        CHECK("textures and picks", t.textured == 1 && t.textures == 2 && t.views_array_ok == 1 && t.colour == 1 && t.colour_srgb == 1 && t.colour_rt == 1 && t.multi_srgb == 1 && t.alpha == 1 &&
                                        t.alpha_is_colour == 1);
        CHECK("a mesh program has no attributes and is no `none`", c.totals(rc::kMesh).noattr == 1 && c.totals(rc::kMesh).cards == 1 && c.totals(rc::kMesh).none == 0);
        c.draw(rc::kStatic), c.draw(rc::kStatic), c.draw(99), c.outside(rc::kStatic), c.outside(-1);
        CHECK("draws and the streams outside the pools", t.draws == 2 && t.outside == 1);
        CHECK("pools counted by their start", c.pool(0x1000) && !c.pool(0x1000) && c.pool(0x9000) && !c.pool(0) && c.pools() == 2);
        c.pool(0x40000000, 16ull << 20), c.pool(0x80000000, 64ull << 20);
        CHECK("pools' sizes in the summary", has(c.summary(1), "4 memory pools hold vertex streams (80 MB in all, the smallest 0 MB, the largest 64 MB"));
    }
    {
        rc::Census c;
        uint32_t told = 0;
        for (uint32_t i = 0; i < rc::kMaxLines + 50; i++)
            if (c.add(facts(1000 + i))) told++;
        CHECK("lines are bounded", told == rc::kMaxLines && c.lines() == rc::kMaxLines && c.dropped() == 50);
        CHECK("the totals go on past the limit", c.totals(rc::kStatic).programs == rc::kMaxLines + 50);
        rc::Census d;
        CHECK("a program of several lines counts them all", d.add(facts(1), 600) && d.add(facts(2), 100) && !d.add(facts(3), 1) && d.lines() == 700 && d.dropped() == 1);
        uint32_t summaries = 0;
        for (uint32_t i = 0; i < rc::kMaxSummaries + 10; i++)
            if (c.take_summary()) summaries++;
        CHECK("summaries are bounded", summaries == rc::kMaxSummaries);
        const auto lines = c.summary(1234);
        CHECK("a summary line a class and the pools", lines.size() == rc::kClasses + 1 && has(lines, " static: ") && has(lines, " skinned: ") &&
                                                           has(lines, " terrain: ") && has(lines, " mesh: ") && has(lines, "frame 1234") &&
                                                           has(lines, "memory pools hold vertex streams") && has(lines, "50 programs left out by the limit"));
    }
    {
        rc::Census c;
        for (uint32_t i = 0; i < rc::kMaxPrograms + 10; i++) c.observe(i, 5, true);
        CHECK("the table of programs is bounded", c.observe(rc::kMaxPrograms + 5, 5, true) == rc::Seen::Again && c.observe(3, 6, true) == rc::Seen::Again);
    }
    std::printf("ok\n");
    return 0;
}
