// (longshot, Widen8) gpu/vk/widen8.h, gpu/vk/widen8_scan.h and the shader's own code (gpu/vk/shaders/widen8_pair.glsl, compiled here as
// C++) on the CPU, against NVN's 8-bit indices (restart on: 0xFF a restart; off: vertex 255) and MoltenVK's widening (MVKCmdDraw.mm
// convertUint8IndexBuffer: its kernel convertUint8Indices, 0xFF to 0xFFFF whatever the draw's state, Metal restarting there on its
// public build; and the private build's convertUint8IndicesRaw), modelled from their source:
// - every 8-bit value, both forms, the form each draw binds (mapped(): index8_raw's NVN rule, and MoltenVK's values with it off, on
//   either build), at_draw(); the shader's words and census for every count from 1 to 300 and larger ones, at every byte of a window's
//   first word, the windows' reads inside their range and its writes inside dst_bytes(n); both forms in one arena slot;
// - primitive restart on and off (0xFF wherever it falls), base vertex and first index: the vertices a draw fetches from LS's widened
//   indices equal NVN's, for direct draws and for indirect records (first index, count, vertex offset); MoltenVK's own differ;
// - widen8::Table: the pass instance, the binding, the form, the draws between that may write memory, ranges widened at a draw;
// - buffers updated after the widening: a timeline of CPU writes before the submit, GPU writes (a dispatch: the pass ends), memory-
//   writing draws in a pass, new passes and draws with restart on and off, some bound elsewhere than the pool in place: every draw's
//   fetched vertices compared with NVN's (index8_raw on, widen8 on and off) or MoltenVK's widening at the draw (index8_raw off);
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
Words src_words, dst_words, census_words;
widen8::Push pc;
uint atomicAdd(Ref r, uint v) {   // (one invocation at a time here)
    const uint old = r;
    r = old + v;
    return old;
}
#include "../gpu/vk/shaders/widen8_pair.glsl"
}   // namespace shader

