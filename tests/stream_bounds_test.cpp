// The replay's copies of a recording's indexed binds (gpu/vk/vk_replay.cpp: NOP_VIEWPORTS, NOP_BIND_VBUF, NOP_BIND_TEX,
// NOP_BIND_SAMP, NOP_BIND_IMG), cut out of the renderer by tests/test_stream_bounds.py and run on records a hostile or
// broken game could write: a negative first, a count past the payload's array or the state's. The state's arrays sit
// between guards; nothing outside an array may change, and nothing is copied from past the payload.
#include "gpu/render/rx_nvn.h"
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using std::size_t;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
constexpr int kNvnStages = 8;
constexpr uint64_t kSentinel = 0xA5A5A5A5A5A5A5A5ull;

struct State {   // (the fields the cut cases touch, as gpu/vk/vk_state.h has them, with guards between)
    float g0[16][4];
    float viewport[16][4];
    float g1[16][4];
    NVNbufferRange g2[16];
    NVNbufferRange vbuf[16];
    NVNbufferRange g3[16];
    uint64_t g4[128];
    uint64_t tex[kNvnStages][128], samp[kNvnStages][128], img[kNvnStages][32];
    uint64_t g5[128];
    uint64_t bind_gen = 0;
    uint64_t tex_gen[kNvnStages] = {};
};
struct Header { uint32_t op, size; };

template <class T>
T payload(const uint8_t* a, uint32_t bytes) {   // (the renderer's: T's size, or the record's when shorter)
    T v{};
    std::memcpy(&v, a, bytes < sizeof v ? bytes : sizeof v);
    return v;
}
static int stage_logged;
void log_stage_bind(uint32_t, int) { stage_logged++; }
#include "stream_bounds_cut.inc"   // (handles_unchanged, cut out of the renderer)

static void apply(State& s, uint32_t op, const void* rec, uint32_t bytes) {
    const Header h{op, bytes + 8};
    const uint8_t* a = static_cast<const uint8_t*>(rec);
    const uint32_t avail = bytes;
    switch (h.op) {
#include "stream_bounds_cases.inc"   // (the replay's cases, cut out of the renderer)
    default: break;
    }
    (void)avail;
}

static bool all_bytes(const void* p, size_t n, uint8_t v) {
    for (size_t i = 0; i < n; i++)
        if (static_cast<const uint8_t*>(p)[i] != v) return false;
    return true;
}
static State* fresh() {
    State* s = static_cast<State*>(std::malloc(sizeof(State)));
    std::memset(s, 0xA5, sizeof *s);
    return s;
}
#define GUARDS_KEPT(s) (all_bytes((s)->g0, sizeof (s)->g0, 0xA5) && all_bytes((s)->g1, sizeof (s)->g1, 0xA5) && \
    all_bytes((s)->g2, sizeof (s)->g2, 0xA5) && all_bytes((s)->g3, sizeof (s)->g3, 0xA5) && \
    all_bytes((s)->g4, sizeof (s)->g4, 0xA5) && all_bytes((s)->g5, sizeof (s)->g5, 0xA5))

int main() {
    // a valid viewport bind: copied
    {
        State* s = fresh();
        nvn_p_viewports v{};
        v.first = 14, v.n = 2;
        for (int i = 0; i < 16; i++) for (int k = 0; k < 4; k++) v.v[i][k] = float(i * 4 + k);
        apply(*s, NOP_VIEWPORTS, &v, sizeof v);
        CHECK(s->viewport[14][0] == 0.f && s->viewport[15][3] == 7.f && GUARDS_KEPT(s));
        std::free(s);
    }
    // a negative first: nothing written before the array
    for (int first : {-1, -16, -40, -2147483647 - 1}) {
        State* s = fresh();
        nvn_p_viewports v{};
        v.first = first, v.n = 16;
        apply(*s, NOP_VIEWPORTS, &v, sizeof v);
        CHECK(GUARDS_KEPT(s));
        std::free(s);
    }
    // a vertex buffer bind: valid, then a negative first
    {
        State* s = fresh();
        nvn_p_bind_vbuf v{};
        v.first = 3, v.n = 1, v.r[0].address = 0x1234, v.r[0].size = 64;
        apply(*s, NOP_BIND_VBUF, &v, sizeof v);
        CHECK(s->vbuf[3].address == 0x1234 && s->vbuf[3].size == 64 && GUARDS_KEPT(s));
        v.first = -8, v.n = 16;
        apply(*s, NOP_BIND_VBUF, &v, sizeof v);
        CHECK(GUARDS_KEPT(s));
        std::free(s);
    }
    // handles: a valid bind copied; a count past the payload's 32 handles copies nothing from past the record
    for (uint32_t op : {(uint32_t)NOP_BIND_TEX, (uint32_t)NOP_BIND_SAMP, (uint32_t)NOP_BIND_IMG}) {
        State* s = fresh();
        nvn_p_bind_handles b{};
        b.stage = 2, b.first = 0, b.n = 2, b.h[0] = 11, b.h[1] = 22;
        apply(*s, op, &b, sizeof b);
        uint64_t* to = op == NOP_BIND_TEX ? s->tex[2] : op == NOP_BIND_SAMP ? s->samp[2] : s->img[2];
        CHECK(to[0] == 11 && to[1] == 22 && to[2] == kSentinel && GUARDS_KEPT(s));
        b.n = 100;
        for (int i = 0; i < 32; i++) b.h[i] = 1000 + i;
        apply(*s, op, &b, sizeof b);
        const int lim = op == NOP_BIND_IMG ? 32 : 128;
        CHECK(to[31] == 1031);
        for (int i = 32; i < lim; i++) CHECK(to[i] == kSentinel);   // (no handle beyond the payload's 32)
        CHECK(GUARDS_KEPT(s));
        std::free(s);
    }
    std::printf("ok stream bounds\n");
    return 0;
}
