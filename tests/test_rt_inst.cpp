// The ray tracing scene's persistent instance store (gpu/vk/rt_inst_policy.h), run on invented instances. tests/test_rt_inst.py builds and runs this.
// No Vulkan, no game.
#include "../gpu/vk/rt_inst_policy.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace inst = mkwvk::rt::inst;
using inst::Bytes;
using inst::Run;
using inst::Store;

namespace {
Bytes instance(uint8_t mask, uint64_t reference, float x = 0) {
    Bytes b;
    b.b[inst::kMaskAt] = mask;
    std::memcpy(b.b.data() + inst::kReferenceAt, &reference, 8);
    std::memcpy(b.b.data() + 12, &x, 4);
    return b;
}
inst::Near at(uint64_t gh, float x, float y = 0, float z = 0) {
    float m[12] = {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z};
    return inst::near_of(gh, m);
}
std::vector<Run> runs(Store& s) {
    std::vector<Run> r;
    s.take_inst_runs(r);
    return r;
}
}   // namespace

int main() {
    Store s;
    int blas[4];
    // the first frame: rows for slots in 256s, every one inactive and written
    s.begin(512, true);
    CHECK("rows", s.base() == 512);
    CHECK("empty", s.live() == 0);
    {
        std::vector<Run> r;
        const bool all = s.take_inst_runs(r);
        CHECK("all rows written the first time", all && r.size() == 1 && r[0].first == 0 && r[0].second == 511);
    }
    // slots and their rows
    const uint32_t a = s.alloc(101, at(1, 0), inst::kStatic, &blas[0], 1000, true);
    const uint32_t b = s.alloc(102, at(2, 10), inst::kRemembered, &blas[1], 1000, true);
    const uint32_t c = s.alloc(103, at(3, 20), inst::kRemembered, &blas[1], 1000, true);
    CHECK("slots from the start", a == 0 && b == 1 && c == 2 && s.live() == 3 && s.live_of(inst::kRemembered) == 2);
    CHECK("the same key is not stored twice", s.alloc(101, at(9, 50), inst::kStatic, &blas[0], 1000, true) == inst::kNoSlot);
    s.put(a, instance(0x80, 0xaa), false, 0);
    s.put(b, instance(0x01, 0xbb), true, 1);
    s.put(c, instance(0x80, 0xcc), false, 0);
    // a frame later: only what changed is written
    s.begin(512, false);
    s.settle();
    runs(s);
    s.put(a, instance(0x80, 0xaa), false, 0);   // (the same: no write)
    CHECK("an unchanged slot writes nothing", runs(s).empty());
    s.put(b, instance(0x01, 0xb2), true, 1);
    s.put(c, instance(0x80, 0xc2), false, 0);
    {
        const std::vector<Run> r = runs(s);
        CHECK("two consecutive changed slots are one run", r.size() == 1 && r[0].first == 1 && r[0].second == 2);
    }
    CHECK("the class counts", s.class_count(0) == 2 && s.class_count(1) == 1);
    // release and reuse
    s.release(b);
    CHECK("released slot is inactive on the GPU", s.gpu(b).b[inst::kMaskAt] == 0 && s.live() == 2);
    CHECK("its key is free", s.find(102) == inst::kNoSlot);
    CHECK("its class is gone", s.class_count(1) == 0);
    const uint32_t d = s.alloc(104, at(4, 30), inst::kStatic, &blas[2], 1000, true);
    CHECK("the lowest freed slot is taken again", d == b);
    s.put(d, instance(0x40, 0xdd), false, 0);
    CHECK("no stale class of the old owner", s.class_count(1) == 0 && s.class_count(0) == 3);
    // the limit and the rows of the frame
    CHECK("no slot over the limit", s.alloc(105, at(5, 40), inst::kStatic, &blas[2], 3, true) == inst::kNoSlot);
    // near duplicates: the same geometry within 2 cm cells, the same rotation
    CHECK("a near duplicate is refused", s.alloc(106, at(1, 0.01f), inst::kStatic, &blas[3], 1000, true) == inst::kNoSlot);
    CHECK("a far one is not", s.alloc(107, at(1, 5.0f), inst::kStatic, &blas[3], 1000, true) != inst::kNoSlot);
    CHECK("another geometry at the same place is not a duplicate", s.alloc(108, at(77, 0.0f), inst::kStatic, &blas[3], 1000, true) != inst::kNoSlot);
    CHECK("without the test it is stored", s.alloc(109, at(1, 0.01f), inst::kStatic, &blas[3], 1000, false) != inst::kNoSlot);
    CHECK("near_dup says it too", s.near_dup(at(1, 0.015f)) && !s.near_dup(at(1, 100.0f)));
    {   // (a rotation a little off, within 0.05, in a cell next to it: the looser test)
        float m[12] = {1, 0.03f, 0, 0.0f, -0.03f, 1, 0, 0, 0, 0, 1, 0};
        CHECK("a slightly turned copy is a near duplicate", s.near_dup(inst::near_of(1, m)));
        float far[12] = {1, 0.2f, 0, 0.0f, -0.2f, 1, 0, 0, 0, 0, 1, 0};
        CHECK("a more turned one is not", !s.near_dup(inst::near_of(1, far)));
    }
    // hidden by the camera's own draw: this frame, and shown again the frame after it is gone
    s.begin(512, false);
    s.settle();
    runs(s);
    s.hide_for(101, at(1, 0), true);
    CHECK("the slot with the key is hidden", s.hidden(a) && s.gpu(a).b[inst::kMaskAt] == 0 && s.gpu(a).b[inst::kReferenceAt] == 0);
    CHECK("its real instance is kept", s.real(a).b[inst::kMaskAt] == 0x80);
    CHECK("the slot and the near duplicate stored beside it are hidden", s.suppressed_now() == 2);
    s.settle();
    CHECK("hidden still: it was this frame's", s.hidden(a));
    s.begin(512, false);   // (next frame: nobody hides it)
    s.settle();
    CHECK("shown again", !s.hidden(a) && s.gpu(a).b[inst::kMaskAt] == 0x80 && s.suppressed_now() == 0);
    CHECK("and written", !runs(s).empty());
    s.begin(512, false);   // (hidden for two frames in a row: not shown in between)
    s.hide_for(101, at(1, 0), true);
    s.settle();
    runs(s);
    s.begin(512, false);
    s.hide_for(101, at(1, 0), true);
    s.settle();
    CHECK("hidden across frames with no write between", s.hidden(a) && runs(s).empty());
    // a near duplicate of the camera's draw is hidden too
    s.begin(512, false);
    s.hide_for(9999, at(1, 0.015f), true);
    CHECK("a stored instance near the camera's is hidden", s.hidden(a));
    s.settle();
    s.begin(512, false);
    s.settle();
    // a bottom level changes or goes
    s.put(a, instance(0x80, 0xaa), false, 0);
    runs(s);
    CHECK("pinned while a slot uses it", s.pinned(&blas[0]) && !s.pinned(&blas[3] + 100));
    s.bottom_changed(&blas[0], true);
    CHECK("gone: inactive on the GPU now", s.gpu(a).b[inst::kMaskAt] == 0 && s.urgent(a));
    CHECK("urgent slots are due whatever the frame", s.due(a, 12345, false) && s.due(a, 12346, false));
    s.put(a, instance(0x80, 0xa2), false, 0);
    CHECK("written again, no more urgent", !s.urgent(a) && s.gpu(a).b[inst::kReferenceAt] == 0xa2);
    s.bottom_changed(&blas[0], false);
    CHECK("changed: written by the next put, stays on the GPU meanwhile", s.urgent(a) && s.gpu(a).b[inst::kMaskAt] == 0x80);
    s.release_kind(inst::kStatic);
    CHECK("a kind goes whole", s.live_of(inst::kStatic) == 0 && s.live_of(inst::kRemembered) == 1 && !s.pinned(&blas[0]));
    // due: one in 16 by the slot's number, one in 4 with alpha, all when asked
    {
        Store t;
        t.begin(512, true);
        int bl = 0;
        const uint32_t x = t.alloc(1, at(1, 0), inst::kRemembered, &bl, 1000, true);
        t.put(x, instance(0x80, 1), false, 0);
        const uint32_t y = t.alloc(2, at(2, 0), inst::kRemembered, &bl, 1000, true);
        t.put(y, instance(0x80, 2), true, 1);
        int due_x = 0, due_y = 0;
        for (uint64_t f = 0; f < 64; f++) due_x += t.due(x, f, false), due_y += t.due(y, f, false);
        CHECK("one frame in 16", due_x == 4);
        CHECK("one in 4 with alpha", due_y == 16);
        CHECK("all frames when asked", t.due(x, 3, true));
    }
    // the rows grow in 256s with room, and the rows they take over are written inactive (the frame before's placed instances were there)
    {
        Store t;
        t.begin(512, true);
        std::vector<Run> r;
        t.take_inst_runs(r);
        t.take_tab_runs(r);
        int bl = 0;
        for (uint32_t k = 0; k < 600; k++) {
            if (t.alloc(1000 + k, at(k + 1000, (float)k * 3), inst::kRemembered, &bl, 100000, false) == inst::kNoSlot) break;
        }
        CHECK("room for the frame's new ones only: 512 rows, 0 + headroom", t.live() == 512 && t.high_water() == 512);
        t.begin(512, false);
        CHECK("more rows next frame", t.base() >= 1024);
        t.take_inst_runs(r);
        CHECK("the new rows are written, inactive", !r.empty() && r.back().second == t.base() - 1 && t.gpu(t.base() - 1).b[inst::kMaskAt] == 0);
        bool all = false;
        t.take_tab_runs(r);
        CHECK("and their table rows", !r.empty() && r.back().second == t.base() - 1 && !all);
    }
    // room: the freed slots and the rows of the frame
    {
        Store t;
        t.begin(256, true);
        int bl = 0;
        CHECK("a frame's rows are its room", t.room() == 256);
        const uint32_t x = t.alloc(1, at(1, 0), inst::kStatic, &bl, 1000, false);
        CHECK("one taken", t.room() == 255);
        t.release(x);
        CHECK("and given back", t.room() == 256);
        t.begin(256, false);
        t.hide_for(1, at(1, 0), false);
        const uint32_t y = t.alloc(2, at(2, 0), inst::kStatic, &bl, 1000, false);
        t.hide_for(2, at(2, 0), false);
        CHECK("hidden in this frame", t.hidden_in(y) == t.frame());
    }
    // a full write on request
    s.begin(512, true);
    {
        std::vector<Run> r;
        CHECK("resync writes every row", s.take_inst_runs(r) && r.size() == 1 && r[0].second == s.base() - 1);
        CHECK("and every table row", s.take_tab_runs(r) && r.size() == 1);
    }
    std::puts("ok");
    return 0;
}
