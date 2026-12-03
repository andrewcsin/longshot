"""The GPU-visible ranges' sort (host/asm/ranges.S lsasm_sort_ranges) gives what host/nvdrv.c's qsort gives.

lsasm_sort_ranges against qsort with cmp_range (hos_gpu_guest_ranges' sort on other CPUs, cut out of host/nvdrv.c with
tests/srccut.py), through tests/asm_kit.py (SSE2 and AVX2 builds, both calling conventions, clang ELF/COFF assembly), for
sizes around its runs (16) and merges and up to 10000 pairs, random, sorted, reversed, tied and all-equal starts, mostly
sorted, up then down, any 64 bits (above 2^63 too): the same starts in the same order, and equal starts in their first
order (stable). The ranges, the scratch list and the result lie between faulting pages: a read or write past either end
fails. hos_gpu_guest_ranges' merge, cut out of host/nvdrv.c, makes the same ranges from qsort's order and the kernel's.
The whole hos_gpu_guest_ranges, cut out of host/nvdrv.c, is compiled twice, its `defined(__x86_64__)` taken as true
(the kernel) and as false (qsort with cmp_range): both give the same ranges for every case, and the first sorts with the
kernel, the second with qsort, once each call. With the kernel's scratch list refused (the commit limit), the call does
not wait for it in hos_xrealloc's tries with the mapping lock held: qsort sorts in place that once, the same ranges, and
the next call grows the scratch and sorts with the kernel.

python -I -B tests/test_asm_ranges.py [--cxx <C++ compiler>] [--clang <clang>]   (default: $CXX, else g++)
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

# (hos_gpu_guest_ranges' world, as host/nvdrv.c has it: the mappings, the tracked pools, the lock as nothing (one thread))
WORLD = r"""
typedef struct { uint64_t va, size, guest; } Map;
typedef struct { uint64_t lo, hi; int n; } Tracked;
static Map *maps;
static int nmaps;
static Tracked *tracked;
static int ntracked;
static long maps_changed;
static int locked;   /* (the mapping lock, held from LOCK to UNLOCK) */
#define LOCK() (locked = 1)
#define UNLOCK() (locked = 0)
/* (refuse_scratch: the commit limit for the kernel's scratch list. hos_xrealloc's own refusal is 5 s of tries and then
   the out-of-memory stop: with the mapping lock held, every mapping change and lookup waits for them) */
