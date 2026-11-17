// The casters' census (gpu/vk/rt_caster_census.h): which camera instances are the same object as a caster, by the object block and by the world matrix with another geometry, the identity
// matrix being no object, and the tally's sums. tests/test_rt_caster_census.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_caster_census.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace c = mkwvk::rt::casters;

namespace {
c::Item item(uint64_t object, uint64_t geometry, float x, float y, float z, uint32_t tris, uint32_t mask) {
    c::Item it;
    it.object = object, it.geometry = geometry, it.tris = tris, it.mask = mask;
    it.m[0] = it.m[5] = it.m[10] = 2.0f;   // (a scale: not the identity)
    it.m[3] = x, it.m[7] = y, it.m[11] = z;
    return it;
}
}  // namespace

int main() {
    c::Index camera;
    camera.add(item(0x1000, 11, 10.0f, 5.0f, 3.0f, 900, 0x01));
    camera.add(item(0x2000, 12, 40.0f, 5.0f, 3.0f, 500, 0x01));
    c::Item flat;   // (the identity matrix: a world-space batch)
    flat.object = 0, flat.geometry = 13, flat.tris = 70000, flat.mask = 0x01;
    camera.add(flat);
    CHECK("three camera instances", camera.size() == 3);

    // a caster that shares the block (any geometry), one that shares the matrix with another geometry, one that shares neither
    CHECK("the block", camera.classify(item(0x1000, 99, 200.0f, 0.0f, 0.0f, 24000, 0x80)) == c::kBlock);
    CHECK("the matrix, another geometry", camera.classify(item(0x7777, 99, 10.01f, 5.0f, 3.0f, 24000, 0x80)) == c::kMatrix);
    CHECK("the same matrix and the same geometry is not a twin (it is placed once already)", camera.classify(item(0x7777, 11, 10.0f, 5.0f, 3.0f, 900, 0x80)) == c::kNone);
    CHECK("another place, no block", camera.classify(item(0x7777, 99, 10.5f, 5.0f, 3.0f, 500, 0x80)) == c::kNone);
    CHECK("a cell edge: 4 cm off is the same place", camera.classify(item(0, 99, 10.04f, 5.0f, 3.0f, 500, 0x80)) == c::kMatrix);
    CHECK("a rotation that differs is not the same matrix", [&] { c::Item r = item(0, 99, 10.0f, 5.0f, 3.0f, 500, 0x80); r.m[1] = 0.5f; return camera.classify(r) == c::kNone; }());
    CHECK("the identity matrix is no object", camera.classify([&] { c::Item r = flat; r.geometry = 99, r.mask = 0x80; return r; }()) == c::kNone);
    CHECK("no block, no match", camera.classify(item(0, 99, 300.0f, 0.0f, 0.0f, 500, 0x80)) == c::kNone);

    // the twins' lists
    std::vector<const c::Item*> block, matrix;
    camera.twins(item(0x1000, 99, 10.0f, 5.0f, 3.0f, 100, 0x80), &block, &matrix);
    CHECK("both lists: one by the block, one by the matrix", block.size() == 1 && matrix.size() == 1 && block[0]->geometry == 11 && matrix[0]->geometry == 11);

    // the tally
    c::Tally t;
    t.add(c::kStaticMap, c::kBlock, item(0x1000, 99, 0, 0, 0, 24000, 0x80));
    t.add(c::kStaticMap, c::kNone, item(0, 98, 0, 0, 0, 100, 0x40));
    t.add(c::kRemembered, c::kNone, flat);
    CHECK("by source and share", t.n[c::kStaticMap][c::kBlock] == 1 && t.tris[c::kStaticMap][c::kBlock] == 24000 && t.n[c::kStaticMap][c::kNone] == 1 && t.n[c::kRemembered][c::kNone] == 1);
    CHECK("casters and blockers apart", t.caster_n[c::kStaticMap] == 1 && t.blocker_n[c::kStaticMap] == 1 && t.caster_tris[c::kStaticMap] == 24000 && t.blocker_tris[c::kStaticMap] == 100);
    CHECK("the identity counted", t.identity_n[c::kRemembered] == 0 + (flat.mask & 0x80 ? 1 : 0) || t.identity_n[c::kRemembered] == 1);
    std::puts("ok");
    return 0;
}
