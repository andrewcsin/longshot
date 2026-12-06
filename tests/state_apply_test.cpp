// tests/test_state_apply.py's cases: gpu/vk/vk_state_apply.cpp, the replay's pure state ops (the records that read only their
// payload and NvnState), compiled with it alone. The replay's cases call them; the engine API and the differential harness
// apply records with op_apply too, so all three must leave the state the replay's cases left.
// - each_op_as_replay: each state op alone, then mixed streams, applied by op_apply and by the replay's cases as they were
//   before the extraction (`old::before`, tests/data/state_apply_before.inc, cut once from main 7a014436's vk_replay.cpp):
//   the two NvnStates are byte-equal after every record, generations included (bind_gen, tex_gen, ssbo_gen, the uniform
//   buffers' beside the state, rt_serial);
// - generations_move_on_change: a rebind of the same values moves no generation, a change moves bind_gen and its stage's own;
// - not_a_state_op: every other op is refused (false) and leaves the state as it was.
#include "vk_state_apply.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <random>
#include <vector>

namespace mkwvk {
std::map<const NvnState*, std::array<uint64_t, 8>> ubo_gens;   // (vk_replay.cpp's: each state its own)
uint64_t* ubo_gen_for(const NvnState& s) { return ubo_gens[&s].data(); }

namespace old {
// (what the cut cases call besides the state: their logging, off here)
bool env_on(const char*) { return false; }
void logf(const char*, ...) {}
void log_stage_bind(uint32_t, int) {}
bool dump_on() { return false; }
int dump_seq() { return 0; }
struct Host {
    void gpu_read(uint64_t, void*, uint64_t) const {}
};
const Host host_ = {};
const Host* const host = &host_;
} // namespace old
} // namespace mkwvk

// namespace mkwvk::old { payload_short, payload, handles_unchanged, buf_unchanged as main had them;
//                        void before(NvnState& s, nvn_op_hdr h, const uint8_t* a, uint32_t avail): replay()'s state cases }
#include "state_apply_before.inc"

using namespace mkwvk;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), failures++;
}

/// A state made as the replay makes one, its padding zero, so that two of them compare byte for byte; its uniform
/// generations go with it (a later state at the same address starts from none)
struct Fresh {
    std::unique_ptr<unsigned char[]> mem{new unsigned char[sizeof(NvnState)]()};
    NvnState* s = new (mem.get()) NvnState();
    ~Fresh() { ubo_gens.erase(s); }
};
bool same(const NvnState& x, const NvnState& y) {
    return std::memcmp(&x, &y, sizeof x) == 0 && ubo_gens[&x] == ubo_gens[&y];
}

/// One record: its op and its payload's bytes (after the op header), as the host's writers lay them out
struct Rec {
    uint32_t op;
    std::vector<uint8_t> bytes;
};
template <class T>
Rec rec(uint32_t op, const T& v, size_t n = sizeof(T)) {
    Rec r{op, std::vector<uint8_t>(n)};
    std::memcpy(r.bytes.data(), &v, std::min(n, sizeof v));
    return r;
}

const nvn_prog progs[3] = {{1, 0, {}, 0}, {1, 2, {{0x1000, 0x2000}, {0x3000, 0x4000}}, 7}, {1, 1, {{0x5000, 0x6000}}, 8}};

constexpr int kKinds = 23;   // (random_rec's kinds: every pure state op)

