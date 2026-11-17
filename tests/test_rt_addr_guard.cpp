// The ranges of device addresses the replay gave back (gpu/vk/rt_addr_guard.h) and the hit records that name them: a record is withdrawn whenever one of its
// addresses is in a range given back after the last look, a ring that was overrun withdraws every record that names an address, a buffer that comes back at the
// same address does not revive a record, and the fault's line says where an address is. tests/test_rt_addr_guard.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_addr_guard.h"

#include <cstdio>
#include <cstdlib>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace ag = mkwvk::rt::addr_guard;
namespace hr = rt_hitrec;

namespace {
void put(uint32_t w[2], uint64_t v) { w[0] = static_cast<uint32_t>(v), w[1] = static_cast<uint32_t>(v >> 32); }
hr::Rec textured(uint64_t index, uint64_t vertex) {
    hr::Rec r = hr::no_texture(0, hr::kStatic);
    r.flags = hr::flags_of(hr::kKindTextured, false, 0, 0, hr::kStatic);
    r.program[0] = 0x1234, r.program[1] = 0x5678;
    put(r.index, index), put(r.vertex, vertex);
    return r;
}
}  // namespace

int main() {
    // the ring: in order, `since` gives what came after, overrun says lost
    {
        ag::Ring ring;
        std::vector<ag::Range> out;
        CHECK("empty ring, nothing since 0", ring.since(0, &out) && out.empty() && ring.last() == 0);
        ring.push(0x1000, 0x1000, 0xA0, 5, "mirror");
        ring.push(0x9000, 0x2000, 0xB0, 6, "import");
        CHECK("two since 0", ring.since(0, &out) && out.size() == 2 && out[0].seq == 1 && out[1].seq == 2);
        CHECK("one since 1", ring.since(1, &out) && out.size() == 1 && out[0].address == 0x9000);
        CHECK("none since the last", ring.since(2, &out) && out.empty());
        for (uint64_t i = 0; i < ag::Ring::kCapacity; i++) ring.push(0x100000 + i * 0x1000, 0x1000, 0xC0, 7, "mirror");
        CHECK("overrun: lost", !ring.since(0, &out) && out.size() == ag::Ring::kCapacity);
        CHECK("not lost for a look made lately", ring.since(ring.last() - 10, &out) && out.size() == 10);
        CHECK("the oldest are gone from find", !ring.find(0x1800) && ring.find(0x100000 + 5 * 0x1000 + 8));
    }
    // a record is withdrawn by any of its addresses, by range, whole
    {
        std::vector<ag::Range> given = {{0x4000, 0x1000, 0xA0, 5, 1, "mirror"}};
        CHECK("no ranges, no withdrawal", !ag::names_gone(textured(0x4000, 0x8000), {}, false));
        CHECK("index in the range", ag::names_gone(textured(0x4800, 0x8000), given, false));
        CHECK("vertex in the range", ag::names_gone(textured(0x2000, 0x4fff), given, false));
        CHECK("first byte of the range", ag::names_gone(textured(0x4000, 0x8000), given, false));
        CHECK("one past the range is another buffer's", !ag::names_gone(textured(0x5000, 0x8000), given, false));
        CHECK("one before the range is another buffer's", !ag::names_gone(textured(0x3fff, 0x8000), given, false));
        hr::Rec v = textured(0x2000, 0x8000);
        put(v.vcol, 0x4100);
        CHECK("the colour stream", ag::names_gone(v, given, false));
        hr::Rec s = textured(0x2000, 0x8000);
        put(s.s_addr[3], 0x4ff0);
        CHECK("a recipe stream", ag::names_gone(s, given, false));
        hr::Rec uv = textured(0x4010, 0x8000);
        uv.flags = hr::flags_of(hr::kKindUvOnly, false, 0, 0, hr::kStatic);
        CHECK("a coordinate-only record too", ag::names_gone(uv, given, false));
        hr::Rec card = textured(0x4010, 0x4020);   // (a card's index is the soup of ours, its vertex word unused)
        card.flags = hr::flags_of(hr::kKindCard, false, 0, 0, hr::kMesh);
        CHECK("a card's soup is not the game's", !ag::names_gone(card, given, false));
        hr::Rec none = hr::no_texture(hr::kWhyAddress, hr::kStatic);
        CHECK("a record with no address names none", !ag::names_gone(none, given, false) && !ag::names_gone(none, given, true));
        // an unknown range (its buffer's address was not known) and a lost ring withdraw everything that names an address
        std::vector<ag::Range> unknown = {{0, 0, 0xA0, 5, 2, "mirror"}};
        CHECK("an unknown range withdraws", ag::names_gone(textured(0x2000, 0x8000), unknown, false));
        CHECK("a lost ring withdraws", ag::names_gone(textured(0x2000, 0x8000), {}, true));
    }
    // the self-check's count: a record names an address unless it is a card's soup alone or has none
    {
        CHECK("names an address", ag::names_address(textured(0x4000, 0x8000)));
        hr::Rec card = textured(0x4010, 0x4020);
        card.flags = hr::flags_of(hr::kKindCard, false, 0, 0, hr::kMesh);
        CHECK("a card names none of the game's", !ag::names_address(card));
        CHECK("withdrawn names none", !ag::names_address(ag::withdrawn(textured(0x4000, 0x8000))));
    }
    // the withdrawn record: in no buffer, the programs' key kept, no address left
    {
        const hr::Rec r = ag::withdrawn(textured(0x4800, 0x8000));
        CHECK("kind none", hr::kind_of(r) == hr::kKindNone);
        CHECK("why: address", hr::why_of(r) == hr::kWhyAddress);
        CHECK("class kept", hr::class_of(r) == hr::kStatic);
        CHECK("programs kept", r.program[0] == 0x1234 && r.program[1] == 0x5678);
        CHECK("no address", !ag::join(r.index) && !ag::join(r.vertex) && !ag::join(r.vcol) && !ag::join(r.s_addr[0]) && !ag::join(r.s_addr[3]));
        CHECK("no slot", r.slot == hr::kNoSlot && r.resid == hr::kNoResid);
        CHECK("it names nothing: a second look leaves it", !ag::names_gone(r, {}, true));
    }
    // a buffer that comes back at the same address with other contents: the record made against the old one is withdrawn by the old range, and stays withdrawn
    // (the new buffer's range is not asked about the old record again: its slot is made again, which writes a record of the new buffer)
    {
        ag::Ring ring;
        std::vector<ag::Range> out;
        hr::Rec row = textured(0x4800, 0x8000);
        uint64_t seen = 0;
        ring.push(0x4000, 0x1000, 0xA0, 5, "mirror");
        seen = 0;
        ring.since(seen, &out);
        seen = ring.last();
        if (ag::names_gone(row, out, false)) row = ag::withdrawn(row);
        CHECK("withdrawn by the range", hr::kind_of(row) == hr::kKindNone);
        // the same address given to a new mirror, and the next look sees nothing new: the row is still the withdrawn one, not revived
        ring.since(seen, &out);
        CHECK("nothing new", out.empty());
        CHECK("not revived", hr::kind_of(row) == hr::kKindNone && !ag::join(row.index));
    }
    // the fault's line
    {
        ag::Ring ring;
        ring.push(0x342600000, 0x80000, 0x7fb0000000, 100, "mirror");
        const std::string a = ag::describe(0x342637000, ring, 103, "");
        CHECK("given back, which and how long ago", a.find("mirror given back") != std::string::npos && a.find("0x7fb0000000") != std::string::npos && a.find("3 submissions ago") != std::string::npos);
        const std::string b = ag::describe(0x900000, ring, 103, "the mirror of pool 0x7fab000000 (64 MB)");
        CHECK("live", b.find("is in the mirror of pool") != std::string::npos);
        const std::string c = ag::describe(0x900000, ring, 103, "");
        CHECK("none known", c.find("no buffer known") != std::string::npos);
    }
    std::puts("ok");
    return 0;
}
