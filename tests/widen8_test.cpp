// (longshot, Widen8) gpu/vk/widen8.h, gpu/vk/widen8_scan.h and the shader's own code (gpu/vk/shaders/widen8_pair.glsl, compiled here as
// C++) on the CPU, against MoltenVK's widening (MVKCmdDraw.mm convertUint8IndexBuffer: its kernel convertUint8Indices, and the private
// build's convertUint8IndicesRaw), modelled from its source:
// - every 8-bit value, restart's mapping and the raw one; the shader's words for every count from 1 to 300 and larger ones, at every
//   byte of a window's first word, the windows' reads inside their range and its writes inside dst_bytes(n);
// - primitive restart (0xFF to 0xFFFF wherever it falls), base vertex and first index: the vertices a draw fetches from LS's widened
//   indices equal those it fetches from MoltenVK's, for direct draws and for indirect records (first index, count, vertex offset);
// - widen8::Table: the pass instance, the binding, the draws between that may write memory, the private build's restart rule;
// - buffers updated after the widening: a timeline of CPU writes before the submit, GPU writes (a dispatch: the pass ends), memory-
//   writing draws in a pass and new passes, every draw's fetched vertices compared with MoltenVK's widening at the draw itself;
// - widen8::scan over op streams: what it finds, where it stops, its limits.
#include "../gpu/vk/widen8_scan.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0, checks = 0;
#define CHECK(c, ...)                                                                                                                 \
    do {                                                                                                                              \
        checks++;                                                                                                                     \
        if (!(c)) {                                                                                                                   \
            failures++;                                                                                                               \
            if (failures <= 30) {                                                                                                     \
                std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                      \
                std::printf(__VA_ARGS__);                                                                                             \
                std::printf("\n");                                                                                                    \
            }                                                                                                                         \
        }                                                                                                                             \
    } while (0)

// ---- the shader's own code, compiled as C++ ----
namespace shader {
using uint = uint32_t;
struct Binding {   // (a storage buffer as the shader sees it: words from a window's start, every access checked against its range)
    uint8_t* base = nullptr;
    uint64_t range = 0;
    bool writable = false, bad = false;
    uint64_t most = 0;   // (the highest byte written, +1)
};
struct Ref {
    Binding* b;
    uint32_t i;
    bool ok() const { return (uint64_t)i * 4 + 4 <= b->range; }
    operator uint32_t() const {
        if (!ok()) {
            b->bad = true;
            return 0xDEADBEEFu;
        }
        uint32_t v;
        std::memcpy(&v, b->base + (uint64_t)i * 4, 4);
        return v;
    }
    Ref& operator=(uint32_t v) {
        if (!ok() || !b->writable) {
            b->bad = true;
            return *this;
        }
        std::memcpy(b->base + (uint64_t)i * 4, &v, 4);
        if ((uint64_t)i * 4 + 4 > b->most) b->most = (uint64_t)i * 4 + 4;
        return *this;
    }
};
struct Words {
    Binding b;
    Ref operator[](uint32_t i) { return Ref{&b, i}; }
};
Words src_words, dst_words;
widen8::Push pc;
#include "../gpu/vk/shaders/widen8_pair.glsl"
}   // namespace shader