/// A random state record of a kind (-1: any), from small sets of values so that rebinds of the same values happen often
Rec random_rec(std::mt19937& g, int kind) {
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(g); };
    const uint64_t addrs[] = {0, 0x10000, 0x20000, 0x30000};
    switch (kind < 0 ? pick(0, kKinds - 1) : kind) {
    case 0: {
        nvn_p_set_rt p{};
        p.n = pick(0, 2), p.color[0] = (const nvn_tex*)(uintptr_t)(pick(1, 3) * 0x100);
        return rec(NOP_SET_RT, p);
    }
    case 1: {
        nvn_p_viewports p{};
        p.first = pick(0, 17), p.n = pick(-1, 17);
        for (auto& v : p.v) v[0] = (float)pick(0, 4), v[2] = (float)pick(0, 4);
        return rec(NOP_VIEWPORTS, p);
    }
    case 2: return rec(NOP_SCISSOR, nvn_p_scissor{pick(0, 3), pick(0, 3), pick(0, 9), pick(0, 9)});
    case 3: return rec(NOP_DEPTH_RANGE, nvn_p_depth_range{(float)pick(0, 1), (float)pick(0, 1)});
    case 4: {
        const int k = pick(0, 3);
        return rec(NOP_BIND_PROGRAM, nvn_p_bind_program{k == 3 ? nullptr : &progs[k], 0xff});
    }
    case 5: {
        nvn_p_bind_state p{};
        p.kind = pick(0, 6);
        for (auto& b : p.bytes) b = (uint8_t)pick(0, 3);
        return rec(NOP_BIND_STATE, p);
    }
    case 6: {
        nvn_p_bind_vattr p{};
        p.n = pick(-1, 17);
        for (auto& v : p.st) v = (uint32_t)pick(0, 3);
        return rec(NOP_BIND_VATTR, p);
    }
    case 7: {
        nvn_p_bind_vstream p{};
        p.n = pick(-1, 17);
        for (auto& v : p.st) v = {(uint32_t)pick(0, 3), (uint32_t)pick(0, 1)};
        return rec(NOP_BIND_VSTREAM, p);
    }
    case 8: {
        nvn_p_bind_vbuf p{};
        p.first = pick(0, 17), p.n = pick(-1, 17);
        for (auto& r : p.r) r = {addrs[pick(0, 3)], (uint64_t)pick(0, 2) * 64};
        return rec(NOP_BIND_VBUF, p);
    }
    case 9: {
        nvn_p_bind_bufs p{};
        p.ssbo = pick(0, 1), p.stage = pick(-1, 8), p.first = pick(-1, 17), p.n = pick(0, 17), p.src = 0x9000;
        for (auto& r : p.r) r = {addrs[pick(0, 3)], (uint64_t)pick(0, 1) * 256};
        return rec(NOP_BIND_BUFS, p);
    }
    case 10: case 11: {
        const nvn_p_bind_buf p{pick(-1, 8), pick(-1, 16), addrs[pick(0, 3)], (uint64_t)pick(0, 1) * 256};
        return rec(kind == 10 || (kind < 0 && pick(0, 1)) ? NOP_BIND_SSBO : NOP_BIND_UBO, p);
    }
    case 12: case 13: {
        nvn_p_bind_handles p{};
        p.stage = pick(-1, 8), p.first = pick(-1, 130), p.n = pick(0, 32);
        for (auto& h : p.h) h = (uint64_t)pick(0, 3);
        const uint32_t ops[] = {NOP_BIND_TEX, NOP_BIND_SAMP, NOP_BIND_IMG};
        // (RECN: the handles the call gave, n of them, or the whole array)
        const size_t n = pick(0, 1) ? sizeof p : offsetof(nvn_p_bind_handles, h) + 8 * (size_t)p.n;
        return rec(ops[pick(0, 2)], p, (n + 7) & ~(size_t)7);
    }
    case 14: return rec(NOP_STENCIL, nvn_p_stencil{pick(0, 3), pick(0, 255), pick(0, 255), pick(0, 255), pick(0, 2)});
    case 15: return rec(NOP_POLY_OFFSET, nvn_p_poly_offset{(float)pick(0, 2), (float)pick(0, 2), (float)pick(0, 2)});
    case 16: return rec(NOP_BLEND_COLOR, nvn_p_blend_color{{(float)pick(0, 1), 0.5f, 0.0f, (float)pick(0, 1)}});
    case 17: return rec(NOP_PRIMITIVE_RESTART, nvn_p_restart{pick(0, 1), pick(0, 0xffff)});
    case 18: return rec(pick(0, 1) ? NOP_DEPTH_CLAMP : NOP_RASTER_DISCARD, nvn_p_flag{pick(0, 1), 0});
    case 19: return rec(pick(0, 1) ? NOP_SET_TEX_POOL : NOP_SET_SAMP_POOL, int64_t{0});
    case 20: return rec(NOP_COPY_STRIDE, nvn_p_copy_stride{pick(0, 64)});
    case 21: return rec(NOP_RENDER_ENABLE, nvn_p_flag{pick(0, 2), 0});
    default: {
        const nvn_p_push_const p{(uint32_t)pick(0, 0x420), (uint32_t)pick(0, 0x40)};
        const size_t data = pick(0, 3) ? p.size : (size_t)pick(0, 0x40);   // (now and then fewer bytes than the size says)
        Rec r = rec(NOP_PUSH_CONST, p, sizeof p + ((data + 7) & ~(size_t)7));
        for (size_t i = sizeof p; i < r.bytes.size(); i++) r.bytes[i] = (uint8_t)pick(0, 2);
        return r;
    }
    }
}

/// count records of a kind (-1: any) through both, from fresh states; false at the first record they differ after
bool stream_as_replay(std::mt19937& g, int kind, int count, const char* what) {
    Fresh x, y;
    for (int i = 0; i < count; i++) {
        const Rec r = random_rec(g, kind);
        const uint32_t avail = (uint32_t)r.bytes.size();
        old::before(*x.s, nvn_op_hdr{r.op, avail + 8}, r.bytes.data(), avail);
        check(op_apply(*y.s, r.op, r.bytes.data(), avail), "a state op is applied");
        if (!same(*x.s, *y.s)) {
            std::printf("FAIL: %s: record %d (op %u, %u bytes): the states differ\n", what, i, r.op, avail);
            failures++;
            return false;
        }
    }
    return true;
}

void each_op_as_replay() {
    std::mt19937 g(12345);
    for (int kind = 0; kind < kKinds; kind++) {
        char what[32];
        std::snprintf(what, sizeof what, "kind %d alone", kind);
        stream_as_replay(g, kind, 2000, what);
    }
    for (int stream = 0; stream < 200; stream++)
        if (!stream_as_replay(g, -1, 400, "a mixed stream")) break;
}