namespace {

// ---- MoltenVK's widening (convertUint8Indices / convertUint8IndicesRaw), from its source; NVN's and Metal's fetch ----
uint16_t mvk_kernel(uint8_t idx, bool raw) { return raw ? idx : idx == 0xFF ? 0xFFFF : idx; }
/// NVN's vertex for an 8-bit index: restart on and 0xFF, a restart (-1); else the index plus the vertex offset
int64_t nvn_vertex(uint8_t v, bool restart, int32_t vo) { return restart && v == 0xFF ? -1 : (int64_t)v + vo; }
/// Metal's vertex for a 16-bit index: a restart at 0xFFFF where its restart is on (the public build: always), else the index plus offset
int64_t metal_vertex(uint16_t x, bool metal_restart, int32_t vo) { return metal_restart && x == 0xFFFF ? -1 : (int64_t)x + vo; }

uint32_t rng_state = 0x9E3779B9u;
uint32_t rng() {
    rng_state ^= rng_state << 13, rng_state ^= rng_state >> 17, rng_state ^= rng_state << 5;
    return rng_state;
}

/// One dispatch of the shader as widen8_before_pass records it: n indices at byte `at` of buf (a window from `at` aligned down to
/// `align`, its range whole words) into dst (dst_bytes(n) bound), restart's form or the zero-extended one (its 0xFF added to
/// census[word], kCensusWords bound). False: an access outside the bindings
bool dispatch(const std::vector<uint8_t>& buf, uint64_t at, uint32_t n, bool restart, uint64_t align, uint8_t* dst, uint32_t* census,
              uint32_t word) {
    const uint64_t base = at & ~(align - 1);
    const uint64_t range = ((at - base + n) + 3) & ~3ull;
    std::vector<uint8_t> window(range, 0);
    for (uint64_t i = 0; i < range && base + i < buf.size(); i++) window[i] = buf[base + i];
    shader::src_words.b = {window.data(), range, false, false, 0};
    shader::dst_words.b = {dst, widen8::dst_bytes(n), true, false, 0};
    shader::census_words.b = {reinterpret_cast<uint8_t*>(census), 4 * widen8::kCensusWords, true, false, 0};
    shader::pc = {(uint32_t)(at - base), n, restart ? 1u : 0u, word};
    for (uint32_t t = 0; t < widen8::groups(n) * widen8::kGroup; t++) shader::widen8_pair(t);
    return !shader::src_words.b.bad && !shader::dst_words.b.bad && !shader::census_words.b.bad &&
           shader::dst_words.b.most <= widen8::dst_bytes(n);
}
/// The GPU's run of the shader over n indices at byte `at` of a buffer: the 16-bit indices it leaves, and whether every access stayed
/// inside its bindings (and an odd count's last high half is 0)
std::vector<uint16_t> gpu_widen(const std::vector<uint8_t>& buf, uint64_t at, uint32_t n, bool restart, uint64_t align, bool* ok,
                                uint32_t* census = nullptr, uint32_t word = widen8::kCensusAhead) {
    uint32_t scratch[widen8::kCensusWords] = {};
    std::vector<uint8_t> out(widen8::dst_bytes(n) + 64, 0xCD);
    *ok = dispatch(buf, at, n, restart, align, out.data(), census ? census : scratch, word) && out[widen8::dst_bytes(n)] == 0xCD;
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
        for (bool restart : {false, true})
            for (bool priv : {false, true}) {
                // (index8_raw on: NVN's vertex, on the public build (Metal restarting at 0xFFFF) and on the private one (its enable the draw's))
                const uint16_t on = widen8::map((uint8_t)v, widen8::mapped(restart, true, priv));
                CHECK(metal_vertex(on, priv ? restart : true, 7) == nvn_vertex((uint8_t)v, restart, 7),
                      "index8_raw: value %d, restart %d, private API %d: not NVN's vertex", v, (int)restart, (int)priv);
                // (off: MoltenVK's own widening at the draw: the public kernel and Metal's restart; the private build's is NVN's)
                const uint16_t off = widen8::map((uint8_t)v, widen8::mapped(restart, false, priv));
                const int64_t mvk = priv ? nvn_vertex((uint8_t)v, restart, 7) : metal_vertex(mvk_kernel((uint8_t)v, false), true, 7);
                CHECK(metal_vertex(off, priv ? restart : true, 7) == mvk,
                      "index8_raw off: value %d, restart %d, private API %d: not MoltenVK's vertex", v, (int)restart, (int)priv);
            }
    }
    CHECK(metal_vertex(mvk_kernel(0xFF, false), true, 7) != nvn_vertex(0xFF, false, 7),
          "MoltenVK's public widening of 0xFF with restart off is a restart, NVN's vertex 255 (the finding)");
    CHECK(widen8::map(0xFF, true) == 0xFFFF && widen8::map(0xFE, true) == 0xFE && widen8::map(0, true) == 0 && widen8::map(0xFF, false) == 0xFF,
          "the forms' values");
    for (bool priv : {false, true}) {
        CHECK(!widen8::mapped(false, true, priv) && widen8::mapped(true, true, priv), "index8_raw: the draw's restart, private API %d",
              (int)priv);
        CHECK(widen8::mapped(true, false, priv) && widen8::mapped(false, false, priv) == !priv,
              "index8_raw off: restart's form on the public build, the draw's restart on the private one (%d)", (int)priv);
    }
    CHECK(widen8::at_draw(true, false, false) && !widen8::at_draw(true, false, true) && !widen8::at_draw(true, true, false) &&
              !widen8::at_draw(false, false, false),
          "at_draw: a restart-off draw no range serves, index8_raw on");
    CHECK(widen8::dst_bytes(1) == 4 && widen8::dst_bytes(2) == 4 && widen8::dst_bytes(3) == 8 && widen8::dst_bytes(6) == 12, "dst_bytes");
    CHECK(widen8::groups(1) == 1 && widen8::groups(128) == 1 && widen8::groups(129) == 2 && widen8::groups(1u << 20) == 8192, "groups");
    for (uint64_t align : {4ull, 16ull, 64ull, 256ull})
        for (uint64_t n = 1; n <= 300; n++) {
            const uint64_t raw = widen8::raw_at(n, align);
            CHECK(raw % align == 0 && raw >= widen8::dst_bytes(n) && raw < widen8::dst_bytes(n) + align &&
                      widen8::pair_bytes(n, align) == raw + widen8::dst_bytes(n),
                  "raw_at(%llu, %llu): the zero-extended form after restart's, aligned", (unsigned long long)n, (unsigned long long)align);
        }
}

