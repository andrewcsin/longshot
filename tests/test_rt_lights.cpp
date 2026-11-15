// The game's list of local lights, decoded (gpu/vk/rt_lights_policy.h), run on invented blocks: a list of lamps, the fairy, records that
// are not lamps, a truncated block, wrong headers, values that are not finite, a list with no lamps, the capture's reads (none with the
// switch off) and the buffer the passes get. tests/test_rt_lights.py builds and runs this. No Vulkan, no game: every number below is made up.
#include "../gpu/vk/rt_lights_policy.h"

#include <cmath>
#include <cstdio>
#include <cstddef>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rl = mkwvk::rt_lights;

namespace {
float bits_f(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

struct Rec {
    uint32_t w[rl::kWords]{};
    Rec& set(int i, float f) { std::memcpy(&w[i], &f, 4); return *this; }
};
// a lamp: its number, colour, range, place, and (kind 2) the way it points
Rec lamp(uint32_t number, float r, float g, float b, float range, float x, float y, float z, uint32_t kind = 0, float dx = 0, float dy = 0, float dz = 0) {
    Rec c;
    c.w[0] = number;
    c.set(4, r).set(5, g).set(6, b).set(7, 1.0f / range).set(8, x).set(9, y).set(10, z).set(11, 0.17f).set(15, 0.43f);
    c.set(16, dx).set(17, dy).set(18, dz).set(19, (float)kind);
    return c;
}
// a block: header (records in use, 0, capacity, 0), `capacity` records, 48 bytes after them
std::vector<uint8_t> block(const std::vector<Rec>& in_use, uint32_t capacity) {
    std::vector<uint8_t> b(rl::kHeadBytes + (size_t)capacity * rl::kWords * 4 + rl::kTailBytes, 0);
    const uint32_t head[4] = {(uint32_t)in_use.size(), 0, capacity, 0};
    std::memcpy(b.data(), head, sizeof head);
    for (size_t i = 0; i < in_use.size(); i++) std::memcpy(b.data() + rl::kHeadBytes + i * rl::kWords * 4, in_use[i].w, sizeof in_use[i].w);
    return b;
}
bool decode(const std::vector<uint8_t>& b, std::vector<rl::Lamp>& out) { return rl::decode_block(b.data(), b.size(), out); }
}  // namespace

int main() {
    // the switches
    CHECK("off by default", !rl::settings_from(nullptr, nullptr).on && !rl::settings_from("", "").on && rl::settings_from(nullptr, nullptr).log_every == 0);
    CHECK("on", rl::settings_from("1", nullptr).on && rl::settings_from("3", nullptr).on);
    CHECK("off", !rl::settings_from("0", "5").on && !rl::settings_from("x", nullptr).on && !rl::settings_from("-1", nullptr).on);
    CHECK("the log's cadence", rl::settings_from("1", "120").log_every == 120 && rl::settings_from("1", "-4").log_every == 0 &&
                                   rl::settings_from("1", "abc").log_every == 0 && rl::settings_from("1", "99999999").log_every == 1000000);

    // a list: an all-round lamp, one that points (a vector 2 long: normalised), the fairy, a glow, then records of another kind
    std::vector<rl::Lamp> got;
    {
        std::vector<Rec> recs = {lamp(7, 1.0f, 0.8f, 0.5f, 10.0f, 3.0f, 2.0f, 1.0f), lamp(8, 2.0f, 2.0f, 2.0f, 4.0f, -5.0f, 0.5f, 9.0f, 2, 0.0f, -1.0f, 0.0f),
                                 lamp(100, 0.1f, 0.4f, 1.0f, 2.5f, 1.0f, 1.0f, 1.0f), lamp(9, 5.0f, 2.0f, 0.5f, 0.25f, 0.0f, 0.0f, 0.0f)};
        Rec other;   // (no colour, no kind of light: not a lamp)
        other.w[0] = 55;
        other.set(7, 0.5f).set(19, 5.0f);
        recs.push_back(other);
        CHECK("a list decodes", decode(block(recs, 12), got) && got.size() == 4);
        CHECK("the first lamp", got[0].number == 7 && got[0].kind == 0 && got[0].place[0] == 3.0f && got[0].place[1] == 2.0f && got[0].place[2] == 1.0f &&
                                    std::fabs(got[0].range - 10.0f) < 1e-4f && got[0].colour[0] == 1.0f && got[0].colour[1] == 0.8f && got[0].colour[2] == 0.5f &&
                                    got[0].way[0] == 0.0f && got[0].way[1] == 0.0f && got[0].way[2] == 0.0f && !got[0].fairy && !got[0].glow);
        CHECK("its cone words are kept as they are", got[0].cone[0] == 0.17f && got[0].cone[1] == 0.43f);
        CHECK("a pointed lamp", got[1].kind == 2 && got[1].way[1] == -1.0f && got[1].place[2] == 9.0f && std::fabs(got[1].range - 4.0f) < 1e-5f);
        CHECK("the fairy", got[2].fairy && got[2].number == rl::kFairyNumber && !got[2].glow && std::fabs(got[2].range - 2.5f) < 1e-5f);
        CHECK("a glow is a glow", got[3].glow && !got[3].fairy && got[3].range < rl::kSmall);
        // (a pointed lamp's direction is turned to unit length when it is within the tolerance)
        std::vector<Rec> long_way = {lamp(1, 1, 1, 1, 5, 0, 0, 0, 2, 0.0f, 0.0f, 1.05f)};
        CHECK("a direction within the tolerance is normalised", decode(block(long_way, 2), got) && got.size() == 1 && std::fabs(got[0].way[2] - 1.0f) < 1e-6f);
    }

    // no lamps: a list is still a list
    CHECK("zero lamps", decode(block({}, 8), got) && got.empty());
    CHECK("a record count of zero with another capacity is not the list", [&] { auto b = block({}, 8); b[8] = 7; return !decode(b, got); }());
    CHECK("only records that are not lamps: a list without lamps", [&] { Rec o; o.w[0] = 3; return decode(block({o, o}, 4), got) && got.empty(); }());

    // blocks that are not the list
    {
        const auto good = block({lamp(1, 1, 1, 1, 5, 0, 0, 0)}, 4);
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

    // values that are not a lamp's
    {
        auto one = [&](Rec r) { return decode(block({r}, 2), got) && got.size() == 1; };
        const Rec base = lamp(1, 1, 1, 1, 5, 2, 3, 4);
        CHECK("the base is a lamp", one(base));
        const float nan = bits_f(0x7fc00000u), inf = bits_f(0x7f800000u);
        for (int i : {4, 5, 6, 7, 8, 9, 10, 11, 15, 16, 17, 18, 19}) {
            Rec n = base, f = base;
            n.set(i, nan), f.set(i, inf);
            CHECK("NaN in a record is refused", !one(n));
            CHECK("infinity in a record is refused", !one(f));
        }
        CHECK("a negative colour", !one(Rec(base).set(5, -0.5f)));
        CHECK("no colour at all", !one(Rec(base).set(4, 0).set(5, 0).set(6, 0)));
        CHECK("a colour of 1e5", !one(Rec(base).set(4, 1e5f)));
        CHECK("a range of nothing: 1 / range is 0", !one(Rec(base).set(7, 0.0f)));
        CHECK("a negative one over range", !one(Rec(base).set(7, -2.0f)));
        CHECK("a one over range beyond 1000", !one(Rec(base).set(7, 5000.0f)));
        CHECK("a place a million units off", !one(Rec(base).set(9, 2e6f)));
        CHECK("a kind of 1", !one(Rec(base).set(19, 1.0f)));
        CHECK("a kind of 3", !one(Rec(base).set(19, 3.0f)));
        CHECK("an all-round lamp with a direction", !one(Rec(base).set(17, 1.0f)));
        CHECK("a pointed lamp with none", !one(Rec(base).set(19, 2.0f)));
        CHECK("a pointed lamp with a vector of length 2", !one(Rec(base).set(19, 2.0f).set(17, 2.0f)));
        CHECK("a pointed lamp with a unit one", one(Rec(base).set(19, 2.0f).set(17, 1.0f)));
        // (the cone words are anything finite: kept as they are)
        CHECK("cone words of any finite size", one(Rec(base).set(11, -3e9f).set(15, 7.0f)));
        // (a good lamp among bad ones: the list keeps it, in its place)
        auto mixed = block({Rec(base).set(4, nan), lamp(2, 1, 1, 1, 5, 0, 0, 0), Rec(base).set(7, 0.0f), lamp(3, 1, 1, 1, 5, 0, 0, 0)}, 8);
        CHECK("bad records are skipped, the good kept in order", decode(mixed, got) && got.size() == 2 && got[0].number == 2 && got[1].number == 3);
    }

    // more records in use than are read: kRead of them
    {
        std::vector<Rec> many(300, lamp(4, 1, 1, 1, 5, 0, 0, 0));
        CHECK("at most kRead records are read", decode(block(many, 300), got) && got.size() == rl::kRead);
    }

    // the capture: nothing is read with the switch off, none bound, or a block too small; reads what it needs otherwise
    {
        const auto good = block({lamp(1, 1, 1, 1, 5, 0, 0, 0), lamp(2, 1, 1, 1, 5, 1, 1, 1)}, 4);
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
        CHECK("on: the list, two reads", rl::capture(on, 0x1000, good.size(), read, out) && reads == 2 && out.size() == 2 && out[1].number == 2);
        reads = 0;
        CHECK("on, not a list: only the header read", !rl::capture(on, 0x1000, good.size() + 1, read, out) && reads == 1);
        auto unreadable = [&](uint64_t, void*, uint64_t) { reads++; return false; };
        reads = 0;
        CHECK("on, memory that cannot be read", !rl::capture(on, 0x1000, good.size(), unreadable, out) && reads == 1);
        auto half = [&](uint64_t at, void* to, uint64_t n) { return at == 0x1000 && read(at, to, n); };
        CHECK("on, the records unreadable", !rl::capture(on, 0x1000, good.size(), half, out));
    }

    // the buffer the passes get: the record is 64 bytes, a header of 16, 64 lamps at most
    {
        CHECK("the record's size", sizeof(rl::GpuLight) == 64 && rl::kGpuHeadBytes == 16 && rl::kGpuBytes == 16 + 64 * 64);
        std::vector<rl::Lamp> two(2);
        two[0].place[0] = 1.5f, two[0].range = 9.0f, two[0].colour[2] = 0.25f, two[0].kind = 2, two[0].way[1] = -1.0f, two[0].number = 100;
        two[1].number = 3;
        std::vector<uint8_t> bytes;
        CHECK("two lamps", rl::gpu_bytes(two, bytes) == 2 && bytes.size() == 16 + 2 * 64);
        uint32_t count = 0;
        std::memcpy(&count, bytes.data(), 4);
        rl::GpuLight g;
        std::memcpy(&g, bytes.data() + 16, sizeof g);
        CHECK("the header counts", count == 2);
        CHECK("the record", g.position[0] == 1.5f && g.range == 9.0f && g.colour[2] == 0.25f && g.kind == 2 && g.direction[1] == -1.0f && g.number == 100);
        std::vector<rl::Lamp> many(70);
        for (size_t i = 0; i < many.size(); i++) many[i].number = (uint32_t)i;
        CHECK("64 lamps at most, the first", rl::gpu_bytes(many, bytes) == 64 && bytes.size() == rl::kGpuBytes);
        std::memcpy(&g, bytes.data() + 16 + 63 * 64, sizeof g);
        CHECK("the 64th is the 64th", g.number == 63);
        CHECK("none", rl::gpu_bytes({}, bytes) == 0 && bytes.size() == 16);
        // (a list that did not change is the same list: what decides an upload; a NaN in a cone word is no change)
        std::vector<rl::Lamp> a = {rl::Lamp()}, b = {rl::Lamp()};
        CHECK("equal lists", a == b);
        b[0].cone[1] = bits_f(0x7fc00000u), a[0].cone[1] = bits_f(0x7fc00000u);
        CHECK("equal by bytes", a == b);
        b[0].place[0] = 1.0f;
        CHECK("a lamp that moved", a != b);
    }

    // the record's layout, for tests/test_rt_lights.py to compare with the shader's
    std::printf("size RtLight %zu\n", sizeof(rl::GpuLight));
    std::printf("offset position %zu\noffset range %zu\noffset colour %zu\noffset kind %zu\noffset direction %zu\noffset number %zu\noffset cone %zu\noffset pad %zu\n",
                offsetof(rl::GpuLight, position), offsetof(rl::GpuLight, range), offsetof(rl::GpuLight, colour), offsetof(rl::GpuLight, kind),
                offsetof(rl::GpuLight, direction), offsetof(rl::GpuLight, number), offsetof(rl::GpuLight, cone), offsetof(rl::GpuLight, pad));
    std::printf("head %u max %u\n", rl::kGpuHeadBytes, rl::kGpuMost);
    std::printf("ok\n");
    return 0;
}
