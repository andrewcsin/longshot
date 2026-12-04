"""The render arena (gpu/render/render_arena.h, host/render_arena.c) and the virtual pools' table in it (host/nvn_native.c).

Compiles host/render_arena.c's allocator and nvn_native.c's virtual pool table (its writers vmap_add, vmap_kill, vmap_set
and its lock-free readers nvn_gpu_guest, nvn_gpu_contiguous over gpu/render/render_arena_lookup.h), cut from the source,
into one program that reserves the real arena at its fixed address. Checks:

- the arena is reserved at RENDER_ARENA_BASE, and refused (not placed elsewhere) when something is mapped there already;
- render_arena_get gives blocks of the right class, inside what the arena handed out (render_arena_holds), and a block put
  back is the next one of its class; a class keeps 64 MB warm, the blocks past that come back with their pages after the
  first zero (given back to the system), as do all of them under NVN_NO_POOL=1;
- eight threads getting, filling, checking and putting back blocks never get one another's;
- render_arena_holds refuses anything below the head, past top or outside the range;
- the table answers lookups (pages mapped, unmapped, a finalized pool, addresses under VBASE) and makes room for a new
  map by dropping finalized ones when full; full of live maps, a new one is refused;
- a reader waits while the generation is odd (a change under way) and answers what the change made;
- readers running against a writer that remaps a pool's pages between two layouts, and adds and finalizes pools enough
  to compact the table, only ever see one layout or the other;
- a generation left odd for good (a writer stopped in its change, or a hostile game's) ends a reader's wait after
  RA_TRIES with 0, and every read after answers 0 at once (ra_gave_up): the renderer never hangs on it (built a second
  time with a small RA_TRIES for this case);
- a table full of garbage (offsets outside the arena, huge sizes, pages outside the guest window, unaligned) answers
  only 0 or addresses inside the guest window, and never reads outside the arena.

No game or GPU is involved. Linux (the arena's mmap path; the Windows one is compiled by scripts/check_host_compile.py).

python -I -B tests/test_render_arena.py [--cc gcc]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

CASES = ["reserve", "taken", "classes", "reuse", "keep", "no-pool", "threads", "holds", "lookup", "compact", "retry", "concurrent",
         "hostile"]
SMALL_CASES = ["stuck-odd"]   # (built with a small RA_TRIES)

PRELUDE = r'''#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "rx_nvn.h"
#include "render_arena.h"
#include "render_arena_lookup.h"

typedef struct { pthread_mutex_t m; } SRWLOCK;
#define SRWLOCK_INIT {PTHREAD_MUTEX_INITIALIZER}
static void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_mutex_lock(&l->m); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_mutex_unlock(&l->m); }
typedef long LONG;
typedef unsigned long DWORD;
typedef size_t SIZE_T;
#define InterlockedExchange(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define YieldProcessor() __builtin_ia32_pause()
static void hos_log(const char *f, ...) { (void)f; }
int rp_game_map_arena(void *at, uint64_t size) { (void)at, (void)size; return -1; }   /* (no split: host/rp_game.c) */
static void hos_fatal(void *c, const char *f, ...) {
    (void)c;
    va_list a;
    va_start(a, f);
    vfprintf(stderr, f, a);
    va_end(a);
    fputc('\n', stderr);
    exit(3);
}
#define GP(a) ((void *)(uintptr_t)(0x100000000000ull + (uint64_t)(a)))
'''

MAIN = r'''
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: failed: %s\n", name, __LINE__, #x); return 1; } } while (0)
static const char *name;

static int holds_block(void *b, unsigned cls) { return render_arena_holds(b, (size_t)1 << cls); }
static int zero(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) if (p[i]) return 0; return 1; }

static void *churn(void *arg) {   /* (threads) */
    const uintptr_t id = (uintptr_t)arg;
    uint64_t x = id * 0x9E3779B97F4A7C15ull + 1;
    void *held[8] = {0};
    unsigned cls[8] = {0};
    size_t len[8] = {0};
    for (int k = 0; k < 200000; k++) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        const int s = (int)(x % 8);
        if (held[s]) {
            for (size_t i = 0; i < len[s]; i += 61)
                if (((uint8_t *)held[s])[i] != (uint8_t)id) { fprintf(stderr, "threads: a block was another's\n"); exit(1); }
            render_arena_put(held[s], cls[s]);
            held[s] = NULL;
        } else {
            len[s] = 1 + (size_t)(x >> 20) % 70000;
            held[s] = render_arena_get(len[s], &cls[s], "test");
            memset(held[s], (int)id, len[s]);
        }
    }
    return NULL;
}

/* (concurrent) the anchor pool: 64 pages, either all mapped contiguously from A, or every even page alone from B */
#define NP 64
#define GA 0x2000000000ull
#define GB 0x3000000000ull
static uint64_t anchor;
static vmap_ref anchor_ref;
static volatile int stop;
static void *remap(void *arg) {
    (void)arg;
    uint64_t adds = 0;
    for (int flip = 0; !stop; flip ^= 1) {
        if (flip) {   /* (one change, as vmap_set makes one: every even page alone) */
            AcquireSRWLockExclusive(&vmap_lock);
            vmap_write_begin();
            for (uint64_t i = 0; i < NP; i++) anchor_ref.page[i] = i % 2 ? 0 : GB + i * VPAGE;
            vmap_runs(&anchor_ref);
            vmap_write_end();
            ReleaseSRWLockExclusive(&vmap_lock);
        } else {
            vmap_set(&anchor_ref, 0, NP, GA);
        }
        for (int k = 0; k < 8; k++) {   /* (pools made and finalized: the table fills and is compacted) */
            const uint64_t g = vmap_add(VPAGE);
            if (!g) { fprintf(stderr, "concurrent: the table was full\n"); exit(1); }
            vmap_kill(g);
            adds++;
        }
    }
    if (adds < RENDER_ARENA_VMAPS) fprintf(stderr, "concurrent: only %llu pools made (no compaction seen)\n",
                                           (unsigned long long)adds);
    return NULL;
}
static volatile uint64_t looked;   /* (retry) */
static void *look_once(void *arg) {
    looked = nvn_gpu_guest((uintptr_t)arg) + 1;
    return NULL;
}
static void *look(void *arg) {
    uint64_t x = (uintptr_t)arg * 0x9E3779B97F4A7C15ull + 7, n = 0;
    while (!stop) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        const uint64_t i = x % NP, in = (x >> 8) % VPAGE, gpu = anchor + i * VPAGE + in;
        const uint64_t g = nvn_gpu_guest(gpu), c = nvn_gpu_contiguous(gpu, ~0ull);
        const int a_g = g == GA + i * VPAGE + in, b_g = (i % 2 ? g == 0 : g == GB + i * VPAGE + in);
        const int a_c = c == (NP - i) * VPAGE - in, b_c = (i % 2 ? c == 0 : c == VPAGE - in);
        if (!(a_g || b_g) || !(a_c || b_c)) {
            fprintf(stderr, "concurrent: page %llu +%#llx: guest %#llx contiguous %#llx, in neither layout\n",
                    (unsigned long long)i, (unsigned long long)in, (unsigned long long)g, (unsigned long long)c);
            exit(1);
        }
        n++;
    }
    if (n < 1000) { fprintf(stderr, "concurrent: only %llu lookups\n", (unsigned long long)n); exit(1); }
    return NULL;
}

int main(int argc, char **argv) {
    name = argc > 1 ? argv[1] : "";
    if (!strcmp(name, "taken")) {
        void *p = mmap((void *)(uintptr_t)RENDER_ARENA_BASE, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                       -1, 0);
        CHECK(p == (void *)(uintptr_t)RENDER_ARENA_BASE);
        CHECK(!render_arena_reserve());
        CHECK(!render_arena_reserve());   /* (asked again: still no) */
        return 0;
    }
    CHECK(render_arena_reserve());
    if (!strcmp(name, "reserve")) {
        CHECK(RENDER_ARENA->magic == RENDER_ARENA_MAGIC);
        CHECK(RENDER_ARENA->top == RENDER_ARENA_HEAD);
        CHECK(render_arena_reserve());
        uint8_t *a = (uint8_t *)render_arena_alloc(100, "test"), *b = (uint8_t *)render_arena_alloc(5000, "test");
        CHECK((uintptr_t)a == RENDER_ARENA_BASE + RENDER_ARENA_HEAD && (uintptr_t)a % 64 == 0);
        CHECK((uintptr_t)b % 4096 == 0 && b >= a + 100 && zero(b, 5000));
        CHECK(RENDER_ARENA->top == (uint64_t)(uintptr_t)(b + 5000) - RENDER_ARENA_BASE);
    } else if (!strcmp(name, "classes")) {
        unsigned c;
        void *b = render_arena_get(1, &c, "test");
        CHECK(c == 6 && holds_block(b, c) && (uintptr_t)b % 64 == 0);
        b = render_arena_get(64, &c, "test");
        CHECK(c == 6 && holds_block(b, c));
        b = render_arena_get(65, &c, "test");
        CHECK(c == 7 && holds_block(b, c));
        b = render_arena_get((1 << 20) + 1, &c, "test");
        CHECK(c == 21 && holds_block(b, c) && (uintptr_t)b % 4096 == 0);
        CHECK(render_arena_class(64) == 6 && render_arena_class(4096) == 12 && render_arena_class(4097) == 13);
    } else if (!strcmp(name, "reuse")) {
        unsigned c, d;
        void *b = render_arena_get(3000, &c, "test");
        const uint64_t top = RENDER_ARENA->top;
        render_arena_put(b, c);
        CHECK(render_arena_get(2049, &d, "test") == b && d == c);
        CHECK(RENDER_ARENA->top == top);   /* (from the list: the arena did not grow) */
        void *e = render_arena_get(3000, &d, "test");
        CHECK(e != b && holds_block(e, d));
    } else if (!strcmp(name, "keep") || !strcmp(name, "no-pool")) {
        const int none = !strcmp(name, "no-pool");
        if (none) setenv("NVN_NO_POOL", "1", 1);
        enum { N = 70 };   /* (1 MB blocks: 64 stay warm, unless NVN_NO_POOL) */
        void *b[N];
        unsigned c[N];
        for (int i = 0; i < N; i++) b[i] = render_arena_get(1 << 20, &c[i], "test"), memset(b[i], 0xAB, 1 << 20);
        for (int i = 0; i < N; i++) render_arena_put(b[i], c[i]);
        const int warm = none ? 0 : 64;
        /* the warm ones come back first, last put first, as they were; then the cold ones, zero past their first page */
        for (int i = 0; i < N; i++) {
            unsigned k;
            uint8_t *p = (uint8_t *)render_arena_get(1 << 20, &k, "test");
            const int expect = i < warm ? warm - 1 - i : N - 1 - (i - warm);
            CHECK(p == b[expect] && k == 20);
            if (i < warm) CHECK(p[4096] == 0xAB && p[(1 << 20) - 1] == 0xAB);
            else CHECK(zero(p + 4096, (1 << 20) - 4096));
        }
    } else if (!strcmp(name, "threads")) {
        pthread_t t[8];
        for (uintptr_t i = 0; i < 8; i++) pthread_create(&t[i], NULL, churn, (void *)(i + 1));
        for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
        CHECK(RENDER_ARENA->top < (512ull << 20));   /* (blocks went back and came out again) */
    } else if (!strcmp(name, "holds")) {
        uint8_t *a = (uint8_t *)render_arena_alloc(256, "test");
        const uint8_t *top = (const uint8_t *)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA->top);
        CHECK(render_arena_holds(a, 256) && render_arena_holds(a + 255, 1) && render_arena_holds(top, 0));
        CHECK(!render_arena_holds(top, 1) && !render_arena_holds(a, 257 + (size_t)(top - a)));
        CHECK(!render_arena_holds(a, ~(size_t)0));   /* (no wrap around) */
        CHECK(!render_arena_holds((void *)(uintptr_t)RENDER_ARENA_BASE, 8));   /* (the head) */
        CHECK(!render_arena_holds((void *)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD - 8), 16));
        CHECK(!render_arena_holds((void *)(uintptr_t)0x100000001000ull, 8));   /* (the guest window: not the arena) */
        CHECK(!render_arena_holds((void *)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_SIZE), 8));
        CHECK(!render_arena_holds(&name, sizeof name));   /* (the host's own memory) */
        CHECK(!render_arena_holds(NULL, 0));
    } else if (!strcmp(name, "lookup")) {
        CHECK(nvn_gpu_guest(0x1040000123ull) == 0x1040000123ull && nvn_gpu_guest(0x1000) == 0);
        CHECK(nvn_gpu_contiguous(HOS_SPACE_END - 16, 64) == 16);
        const uint64_t g = vmap_add(4 * VPAGE), h = vmap_add(2 * VPAGE);
        CHECK(g == VBASE && h == VBASE + 4 * VPAGE);
        vmap_ref r;
        nvn_pool pool = {0};
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL, pool.gpu = g;
        CHECK(pool_vmap(&pool, &r) && r.gpu == g && r.size == 4 * VPAGE && render_arena_holds(r.page, 4 * 8));
        CHECK(nvn_gpu_guest(g) == 0 && nvn_gpu_contiguous(g, 1) == 0);   /* (nothing mapped yet) */
        vmap_set(&r, 1, 2, 0x1040000000ull);
        CHECK(nvn_gpu_guest(g + VPAGE + 0x10) == 0x1040000010ull);
        CHECK(nvn_gpu_contiguous(g + VPAGE + 0x10, ~0ull) == 2 * VPAGE - 0x10);
        CHECK(nvn_gpu_contiguous(g + VPAGE, 5) == 5);
        CHECK(nvn_gpu_guest(g + 3 * VPAGE) == 0 && nvn_gpu_guest(g) == 0);
        CHECK(nvn_gpu_guest(h + 2 * VPAGE) == 0);   /* (past the last pool) */
        vmap_kill(g);
        CHECK(nvn_gpu_guest(g + VPAGE) == 0 && nvn_gpu_contiguous(g + VPAGE, 1) == 0 && !pool_vmap(&pool, &r));
        pool.gpu = h;
        CHECK(pool_vmap(&pool, &r));
        vmap_set(&r, 0, 2, HOS_SPACE_END - 2 * VPAGE);   /* (the window's last pages: contiguous stops at its end) */
        CHECK(nvn_gpu_contiguous(h + 8, ~0ull) == 2 * VPAGE - 8);
    } else if (!strcmp(name, "compact")) {
        uint64_t keep[4];
        for (int i = 0; i < RENDER_ARENA_VMAPS; i++) {
            const uint64_t g = vmap_add(VPAGE);
            CHECK(g);
            if (i % 400 == 7) keep[i / 400] = g;
            else vmap_kill(g);
        }
        vmap_ref r;
        nvn_pool pool = {0};
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL, pool.gpu = keep[2];
        CHECK(pool_vmap(&pool, &r));
        vmap_set(&r, 0, 1, 0x1050000000ull);
        CHECK(RENDER_ARENA->count == RENDER_ARENA_VMAPS);
        const uint64_t g = vmap_add(VPAGE);   /* (full: the finalized ones go) */
        CHECK(g && RENDER_ARENA->count == 5);
        CHECK(nvn_gpu_guest(keep[2] + 4) == 0x1050000004ull);
        for (int i = 0; i < 4; i++) { pool.gpu = keep[i]; CHECK(pool_vmap(&pool, &r)); }
        for (int i = 5; i < RENDER_ARENA_VMAPS; i++) CHECK(vmap_add(VPAGE));
        CHECK(vmap_add(VPAGE) == 0);   /* (full of live pools) */
        CHECK(nvn_gpu_guest(keep[2] + 4) == 0x1050000004ull);
    } else if (!strcmp(name, "retry")) {
        const uint64_t g = vmap_add(VPAGE);
        vmap_ref r;
        nvn_pool pool = {0};
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL, pool.gpu = g;
        CHECK(pool_vmap(&pool, &r));
        vmap_set(&r, 0, 1, 0x1040000000ull);
        AcquireSRWLockExclusive(&vmap_lock);
        vmap_write_begin();   /* (a change under way: the page half written, as far as a reader can tell) */
        r.page[0] = 0x1060000000ull;
        pthread_t t;
        pthread_create(&t, NULL, look_once, (void *)(uintptr_t)(g + 8));
        usleep(100 * 1000);
        CHECK(looked == 0);   /* (still waiting) */
        vmap_runs(&r);
        vmap_write_end();
        ReleaseSRWLockExclusive(&vmap_lock);
        pthread_join(t, NULL);
        CHECK(looked == 0x1060000008ull + 1);
    } else if (!strcmp(name, "stuck-odd")) {
        const uint64_t g = vmap_add(VPAGE);
        vmap_ref r;
        nvn_pool pool = {0};
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL, pool.gpu = g;
        CHECK(pool_vmap(&pool, &r));
        vmap_set(&r, 0, 1, 0x1040000000ull);
        CHECK(nvn_gpu_guest(g + 8) == 0x1040000008ull);
        __atomic_fetch_or(&RENDER_ARENA->gen, 1, __ATOMIC_RELEASE);   /* (odd, and nobody will end the change) */
        pthread_t t;
        pthread_create(&t, NULL, look_once, (void *)(uintptr_t)(g + 8));
        for (int i = 0; i < 100 && !looked; i++) usleep(50 * 1000);
        CHECK(looked == 0 + 1);   /* (gave up within 5 s: 0, unmapped) */
        pthread_join(t, NULL);
        CHECK(__atomic_load_n(&ra_gave_up, __ATOMIC_ACQUIRE));
        CHECK(nvn_gpu_contiguous(g + 8, 16) == 0 && !pool_vmap(&pool, &r));
        __atomic_fetch_add(&RENDER_ARENA->gen, 1, __ATOMIC_RELEASE);   /* (even again: given up for good all the same) */
        CHECK(nvn_gpu_guest(g + 8) == 0);
    } else if (!strcmp(name, "concurrent")) {
        anchor = vmap_add(NP * VPAGE);
        nvn_pool pool = {0};
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL, pool.gpu = anchor;
        CHECK(pool_vmap(&pool, &anchor_ref));
        vmap_set(&anchor_ref, 0, NP, GA);
        pthread_t w, r[4];
        pthread_create(&w, NULL, remap, NULL);
        for (uintptr_t i = 0; i < 4; i++) pthread_create(&r[i], NULL, look, (void *)(i + 1));
        usleep(1500 * 1000);
        stop = 1;
        pthread_join(w, NULL);
        for (int i = 0; i < 4; i++) pthread_join(r[i], NULL);
    } else if (!strcmp(name, "hostile")) {
        /* pages of junk in the arena the entries may name, then entries of junk: what a hijacked game could write */
        uint64_t *junk = (uint64_t *)render_arena_alloc(1 << 20, "test");
        uint64_t x = 0x1234567;
        for (int i = 0; i < (1 << 17); i++) x ^= x << 13, x ^= x >> 7, x ^= x << 17, junk[i] = i % 3 ? x : x % (HOS_SPACE_END + VPAGE * 4);
        const uint64_t junk_off = (uint64_t)(uintptr_t)junk - RENDER_ARENA_BASE, top = RENDER_ARENA->top;
        for (int round = 0; round < 2000; round++) {
            const uint64_t n = 1 + x % RENDER_ARENA_VMAPS;
            for (uint64_t i = 0; i < n; i++) {
                x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                render_arena_vmap *e = &RENDER_ARENA->vmap[i];
                e->gpu = i % 5 ? VBASE + i * 16 * VPAGE : x;
                e->size = x % 7 == 0 ? x : (1 + x % 40) * VPAGE;
                e->page_off = x % 11 == 0 ? x : x % 11 == 1 ? top - 8 : junk_off + (x >> 9) % (1 << 19);
                e->run_off = x % 13 == 0 ? (x >> 3) : junk_off + (x >> 17) % (1 << 19);
                e->live = x % 17 != 0;
            }
            RENDER_ARENA->count = round % 50 ? n : ~0ull;
            for (int q = 0; q < 200; q++) {
                x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                const uint64_t gpu = q % 4 ? VBASE + x % ((uint64_t)RENDER_ARENA_VMAPS * 16 * VPAGE) : x;
                const uint64_t g = nvn_gpu_guest(gpu), c = nvn_gpu_contiguous(gpu, ~0ull);
                CHECK(g == 0 || (g >= HOS_SYSTEM_BASE && g < HOS_SPACE_END));
                const uint64_t at = nvn_gpu_guest(gpu);   /* (the table does not change between: the same page) */
                CHECK(c == 0 || (at && c <= HOS_SPACE_END - at));
            }
        }
    } else {
        fprintf(stderr, "unknown case %s\n", name);
        return 2;
    }
    return 0;
}
'''


def define(source, name):
    found = re.findall(r"^#define %s (0x[0-9A-Fa-f]+ULL|0x[0-9a-f]+ull)\b" % name, source, re.M)
    assert len(found) == 1, (name, found)
    return "#define %s %s" % (name, found[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    arena = (ROOT / "host/render_arena.c").read_text(encoding="utf-8")
    nvn = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")
    hos = (ROOT / "host/hos.h").read_text(encoding="utf-8")
    pieces = [
        PRELUDE,
        define(hos, "HOS_SYSTEM_BASE"), define(hos, "HOS_SPACE_END"), define(nvn, "VPAGE"), define(nvn, "VBASE"),
        # the allocator: all of render_arena.c past its includes
        between(arena, "#define RENDER_ARENA_STEP", "\nvoid render_arena_put(") + "\n" + block(arena, "void render_arena_put("),
        # the table: its lock and generations, the writers and the readers
        between(nvn, "static SRWLOCK vmap_lock = SRWLOCK_INIT;", "uint8_t *nvn_gpu_host(uint64_t gpu) {"),
        block(nvn, "uint64_t nvn_gpu_contiguous(uint64_t gpu, uint64_t n) {"),
        MAIN,
    ]
    with tempfile.TemporaryDirectory(prefix="render-arena-") as temp:
        src, exe = Path(temp) / "arena.c", Path(temp) / "arena"
        src.write_text("\n".join(pieces), encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-pthread",
                        "-I", str(ROOT / "gpu/render"), str(src), "-o", str(exe)], check=True)
        for case in CASES:
            subprocess.run([str(exe), case], check=True, timeout=60)
        small = Path(temp) / "arena-small"
        subprocess.run([args.cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-pthread",
                        "-DRA_TRIES=(1u<<20)", "-I", str(ROOT / "gpu/render"), str(src), "-o", str(small)], check=True)
        for case in SMALL_CASES:
            subprocess.run([str(small), case], check=True, timeout=30)
    print(f"PASS: {len(CASES) + len(SMALL_CASES)} render arena cases: the allocator, its bounds, the virtual pools' table under a writer and "
          "with junk in it")


if __name__ == "__main__":
    main()