void shader_words() {
    const uint64_t aligns[] = {4, 16, 64, 256};
    std::vector<uint32_t> counts;
    for (uint32_t n = 1; n <= 300; n++) counts.push_back(n);
    for (uint32_t n : {511u, 512u, 513u, 4095u, 4097u, 65539u, 1u << 20}) counts.push_back(n);
    for (uint32_t n : counts)
        for (uint64_t align : aligns) {
            const uint64_t shifts[] = {0, 1, 2, 3, 5, 7, align - 1};
            for (uint64_t shift : shifts) {
                if (n > 4097 && (align != 16 || shift > 3)) continue;   // (the large counts once a shift)
                const uint64_t at = 4096 + shift;
                std::vector<uint8_t> buf(at + n + 8192);
                for (auto& b : buf) b = (uint8_t)rng();
                for (uint32_t k = 0; k < n; k += 7) buf[at + k] = 0xFF;   // (restart's value throughout, the first and last too)
                buf[at + n - 1] = 0xFF;
                uint32_t ff = 0;
                for (uint32_t k = 0; k < n; k++) ff += buf[at + k] == 0xFF;
                for (bool restart : {true, false}) {
                    bool ok = false;
                    uint32_t census[widen8::kCensusWords] = {};
                    const uint32_t word = n % widen8::kCensusWords;
                    const std::vector<uint16_t> w = gpu_widen(buf, at, n, restart, align, &ok, census, word);
                    CHECK(ok, "n %u align %llu shift %llu: an access outside the bindings", n, (unsigned long long)align,
                          (unsigned long long)shift);
                    bool same = true;
                    for (uint32_t k = 0; k < n && same; k++) same = w[k] == mvk_kernel(buf[at + k], !restart);
                    CHECK(same, "n %u align %llu shift %llu restart %d: not MoltenVK's kernel's form", n, (unsigned long long)align,
                          (unsigned long long)shift, (int)restart);
                    CHECK(census[word] == (restart ? 0u : ff) && census[word ^ 1u] == 0,
                          "n %u restart %d: census %u/%u, the range holds %u 0xFF", n, (int)restart, census[word], census[word ^ 1u], ff);
                }
            }
        }
}

/// The vertices a draw fetches from 16-bit indices: idx[first + i] for i < count, a restart (16-bit 0xFFFF, Metal's on the public build)
/// as -1, the rest plus vertexOffset
std::vector<int64_t> fetched(const std::vector<uint16_t>& idx, uint32_t first, uint32_t count, int32_t vertex_offset) {
    std::vector<int64_t> v;
    for (uint32_t i = 0; i < count; i++) {
        const uint16_t x = first + i < idx.size() ? idx[first + i] : 0xBEEF;   // (past the buffer: as the model reads nothing there)
        v.push_back(metal_vertex(x, true, vertex_offset));
    }
    return v;
}
/// NVN's vertices for the same draw from its 8-bit indices at `at`
std::vector<int64_t> nvn_fetched(const std::vector<uint8_t>& bytes, uint64_t at, uint32_t first, uint32_t count, int32_t vertex_offset,
                                 bool restart) {
    std::vector<int64_t> v;
    for (uint32_t i = 0; i < count; i++) v.push_back(nvn_vertex(bytes[at + first + i], restart, vertex_offset));
    return v;
}

