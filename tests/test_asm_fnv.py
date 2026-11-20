"""The FNV-1a kernels (gpu/asm/fnv.S) are the C they replaced, bit for bit, and the hashes call them.

lsasm_fnv1a64 (vk_predict.cpp's fnv, vk_shader.cpp's hash_bytes and the stamps, vk_draw.cpp's state_hash and the seed's
tail, vk_texture.cpp's guest_hash, nvn_native.c's pin_hash: keys of files on disk among them) and lsasm_fnv1a64_words
(drawn_writeback.h's hash), each against that C copied here: every length 0-4096 at all 8 alignments with the seeds
chained, large buffers, a buffer hashed in pieces, the known answers, and no byte read before or after the buffer (guard
pages on both sides). At every level the kit builds (SSE2, AVX2) and each convention (tests/asm_kit.py). Then the source:
each of those hashes calls the kernel with the seed it had (FNV's basis, or 1469598103934665603 where the C began there),
and none of the byte loops is left.

python -I -B tests/test_asm_fnv.py --cxx <compiler>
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

ROOT = asm_kit.ROOT

FIXTURE = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "gpu/asm/fnv.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

// ---- the C the kernels replaced ----
uint64_t fnv(const void* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {   // (vk_predict.cpp)
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)p)[i]) * 0x100000001b3ull;
    return h;
}
uint64_t words(const uint8_t* p, size_t n, uint64_t h) {   // (drawn_writeback.h hash, its start and h ? h : 1 left there)
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint8_t next_byte() {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (uint8_t)(rng >> 24);
}
static void fill(uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) p[i] = next_byte();
}
struct Seeds { uint64_t f = LSASM_FNV1A64_BASIS, w = 1469598103934665603ull; };
// (each result is the next call's seed: the callers chain them, and a wrong seed's use shows in every later one)
static void same(const uint8_t* p, size_t n, Seeds& s) {
    const uint64_t f = lsasm_fnv1a64(p, n, s.f), w = lsasm_fnv1a64_words(p, n, s.w);
    const uint64_t rf = fnv(p, n, s.f), rw = words(p, n, s.w);
    if (f != rf || w != rw) {
        std::fprintf(stderr, "n %zu at %u: fnv %016llx/%016llx words %016llx/%016llx\n", n, (unsigned)((uintptr_t)p & 63),
                     (unsigned long long)f, (unsigned long long)rf, (unsigned long long)w, (unsigned long long)rw);
        std::exit(1);
    }
    s.f = f, s.w = w;
}
// (pages with no access on both sides of [lo, hi): a read before or after the buffer faults)
static uint8_t* guarded(size_t bytes, size_t* page_out) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const size_t page = si.dwPageSize;
    const size_t inner = (bytes + page - 1) / page * page;
    uint8_t* base = (uint8_t*)VirtualAlloc(nullptr, inner + 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    CHECK(base);
    DWORD old;
    CHECK(VirtualProtect(base + page, inner, PAGE_READWRITE, &old));
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t inner = (bytes + page - 1) / page * page;
    uint8_t* base = (uint8_t*)mmap(nullptr, inner + 2 * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(base != MAP_FAILED);
    CHECK(mprotect(base + page, inner, PROT_READ | PROT_WRITE) == 0);
#endif
    *page_out = inner;
    return base + page;
}

int main() {
    // the known answers: FNV-1a 64 of "a" and of nothing
    CHECK(lsasm_fnv1a64("a", 1, LSASM_FNV1A64_BASIS) == 0xaf63dc4c8601ec8cull);
    CHECK(lsasm_fnv1a64("", 0, LSASM_FNV1A64_BASIS) == LSASM_FNV1A64_BASIS);
    CHECK(lsasm_fnv1a64_words("", 0, 7) == 7);

    // every length to 4096 at each alignment, the seeds chained through all of them
    alignas(64) static uint8_t small[4096 + 64];
    fill(small, sizeof small);
    Seeds s;
    for (size_t n = 0; n <= 4096; n++)
        for (unsigned a = 0; a < 8; a++) same(small + a, n, s);
    // the seeds' other ends: 0 and all ones
    for (const uint64_t seed : {0ull, ~0ull})
        for (size_t n = 0; n <= 300; n++) {
            Seeds e;
            e.f = e.w = seed;
            same(small + (n & 7), n, e);
        }

    // large buffers, whole and in pieces (the stamps hash their parts one after another)
    std::vector<uint8_t> big((16u << 20) + 64);
    fill(big.data(), big.size());
    for (const size_t n : {(size_t)65536, (size_t)(1u << 20) + 13, (size_t)(4u << 20) + 7, (size_t)(16u << 20) + 61})
        for (unsigned a : {0u, 3u}) same(big.data() + a, n, s);
    {
        const size_t n = (3u << 20) + 5;
        const uint8_t* p = big.data() + 1;
        uint64_t f = LSASM_FNV1A64_BASIS;
        for (size_t at = 0, k = 1; at < n; k = k * 7 % 9973 + 1) {
            const size_t piece = k < n - at ? k : n - at;
            f = lsasm_fnv1a64(p + at, piece, f);
            at += piece;
        }
        CHECK(f == fnv(p, n));
    }

    // nothing read outside the buffer: each length ending on a no-access page, and each starting right after one
    size_t inner = 0;
    uint8_t* g = guarded(8192, &inner);
    fill(g, inner);
    for (size_t n = 0; n <= 4096 + 80; n++) {
        same(g + inner - n, n, s);
        same(g, n, s);
    }
    std::printf("fnv: lengths 0-4096 at 8 alignments, chained; large and in pieces; guard pages: same as the C\n");
    return 0;
}
'''

# (each hash that was a byte loop, where it is, and what it holds now: the kernel with the seed the C began with)
SITES = [
    ("gpu/vk/vk_shader.cpp", "uint64_t code_key(", ["lsasm_fnv1a64(area, end, lsasm_fnv1a64(ctl, kControlSize, LSASM_FNV1A64_BASIS))"]),
    ("gpu/vk/vk_shader.cpp", "uint64_t graphics_key(", ['lsasm_fnv1a64("psychov35", 9, key)', "lsasm_fnv1a64(written, 8, key)"]),
    ("gpu/vk/vk_shader.cpp", "uint64_t mesh_key(", ['lsasm_fnv1a64("mesh", 4, mesh.key)',
                                                   "lsasm_fnv1a64(prim->sph, sizeof prim->sph, key)"]),
    ("gpu/vk/vk_shader.cpp", "uint64_t translator_stamp() {", ["uint64_t h = 0xCBF29CE484222325ull;",
                                                              "{ h = lsasm_fnv1a64(d, n, h); }"]),
    ("gpu/vk/vk_progcache.cpp", "uint64_t program_cache_stamp_of(uint32_t format) {",
     ["lsasm_fnv1a64(&format, sizeof format, translator_stamp())"]),
    ("gpu/vk/vk_predict.cpp", "struct ClassHash {", ["lsasm_fnv1a64(c.data(), c.size() * 4, LSASM_FNV1A64_BASIS)"]),
    ("gpu/vk/vk_predict.cpp", "std::vector<std::unique_ptr<PipeNote>> predict_pipelines(",
     ["lsasm_fnv1a64(spirv.data(), spirv.size() * 4, LSASM_FNV1A64_BASIS)"]),
    ("gpu/vk/vk_draw.cpp", "uint64_t state_hash(const R& r) {", ["lsasm_fnv1a64(&r, sizeof r, LSASM_FNV1A64_BASIS)"]),
    ("gpu/vk/vk_draw.cpp", "void state_list_prepare(", ["{ h = lsasm_fnv1a64(d, n, h); }", "add(types, sizeof types);"]),
    ("gpu/vk/vk_draw.cpp", "bool seed_file_hash(", ["tail = 0xCBF29CE484222325ull",
                                                    "tail = lsasm_fnv1a64(buf.data() + at, n - at, tail);"]),
    ("gpu/vk/vk_draw.cpp", "uint64_t warmed_stamp(bool libraries) {", ["{ h = lsasm_fnv1a64(d, n, h); }"]),
    ("gpu/vk/vk_texture.cpp", "uint64_t guest_hash(", ["lsasm_fnv1a64(b.data(), b.size(), 1469598103934665603ull)"]),
    ("gpu/vk/drawn_writeback.h", "inline uint64_t hash(", ["lsasm_fnv1a64_words(p, n, 1469598103934665603ull)"]),
    ("host/nvn_native.c", "static uint64_t pin_hash(", ["lsasm_fnv1a64(&k, sizeof k, LSASM_FNV1A64_BASIS)"]),
]


def check_source():
    for path, marker, needs in SITES:
        text = block((ROOT / path).read_text(encoding="utf-8"), marker, where=path)
        for need in needs:
            if need not in text:
                raise SystemExit("%s %s: %r is not there (the FNV-1a loop back?)" % (path, marker, need))
        if "1099511628211ull;" in text.replace("key * 1099511628211ull ^", "") or "0x100000001b3ull" in text:
            raise SystemExit("%s %s: a byte loop of FNV-1a beside the kernel" % (path, marker))
    for path in ("gpu/vk/vk_shader.cpp", "gpu/vk/vk_predict.cpp"):
        text = (ROOT / path).read_text(encoding="utf-8")
        if "uint64_t hash_bytes(" in text or "uint64_t fnv(" in text:
            raise SystemExit(path + ": the C FNV-1a is back beside lsasm_fnv1a64")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    args = parser.parse_args()
    check_source()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    with tempfile.TemporaryDirectory(prefix="asm-fnv-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_fnv", FIXTURE, [ROOT / "gpu/asm/fnv.S"], tmp, clang=args.clang)


if __name__ == "__main__":
    main()
