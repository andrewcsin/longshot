"""A mirror sync's walk (gpu/vk/asm/mirror.S lsasm_mirror_next) finds the pages the C walk it replaced found.

mirror_sync (gpu/vk/vk_memory.cpp) walks a pool's pages with next_written_page, which calls the kernel on x86-64 and runs
the same walk in C elsewhere. Its loop header, next_written_page (both branches) and page_gen are cut out of the source
and run against the original walk (main's loop before it, copied below with its per-page decisions left out: the pages
it took as written), over the production tables' sizes, each between pages that fault (the generation tables, every
chunk of page entries: a read past a table's or a chunk's end fails). Random tables: regions clean and written,
region_gen in step with its pages (as the stamps leave it) or not (whatever the tables hold, the same answer),
region_full below and above the sync, chunks there and missing; page entries none, sparse, dense, clustered and all
written. Syncs around the old 32-bit limit, the 64-bit sign bit and UINT64_MAX (an unsigned compare), generations at the
sync and one either side. Pools at any byte, from one byte to a few chunks, at the tables' first and last pages; the
kernel alone from every page of small pools. Each at the SSE2 and AVX2 levels, in the Windows and System V conventions
(tests/asm_kit.py).

--bench: the walk over a 1 GB pool with a few hundred written pages (and none), the kernel against the original C.

python -I -B tests/test_asm_mirror.py --cxx <compiler> [--bench]
"""
import argparse
import os
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

# (the original: mirror_sync's walk before lsasm_mirror_next, as it was, its decisions on a written page left out)
REFERENCE = r"""
static void reference_walk(const Pool& p, std::vector<uint64_t>& out) {
    const uint64_t end_page = (p.hi + 4095) >> kPageShift;
    for (uint64_t page = p.lo >> kPageShift; page < end_page;) {
        if (region_gen[page / kRegionPages] <= p.synced_gen) {   // (a clean 2 MB region, or its rest when the pool starts in it)
            page = std::min(end_page, (page / kRegionPages + 1) * kRegionPages);
            continue;
        }
        const uint64_t pg = page_gen(page);
        const bool dirty = pg > p.synced_gen;
        if (dirty) out.push_back(page);
        page++;
    }
}
// (the same walk from any page: the first written one, or end)
static uint64_t reference_next(uint64_t page, uint64_t end, uint64_t synced) {
    while (page < end) {
        if (region_gen[page / kRegionPages] <= synced) {
            page = std::min(end, (page / kRegionPages + 1) * kRegionPages);
            continue;
        }
        if (page_gen(page) > synced) return page;
        page++;
    }
    return end;
}
"""

FIXTURE = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include "gpu/vk/asm/mirror.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
@CONSTANTS@
// (the tables between pages that fault, the production sizes: a read past an end fails)
static void* guarded(size_t bytes) {
#ifdef _WIN32
    uint8_t* p = (uint8_t*)VirtualAlloc(nullptr, bytes + 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    CHECK(p && VirtualProtect(p, 4096, PAGE_NOACCESS, &old) && VirtualProtect(p + 4096 + bytes, 4096, PAGE_NOACCESS, &old));
#else
    uint8_t* p = (uint8_t*)mmap(nullptr, bytes + 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED && !mprotect(p, 4096, PROT_NONE) && !mprotect(p + 4096 + bytes, 4096, PROT_NONE));
#endif
    return p + 4096;
}
template <class T> struct Table {   // (vk_memory.cpp's std::vectors, as they are used)
    T* p = nullptr;
    T* data() const { return p; }
    T& operator[](uint64_t i) const { return p[i]; }
};
Table<uint64_t*> gen_chunks;
Table<uint64_t> region_gen, region_full;
@PAGE_GEN@
@NEXT@
@NEXT_C@
struct Pool { uint64_t lo, hi, synced_gen; };
@REFERENCE@
static void walk_now(const Pool& p, std::vector<uint64_t>& out) {
    @END_PAGE@
    @FOR@
        out.push_back(page);
    }
}
static void walk_c(const Pool& p, std::vector<uint64_t>& out) {
    @END_PAGE@
    @FOR_C@
        out.push_back(page);
    }
}