/// Both forms of a range in one arena slot, as widen8_before_pass lays them out: restart's at its start, the zero-extended one at
/// raw_at, each dispatch bound to its own dst_bytes(n); nothing written between them or past the slot
void pair_slot() {
    for (uint64_t align : {4ull, 16ull, 64ull, 256ull})
        for (uint32_t n : {1u, 2u, 3u, 7u, 64u, 129u, 1000u}) {
            std::vector<uint8_t> buf(n + 64);
            for (size_t i = 0; i < buf.size(); i++) buf[i] = i % 3 == 0 ? 0xFF : (uint8_t)rng();
            const uint64_t raw = widen8::raw_at(n, align), bytes = widen8::pair_bytes(n, align);
            std::vector<uint8_t> slot(bytes + 16, 0xCD);
            uint32_t census[widen8::kCensusWords] = {};
            const bool ok = dispatch(buf, 5, n, true, align, slot.data(), census, widen8::kCensusAhead) &&
                            dispatch(buf, 5, n, false, align, slot.data() + raw, census, widen8::kCensusAhead);
            bool right = ok;
            for (uint32_t k = 0; k < n && right; k++) {
                uint16_t a, b;
                std::memcpy(&a, slot.data() + 2 * k, 2), std::memcpy(&b, slot.data() + raw + 2 * k, 2);
                right = a == widen8::map(buf[5 + k], true) && b == widen8::map(buf[5 + k], false);
            }
            for (uint64_t i = widen8::dst_bytes(n); i < raw && right; i++) right = slot[i] == 0xCD;
            for (uint64_t i = bytes; i < slot.size() && right; i++) right = slot[i] == 0xCD;
            CHECK(right, "n %u align %llu: both forms in one slot", n, (unsigned long long)align);
        }
}

void draws() {
    // (a pool buffer of 64 KiB, a draw's binding at its offset: MoltenVK widens the bound size (direct: the draw's count, bound with its
    // size) or to the buffer's end (indirect, no size), into a temporary, and draws temporary[firstIndex + i]; LS widens the same bytes in
    // both forms and the draw binds the one its restart asks for, at offset 0 with the same firstIndex)
    std::vector<uint8_t> pool(65536);
    int differs = 0;
    for (int round = 0; round < 400; round++) {
        for (auto& b : pool) b = (uint8_t)(rng() % 7 == 0 ? 0xFF : rng());
        const uint64_t offset = rng() % 60000;
        // direct: firstIndex 0 (draw() records 0; the game's offset is in the bound address), base vertex the draw's
        const uint32_t count = 1 + rng() % 4000;
        if (offset + count > pool.size()) continue;
        const int32_t base_vertex = (int32_t)(rng() % 100000) - 50000;
        const bool restart = rng() % 2 == 0;
        std::vector<uint16_t> mvk(count);
        for (uint32_t k = 0; k < count; k++) mvk[k] = mvk_kernel(pool[offset + k], false);
        bool ok = false;
        const std::vector<uint16_t> ls = gpu_widen(pool, offset, count, widen8::mapped(restart, true, false), 16, &ok);
        const std::vector<int64_t> nvn = nvn_fetched(pool, offset, 0, count, base_vertex, restart);
        CHECK(ok && fetched(ls, 0, count, base_vertex) == nvn, "direct draw at %llu, count %u, base vertex %d, restart %d: not NVN's vertices",
              (unsigned long long)offset, count, base_vertex, (int)restart);
        differs += fetched(mvk, 0, count, base_vertex) != nvn;   // (MoltenVK's own widening: other vertices where restart is off)
        if (restart) CHECK(fetched(mvk, 0, count, base_vertex) == nvn, "restart on: MoltenVK's widening is NVN's");
        // indirect: records with their own first index, count and vertex offset over the extent to the buffer's end
        const uint32_t extent = (uint32_t)(pool.size() - offset);
        const bool irestart = rng() % 2 == 0;
        const std::vector<uint16_t> ls_all = gpu_widen(pool, offset, extent, widen8::mapped(irestart, true, false), 16, &ok);
        CHECK(ok, "indirect extent %u: an access outside the bindings", extent);
        for (int r = 0; r < 8; r++) {
            const uint32_t first = rng() % extent, n = 1 + rng() % std::min<uint32_t>(3000, extent - first);
            const int32_t vo = (int32_t)(rng() % 2000) - 1000;
            CHECK(fetched(ls_all, first, n, vo) == nvn_fetched(pool, offset, first, n, vo, irestart),
                  "indirect record first %u count %u offset %d restart %d", first, n, vo, (int)irestart);
        }
    }
    CHECK(differs > 0, "MoltenVK's widening draws NVN's vertices in every round: the restart-off draws met no 0xFF");
    // (a strip: restart on, the 0xFF positions restarts wherever they are; off, vertex 255)
    std::vector<uint8_t> strip = {0, 1, 2, 3, 0xFF, 4, 5, 6, 0xFF, 0xFF, 7, 8, 9, 0xFF};
    bool ok = false;
    const std::vector<uint16_t> s = gpu_widen(strip, 0, (uint32_t)strip.size(), widen8::mapped(true, true, false), 4, &ok);
    std::vector<int64_t> want = {10, 11, 12, 13, -1, 14, 15, 16, -1, -1, 17, 18, 19, -1};
    CHECK(ok && fetched(s, 0, (uint32_t)strip.size(), 10) == want, "a strip's restarts");
    const std::vector<uint16_t> z = gpu_widen(strip, 0, (uint32_t)strip.size(), widen8::mapped(false, true, false), 4, &ok);
    want = {10, 11, 12, 13, 265, 14, 15, 16, 265, 265, 17, 18, 19, 265};
    CHECK(ok && fetched(z, 0, (uint32_t)strip.size(), 10) == want, "a strip with restart off: vertex 255");
    pair_slot();
}

