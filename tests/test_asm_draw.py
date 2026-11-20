"""A draw's state compares (gpu/vk/asm/draw.S) answer what the C they replaced answered.

gpu/vk/draw_key.h (which vk_draw.cpp's draws call) checks a draw's inputs against the draw before's with them: dyn_same
(lsasm_same_f32, lsasm_same_bytes), vertex_set_same (lsasm_vertex_set_same), vertex_bind_range (lsasm_diff_mask64x4) and
pipe_same (lsasm_same_bytes over PipeSame). Those functions are cut out of the header and run against the originals
(main's, copied below as they were), on deterministic random inputs that are mostly the same with a change here and
there, and on the edges: no element, every length to a few hundred bytes with the change at each place, -0 against 0 and
NaNs, the 16th vertex stream's address and stride, a size of 0 kept as 1, all 16 and 64 lanes. The byte and float
kernels also run on buffers that end at a page that faults: nothing past n is read. Each at the SSE2 and AVX2 levels, in
the Windows and System V conventions (tests/asm_kit.py).

--bench: the originals against the kernels on a draw's shapes.

python -I -B tests/test_asm_draw.py --cxx <compiler> [--bench]
"""
import argparse
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

# (the originals: draw_key.h's before the kernels, as main had them)
REFERENCE = r"""
static bool ref_dyn_same(const float* fp, int nf, const uint32_t* up, int nu, const uint8_t* raw, int nb, const float* cfp,
                         const uint32_t* cup, const uint8_t* craw) {
    if (nf <= 0 || nu <= 0 || nb <= 0) return false;
    for (int i = 0; i < nf; i++)
        if (fp[i] != cfp[i]) return false;
    return !std::memcmp(up, cup, (size_t)nu * sizeof *up) && !std::memcmp(raw, craw, (size_t)nb);
}
static bool ref_vertex_set_same(uint64_t stamp, const uint64_t* addr, const uint64_t* size, const uint32_t* stride,
                                uint64_t cached_stamp, const uint64_t* cached_addr, const uint64_t* cached_size,
                                const uint32_t* cached_stride, int on) {
    if (!on || stamp != cached_stamp) return false;
    for (int i = 0; i < 16; i++) {
        const bool used = i != 15 && addr[i];
        if (!used) {
            if (cached_addr[i] || cached_stride[i]) return false;
            continue;
        }
        const uint64_t sz = size[i] ? size[i] : 1;
        if (cached_addr[i] != addr[i] || cached_size[i] != sz || cached_stride[i] != stride[i]) return false;
    }
    return true;
}
static void ref_vertex_bind_range(const VkBuffer* b, const VkDeviceSize* o, const VkDeviceSize* z, const VkDeviceSize* s,
                                  const VkBuffer* lb, const VkDeviceSize* lo, const VkDeviceSize* lz, const VkDeviceSize* ls,
                                  bool valid, uint32_t* first, uint32_t* count) {
    if (!valid) {
        *first = 0, *count = 16;
        return;
    }
    uint32_t a = 16, e = 0;
    for (uint32_t i = 0; i < 16; i++)
        if (b[i] != lb[i] || o[i] != lo[i] || z[i] != lz[i] || s[i] != ls[i]) {
            if (a == 16) a = i;
            e = i + 1;
        }
    *first = a == 16 ? 0 : a, *count = a == 16 ? 0 : e - a;
}
static bool ref_pipe_same(uint64_t prog, uint64_t variant, int topo, uint32_t samples, int n, uint32_t depth, const uint32_t* formats,
                          int nvattr, const uint32_t* vattr, const uint32_t* div, uint32_t blend_en, const uint64_t* blend,
                          uint32_t chmask, uint32_t poly, uint32_t clamp, uint32_t a2c, uint64_t cprog, uint64_t cvariant, int ctopo,
                          uint32_t csamples, int cn, uint32_t cdepth, const uint32_t* cformats, int cnvattr, const uint32_t* cvattr,
                          const uint32_t* cdiv, uint32_t cblend_en, const uint64_t* cblend, uint32_t cchmask, uint32_t cpoly,
                          uint32_t cclamp, uint32_t ca2c) {
    if (prog != cprog || variant != cvariant || topo != ctopo || samples != csamples || n != cn || depth != cdepth ||
        nvattr != cnvattr || blend_en != cblend_en || chmask != cchmask || poly != cpoly || clamp != cclamp || a2c != ca2c)
        return false;
    for (int i = 0; i < 8; i++)
        if (formats[i] != cformats[i] || blend[i] != cblend[i]) return false;
    for (int i = 0; i < 16; i++)
        if (vattr[i] != cvattr[i] || div[i] != cdiv[i]) return false;
    return true;
}
"""