static std::mt19937_64 rng(12345);
static uint64_t below(uint64_t n) { return n ? rng() % n : 0; }
static uint64_t synced;
static uint64_t gen_above() {
    const uint64_t room = UINT64_MAX - synced;
    return room ? synced + 1 + below(rng() % 3 ? std::min<uint64_t>(3, room) : room) : synced;
}
static uint64_t gen_at_most() {
    return rng() % 3 ? synced - below(std::min<uint64_t>(synced, 3) + 1) : synced == UINT64_MAX ? rng() : below(synced + 1);
}
static uint64_t* chunk_store[kPages / kChunkPages];

// (the chunks of [c0, c1): page entries, region_gen and region_full of each region in one of the modes)
static void fill(uint64_t c0, uint64_t c1) {
    for (uint64_t c = c0; c < c1; c++) {
        if (!chunk_store[c]) chunk_store[c] = (uint64_t*)guarded(kChunkPages * sizeof(uint64_t));
        gen_chunks[c] = rng() % 5 ? chunk_store[c] : nullptr;
        for (uint64_t r = c * kChunkPages / kRegionPages; r < (c + 1) * kChunkPages / kRegionPages; r++) {
            uint64_t* e = chunk_store[c] + (r * kRegionPages) % kChunkPages;
            const int mode = (int)below(6);   // (none, sparse, dense, clustered, all, at the sync only)
            uint64_t newest = 0;
            uint64_t run = 0;
            for (uint64_t i = 0; i < kRegionPages; i++) {
                bool w = false;
                if (mode == 1) w = below(200) == 0;
                else if (mode == 2) w = below(2) == 0;
                else if (mode == 3) {
                    if (!run && below(64) == 0) run = 1 + below(40);
                    if (run) w = true, run--;
                }
                else if (mode == 4) w = true;
                e[i] = w ? gen_above() : mode == 5 ? synced : (below(4) ? 0 : gen_at_most());
                if (gen_chunks[c]) newest = std::max(newest, e[i]);
            }
            const int full = (int)below(10);
            region_full[r] = full < 7 ? 0 : full < 9 ? gen_at_most() : gen_above();
            newest = std::max(newest, region_full[r]);
            // (as the stamps leave it, mostly; whatever the tables hold otherwise)
            region_gen[r] = below(10) < 7 ? newest : below(2) ? gen_above() : gen_at_most();
        }
    }
}

static void compare(const Pool& p) {
    std::vector<uint64_t> ref, now, c;
    reference_walk(p, ref);
    walk_now(p, now);
    walk_c(p, c);
    if (ref != now || ref != c) {
        std::fprintf(stderr, "pool %#llx-%#llx synced %llu: %zu pages, kernel %zu, C %zu\n", (unsigned long long)p.lo,
                     (unsigned long long)p.hi, (unsigned long long)p.synced_gen, ref.size(), now.size(), c.size());
        CHECK(false);
    }
}

static Pool pool_in(uint64_t c0, uint64_t c1) {
    const uint64_t lo_min = c0 * kChunkPages << kPageShift, hi_max = c1 * kChunkPages << kPageShift;
    uint64_t size;
    switch (below(8)) {
    case 0: size = 1 + below(3); break;
    case 1: size = 4095 + below(3); break;
    case 2: size = (1 + below(4)) * 4096; break;
    case 3: size = (kRegionPages << kPageShift) + below(3) - 1; break;
    case 4: size = below(3 * kRegionPages << kPageShift) + 1; break;
    default: size = below(hi_max - lo_min) + 1; break;
    }
    uint64_t lo;
    switch (below(5)) {
    case 0: lo = lo_min + below(hi_max - lo_min) / 4096 * 4096; break;   // (a page's start)
    case 1: lo = lo_min + below((hi_max - lo_min) >> 21) * (kRegionPages << kPageShift); break;   // (a region's)
    case 2: lo = lo_min + below(64) * 4096 + below(4096); break;   // (the tables' first pages)
    default: lo = lo_min + below(hi_max - lo_min); break;
    }
    if (lo >= hi_max) lo = hi_max - 1;
    uint64_t hi = std::min(hi_max, lo + size);
    if (below(6) == 0) hi = hi_max;   // (to the last page: the end of the tables or a chunk)
    else if (below(5) == 0) hi = (hi + 4095) / 4096 * 4096;
    return {lo, hi, synced};
}