void table() {
    widen8::Table t;
    CHECK(!t.live(1, 7) && !t.find(1, 7, 0x1000, 6, false, 5, 64, true), "an empty table finds nothing");
    t.begin(3, 7);
    CHECK(!t.live(3, 7), "a table without ranges is not live");
    t.ranges.push_back({0x1000, 6, false, 5, 64, 9, 256, 512});                 // (before the pass: both forms)
    t.ranges.push_back({0x2000, 777, true, 5, 4096, 9, 1024, 2048});
    t.ranges.push_back({0x3000, 9, false, 6, 128, 9, widen8::kNone, 4096});   // (at a draw: zero-extended only)
    CHECK(t.live(3, 7) && !t.live(4, 7) && !t.live(3, 8), "live: its pass instance and command buffer only");
    const widen8::Range* r = t.find(3, 7, 0x1000, 6, false, 5, 64, true);
    CHECK(r && r->dst(true) == 256 && r->dst(false) == 512 && !r->at_draw() && t.find(3, 7, 0x1000, 6, false, 5, 64, false) == r,
          "a direct draw finds its range, in either form: restart's and the zero-extended one");
    CHECK(!t.find(4, 7, 0x1000, 6, false, 5, 64, true), "another pass instance does not");
    CHECK(!t.find(3, 8, 0x1000, 6, false, 5, 64, true), "another command buffer does not");
    CHECK(!t.find(3, 7, 0x1000, 7, false, 5, 64, true), "another count does not");
    CHECK(!t.find(3, 7, 0x1000, 6, false, 6, 64, true) && !t.find(3, 7, 0x1000, 6, false, 5, 128, false), "another binding does not");
    CHECK(!t.find(3, 7, 0x1000, 6, true, 5, 64, true), "an indirect draw at a direct draw's range does not");
    const widen8::Range* ri = t.find(3, 7, 0x2000, 0, true, 5, 4096, false);
    CHECK(ri && ri->dst(false) == 2048 && ri->dst(true) == 1024 && ri->count == 777, "an indirect draw finds its extent");
    const widen8::Range* ra = t.find(3, 7, 0x3000, 9, false, 6, 128, false);
    CHECK(ra && ra->at_draw() && ra->dst(false) == 4096, "a range widened at its draw serves a restart-off draw of its binding");
    CHECK(!t.find(3, 7, 0x3000, 9, false, 6, 128, true), "never one that binds restart's form, not widened there");
    CHECK(t.has({0x1000, 6, false}) && !t.has({0x1000, 5, false}) && t.has({0x2000, 0, true}) && !t.has({0x2000, 0, false}), "has");
    t.drawn(true);   // (a first draw that may write memory: it may still use its own range)
    CHECK(t.find(3, 7, 0x1000, 6, false, 5, 64, true), "a draw's own memory writes do not stop its own range");
    t.drawn(false);   // (the next draw: the one before it may write memory)
    CHECK(!t.find(3, 7, 0x1000, 6, false, 5, 64, true) && !t.find(3, 7, 0x2000, 0, true, 5, 4096, false) &&
              !t.find(3, 7, 0x3000, 9, false, 6, 128, false),
          "after a memory-writing draw: none");
    t.drawn(false);
    CHECK(!t.find(3, 7, 0x1000, 6, false, 5, 64, false), "and none for the rest of the pass");
    t.begin(4, 7);
    CHECK(!t.live(4, 7) && t.ranges.empty() && !t.writes && !t.last_writes, "begin: a new pass instance starts empty");
    t.ranges.push_back({0x1000, 6, false, 5, 64, 9, 0, 16});
    t.drawn(false), t.drawn(false), t.drawn(false);
    CHECK(t.find(4, 7, 0x1000, 6, false, 5, 64, true), "draws that write no memory keep the ranges");
}

