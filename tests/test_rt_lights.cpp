// The game's list of local lights, decoded (gpu/vk/rt_lights_policy.h), run on invented blocks: a point light, a spot, a sphere, volume types,
// records to skip, a truncated block, wrong headers, values that are not finite, a list with no lights, the capture's reads (none with the
// switch off), the buffer the passes get, and the attenuation on hand-computed numbers. tests/test_rt_lights.py builds and runs this.
// No Vulkan, no game: every number below is made up.
#include "../gpu/vk/rt_lights_policy.h"

#include <cmath>
#include <cstdio>
#include <cstddef>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rl = mkwvk::rt_lights;

namespace {
float bits_f(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

struct Rec {
    uint32_t w[rl::kWords]{};
    Rec& set(int i, float f) { std::memcpy(&w[i], &f, 4); return *this; }
};
// a point light: type 0, colour, range, place, the denominator 1 + 0 d + 0 d^2 unless given
Rec point(float r, float g, float b, float range, float x, float y, float z, float q0 = 1.0f, float q1 = 0.0f, float q2 = 0.0f) {
    Rec c;
    c.w[0] = rl::kTypePoint;
    c.set(4, r).set(5, g).set(6, b).set(7, 1.0f / range).set(8, x).set(9, y).set(10, z).set(12, q0).set(13, q1).set(14, q2);
    return c;
}
// a spot: a point light of type 1 with its cones (cosines), direction, exponent, near fade
Rec spot(float range, float inner, float outer, float dx, float dy, float dz, float exponent, float near_fade, float x = 0, float y = 0, float z = 0) {
    Rec c = point(1, 1, 1, range, x, y, z);
    c.w[0] = rl::kTypeSpot;
    c.set(11, inner).set(15, outer).set(16, dx).set(17, dy).set(18, dz).set(19, exponent).set(21, near_fade);
    return c;
}
Rec sphere(float range, float radius, float x, float y, float z) {
    Rec c = point(1, 1, 1, range, x, y, z, 0, 0, 0);
    c.w[0] = rl::kTypeSphere;
    c.set(11, 1.0f / radius);
    return c;
}
Rec of_type(Rec c, uint32_t type) { c.w[0] = type; return c; }
// a block: header (records in use, 0, capacity, 0), `capacity` records, 48 bytes after them
std::vector<uint8_t> block(const std::vector<Rec>& in_use, uint32_t capacity) {
    std::vector<uint8_t> b(rl::kHeadBytes + (size_t)capacity * rl::kWords * 4 + rl::kTailBytes, 0);
    const uint32_t head[4] = {(uint32_t)in_use.size(), 0, capacity, 0};
    std::memcpy(b.data(), head, sizeof head);
    for (size_t i = 0; i < in_use.size(); i++) std::memcpy(b.data() + rl::kHeadBytes + i * rl::kWords * 4, in_use[i].w, sizeof in_use[i].w);
    return b;
}
bool decode(const std::vector<uint8_t>& b, std::vector<rl::Lamp>& out) { return rl::decode_block(b.data(), b.size(), out); }
// the GPU record of the first light of a list of records
rl::GpuLight gpu_of(const Rec& r) {
    std::vector<rl::Lamp> l;
    decode(block({r}, 2), l);
    return l.empty() ? rl::GpuLight{} : rl::gpu_light(l[0]);
}
}  // namespace

int main() {
    // the switches
    CHECK("off by default", !rl::settings_from(nullptr, nullptr).on && !rl::settings_from("", "").on && rl::settings_from(nullptr, nullptr).log_every == 0);
    CHECK("on", rl::settings_from("1", nullptr).on && rl::settings_from("3", nullptr).on);
    CHECK("off", !rl::settings_from("0", "5").on && !rl::settings_from("x", nullptr).on && !rl::settings_from("-1", nullptr).on);
    CHECK("the log's cadence", rl::settings_from("1", "120").log_every == 120 && rl::settings_from("1", "-4").log_every == 0 &&
                                   rl::settings_from("1", "abc").log_every == 0 && rl::settings_from("1", "99999999").log_every == 1000000);

    // a list: a point light, a spot, a sphere, a fairy and a volume light, then records to skip
    std::vector<rl::Lamp> got;
    {
        Rec fairy = of_type(point(0.1f, 0.4f, 1.0f, 2.5f, 1.0f, 1.0f, 1.0f), 100);
        fairy.set(21, 0.3f);
        Rec volume = of_type(point(1, 1, 1, 6, 0, 0, 0), 103);
        std::vector<Rec> recs = {point(1.0f, 0.8f, 0.5f, 10.0f, 3.0f, 2.0f, 1.0f, 2.0f, 0.5f, 0.25f),
                                 spot(4.0f, 0.9f, 0.5f, 0.0f, -1.0f, 0.0f, 2.0f, 1.5f, -5.0f, 0.5f, 9.0f), sphere(8.0f, 0.1f, 1, 2, 3), fairy, volume,
                                 point(5.0f, 2.0f, 0.5f, 0.25f, 0.0f, 0.0f, 0.0f)};
        Rec skip = point(1, 1, 1, 5, 0, 0, 0);   // (type 5: a record to skip, whatever else it holds)
        skip.w[0] = rl::kTypeSkip;
        recs.push_back(skip);
        CHECK("a list decodes", decode(block(recs, 12), got) && got.size() == 6);
        const rl::Lamp& p = got[0];
        CHECK("a point light", p.type == rl::kTypePoint && p.place[0] == 3.0f && p.place[1] == 2.0f && p.place[2] == 1.0f && near(p.range, 10.0f, 1e-4f) &&
                                   p.inv_range == 1.0f / 10.0f && p.colour[0] == 1.0f && p.colour[1] == 0.8f && p.colour[2] == 0.5f && p.quad[0] == 2.0f &&
                                   p.quad[1] == 0.5f && p.quad[2] == 0.25f && p.way[0] == 0.0f && p.way[1] == 0.0f && p.cone[0] == 0.0f && p.exponent == 0.0f &&
                                   p.inv_radius == 0.0f && p.near_fade == 0.0f && !p.glow);
        const rl::Lamp& s = got[1];
        CHECK("a spot", s.type == rl::kTypeSpot && s.way[1] == -1.0f && s.place[2] == 9.0f && near(s.range, 4.0f) && s.cone[0] == 0.9f && s.cone[1] == 0.5f &&
                            s.exponent == 2.0f && s.near_fade == 1.5f && s.quad[0] == 1.0f && s.inv_radius == 0.0f);
        const rl::Lamp& q = got[2];
        CHECK("a sphere", q.type == rl::kTypeSphere && near(q.inv_radius, 10.0f, 1e-4f) && q.place[2] == 3.0f && q.quad[0] == 0.0f && q.cone[0] == 0.0f);
        CHECK("the fairy, a type of 100", got[3].type == 100 && got[3].near_fade == 0.3f && !got[3].glow && near(got[3].range, 2.5f) && got[3].quad[0] == 0.0f &&
                                              std::strcmp(rl::type_name(got[3].type), "fairy") == 0);
        CHECK("a volume type", got[4].type == 103 && got[4].near_fade == 0.0f && std::strcmp(rl::type_name(103), "volume") == 0);
        CHECK("a glow is a glow", got[5].glow && got[5].type == 0 && got[5].range < rl::kSmall);
        CHECK("the type's names", std::strcmp(rl::type_name(0), "point") == 0 && std::strcmp(rl::type_name(1), "spot") == 0 &&
                                      std::strcmp(rl::type_name(2), "sphere") == 0 && std::strcmp(rl::type_name(5), "unknown") == 0);
        // (the words that are not the old layout's "kind": a point light or a spot with any word 19 is a light all the same)
        for (float k : {0.0f, 1.0f, 2.0f, 3.0f, 7.5f}) {
            CHECK("word 19 of a point light is not read", decode(block({point(1, 1, 1, 5, 0, 0, 0).set(19, k)}, 2), got) && got.size() == 1 && got[0].exponent == 0.0f);
            CHECK("word 19 of a spot is its exponent", decode(block({spot(5, 0.9f, 0.5f, 0, 1, 0, k, 0).set(19, k)}, 2), got) && got.size() == 1 && got[0].exponent == k);
        }
        CHECK("a spot's direction is kept as it is", decode(block({spot(5, 0.9f, 0.5f, 0, 0, 2.0f, 1, 0)}, 2), got) && got.size() == 1 && got[0].way[2] == 2.0f);
    }

    // no lights: a list is still a list
    CHECK("zero lights", decode(block({}, 8), got) && got.empty());
    CHECK("a record count of zero with another capacity is not the list", [&] { auto b = block({}, 8); b[8] = 7; return !decode(b, got); }());
    CHECK("only records to skip: a list without lights", [&] { Rec o; o.w[0] = rl::kTypeSkip; return decode(block({o, o}, 4), got) && got.empty(); }());
    CHECK("types 3, 4 and 6 to 99 are not lights", [&] {
        for (uint32_t t : {3u, 4u, 6u, 50u, 99u})
            if (!decode(block({of_type(point(1, 1, 1, 5, 0, 0, 0), t)}, 2), got) || !got.empty()) return false;
        return true;
    }());

    // blocks that are not the list
    {
        const auto good = block({point(1, 1, 1, 5, 0, 0, 0)}, 4);
        CHECK("the good one", decode(good, got) && got.size() == 1);
        std::vector<uint8_t> truncated(good.begin(), good.end() - 1);
        CHECK("truncated: not a multiple of a record", !decode(truncated, got) && got.empty());
        std::vector<uint8_t> shorter(good.begin(), good.begin() + (long)(rl::kHeadBytes + rl::kWords * 4));
        CHECK("truncated to a head and a record, without the tail", !decode(shorter, got));
        std::vector<uint8_t> head_only(good.begin(), good.begin() + 8);
        CHECK("shorter than its header", !decode(head_only, got));
        CHECK("no bytes", !rl::decode_block(nullptr, 0, got) && !rl::decode_block(nullptr, 400, got));
        auto wrong_capacity = good;
        wrong_capacity[8] = 5;
        CHECK("capacity that is not the size's", !decode(wrong_capacity, got));
        auto too_many = good;
        too_many[0] = 5;   // (5 in use, capacity 4)
        CHECK("more in use than the capacity", !decode(too_many, got));
        CHECK("a block of zeros: capacity 0 is not the size's", !decode(std::vector<uint8_t>(rl::kHeadBytes + 4 * rl::kWords * 4 + rl::kTailBytes, 0), got));
        // a block too large to be the list
        const uint32_t huge_cap = (uint32_t)((rl::kBlockMost / (rl::kWords * 4)) + 8);
        std::vector<uint8_t> big(rl::kHeadBytes + (size_t)huge_cap * rl::kWords * 4 + rl::kTailBytes, 0);
        const uint32_t head[4] = {1, 0, huge_cap, 0};
        std::memcpy(big.data(), head, sizeof head);
        CHECK("larger than any list", !decode(big, got));
    }

    // values that are not a light's
    {
        auto one = [&](Rec r) { return decode(block({r}, 2), got) && got.size() == 1; };
        const float nan = bits_f(0x7fc00000u), inf = bits_f(0x7f800000u);
        const Rec base = point(1, 1, 1, 5, 2, 3, 4);
        const Rec sp = spot(5, 0.9f, 0.5f, 0, 1, 0, 2, 1, 2, 3, 4);
        const Rec sph = sphere(5, 0.5f, 2, 3, 4);
        Rec vol = of_type(base, 100);
        vol.set(21, 1.0f);
        CHECK("the bases are lights", one(base) && one(sp) && one(sph) && one(vol));
        // (the words each type reads must be finite; the others may hold anything: a sphere's word 12 is not read)
        struct Case { const char* name; Rec r; std::vector<int> words; };
        const Case cases[] = {{"point", base, {4, 5, 6, 7, 8, 9, 10, 12, 13, 14}},
                              {"spot", sp, {4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 21}},
                              {"sphere", sph, {4, 5, 6, 7, 8, 9, 10, 11}},
                              {"volume", vol, {4, 5, 6, 7, 8, 9, 10, 21}}};
        for (const Case& c : cases)
            for (int i : c.words) {
                CHECK("NaN in a word the type reads is refused", !one(Rec(c.r).set(i, nan)));
                CHECK("infinity in a word the type reads is refused", !one(Rec(c.r).set(i, inf)));
            }
        CHECK("NaN in a word a sphere does not read", one(Rec(sph).set(12, nan).set(15, nan).set(19, nan).set(21, nan)));
        CHECK("NaN in a word a point light does not read", one(Rec(base).set(11, nan).set(15, nan).set(16, nan).set(19, nan).set(21, nan)));
        CHECK("a negative colour", !one(Rec(base).set(5, -0.5f)));
        CHECK("no colour at all", !one(Rec(base).set(4, 0).set(5, 0).set(6, 0)));
        CHECK("a colour of 1e5", !one(Rec(base).set(4, 1e5f)));
        CHECK("a range of nothing: 1 / range is 0", !one(Rec(base).set(7, 0.0f)));
        CHECK("a negative one over range", !one(Rec(base).set(7, -2.0f)));
        CHECK("a one over range beyond 1000", !one(Rec(base).set(7, 5000.0f)));
        CHECK("a place a million units off", !one(Rec(base).set(9, 2e6f)));
        CHECK("a denominator of nothing", !one(Rec(base).set(12, 0).set(13, 0).set(14, 0)));
        CHECK("a negative denominator word", !one(Rec(base).set(13, -0.5f)));
        CHECK("a denominator of 1/d alone is a light", one(Rec(base).set(12, 0).set(13, 1.0f)));
        CHECK("a sphere with no radius", !one(Rec(sph).set(11, 0.0f)));
        CHECK("a negative near fade", !one(Rec(sp).set(21, -1.0f)) && !one(Rec(vol).set(21, -1.0f)));
        // (a spot's cones are anything finite: kept as they are)
        CHECK("cone words of any finite size", one(Rec(sp).set(11, -3e9f).set(15, 7.0f)));
        // (a good light among bad ones: the list keeps it, in its place)
        auto mixed = block({Rec(base).set(4, nan), point(1, 1, 1, 5, 0, 0, 0).set(4, 2.0f), Rec(base).set(7, 0.0f), point(1, 1, 1, 5, 0, 0, 0).set(4, 3.0f)}, 8);
        CHECK("bad records are skipped, the good kept in order", decode(mixed, got) && got.size() == 2 && got[0].colour[0] == 2.0f && got[1].colour[0] == 3.0f);
    }

    // more records in use than are read: kRead of them
    {
        std::vector<Rec> many(300, point(1, 1, 1, 5, 0, 0, 0));
        CHECK("at most kRead records are read", decode(block(many, 300), got) && got.size() == rl::kRead);
    }

    // the capture: nothing is read with the switch off, none bound, or a block too small; reads what it needs otherwise
    {
        const auto good = block({point(1, 1, 1, 5, 0, 0, 0), point(1, 1, 1, 5, 1, 1, 1)}, 4);
        int reads = 0;
        auto read = [&](uint64_t at, void* to, uint64_t n) {
            reads++;
            if (at < 0x1000 || at - 0x1000 + n > good.size()) return false;
            std::memcpy(to, good.data() + (at - 0x1000), n);
            return true;
        };
        std::vector<rl::Lamp> out;
        const rl::Settings off = rl::settings_from(nullptr, nullptr), on = rl::settings_from("1", nullptr);
        CHECK("off: no read, no list", !rl::capture(off, 0x1000, good.size(), read, out) && reads == 0 && out.empty());
        CHECK("off: even with a log asked for", !rl::capture(rl::settings_from("0", "10"), 0x1000, good.size(), read, out) && reads == 0);
        CHECK("on, no block bound: no read", !rl::capture(on, 0, good.size(), read, out) && reads == 0);
        CHECK("on, a block of 8 bytes: no read", !rl::capture(on, 0x1000, 8, read, out) && reads == 0);
        CHECK("on: the list, two reads", rl::capture(on, 0x1000, good.size(), read, out) && reads == 2 && out.size() == 2 && out[1].place[0] == 1.0f);
        reads = 0;
        CHECK("on, not a list: only the header read", !rl::capture(on, 0x1000, good.size() + 1, read, out) && reads == 1);
        auto unreadable = [&](uint64_t, void*, uint64_t) { reads++; return false; };
        reads = 0;
        CHECK("on, memory that cannot be read", !rl::capture(on, 0x1000, good.size(), unreadable, out) && reads == 1);
        auto half = [&](uint64_t at, void* to, uint64_t n) { return at == 0x1000 && read(at, to, n); };
        CHECK("on, the records unreadable", !rl::capture(on, 0x1000, good.size(), half, out));
    }

    // the buffer the passes get: the record is 80 bytes (a multiple of 16), a header of 16, 64 lamps at most
    {
        CHECK("the record's size", sizeof(rl::GpuLight) == 80 && sizeof(rl::GpuLight) % 16 == 0 && rl::kGpuHeadBytes == 16 && rl::kGpuBytes == 16 + 64 * 80);
        std::vector<rl::Lamp> two(2);
        two[0].place[0] = 1.5f, two[0].inv_range = 0.1f, two[0].colour[2] = 0.25f, two[0].type = 1, two[0].way[1] = -1.0f, two[0].quad[2] = 0.5f;
        two[0].cone[0] = 0.9f, two[0].cone[1] = 0.4f, two[0].exponent = 2.0f, two[0].near_fade = 1.25f, two[0].inv_radius = 8.0f;
        two[1].type = 100;
        std::vector<uint8_t> bytes;
        CHECK("two lamps", rl::gpu_bytes(two, bytes) == 2 && bytes.size() == 16 + 2 * 80);
        uint32_t count = 0;
        std::memcpy(&count, bytes.data(), 4);
        rl::GpuLight g;
        std::memcpy(&g, bytes.data() + 16, sizeof g);
        CHECK("the header counts", count == 2);
        CHECK("the record", g.position[0] == 1.5f && g.inv_range == 0.1f && g.colour[2] == 0.25f && g.type == 1 && g.direction[1] == -1.0f && g.quad[2] == 0.5f &&
                                g.cone[0] == 0.9f && g.cone[1] == 0.4f && g.exponent == 2.0f && g.near_fade == 1.25f && g.inv_radius == 8.0f);
        std::vector<rl::Lamp> many(70);
        for (size_t i = 0; i < many.size(); i++) many[i].type = 100 + (uint32_t)i;
        CHECK("64 lamps at most, the first", rl::gpu_bytes(many, bytes) == 64 && bytes.size() == rl::kGpuBytes);
        std::memcpy(&g, bytes.data() + 16 + 63 * 80, sizeof g);
        CHECK("the 64th is the 64th", g.type == 163);
        CHECK("none", rl::gpu_bytes({}, bytes) == 0 && bytes.size() == 16);
        // (a list that did not change is the same list: what decides an upload)
        std::vector<rl::Lamp> a = {rl::Lamp()}, b = {rl::Lamp()};
        CHECK("equal lists", a == b);
        b[0].place[0] = 1.0f;
        CHECK("a lamp that moved", a != b);
        b = a;
        b[0].exponent = 3.0f;
        CHECK("a spot's exponent that changed", a != b);
    }

    // the attenuation, on numbers worked out by hand (tolerances far above float rounding, far below any term)
    {
        const Rec pt = point(1, 1, 1, 10.0f, 0, 5, 0, 1.0f, 0.0f, 0.01f);   // (range 10, denominator 1 + 0.01 d^2)
        const rl::GpuLight p = gpu_of(pt);
        CHECK("a point light at the lamp: 1", near(rl::attenuation(p, 0.0f, 0.0f), 1.0f));
        CHECK("at half the range: (1 - 1/16)^2 / 1.25 = 0.703125", near(rl::attenuation(p, 5.0f, 0.0f), 0.703125f, 1e-5f));
        CHECK("at the range: 0", near(rl::attenuation(p, 10.0f, 0.0f), 0.0f, 1e-6f));
        CHECK("beyond the range: 0, not the window's rise again", rl::attenuation(p, 12.0f, 0.0f) == 0.0f && rl::attenuation(p, 1e4f, 0.0f) == 0.0f);
        CHECK("a point light does not read the cone", rl::attenuation(p, 5.0f, -1.0f) == rl::attenuation(p, 5.0f, 1.0f));
        CHECK("a denominator of zero is held, not infinite", std::isfinite(rl::attenuation(gpu_of(point(1, 1, 1, 10, 0, 0, 0, 0.0f, 1.0f, 0.0f)), 0.0f, 0.0f)));

        // a spot: range 10, cones 0.9 / 0.5, exponent 2, near fade 2, denominator 1
        const rl::GpuLight s = gpu_of(spot(10.0f, 0.9f, 0.5f, 0, -1, 0, 2.0f, 2.0f));
        CHECK("a spot inside the inner cone, in the near fade: window * 4/64 = 0.0624875", near(rl::attenuation(s, 1.0f, 1.0f), 0.0624875f, 1e-5f));
        CHECK("a spot at its place: the near fade is 0", rl::attenuation(s, 0.0f, 1.0f) == 0.0f);
        CHECK("a spot past the near fade, on the inner cone's edge: window 0.94945536", near(rl::attenuation(s, 4.0f, 0.9f), 0.94945536f, 1e-5f));
        CHECK("a spot between the cones, halfway: t = 0.5, t^2 = 0.25", near(rl::attenuation(s, 4.0f, 0.7f), 0.23736384f, 1e-5f));
        CHECK("a spot at the outer cone's edge: 0", near(rl::attenuation(s, 4.0f, 0.5f), 0.0f, 1e-6f));
        CHECK("a spot outside the outer cone: 0", rl::attenuation(s, 4.0f, 0.4f) == 0.0f && rl::attenuation(s, 4.0f, -1.0f) == 0.0f);
        const rl::GpuLight s0 = gpu_of(spot(10.0f, 0.9f, 0.5f, 0, -1, 0, 2.0f, 0.0f));
        CHECK("a near fade of 0 is none", near(rl::attenuation(s0, 0.0f, 1.0f), 1.0f) && near(rl::attenuation(s0, 4.0f, 1.0f), 0.94945536f, 1e-5f));
        CHECK("a spot's range still ends it", near(rl::attenuation(s0, 10.0f, 1.0f), 0.0f, 1e-6f));
        CHECK("the fade is x^6 (7 - 6x): d = 1.5 of 2: 0.75^6 * 2.5 = 0.44494629", near(rl::near_factor(2.0f, 1.5f), 0.44494629f, 1e-5f) &&
                                                                              rl::near_factor(2.0f, 2.0f) == 1.0f && rl::near_factor(2.0f, 9.0f) == 1.0f);

        // a sphere: radius 0.5, range 10
        const rl::GpuLight q = gpu_of(sphere(10.0f, 0.5f, 0, 0, 0));
        CHECK("a sphere inside its radius: the window alone", near(rl::attenuation(q, 0.25f, 0.0f), 1.0f, 1e-5f));
        CHECK("a sphere at 4 radii: window 0.99680256 / 16", near(rl::attenuation(q, 2.0f, 0.0f), 0.06230016f, 1e-6f));
        CHECK("a sphere at its range: 0", near(rl::attenuation(q, 10.0f, 0.0f), 0.0f, 1e-6f));

        // 100 and up: window / (1 + max(d - w21, 0.001)^2), w21 = 1
        Rec vr = of_type(point(1, 1, 1, 10.0f, 0, 0, 0), 100);
        vr.set(21, 1.0f);
        const rl::GpuLight v = gpu_of(vr);
        CHECK("a type of 100 within w21 of the lamp: about 1", near(rl::attenuation(v, 0.0f, 0.0f), 1.0f, 1e-5f));
        CHECK("a type of 100 at d = 3: window 0.98386561 / 5", near(rl::attenuation(v, 3.0f, 0.0f), 0.19677312f, 1e-6f));
        CHECK("a type of 100 at the range: 0", near(rl::attenuation(v, 10.0f, 0.0f), 0.0f, 1e-6f));
        rl::GpuLight skipped = p;
        skipped.type = rl::kTypeSkip;
        CHECK("a type that is not a light gives nothing", rl::attenuation(skipped, 1.0f, 1.0f) == 0.0f);

        // at a point: the way to the lamp, the cone from it, the diffuse scale
        const float origin[3] = {0, 0, 0}, up[3] = {0, 1, 0}, down[3] = {0, -1, 0}, side[3] = {1, 0, 0}, slant[3] = {0.6f, 0.8f, 0};
        float to[3];
        CHECK("incident: the lamp 5 above", near(rl::incident(p, origin, to), 0.703125f, 1e-5f) && near(to[0], 0.0f) && near(to[1], 1.0f) && near(to[2], 0.0f));
        CHECK("diffuse, facing the lamp: 0.703125 / pi", near(rl::diffuse_scale(p, origin, up), 0.703125f * 0.31830988618f, 1e-5f));
        CHECK("diffuse at a slant: n . l = 0.8", near(rl::diffuse_scale(p, origin, slant), 0.8f * 0.703125f * 0.31830988618f, 1e-5f));
        CHECK("diffuse, side on or turned away: 0", rl::diffuse_scale(p, origin, side) == 0.0f && rl::diffuse_scale(p, origin, down) == 0.0f);
        const float at_lamp[3] = {0, 5, 0};
        CHECK("at the lamp: no direction, no diffuse, no NaN", near(rl::incident(p, at_lamp, to), 1.0f) && to[0] == 0.0f && to[1] == 0.0f && rl::diffuse_scale(p, at_lamp, up) == 0.0f);
        // (a spot at (0,5,0) pointing down, range 10, cones 0.9 / 0.5, exponent 2, no near fade)
        const rl::GpuLight sd = gpu_of(spot(10.0f, 0.9f, 0.5f, 0, -1, 0, 2.0f, 0.0f, 0, 5, 0));
        CHECK("a spot lights the point under it with the window alone: 0.87890625", near(rl::incident(sd, origin, to), 0.87890625f, 1e-5f));
        const float off_axis[3] = {5, 0, 0};   // (d = 7.0711, cone cosine 0.70711: t = 0.51777, t^2 = 0.26808, window 0.5625)
        CHECK("a spot's penumbra from its position", near(rl::incident(sd, off_axis, to), 0.5625f * 0.26808f, 1e-4f));
        const float behind[3] = {0, 10, 0};
        CHECK("a spot gives nothing behind it", rl::incident(sd, behind, to) == 0.0f);
    }

    // the record's layout, for tests/test_rt_lights.py to compare with the shader's
    std::printf("size RtLight %zu\n", sizeof(rl::GpuLight));
    std::printf("offset position %zu\noffset inv_range %zu\noffset colour %zu\noffset type %zu\noffset direction %zu\noffset exponent %zu\n"
                "offset quad %zu\noffset near_fade %zu\noffset cone %zu\noffset inv_radius %zu\noffset origin %zu\n",
                offsetof(rl::GpuLight, position), offsetof(rl::GpuLight, inv_range), offsetof(rl::GpuLight, colour), offsetof(rl::GpuLight, type),
                offsetof(rl::GpuLight, direction), offsetof(rl::GpuLight, exponent), offsetof(rl::GpuLight, quad), offsetof(rl::GpuLight, near_fade),
                offsetof(rl::GpuLight, cone), offsetof(rl::GpuLight, inv_radius), offsetof(rl::GpuLight, origin));
    std::printf("head %u max %u\n", rl::kGpuHeadBytes, rl::kGpuMost);
    std::printf("ok\n");
    return 0;
}