static int refuse_scratch;
static void *hos_xrealloc(void *old, size_t size, const char *what) {
    if (refuse_scratch && std::strstr(what, "sort")) {
        std::fprintf(stderr, "FAIL: the sort's scratch refused: hos_xrealloc's tries (5 s, then the stop)%s\n",
                     locked ? " with the mapping lock held" : "");
        std::exit(1);
    }
    void *p = std::realloc(old, size);
    if (!p) { std::fprintf(stderr, "%s: out of memory\n", what); std::exit(2); }
    return p;
}
static void *refusing_realloc(void *old, size_t size) { return refuse_scratch ? nullptr : std::realloc(old, size); }
static int kernel_sorts, qsorts;
static void counted_kernel(uint64_t (*r)[2], uint64_t (*t)[2], size_t n) { kernel_sorts++; lsasm_sort_ranges(r, t, n); }
static void counted_qsort(void *b, size_t n, size_t s, int (*f)(const void *, const void *)) { qsorts++; std::qsort(b, n, s, f); }
#define lsasm_sort_ranges counted_kernel
#define qsort counted_qsort
#define realloc refusing_realloc
@WITH_KERNEL@
@WITH_QSORT@
#undef lsasm_sort_ranges
#undef qsort
#undef realloc
"""

FIXTURE = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "host/asm/ranges.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

/* (n bytes ending where a no-access page begins, with another before them: a read past either end faults) */
static uint8_t *guarded(size_t n) {
    const size_t span = (n + 4095) & ~(size_t)4095;
#ifdef _WIN32
    uint8_t *b = (uint8_t *)VirtualAlloc(nullptr, span + 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    CHECK(b && VirtualProtect(b, 4096, PAGE_NOACCESS, &old) && VirtualProtect(b + 4096 + span, 4096, PAGE_NOACCESS, &old));
#else
    uint8_t *b = (uint8_t *)mmap(nullptr, span + 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(b != MAP_FAILED && !mprotect(b, 4096, PROT_NONE) && !mprotect(b + 4096 + span, 4096, PROT_NONE));
#endif
    return b + 4096 + span - n;
}
static void unguard(uint8_t *p, size_t n) {
    const size_t span = (n + 4095) & ~(size_t)4095;
    uint8_t *b = p - (span - n) - 4096;
#ifdef _WIN32
    VirtualFree(b, 0, MEM_RELEASE);
#else
    munmap(b, span + 8192);
#endif
}

@REFERENCE_SORT@
@WORLD@
static int merge_ranges(uint64_t (*merged)[2], int nall) {   /* (hos_gpu_guest_ranges' merge, cut out of the source) */
    int nmerged = 0;
    @MERGE@
    return nmerged;
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd() {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}

static void sort_case(size_t n, int kind) {
    const size_t bytes = n * 16;
    uint64_t (*a)[2] = (uint64_t (*)[2])guarded(bytes), (*b)[2] = (uint64_t (*)[2])guarded(bytes);
    uint64_t (*tmp)[2] = (uint64_t (*)[2])guarded(bytes);
    std::vector<uint64_t> in(2 * n);
    for (size_t i = 0; i < n; i++) {
        uint64_t lo;
        switch (kind) {
        case 0: lo = (rnd() % (1ull << 36)) & ~0xFFFull; break;                      /* (guest addresses) */
        case 1: lo = (uint64_t)i << 16; break;                                      /* (sorted) */
        case 2: lo = (uint64_t)(n - i) << 16; break;                                /* (reversed) */
        case 3: lo = (rnd() % 7) << 20; break;                                      /* (few starts: ties) */
        case 4: lo = 0x5000000; break;                                              /* (all one start) */
        case 5: lo = ((uint64_t)i << 16) ^ (rnd() % 16 == 0 ? rnd() % (1ull << 22) : 0); break;   /* (mostly sorted) */
        case 6: lo = rnd(); break;                                                  /* (any 64 bits: above 2^63 too) */
        default: lo = (uint64_t)(i < n / 2 ? i : n - i) << 14; break;               /* (up, then down) */
        }
        in[2 * i] = lo;
        in[2 * i + 1] = lo + ((rnd() % 64) << 12) + (kind == 6 ? 0 : 4096 * (i % 3));   /* (an end, never below its start) */
        if (in[2 * i + 1] < lo) in[2 * i + 1] = lo;
    }
    if (n) std::memcpy(a, in.data(), bytes), std::memcpy(b, in.data(), bytes);
    std::qsort(a, n, sizeof *a, cmp_range);
    lsasm_sort_ranges(b, tmp, n);
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return in[2 * x] < in[2 * y]; });
    for (size_t i = 0; i < n; i++) {
        if (a[i][0] != b[i][0] || b[i][0] != in[2 * order[i]] || b[i][1] != in[2 * order[i] + 1]) {
            std::fprintf(stderr, "sort: %zu pairs (kind %d): pair %zu not in order, or not stable\n", n, kind, i);
            std::exit(1);
        }
    }
    static uint64_t ma[20000][2], mb[20000][2];
    if (n) std::memcpy(ma, a, bytes), std::memcpy(mb, b, bytes);
    const int ka = merge_ranges(ma, (int)n), kb = merge_ranges(mb, (int)n);
    CHECK(ka == kb && !std::memcmp(ma, mb, (size_t)ka * 16));
    /* (the whole hos_gpu_guest_ranges, both ways: the pairs as tracked pools, no mapping) */
    tracked = (Tracked *)std::realloc(tracked, (n ? n : 1) * sizeof *tracked);
    for (size_t i = 0; i < n; i++) tracked[i].lo = in[2 * i], tracked[i].hi = in[2 * i + 1], tracked[i].n = 1;
    nmaps = 0, ntracked = (int)n;
    static uint64_t ra[20000][2], rc[20000][2];
    const int k0 = kernel_sorts, q0 = qsorts;
    maps_changed = 1;
    const int na = ranges_with_kernel(ra, 20000);
    CHECK(kernel_sorts == k0 + 1 && qsorts == q0);
    maps_changed = 1;
    const int nc = ranges_with_qsort(rc, 20000);
    CHECK(kernel_sorts == k0 + 1 && qsorts == q0 + 1);
    CHECK(na == nc && na == ka && !std::memcmp(ra, rc, (size_t)na * 16) && !std::memcmp(ra, ma, (size_t)na * 16));
    unguard((uint8_t *)a, bytes), unguard((uint8_t *)b, bytes), unguard((uint8_t *)tmp, bytes);
}

/* (the kernel's scratch list refused at the commit limit, on a call whose ranges outgrow it: no wait for it with the
   mapping lock held; qsort sorts in place that once, the same ranges; the next call grows it and the kernel sorts) */
static void scratch_refused() {
    const int n = 12000;   /* (past every list sort_case grew: 10000 pairs and 64 more) */
    tracked = (Tracked *)std::realloc(tracked, n * sizeof *tracked);
    for (int i = 0; i < n; i++) {
        const uint64_t lo = (rnd() % (1ull << 36)) & ~0xFFFull;
        tracked[i].lo = lo, tracked[i].hi = lo + ((rnd() % 64) << 12), tracked[i].n = 1;
    }
    nmaps = 0, ntracked = n;
    static uint64_t ra[20000][2], rb[20000][2];
    const int k0 = kernel_sorts, q0 = qsorts;
    refuse_scratch = 1, maps_changed = 1;
    const int na = ranges_with_kernel(ra, 20000);
    refuse_scratch = 0;
    CHECK(kernel_sorts == k0 && qsorts == q0 + 1 && !locked);
    maps_changed = 1;
    const int nb = ranges_with_kernel(rb, 20000);
    CHECK(kernel_sorts == k0 + 1 && qsorts == q0 + 1);
    CHECK(na > 0 && na == nb && !std::memcmp(ra, rb, (size_t)na * 16));
}

int main() {
    int cases = 0;
    for (size_t n : {0, 1, 2, 3, 15, 16, 17, 31, 32, 33, 47, 48, 255, 256, 257, 511, 512, 513, 1000, 4000, 4097, 10000})
        for (int kind = 0; kind < 8; kind++) sort_case(n, kind), cases++;
    std::printf("sort: %d cases (22 sizes x 8 key patterns), the same as qsort, stable, the same merged ranges\n", cases);
    scratch_refused();
    std::printf("scratch refused: qsort in place, no wait with the lock held, the same ranges; the next call the kernel\n");
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    nvdrv = (asm_kit.ROOT / "host" / "nvdrv.c").read_text(encoding="utf-8")
    ranges = block(nvdrv, "int hos_gpu_guest_ranges(")
    if "defined(__x86_64__)" not in ranges:
        raise SystemExit("FAIL: hos_gpu_guest_ranges has no x86-64 path to take both ways")
    both = (ranges.replace("defined(__x86_64__)", "1").replace("int hos_gpu_guest_ranges(", "static int ranges_with_kernel(", 1),
            ranges.replace("defined(__x86_64__)", "0").replace("int hos_gpu_guest_ranges(", "static int ranges_with_qsort(", 1))
    world = WORLD.replace("@WITH_KERNEL@", both[0]).replace("@WITH_QSORT@", both[1])
    fixture = (FIXTURE.replace("@REFERENCE_SORT@", block(nvdrv, "static int cmp_range(")).replace("@WORLD@", world)
               .replace("@MERGE@", block(ranges, "for (int i = 0; i < nall; i++) {")))
    with tempfile.TemporaryDirectory(prefix="asm-ranges-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_ranges", fixture, [asm_kit.ROOT / "host/asm/ranges.S"], tmp, clang=args.clang)


if __name__ == "__main__":
    main()
