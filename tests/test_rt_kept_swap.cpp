// The remembered copies a level of detail has replaced (gpu/vk/rt_kept_swap.h): a swap (something stands where the copy stood, began when it stopped, never drawn with it) lets the copy go; parts of one building drawn
// together, a culled building and a neighbour, a late arrival are kept; a far picture is replaced by one of several near parts. tests/test_rt_kept_swap.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_kept_swap.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace ks = mkwvk::rt::kept_swap;

namespace {
ks::Entry entry(uint64_t key, float x, float y, float z, float r, uint64_t seen, uint64_t streak) {
    ks::Entry e;
    e.key = key, e.c[0] = x, e.c[1] = y, e.c[2] = z, e.r = r, e.seen = seen, e.streak = streak;
    return e;
}
}  // namespace

int main() {
    ks::CoDrawn together;

    // the tree: the far picture (46 triangles, 18 m tall) last drawn at 100; the crown (860 triangles) began at 101
    const ks::Entry picture = entry(1, 28.8f, 110.7f, -23.8f, 10.4f, 100, 20);
    const ks::Entry crown = entry(2, 28.9f, 113.0f, -23.8f, 10.3f, 4000, 101);
    CHECK("the crown replaces the picture", ks::replaces(crown, picture, together));
    CHECK("not the other way round: the picture began long before the crown stopped", !ks::replaces(picture, crown, together));

    // the chain: the crown (kept, last drawn at 300) replaced by one of the near parts that began at 301
    const ks::Entry crown_kept = entry(2, 28.9f, 113.0f, -23.8f, 10.3f, 300, 101);
    const ks::Entry part = entry(3, 29.5f, 112.0f, -24.0f, 4.0f, 4000, 301);
    CHECK("a near part replaces the kept crown", ks::replaces(part, crown_kept, together));
    CHECK("a far picture is replaced by one of several near parts (a smaller sphere in the same place)", ks::replaces(part, entry(1, 28.8f, 110.7f, -23.8f, 10.4f, 300, 20), together));
    CHECK("a part too small against the picture (a factor over 6) is no replacement", !ks::replaces(entry(4, 29.0f, 111.0f, -23.8f, 1.5f, 4000, 301), picture, together));

    // the parts of one building: a roof and its walls, drawn together once
    const ks::Entry roof = entry(10, 0, 8, 0, 6, 500, 400);
    const ks::Entry walls = entry(11, 0, 4, 0, 7, 500, 501);
    ks::CoDrawn building;
    CHECK("without the history a part that began as the other stopped would look like a swap", ks::replaces(walls, roof, building));
    building.add(10, 11);
    CHECK("drawn together once: never a replacement", !ks::replaces(walls, roof, building) && !ks::replaces(roof, walls, building));

    // a culled building and a neighbour that came into view: centres 12 m apart against radii 8 and 10
    const ks::Entry hidden = entry(20, 0, 5, 0, 8, 700, 300);
    const ks::Entry neighbour = entry(21, 12, 5, 0, 10, 4000, 701);
    CHECK("a neighbour is not where it stood", !ks::replaces(neighbour, hidden, together));
    // and one that stands there but arrives long after
    CHECK("a late arrival: no swap", !ks::replaces(entry(22, 0.5f, 5, 0, 8, 4000, 900), hidden, together));
    CHECK("one that began long before it stopped: no swap", !ks::replaces(entry(23, 0.5f, 5, 0, 8, 4000, 200), hidden, together));
    CHECK("a copy never replaces itself", !ks::replaces(hidden, hidden, together));

    CHECK("overlap", ks::overlap(roof, walls) && !ks::overlap(hidden, entry(30, 100, 0, 0, 5, 0, 0)));
    ks::CoDrawn small;
    for (uint64_t i = 0; i < ks::CoDrawn::kCap + 10; i++) small.add(i, i + 1000000);
    CHECK("the history is capped", small.size() == ks::CoDrawn::kCap);
    CHECK("a full history refuses: a pair not learnt is no proof", small.full() && !ks::replaces(crown, picture, small));
    std::puts("ok");
    return 0;
}