/// Buffers updated after the widening: one guest buffer and a scripted command stream, LS as vk_draw.cpp records it. begin_pass widens
/// both forms of the ranges found ahead (widen8 on) from the guest bytes the GPU has at the pass's start, after the full barrier; a
/// restart-off 8-bit draw no range of the open pass serves asks for its own (index8_raw on: widen8_before_draw, its pass ended and begun
/// again for it), widened from its own binding unless a range ahead of the new pass serves it; each draw binds a range's form
/// (mapped()) only through Table::find, else its 8-bit indices, which MoltenVK widens at the draw (0xFF to 0xFFFF, Metal restarting
/// there). Every draw must fetch NVN's vertices (index8_raw on), or MoltenVK's widening at the draw (off)
struct Event {
    enum Kind { Pass, Draw8, DrawWrites, GpuWrite, CpuWrite } kind;
    uint64_t at = 0;
    uint32_t n = 0;
    uint8_t value = 0;
    bool restart = false;     // (Draw8: the draw's primitive restart)
    bool elsewhere = false;   // (Draw8: bound elsewhere than the pool in place, a gathered extent or a mirror: no range ahead serves it)
};
struct Seen {
    int ahead_off = 0, at_draw = 0, split = 0;   // (restart-off draws bound from a range ahead, from their own; passes ended for one)
};
void timeline_run(bool widen, bool raw, Seen& seen) {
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
            else ev.push_back({Event::Draw8, rg[0], (uint32_t)rg[1], 0, rng() % 2 == 0, rng() % 8 == 0});
        }
        // (the CPU's writes land before the submit: every model reads them; a GPU write is a dispatch or copy, which ends LS's pass; a
        // draw that writes memory writes its range, ordered for later passes by a barrier and, inside one, as the API leaves it)
        std::vector<uint8_t> g = guest;
        for (const Event& e : ev)
            if (e.kind == Event::CpuWrite) g[e.at] = e.value;
        std::vector<std::vector<int64_t>> out_ref, out_ls;
        widen8::Table t;
        uint64_t serial = 0;
        bool open = false;
        std::vector<std::vector<uint16_t>> arena;   // (by slot: what Range::dst gives)
        struct Ask {
            uint64_t serial = 0, at = 0, src = 0;
            uint32_t n = 0;
        } ask;
        const auto src_of = [](const Event& e) -> uint64_t { return e.elsewhere ? 6 : 5; };
        const auto take = [&](uint64_t at, uint32_t n, bool restart) -> uint64_t {   // (a slot widened from the GPU's bytes now)
            bool ok = false;
            arena.push_back(gpu_widen(g, at, n, restart, 4, &ok));
            CHECK(ok, "round %d: a widening outside its bindings", round);
            return arena.size() - 1;
        };
        const auto begin_pass = [&](size_t from) {   // (widen8_before_pass)
            t.begin(++serial, 1);
            // (the scan: the 8-bit draws ahead until the pass ends: a new pass or a GPU write; from the pool's binding in place)
            for (size_t j = from; widen && j < ev.size() && ev[j].kind != Event::Pass && ev[j].kind != Event::GpuWrite; j++) {
                if (ev[j].kind != Event::Draw8) continue;
                const widen8::Want w{ev[j].at, ev[j].n, false};
                if (t.has(w)) continue;
                const uint64_t mapped_slot = take(w.ibuf, (uint32_t)w.count, true), zero_slot = take(w.ibuf, (uint32_t)w.count, false);
                t.ranges.push_back({w.ibuf, w.count, false, 5, w.ibuf, 9, mapped_slot, zero_slot});
            }
            if (ask.serial == serial && !t.find(serial, 1, ask.at, ask.n, false, ask.src, ask.at, false))
                t.ranges.push_back({ask.at, ask.n, false, ask.src, ask.at, 9, widen8::kNone, take(ask.at, ask.n, false)});
            ask = {};
            open = true;
        };
        for (size_t i = 0; i < ev.size(); i++) {
            const Event& e = ev[i];
            if (e.kind == Event::Pass || e.kind == Event::GpuWrite) {
                open = false;
                if (e.kind == Event::GpuWrite) g[e.at] = e.value;
                continue;
            }
            if (e.kind == Event::CpuWrite) continue;
            if (e.kind == Event::Draw8) {   // (widen8_before_draw: before begin_pass)
                const bool served = open && !t.last_writes &&
                                    t.find(serial, 1, e.at, e.n, false, src_of(e), e.at, widen8::mapped(e.restart, raw, false));
                if (widen8::at_draw(raw, e.restart, served)) {
                    if (open) open = false, seen.split++;
                    ask = {serial + 1, e.at, src_of(e), e.n};
                }
            }
            if (!open) begin_pass(i);
            if (e.kind == Event::DrawWrites) {
                t.drawn(true);
                for (uint32_t k = 0; k < e.n; k++) g[e.at + k] = (uint8_t)(e.value + k);
                continue;
            }
            t.drawn(false);
            std::vector<int64_t> ref;
            for (uint32_t k = 0; k < e.n; k++)
                ref.push_back(raw ? nvn_vertex(g[e.at + k], e.restart, 3) : metal_vertex(mvk_kernel(g[e.at + k], false), true, 3));
            out_ref.push_back(ref);
            const bool m = widen8::mapped(e.restart, raw, false);
            const widen8::Range* r = t.find(serial, 1, e.at, e.n, false, src_of(e), e.at, m);
            std::vector<uint16_t> l(e.n);
            if (r) {
                l = arena[r->dst(m)];
                if (!e.restart) (r->at_draw() ? seen.at_draw : seen.ahead_off)++;
            } else {
                for (uint32_t k = 0; k < e.n; k++) l[k] = mvk_kernel(g[e.at + k], false);   // (bound 8-bit: MoltenVK widens it)
            }
            out_ls.push_back(fetched(l, 0, e.n, 3));
        }
        CHECK(out_ref == out_ls, "round %d (widen8 %d, index8_raw %d): a draw fetched other vertices than %s", round, (int)widen, (int)raw,
              raw ? "NVN's" : "MoltenVK's widening at the draw gives");
    }
}
void timeline() {
    Seen on, a_arm, off;
    timeline_run(true, true, on);       // (widen8 and index8_raw on: RX_VK_WIDEN8=1)
    timeline_run(false, true, a_arm);   // (widen8 off, index8_raw on: the default on MoltenVK since Integration 40; PerfInstr B1's A arm)
    timeline_run(true, false, off);     // (index8_raw off: MoltenVK's values, as before)
    CHECK(on.ahead_off > 0 && on.at_draw > 0 && on.split > 0, "widen8 on: restart-off draws from ranges ahead %d, at the draw %d (%d "
          "passes ended)", on.ahead_off, on.at_draw, on.split);
    CHECK(a_arm.ahead_off == 0 && a_arm.at_draw > 0 && a_arm.split > 0, "widen8 off (the default): every restart-off draw widened at the draw (%d)",
          a_arm.at_draw);
    CHECK(off.at_draw == 0 && off.split == 0, "index8_raw off: none widened at the draw");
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