namespace {

// ---- MoltenVK's widening (convertUint8Indices / convertUint8IndicesRaw), from its source ----
uint16_t mvk_kernel(uint8_t idx, bool raw) { return raw ? idx : idx == 0xFF ? 0xFFFF : idx; }

uint32_t rng_state = 0x9E3779B9u;
uint32_t rng() {
    rng_state ^= rng_state << 13, rng_state ^= rng_state >> 17, rng_state ^= rng_state << 5;
    return rng_state;
}

/// The GPU's run of the shader over n indices at byte `at` of a buffer (a window from `at` aligned down to `align`, its range whole words,
/// as widen8_before_pass binds it): the 16-bit indices it leaves, and whether every access stayed inside its bindings
std::vector<uint16_t> gpu_widen(const std::vector<uint8_t>& buf, uint64_t at, uint32_t n, bool restart, uint64_t align, bool* ok) {
    const uint64_t base = at & ~(align - 1);
    const uint64_t range = ((at - base + n) + 3) & ~3ull;
    std::vector<uint8_t> window(range, 0);
    for (uint64_t i = 0; i < range && base + i < buf.size(); i++) window[i] = buf[base + i];
    std::vector<uint8_t> out(widen8::dst_bytes(n) + 64, 0xCD);
    shader::src_words.b = {window.data(), range, false, false, 0};
    shader::dst_words.b = {out.data(), widen8::dst_bytes(n), true, false, 0};
    shader::pc = {(uint32_t)(at - base), n, restart ? 1u : 0u, 0u};
    for (uint32_t t = 0; t < widen8::groups(n) * widen8::kGroup; t++) shader::widen8_pair(t);
    *ok = !shader::src_words.b.bad && !shader::dst_words.b.bad && shader::dst_words.b.most <= widen8::dst_bytes(n) &&
          out[widen8::dst_bytes(n)] == 0xCD;
    std::vector<uint16_t> r(n);
    for (uint32_t k = 0; k < n; k++) std::memcpy(&r[k], out.data() + 2 * k, 2);
    if (n % 2) {   // (an odd count's last word: its high half 0)
        uint16_t hi;
        std::memcpy(&hi, out.data() + 2 * n, 2);
        if (hi != 0) *ok = false;
    }
    return r;
}

void values() {
    for (int v = 0; v < 256; v++) {
        CHECK(widen8::map((uint8_t)v, true) == mvk_kernel((uint8_t)v, false), "map(%d, restart) is not convertUint8Indices'", v);
        CHECK(widen8::map((uint8_t)v, false) == mvk_kernel((uint8_t)v, true), "map(%d, raw) is not convertUint8IndicesRaw's", v);
    }
    CHECK(widen8::map(0xFF, true) == 0xFFFF && widen8::map(0xFE, true) == 0xFE && widen8::map(0, true) == 0, "restart's values");
    CHECK(widen8::usable(false, false) && widen8::usable(false, true) && widen8::usable(true, true) && !widen8::usable(true, false),
          "usable(): the public build always, the private build only with restart on");
    CHECK(widen8::dst_bytes(1) == 4 && widen8::dst_bytes(2) == 4 && widen8::dst_bytes(3) == 8 && widen8::dst_bytes(6) == 12, "dst_bytes");
    CHECK(widen8::groups(1) == 1 && widen8::groups(128) == 1 && widen8::groups(129) == 2 && widen8::groups(1u << 20) == 8192, "groups");
}

void shader_words() {
    const uint64_t aligns[] = {4, 16, 64, 256};
    std::vector<uint32_t> counts;
    for (uint32_t n = 1; n <= 300; n++) counts.push_back(n);
    for (uint32_t n : {511u, 512u, 513u, 4095u, 4097u, 65539u, 1u << 20}) counts.push_back(n);
    for (uint32_t n : counts)
        for (uint64_t align : aligns)
            for (uint64_t shift : {0ull, 1ull, 2ull, 3ull, 5ull, 7ull, align - 1}) {
                if (n > 4097 && (align != 16 || shift > 3)) continue;   // (the large counts once a shift)
                const uint64_t at = 4096 + shift;
                std::vector<uint8_t> buf(at + n + 8192);
                for (auto& b : buf) b = (uint8_t)rng();
                for (uint32_t k = 0; k < n; k += 7) buf[at + k] = 0xFF;   // (restart's value throughout, the first and last too)
                buf[at + n - 1] = 0xFF;
                for (bool restart : {true, false}) {
                    bool ok = false;
                    const std::vector<uint16_t> w = gpu_widen(buf, at, n, restart, align, &ok);
                    CHECK(ok, "n %u align %llu shift %llu: an access outside the bindings", n, (unsigned long long)align,
                          (unsigned long long)shift);
                    bool same = true;
                    for (uint32_t k = 0; k < n && same; k++) same = w[k] == mvk_kernel(buf[at + k], !restart);
                    CHECK(same, "n %u align %llu shift %llu restart %d: not MoltenVK's widening", n, (unsigned long long)align,
                          (unsigned long long)shift, (int)restart);
                }
            }
}

/// The vertices a draw fetches: indices[first + i] for i < count, a restart index (16-bit 0xFFFF) as -1, the rest plus vertexOffset
std::vector<int64_t> fetched(const std::vector<uint16_t>& idx, uint32_t first, uint32_t count, int32_t vertex_offset) {
    std::vector<int64_t> v;
    for (uint32_t i = 0; i < count; i++) {
        const uint16_t x = first + i < idx.size() ? idx[first + i] : 0xBEEF;   // (past the buffer: as the model reads nothing there)
        v.push_back(x == 0xFFFF ? -1 : (int64_t)x + vertex_offset);
    }
    return v;
}

void draws() {
    // (a pool buffer of 64 KiB, a draw's binding at its offset: MoltenVK widens the bound size (direct: the draw's count, bound with its
    // size) or to the buffer's end (indirect, no size), into a temporary, and draws temporary[firstIndex + i]; LS widens the same bytes
    // and the draw binds its range at offset 0 with the same firstIndex)
    std::vector<uint8_t> pool(65536);
    for (int round = 0; round < 400; round++) {
        for (auto& b : pool) b = (uint8_t)(rng() % 7 == 0 ? 0xFF : rng());
        const uint64_t offset = rng() % 60000;
        // direct: firstIndex 0 (draw() records 0; the game's offset is in the bound address), base vertex the draw's
        const uint32_t count = 1 + rng() % 4000;
        if (offset + count > pool.size()) continue;
        const int32_t base_vertex = (int32_t)(rng() % 100000) - 50000;
        std::vector<uint16_t> mvk(count);
        for (uint32_t k = 0; k < count; k++) mvk[k] = mvk_kernel(pool[offset + k], false);
        bool ok = false;
        const std::vector<uint16_t> ls = gpu_widen(pool, offset, count, true, 16, &ok);
        CHECK(ok && fetched(ls, 0, count, base_vertex) == fetched(mvk, 0, count, base_vertex),
              "direct draw at %llu, count %u, base vertex %d: other vertices", (unsigned long long)offset, count, base_vertex);
        // indirect: records with their own first index, count and vertex offset over the extent to the buffer's end
        const uint32_t extent = (uint32_t)(pool.size() - offset);
        std::vector<uint16_t> mvk_all(extent);
        for (uint32_t k = 0; k < extent; k++) mvk_all[k] = mvk_kernel(pool[offset + k], false);
        const std::vector<uint16_t> ls_all = gpu_widen(pool, offset, extent, true, 16, &ok);
        CHECK(ok, "indirect extent %u: an access outside the bindings", extent);
        for (int r = 0; r < 8; r++) {
            const uint32_t first = rng() % extent, n = 1 + rng() % std::min<uint32_t>(3000, extent - first);
            const int32_t vo = (int32_t)(rng() % 2000) - 1000;
            CHECK(fetched(ls_all, first, n, vo) == fetched(mvk_all, first, n, vo), "indirect record first %u count %u offset %d", first, n, vo);
        }
    }
    // (restart in a strip: the 0xFF positions are restarts in both, wherever they are)
    std::vector<uint8_t> strip = {0, 1, 2, 3, 0xFF, 4, 5, 6, 0xFF, 0xFF, 7, 8, 9, 0xFF};
    bool ok = false;
    const std::vector<uint16_t> s = gpu_widen(strip, 0, (uint32_t)strip.size(), true, 4, &ok);
    std::vector<int64_t> want = {10, 11, 12, 13, -1, 14, 15, 16, -1, -1, 17, 18, 19, -1};
    CHECK(ok && fetched(s, 0, (uint32_t)strip.size(), 10) == want, "a strip's restarts");
}

void table() {
    widen8::Table t;
    CHECK(!t.live(1, 7) && !t.find(1, 7, 0x1000, 6, false, 5, 64), "an empty table finds nothing");
    t.begin(3, 7);
    CHECK(!t.live(3, 7), "a table without ranges is not live");
    t.ranges.push_back({0x1000, 6, false, 5, 64, 9, 256});
    t.ranges.push_back({0x2000, 0, true, 5, 4096, 9, 512});
    t.ranges.back().count = 777;
    CHECK(t.live(3, 7) && !t.live(4, 7) && !t.live(3, 8), "live: its pass instance and command buffer only");
    const widen8::Range* r = t.find(3, 7, 0x1000, 6, false, 5, 64);
    CHECK(r && r->dst_offset == 256, "a direct draw finds its range");
    CHECK(!t.find(4, 7, 0x1000, 6, false, 5, 64), "another pass instance does not");
    CHECK(!t.find(3, 8, 0x1000, 6, false, 5, 64), "another command buffer does not");
    CHECK(!t.find(3, 7, 0x1000, 7, false, 5, 64), "another count does not");
    CHECK(!t.find(3, 7, 0x1000, 6, false, 6, 64) && !t.find(3, 7, 0x1000, 6, false, 5, 128), "another binding does not");
    CHECK(!t.find(3, 7, 0x1000, 6, true, 5, 64), "an indirect draw at a direct draw's range does not");
    const widen8::Range* ri = t.find(3, 7, 0x2000, 0, true, 5, 4096);
    CHECK(ri && ri->dst_offset == 512 && ri->count == 777, "an indirect draw finds its extent");
    CHECK(t.has({0x1000, 6, false}) && !t.has({0x1000, 5, false}) && t.has({0x2000, 0, true}) && !t.has({0x2000, 0, false}), "has");
    t.drawn(true);   // (a first draw that may write memory: it may still use its own range)
    CHECK(t.find(3, 7, 0x1000, 6, false, 5, 64), "a draw's own memory writes do not stop its own range");
    t.drawn(false);   // (the next draw: the one before it may write memory)
    CHECK(!t.find(3, 7, 0x1000, 6, false, 5, 64) && !t.find(3, 7, 0x2000, 0, true, 5, 4096), "after a memory-writing draw: none");
    t.drawn(false);
    CHECK(!t.find(3, 7, 0x1000, 6, false, 5, 64), "and none for the rest of the pass");
    t.begin(4, 7);
    CHECK(!t.live(4, 7) && t.ranges.empty() && !t.writes && !t.last_writes, "begin: a new pass instance starts empty");
    t.ranges.push_back({0x1000, 6, false, 5, 64, 9, 0});
    t.drawn(false), t.drawn(false), t.drawn(false);
    CHECK(t.find(4, 7, 0x1000, 6, false, 5, 64), "draws that write no memory keep the ranges");
}

/// Buffers updated after the widening: one guest buffer and a scripted command stream. MoltenVK: each 8-bit draw widens the guest bytes
/// as the GPU has them at the draw. LS: begin_pass widens the ranges found ahead (the guest bytes as the GPU has them at the pass's
/// start, after the full barrier), and each draw uses its range only through Table::find. Every draw must fetch the same vertices
struct Event {
    enum Kind { Pass, Draw8, DrawWrites, GpuWrite, CpuWrite } kind;
    uint64_t at = 0;
    uint32_t n = 0;
    uint8_t value = 0;
};
void timeline() {
    for (int round = 0; round < 300; round++) {
        std::vector<uint8_t> guest(4096);
        for (auto& b : guest) b = (uint8_t)(rng() % 5 == 0 ? 0xFF : rng());
        std::vector<Event> ev;
        const uint64_t ranges[3][2] = {{64, 6}, {640, 30}, {2000, 9}};
        for (int i = 0; i < 40; i++) {
            const int k = rng() % 10;
            const auto& rg = ranges[rng() % 3];
            if (k == 0) ev.push_back({Event::Pass});
            else if (k == 1) ev.push_back({Event::DrawWrites, rg[0], (uint32_t)rg[1], (uint8_t)rng()});
            else if (k == 2) ev.push_back({Event::GpuWrite, rg[0] + rng() % rg[1], 1, (uint8_t)rng()});
            else if (k == 3) ev.push_back({Event::CpuWrite, rg[0] + rng() % rg[1], 1, (uint8_t)rng()});
            else ev.push_back({Event::Draw8, rg[0], (uint32_t)rg[1]});
        }
        // (the CPU's writes land before the submit: both read them; a GPU write is a dispatch or copy, which ends LS's pass; a draw
        // that writes memory writes its range, ordered for later passes by a barrier and, inside one, as the API leaves it)
        std::vector<uint8_t> cpu = guest;
        for (const Event& e : ev)
            if (e.kind == Event::CpuWrite) cpu[e.at] = e.value;
        std::vector<uint8_t> g_mvk = cpu, g_ls = cpu;
        std::vector<std::vector<int64_t>> out_mvk, out_ls;
        widen8::Table t;
        uint64_t serial = 0;
        bool open = false;
        std::vector<std::vector<uint16_t>> widened;   // (by range index in t)
        const auto begin_pass = [&](size_t from) {
            t.begin(++serial, 1);
            widened.clear();
            // (the scan: the 8-bit draws ahead until the pass ends: a new pass or a GPU write)
            for (size_t j = from; j < ev.size() && ev[j].kind != Event::Pass && ev[j].kind != Event::GpuWrite; j++) {
                if (ev[j].kind != Event::Draw8) continue;
                const widen8::Want w{ev[j].at, ev[j].n, false};
                if (t.has(w)) continue;
                t.ranges.push_back({w.ibuf, w.count, false, 5, w.ibuf, 9, widened.size()});
                bool ok = false;
                widened.push_back(gpu_widen(g_ls, w.ibuf, (uint32_t)w.count, true, 4, &ok));
            }
            open = true;
        };
        for (size_t i = 0; i < ev.size(); i++) {
            const Event& e = ev[i];
            if (e.kind == Event::Pass || e.kind == Event::GpuWrite) {
                open = false;
                if (e.kind == Event::GpuWrite) g_mvk[e.at] = e.value, g_ls[e.at] = e.value;
                continue;
            }
            if (e.kind == Event::CpuWrite) continue;
            if (!open) begin_pass(i);
            if (e.kind == Event::DrawWrites) {
                t.drawn(true);
                for (uint32_t k = 0; k < e.n; k++) g_mvk[e.at + k] = (uint8_t)(e.value + k), g_ls[e.at + k] = (uint8_t)(e.value + k);
                continue;
            }
            t.drawn(false);
            std::vector<uint16_t> m(e.n);
            for (uint32_t k = 0; k < e.n; k++) m[k] = mvk_kernel(g_mvk[e.at + k], false);
            out_mvk.push_back(fetched(m, 0, e.n, 3));
            const widen8::Range* r = t.find(serial, 1, e.at, e.n, false, 5, e.at);
            std::vector<uint16_t> l(e.n);
            if (r) l = widened[r->dst_offset];
            else
                for (uint32_t k = 0; k < e.n; k++) l[k] = mvk_kernel(g_ls[e.at + k], false);   // (bound 8-bit: MoltenVK widens it)
            out_ls.push_back(fetched(l, 0, e.n, 3));
        }
        CHECK(out_mvk == out_ls, "round %d: a draw fetched other vertices than MoltenVK's widening at the draw gives", round);
    }
}

// ---- op streams ----
struct Stream {
    std::vector<uint8_t> bytes;
    template <class T> void op(uint32_t code, const T& payload) {
        nvn_op_hdr h{code, (uint32_t)((sizeof h + sizeof payload + 7) & ~7u)};
        const size_t at = bytes.size();
        bytes.resize(at + h.size, 0);
        std::memcpy(bytes.data() + at, &h, sizeof h);
        std::memcpy(bytes.data() + at + sizeof h, &payload, sizeof payload);
    }
    void bare(uint32_t code) {
        nvn_op_hdr h{code, 8};
        const size_t at = bytes.size();
        bytes.resize(at + 8);
        std::memcpy(bytes.data() + at, &h, 8);
    }
};
nvn_p_draw_idx idx(int32_t itype, int32_t count, uint64_t ibuf, int32_t prim = 4) {
    nvn_p_draw_idx d{};
    d.prim = prim, d.itype = itype, d.count = count, d.ibuf = ibuf, d.instances = 1;
    return d;
}
nvn_p_draw_indirect ind(int32_t indexed, int32_t itype, uint64_t ibuf, int32_t prim = 4) {
    nvn_p_draw_indirect d{};
    d.indexed = indexed, d.prim = prim, d.itype = itype, d.max = 1, d.stride = 20, d.ibuf = ibuf;
    return d;
}
std::vector<widen8::Want> run(const Stream& s, size_t most = 64, bool with_end = true) {
    std::vector<widen8::Want> out;
    widen8::scan(s.bytes.data(), with_end ? s.bytes.data() + s.bytes.size() : nullptr, most, out);
    return out;
}

void scans() {
    Stream s;
    s.op(NOP_DRAW_IDX, idx(0, 6, 0x1000));
    s.op(NOP_DRAW_IDX, idx(1, 6, 0x2000));                                      // (16-bit: not)
    s.op(NOP_DRAW_IDX, idx(0, 8, 0x3000, NVN_DRAW_PRIMITIVE_QUADS));            // (a quad draw: 32-bit by draw())
    s.op(NOP_DRAW_INDIRECT, ind(1, 0, 0x4000));
    s.op(NOP_DRAW_INDIRECT, ind(0, 0, 0x5000));                                 // (not indexed)
    s.op(NOP_DRAW_INDIRECT, ind(1, 0, 0x6000, NVN_DRAW_PRIMITIVE_QUADS));       // (an indirect quad draw: rewritten into 32 or 16 bits)
    s.op(NOP_DRAW_IDX, idx(0, 0, 0x7000));                                      // (no index)
    s.bare(NOP_BIND_PROGRAM), s.bare(NOP_BIND_STATE), s.bare(NOP_PRIMITIVE_RESTART), s.bare(NOP_JUMP), s.bare(NOP_UPDATE_UB);
    s.op(NOP_DRAW_IDX, idx(0, 9, 0x8000));
    std::vector<widen8::Want> w = run(s);
    CHECK(w.size() == 3 && w[0].ibuf == 0x1000 && w[0].count == 6 && !w[0].indirect && w[1].ibuf == 0x4000 && w[1].indirect &&
              w[2].ibuf == 0x8000 && w[2].count == 9,
          "the 8-bit draws found: %zu", w.size());
    for (uint32_t stop : {NOP_END, NOP_BARRIER, NOP_DISPATCH, NOP_DISPATCH_INDIRECT, NOP_DRAW_MESH, NOP_SIGNAL_EVENT, NOP_WAIT_EVENT,
                          NOP_COPY_B2B, NOP_COPY_B2T, NOP_COPY_T2B, NOP_COPY_T2T, NOP_CLEAR_TEX, NOP_CLEAR_BUF, NOP_SET_RT}) {
        Stream t;
        t.op(NOP_DRAW_IDX, idx(0, 6, 0x1000));
        t.bare(stop);
        t.op(NOP_DRAW_IDX, idx(0, 6, 0x2000));
        CHECK(run(t).size() == 1, "op %u stops the scan", stop);
    }
    {
        Stream t;   // (a clear before the pass's first draw does not stop it; one after a draw ends the pass)
        t.bare(NOP_CLEAR_COLOR), t.bare(NOP_CLEAR_DS);
        t.op(NOP_DRAW_IDX, idx(0, 6, 0x1000));
        t.bare(NOP_CLEAR_COLOR);
        t.op(NOP_DRAW_IDX, idx(0, 6, 0x2000));
        w = run(t);
        CHECK(w.size() == 1 && w[0].ibuf == 0x1000, "clears: before the first draw go on, after a draw stop");
        Stream u;
        u.op(NOP_DRAW, nvn_p_draw{});
        u.bare(NOP_CLEAR_DS);
        u.op(NOP_DRAW_IDX, idx(0, 6, 0x2000));
        CHECK(run(u).empty(), "a clear after a plain draw stops it too");
    }
    {
        Stream t;   // (past a part split the draws are another pass instance's: found, never bound from this pass's table)
        for (int i = 0; i < 10; i++) t.op(NOP_DRAW_IDX, idx(0, 6, 0x1000 + 0x100 * (uint64_t)i));
        CHECK(run(t).size() == 10, "every 8-bit draw of the pass found");
        Stream u;
        u.op(NOP_DRAW, nvn_p_draw{}), u.op(NOP_DRAW, nvn_p_draw{});
        u.op(NOP_DRAW_IDX, idx(0, 6, 0x1000));
        CHECK(run(u).size() == 1, "plain draws before it go on");
        CHECK(run(t, 3).size() == 3, "the most found");
        Stream v = t;
        v.bare(NOP_END);
        CHECK(run(v, 64, false).size() == 10, "no end pointer: to NOP_END");
        Stream x;
        x.op(NOP_DRAW_IDX, idx(0, 6, 0x1000));
        x.bytes.resize(x.bytes.size() + 4, 0);   // (a header cut short: the scan stops, reading nothing past the end)
        CHECK(run(x).size() == 1, "a cut header stops it");
        Stream y;
        nvn_op_hdr bad{NOP_DRAW_IDX, 4};
        y.bytes.resize(8);
        std::memcpy(y.bytes.data(), &bad, sizeof bad);
        CHECK(run(y).empty(), "an op shorter than its header stops it");
        Stream z;   // (a size of 0 with an 8-bit draw's payload after it: never read, never stepped over by nothing)
        const nvn_p_draw_idx p0 = idx(0, 6, 0x1000);
        nvn_op_hdr zero{NOP_DRAW_IDX, 0};
        z.bytes.resize(8 + sizeof p0);
        std::memcpy(z.bytes.data(), &zero, sizeof zero);
        std::memcpy(z.bytes.data() + 8, &p0, sizeof p0);
        CHECK(run(z, 10).empty(), "an op of size 0 stops it");
    }
}

} // namespace

int main() {
    values();
    shader_words();
    draws();
    table();
    timeline();
    scans();
    std::printf("widen8: %d checks, %d failures\n", checks, failures);
    if (failures) return 1;
    std::printf("ALL PASS\n");
    return 0;
}