int main() {
    static_assert(kRegionPages == 512 && kChunkPages == 1u << 16, "mirror.S's shifts");
    gen_chunks.p = (uint64_t**)guarded(kPages / kChunkPages * sizeof(uint64_t*));
    region_gen.p = (uint64_t*)guarded(kPages / kRegionPages * sizeof(uint64_t));
    region_full.p = (uint64_t*)guarded(kPages / kRegionPages * sizeof(uint64_t));
    const uint64_t syncs[] = {0, 1, 2, 1000, 0x7FFFFFFEu, 0x7FFFFFFFu, 0x80000000u, 0x80000001u,
                              UINT32_MAX - 1, UINT32_MAX, 1ull << 32, (1ull << 32) + 1, INT64_MAX - 1, INT64_MAX,
                              1ull << 63, (1ull << 63) + 1, UINT64_MAX - 1, UINT64_MAX};
    // (windows of chunks: the tables' first, a run inside, and their last)
    const uint64_t last = kPages / kChunkPages;
    const uint64_t windows[][2] = {{0, 3}, {37, 39}, {last - 2, last}};
    long pools = 0, starts = 0;
    for (int trial = 0; trial < 300; trial++) {
        synced = trial < 2 * (int)(sizeof syncs / sizeof *syncs) ? syncs[trial / 2] : rng();
        const auto& w = windows[trial % 3];
        fill(w[0], w[1]);
        for (int k = 0; k < 60; k++, pools++) {
            const Pool p = pool_in(w[0], w[1]);
            compare(p);
            const uint64_t p0 = p.lo >> kPageShift, end = (p.hi + 4095) >> kPageShift;
            if (end - p0 <= 3 * kRegionPages && k % 4 == 0) {   // (the kernel alone, from every page and one past)
                for (uint64_t s = p0; s <= end; s++, starts++)
                    CHECK(lsasm_mirror_next(region_gen.data(), region_full.data(), gen_chunks.data(), s, end, synced) ==
                          reference_next(s, end, synced));
            } else {
                for (int i = 0; i < 64; i++, starts++) {
                    const uint64_t s = p0 + below(end - p0 + 1);
                    CHECK(lsasm_mirror_next(region_gen.data(), region_full.data(), gen_chunks.data(), s, end, synced) ==
                          reference_next(s, end, synced));
                }
            }
        }
        // (empty and reversed walks: end itself)
        CHECK(lsasm_mirror_next(region_gen.data(), region_full.data(), gen_chunks.data(), w[0] * kChunkPages, w[0] * kChunkPages, synced) ==
              w[0] * kChunkPages);
        CHECK(lsasm_mirror_next(region_gen.data(), region_full.data(), gen_chunks.data(), w[0] * kChunkPages + 9, w[0] * kChunkPages + 3, synced) ==
              w[0] * kChunkPages + 3);
    }
    std::printf("PASS %ld pools walked as the original walked them, %ld starts of the kernel alone\n", pools, starts);
#ifdef MIRROR_BENCH
    {   // (a 1 GB pool, 12 KB past a region's start; sync 100; the written pages random, in runs of 8, none)
        const uint64_t c0 = 64, base = c0 * kChunkPages;
        const uint64_t pages = (1ull << 30) >> kPageShift;
        for (uint64_t c = c0; c < c0 + pages / kChunkPages + 1; c++) {
            if (!chunk_store[c]) chunk_store[c] = (uint64_t*)guarded(kChunkPages * sizeof(uint64_t));
            gen_chunks[c] = chunk_store[c];
        }
        const Pool p = {(base + 3) << kPageShift, ((base + 3 + pages) << kPageShift) - 100, 100};
        for (int shape = 0; shape < 3; shape++) {
            for (uint64_t q = base; q < base + pages + kRegionPages; q++) chunk_store[q / kChunkPages][q % kChunkPages] = 50;
            for (uint64_t r = base / kRegionPages; r < (base + pages) / kRegionPages + 1; r++) region_gen[r] = 50, region_full[r] = 0;
            const int n = shape == 2 ? 0 : 300;
            uint64_t run = 0;
            for (int i = 0; i < n; i++) {
                if (i % 8 == 0) run = below(pages / 8 - 1) * 8;
                const uint64_t q = base + 3 + (shape == 1 ? run + i % 8 : below(pages));
                chunk_store[q / kChunkPages][q % kChunkPages] = 101 + (uint32_t)below(50);
                region_gen[q / kRegionPages] = std::max(region_gen[q / kRegionPages], chunk_store[q / kChunkPages][q % kChunkPages]);
            }
            std::vector<uint64_t> out;
            out.reserve(1 << 16);
            double best[3] = {1e30, 1e30, 1e30};
            size_t found[3] = {};
            for (int rep = 0; rep < 200; rep++) {
                for (int which = 0; which < 3; which++) {
                    out.clear();
                    const auto t0 = std::chrono::steady_clock::now();
                    if (which == 0) reference_walk(p, out);
                    else if (which == 1) walk_now(p, out);
                    else walk_c(p, out);
                    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
                    best[which] = std::min(best[which], us);
                    found[which] = out.size();
                }
            }
            CHECK(found[0] == found[1] && found[0] == found[2]);
            uint64_t written_regions = 0;
            for (uint64_t r = (p.lo >> kPageShift) / kRegionPages; r <= ((p.hi - 1) >> kPageShift) / kRegionPages; r++)
                written_regions += region_gen[r] > p.synced_gen;
            std::printf("BENCH 1 GB pool, %s: %zu pages written in %llu of 513 regions: original C %.2f us, kernel %.2f us "
                        "(%.1fx), next_written_page's C %.2f us (best of 200)\n",
                        shape == 0 ? "random pages" : shape == 1 ? "runs of 8" : "none written", found[0],
                        (unsigned long long)written_regions, best[0], best[1], best[0] / best[1], best[2]);
        }
    }
#endif
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    parser.add_argument("--bench", action="store_true", help="time the walk over a 1 GB pool too")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    mem = (asm_kit.ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    constants = "\n".join(re.findall(r"^constexpr uint64_t (?:kPageShift|kPages)\b[^;\n]*;", mem, re.M))
    if "kRegionPages" not in constants or "kPages =" not in constants:
        raise SystemExit("vk_memory.cpp: the page generations' constants moved")
    sync = block(mem, "void mirror_sync(Pool& p)")
    end_page = "const uint64_t end_page = (p.hi + 4095) >> kPageShift;"
    at = sync.index("for (uint64_t page = next_written_page(")
    header = sync[at:sync.index(") {", at) + 3]
    if end_page not in sync or "page_gen(page) >" in sync or "region_gen[" in sync:
        raise SystemExit("vk_memory.cpp: mirror_sync() walks its pages without next_written_page")
    nxt = block(mem, "uint64_t next_written_page(")
    x86 = "#if defined(__x86_64__) || defined(_M_X64)"
    if x86 not in nxt or "lsasm_mirror_next(region_gen.data(), region_full.data(), gen_chunks.data(), page, end, synced)" not in nxt:
        raise SystemExit("vk_memory.cpp: next_written_page() no longer calls lsasm_mirror_next on x86-64")
    fixture = (FIXTURE.replace("@CONSTANTS@", constants)
               .replace("@PAGE_GEN@", block(mem, "inline uint64_t load_gen(") + "\n" + block(mem, "inline uint64_t page_gen("))
               .replace("@NEXT@", nxt)
               .replace("@NEXT_C@", nxt.replace(x86, "#if 0").replace("next_written_page(", "next_written_page_c("))
               .replace("@REFERENCE@", REFERENCE).replace("@END_PAGE@", end_page)
               .replace("@FOR_C@", header.replace("next_written_page(", "next_written_page_c(")).replace("@FOR@", header))
    with tempfile.TemporaryDirectory(prefix="asm-mirror-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_mirror", fixture, [asm_kit.ROOT / "gpu/vk/asm/mirror.S"], tmp,
                            extra=["-DMIRROR_BENCH"] if args.bench else [], clang=args.clang)


if __name__ == "__main__":
    main()