FIXTURE = r'''
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "gpu/vk/asm/draw.h"
typedef uint64_t VkBuffer;       // (a handle: compared, never read through)
typedef uint64_t VkDeviceSize;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

@REFERENCE@
// ---- draw_key.h, as it is ----
@DYN_SAME@
@VERTEX_SET_SAME@
@VERTEX_BIND_RANGE@
@PIPE_SAME_KEY@;
@PIPE_SAME@

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t next() { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return rng; }
static uint64_t below(uint64_t n) { return next() % n; }

// (two buffers that end where a page that faults begins: a read past them fails)
static uint8_t* guarded(size_t room) {
    const size_t page = 4096, span = (room + page - 1) / page * page;
#ifdef _WIN32
    uint8_t* p = (uint8_t*)VirtualAlloc(nullptr, span + page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    CHECK(p && VirtualProtect(p + span, page, PAGE_NOACCESS, &old));
#else
    uint8_t* p = (uint8_t*)mmap(nullptr, span + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED && mprotect(p + span, page, PROT_NONE) == 0);
#endif
    return p + span;   // (the end: the buffer is the room before it)
}

static void check_bytes() {
    uint8_t* const ea = guarded(512);
    uint8_t* const eb = guarded(512);
    for (size_t n = 0; n <= 300; n++) {
        uint8_t* a = ea - n;
        uint8_t* b = eb - n;
        for (size_t i = 0; i < n; i++) a[i] = b[i] = (uint8_t)next();
        CHECK(lsasm_same_bytes(a, b, n) == 1);
        for (size_t i = 0; i < n; i++) {   // (a change at each place, each bit of it in turn over the places)
            b[i] ^= (uint8_t)(1u << (i % 8));
            CHECK(lsasm_same_bytes(a, b, n) == 0 && lsasm_same_bytes(b, a, n) == 0);
            b[i] = a[i];
        }
        CHECK(lsasm_same_bytes(a, b, n) == 1);
    }
    for (int t = 0; t < 100000; t++) {   // (at any alignment, mostly the same)
        uint8_t a[600], b[600];
        const size_t n = below(512), oa = below(64), ob = below(64);
        for (size_t i = 0; i < n; i++) a[oa + i] = b[ob + i] = (uint8_t)next();
        for (int k = (int)below(3); k > 0 && n; k--) b[ob + below(n)] ^= (uint8_t)(1 + below(255));
        CHECK(lsasm_same_bytes(a + oa, b + ob, n) == (std::memcmp(a + oa, b + ob, n) == 0));
    }
}

static void check_floats() {
    float* const ea = (float*)guarded(256);
    float* const eb = (float*)guarded(256);
    const float odd[] = {0.0f, -0.0f, NAN, -NAN, INFINITY, -INFINITY, 1e-45f, -1e-45f, 1.0f, -1.0f, 3.4e38f};
    for (size_t n = 0; n <= 40; n++) {
        float* a = ea - n;
        float* b = eb - n;
        for (int t = 0; t < 400; t++) {
            for (size_t i = 0; i < n; i++) a[i] = b[i] = (float)(int)below(9) - 4.0f;
            for (int k = (int)below(3); k > 0 && n; k--) {
                const size_t i = below(n);
                a[i] = odd[below(sizeof odd / sizeof *odd)], b[i] = below(2) ? a[i] : odd[below(sizeof odd / sizeof *odd)];
            }
            bool same = true;
            for (size_t i = 0; i < n; i++) same = same && a[i] == b[i];
            CHECK(lsasm_same_f32(a, b, n) == (same ? 1 : 0));
        }
    }
}

static void check_dyn() {
    float fp[13], cfp[13];
    uint32_t up[35], cup[35];
    uint8_t raw[160], craw[160];
    for (int t = 0; t < 200000; t++) {
        for (int i = 0; i < 13; i++) fp[i] = cfp[i] = (float)(int)below(5) * 0.5f;
        for (int i = 0; i < 35; i++) up[i] = cup[i] = (uint32_t)below(4);
        for (int i = 0; i < 160; i++) raw[i] = craw[i] = (uint8_t)below(4);
        const int nf = below(8) ? 13 : (int)below(15) - 1, nu = below(8) ? 35 : (int)below(37) - 1;
        const int nb = below(4) ? 80 : (int)below(162) - 1;
        switch (below(8)) {   // (most the same; else one change: a float, -0 for 0, NaNs, a word, a byte)
        case 0: cfp[below(13)] += 1.0f; break;
        case 1: { const int i = (int)below(13); fp[i] = 0.0f, cfp[i] = -0.0f; } break;
        case 2: { const int i = (int)below(13); fp[i] = cfp[i] = NAN; } break;
        case 3: cup[below(35)] ^= 1u << below(32); break;
        case 4: craw[below(160)] ^= (uint8_t)(1u << below(8)); break;
        default: break;
        }
        CHECK(dyn_same(fp, nf, up, nu, raw, nb, cfp, cup, craw) == ref_dyn_same(fp, nf, up, nu, raw, nb, cfp, cup, craw));
    }
}

static void check_vertex_sets() {
    for (int t = 0; t < 300000; t++) {
        uint64_t addr[16], size[16], caddr[16], csize[16];
        uint32_t stride[16], cstride[16];
        for (int i = 0; i < 16; i++) {   // (a few streams used, the rest 0; what is kept made from them, then changed here and there)
            const bool used = below(3) == 0;
            addr[i] = used ? 0x10000 * (1 + below(4)) : 0, size[i] = below(3) ? 4096 : below(2), stride[i] = used ? 4 * (uint32_t)below(9) : 0;
            caddr[i] = addr[i], csize[i] = size[i] ? size[i] : 1, cstride[i] = stride[i];
            if (!used) csize[i] = below(3);   // (not compared: anything)
        }
        if (below(4) == 0) addr[15] = 0x9000 + below(2), stride[15] = (uint32_t)below(3), size[15] = below(3);   // (the 16th's own)
        if (below(4) == 0) caddr[15] = 0, cstride[15] = 0;
        for (int k = (int)below(3); k > 0; k--) {
            const int i = (int)below(16);
            switch (below(5)) {
            case 0: caddr[i] ^= 1ull << below(64); break;
            case 1: csize[i] = below(3); break;
            case 2: cstride[i] ^= 1u << below(32); break;
            case 3: size[i] = 0, csize[i] = below(2); break;
            default: addr[i] = 0; break;
            }
        }
        const uint64_t stamp = below(8) ? 5 : 6;
        const int on = below(8) ? 1 : 0;
        CHECK(vertex_set_same(stamp, addr, size, stride, 5, caddr, csize, cstride, on) ==
              ref_vertex_set_same(stamp, addr, size, stride, 5, caddr, csize, cstride, on));
    }
}

static void check_vertex_ranges() {
    for (int t = 0; t < 300000; t++) {
        VkBuffer b[16], cb[16];
        VkDeviceSize o[16], z[16], s[16], co[16], cz[16], cs[16];
        for (int i = 0; i < 16; i++)
            b[i] = cb[i] = below(3), o[i] = co[i] = below(3) * 64, z[i] = cz[i] = 65536, s[i] = cs[i] = below(2) * 12;
        VkDeviceSize* rows[] = {b, o, z, s, cb, co, cz, cs};
        for (int k = (int)below(4); k > 0; k--) rows[below(8)][below(16)] ^= 1ull << below(64);
        const bool valid = below(4) != 0;
        uint32_t f1 = 77, c1 = 77, f2 = 77, c2 = 77;
        vertex_bind_range(b, o, z, s, cb, co, cz, cs, valid, &f1, &c1);
        ref_vertex_bind_range(b, o, z, s, cb, co, cz, cs, valid, &f2, &c2);
        CHECK(f1 == f2 && c1 == c2);
    }
    for (size_t n = 0; n <= 64; n++)   // (the kernel at every lane count: each lane, in each array)
        for (size_t i = 0; i < n; i++)
            for (int k = 0; k < 4; k++) {
                uint64_t a[4][64], c[4][64];
                for (int r = 0; r < 4; r++)
                    for (int j = 0; j < 64; j++) a[r][j] = c[r][j] = (uint64_t)(r * 64 + j);
                c[k][i] ^= 1ull << (i % 64);
                if (n < 64) c[k][n] ^= 1;   // (past n: not looked at)
                const uint64_t* const pa[4] = {a[0], a[1], a[2], a[3]};
                const uint64_t* const pc[4] = {c[0], c[1], c[2], c[3]};
                CHECK(lsasm_diff_mask64x4(pa, pc, n) == 1ull << i);
            }
}

static void check_pipes() {
    static_assert(sizeof(PipeSame) == 280, "the key's fields");
    for (int t = 0; t < 300000; t++) {
        PipeSame a{}, b{};
        a.prog = 0x1000 + below(2), a.variant = below(2), a.topo = (int32_t)below(3), a.n = (int32_t)below(9), a.nvattr = (int32_t)below(17);
        a.samples = 1u << below(3), a.depth = (uint32_t)below(3), a.blend_en = (uint32_t)below(256), a.chmask = (uint32_t)below(3);
        a.poly = (uint32_t)below(3), a.clamp = (uint32_t)below(2), a.a2c = (uint32_t)below(2);
        for (int i = 0; i < 8; i++) a.formats[i] = (uint32_t)below(3), a.blend[i] = below(3);
        for (int i = 0; i < 16; i++) a.vattr[i] = (uint32_t)below(3), a.div[i] = (uint32_t)below(2);
        b = a;
        for (int k = (int)below(3); k > 0; k--) ((uint8_t*)&b)[below(sizeof b)] ^= (uint8_t)(1u << below(8));
        CHECK(pipe_same(a, b) == ref_pipe_same(a.prog, a.variant, a.topo, a.samples, a.n, a.depth, a.formats, a.nvattr, a.vattr,
                                               a.div, a.blend_en, a.blend, a.chmask, a.poly, a.clamp, a.a2c, b.prog, b.variant,
                                               b.topo, b.samples, b.n, b.depth, b.formats, b.nvattr, b.vattr, b.div, b.blend_en,
                                               b.blend, b.chmask, b.poly, b.clamp, b.a2c));
    }
}

#ifdef DRAW_BENCH
template <class F>
static double best_ns(F f) {
    double best = 1e30;
    for (int r = 0; r < 41; r++) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 100000; i++) f();
        best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 100000);
    }
    return best;
}
static volatile int sink;
static void bench() {
    float fp[13], cfp[13];
    uint32_t up[35], cup[35];
    uint8_t raw[80], craw[80];
    for (int i = 0; i < 13; i++) fp[i] = cfp[i] = i * 1.5f;
    for (int i = 0; i < 35; i++) up[i] = cup[i] = i * 7u;
    for (int i = 0; i < 80; i++) raw[i] = craw[i] = (uint8_t)i;
    std::printf("BENCH dyn_same, the same (13 floats, 35 words, 80 bytes): original %.1f ns, now %.1f ns\n",
                best_ns([&] { sink = ref_dyn_same(fp, 13, up, 35, raw, 80, cfp, cup, craw); }),
                best_ns([&] { sink = dyn_same(fp, 13, up, 35, raw, 80, cfp, cup, craw); }));
    uint64_t addr[16]{}, size[16]{}, caddr[16]{}, csize[16]{};
    uint32_t stride[16]{}, cstride[16]{};
    for (int i = 0; i < 3; i++) addr[i] = caddr[i] = 0x10000u * (i + 1), size[i] = csize[i] = 4096, stride[i] = cstride[i] = 32;
    std::printf("BENCH vertex_set_same, 3 streams kept: original %.1f ns, now %.1f ns\n",
                best_ns([&] { sink = ref_vertex_set_same(1, addr, size, stride, 1, caddr, csize, cstride, 1); }),
                best_ns([&] { sink = vertex_set_same(1, addr, size, stride, 1, caddr, csize, cstride, 1); }));
    VkBuffer b[16], cb[16];
    VkDeviceSize o[16], z[16], s[16], co[16], cz[16], cs[16];
    for (int i = 0; i < 16; i++) b[i] = cb[i] = i, o[i] = co[i] = 64u * i, z[i] = cz[i] = 65536, s[i] = cs[i] = 12;
    cb[1] ^= 1, co[2] ^= 64;
    uint32_t f, c;
    std::printf("BENCH vertex_bind_range, streams 1-2 moved: original %.1f ns, now %.1f ns\n",
                best_ns([&] { ref_vertex_bind_range(b, o, z, s, cb, co, cz, cs, true, &f, &c); sink = (int)c; }),
                best_ns([&] { vertex_bind_range(b, o, z, s, cb, co, cz, cs, true, &f, &c); sink = (int)c; }));
    PipeSame pa{}, pb{};
    pa.prog = pb.prog = 1, pa.n = pb.n = 2;
    for (int i = 0; i < 16; i++) pa.vattr[i] = pb.vattr[i] = 3u * i;
    std::printf("BENCH pipe_same, the same: original %.1f ns, now %.1f ns\n",
                best_ns([&] { sink = ref_pipe_same(pa.prog, pa.variant, pa.topo, pa.samples, pa.n, pa.depth, pa.formats, pa.nvattr,
                                                   pa.vattr, pa.div, pa.blend_en, pa.blend, pa.chmask, pa.poly, pa.clamp, pa.a2c,
                                                   pb.prog, pb.variant, pb.topo, pb.samples, pb.n, pb.depth, pb.formats, pb.nvattr,
                                                   pb.vattr, pb.div, pb.blend_en, pb.blend, pb.chmask, pb.poly, pb.clamp, pb.a2c); }),
                best_ns([&] { sink = pipe_same(pa, pb); }));
}
#endif

int main() {
    check_bytes();
    check_floats();
    check_dyn();
    check_vertex_sets();
    check_vertex_ranges();
    check_pipes();
#ifdef DRAW_BENCH
    bench();
#endif
    std::printf("draw compares: bytes and floats to their last byte, dynamic state, vertex sets and ranges, pipeline keys\n");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    parser.add_argument("--bench", action="store_true", help="time the originals against the kernels too")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    draw = (asm_kit.ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    key = (asm_kit.ROOT / "gpu/vk/draw_key.h").read_text(encoding="utf-8")
    if '#include "draw_key.h"' not in draw or '#include "asm/draw.h"' not in key:
        raise SystemExit("vk_draw.cpp no longer includes draw_key.h, or draw_key.h no longer the kernels' header")
    calls = {"bool dyn_same(": "lsasm_same_f32(fp, cfp, (size_t)nf) && lsasm_same_bytes(up, cup, (size_t)nu * sizeof *up)",
             "bool vertex_set_same(": "lsasm_vertex_set_same(addr, size, stride, cached_addr, cached_size, cached_stride)",
             "void vertex_bind_range(": "lsasm_diff_mask64x4(now, was, 16)",
             "bool pipe_same(": "lsasm_same_bytes(&a, &b, sizeof a)"}
    for marker, call in calls.items():
        if marker in draw:
            raise SystemExit("vk_draw.cpp: %s..) is defined there again, not only in draw_key.h" % marker)
        if call not in block(key, marker):
            raise SystemExit("draw_key.h: %s..) no longer calls %s" % (marker, call))
    if "std::has_unique_object_representations_v<PipeSame>" not in key:
        raise SystemExit("draw_key.h: PipeSame is compared as bytes without the check that it has no padding")
    pipes = block(draw, "PipeEntry* graphics_pipeline(")
    if "pipe_same(same, f.k)" not in pipes or "pipe_fast[0] = {true, e, same};" not in pipes:
        raise SystemExit("vk_draw.cpp: graphics_pipeline no longer keeps and compares its PipeSame")
    fixture = (FIXTURE.replace("@REFERENCE@", REFERENCE)
               .replace("@DYN_SAME@", block(key, "bool dyn_same("))
               .replace("@VERTEX_SET_SAME@", block(key, "bool vertex_set_same("))
               .replace("@VERTEX_BIND_RANGE@", block(key, "void vertex_bind_range("))
               .replace("@PIPE_SAME_KEY@", block(key, "struct PipeSame {"))
               .replace("@PIPE_SAME@", block(key, "bool pipe_same(")))
    with tempfile.TemporaryDirectory(prefix="asm-draw-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_draw", fixture, [asm_kit.ROOT / "gpu/vk/asm/draw.S"], tmp,
                            extra=["-DDRAW_BENCH"] if args.bench else [], clang=args.clang)


if __name__ == "__main__":
    main()