void generations_move_on_change() {
    Fresh f;
    NvnState& s = *f.s;
    nvn_p_bind_handles t{};
    t.stage = 1, t.first = 3, t.n = 2, t.h[0] = 7, t.h[1] = 8;
    op_apply_bind_handles(s, NOP_BIND_TEX, t);
    const uint64_t g1 = s.bind_gen;
    check(g1 == 1 && s.tex_gen[1] == 1 && s.tex[1][3] == 7 && s.tex[1][4] == 8, "a texture bind: bind_gen and tex_gen move");
    op_apply_bind_handles(s, NOP_BIND_TEX, t);
    check(s.bind_gen == g1, "the same textures again: no generation moves");
    op_apply_bind_buf(s, true, {2, 4, 0x1000, 256});
    check(s.bind_gen == g1 + 1 && s.ssbo_gen[2] == s.bind_gen && s.tex_gen[1] == g1, "a storage buffer: ssbo_gen alone");
    op_apply_bind_buf(s, false, {2, 4, 0x1000, 256});
    check(ubo_gen_for(s)[2] == s.bind_gen && s.ssbo_gen[2] == g1 + 1, "a uniform buffer: its own generation, beside the state");
    const uint64_t g2 = s.bind_gen;
    op_apply_bind_buf(s, false, {2, 4, 0x1000, 256});
    check(s.bind_gen == g2, "the same uniform buffer again: nothing moves");
    op_apply_bind_program(s, {&progs[1], 0xff});
    op_apply_bind_program(s, {&progs[1], 0xff});
    check(s.bind_gen == g2 + 1 && s.has_prog, "a program bound twice: one change");
    const uint64_t serial = s.rt_serial;
    op_apply_set_rt(s, nvn_p_set_rt{});
    check(s.rt_serial == serial + 1, "a target change: rt_serial moves");
    op_apply_set_pool(s);
    check(s.tex_gen[0] == s.bind_gen && s.tex_gen[7] == s.bind_gen, "a pool change: every stage's textures");
    const uint8_t push[16] = {1, 2, 3, 4};
    const uint64_t g3 = s.bind_gen;
    op_apply_push_const(s, {0x10, 4}, push, sizeof push);
    op_apply_push_const(s, {0x10, 4}, push, sizeof push);
    check(s.bind_gen == g3 + 1 && s.cs_push_n == 0x14, "the same push constants twice: one change");
}

void not_a_state_op() {
    static const uint32_t state_ops[] = {NOP_SET_RT, NOP_VIEWPORTS, NOP_SCISSOR, NOP_DEPTH_RANGE, NOP_BIND_PROGRAM,
                                         NOP_BIND_STATE, NOP_BIND_VATTR, NOP_BIND_VSTREAM, NOP_BIND_VBUF, NOP_BIND_BUFS,
                                         NOP_BIND_UBO, NOP_BIND_SSBO, NOP_BIND_TEX, NOP_BIND_SAMP, NOP_BIND_IMG, NOP_STENCIL,
                                         NOP_POLY_OFFSET, NOP_BLEND_COLOR, NOP_PRIMITIVE_RESTART, NOP_DEPTH_CLAMP,
                                         NOP_RASTER_DISCARD, NOP_RENDER_ENABLE, NOP_SET_TEX_POOL, NOP_SET_SAMP_POOL,
                                         NOP_COPY_STRIDE, NOP_PUSH_CONST};
    Fresh x, y;
    uint8_t bytes[2048];
    for (size_t i = 0; i < sizeof bytes; i++) bytes[i] = (uint8_t)(i * 37 + 1);
    for (uint32_t op = 0; op < NOP_COUNT_ + 8; op++) {
        if (std::find(std::begin(state_ops), std::end(state_ops), op) != std::end(state_ops)) continue;
        if (op_apply(*y.s, op, bytes, sizeof bytes)) {
            std::printf("FAIL: op %u is not a state op, and op_apply took it\n", op);
            failures++;
        }
    }
    // (a corrupt op: a state op's number with high bits set is refused, not cut down to that op)
    for (const uint32_t op : state_ops)
        for (const uint32_t high : {0x100u, 0x10000u, 0x80000000u})
            if (op_apply(*y.s, high | op, bytes, sizeof bytes)) {
                std::printf("FAIL: op %#x is not a state op, and op_apply took it\n", high | op);
                failures++;
            }
    check(same(*x.s, *y.s), "the ops refused leave the state as it was");
    const uint8_t zero[2048] = {};   // (a null program, no handles, no constants: every state op can read it)
    for (const uint32_t op : state_ops) {
        Fresh z;
        check(op_apply(*z.s, op, zero, sizeof zero), "a state op is taken");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const char* name = argv[1];
    if (!std::strcmp(name, "each_op_as_replay")) each_op_as_replay();
    else if (!std::strcmp(name, "generations_move_on_change")) generations_move_on_change();
    else if (!std::strcmp(name, "not_a_state_op")) not_a_state_op();
    else return std::printf("FAIL: no case %s\n", name), 2;
    if (failures) return 1;
    std::printf("PASS: %s\n", name);
    return 0;
}
