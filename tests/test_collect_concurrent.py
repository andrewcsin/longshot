"""The write marks' collection loses no mark the game's threads set while it runs (host/rx_backend.c collect_in).

collect_in and its 256-mark test are cut out of the source and compiled against a small mark array, with threads that
mark pages as the lifted code does (the store, then its mark, a release store of 1) while the collection runs over and
over. Every mark set before a collection starts must be in what it returns; every page marked while collections run
must be in what one of them returns, and once the threads stop, a last collection leaves no mark in the ranges. Each
page is marked once in that part, so a mark lost (cleared by a walk that never returned it, as a block clear after
reading the block would) is a page no collection returns. The same checks hold for any new walk of the marks (a single scan per submit, a summary level over the marks).

python -I -B tests/test_collect_concurrent.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#define _POSIX_C_SOURCE 200112L
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A64_DIRTY_PAGES (1ull << 18)
static uint8_t a64_dirty[A64_DIRTY_PAGES];
static uint64_t hos_guest_size(void) { return A64_DIRTY_PAGES << 12; }

@MARKS_CLEAR@
@COLLECT_IN@

enum { THREADS = 4, NRANGES = 6 };
static uint64_t ranges[NRANGES][2];
static uint8_t found[A64_DIRTY_PAGES];      /* (pages some collection returned) */
static uint32_t order[A64_DIRTY_PAGES];     /* (the ranges' pages, shuffled: each marked once, by one thread) */
static uint64_t norder;
static int go, finished;
static uint32_t data[A64_DIRTY_PAGES];      /* (the "stores": one word a page) */

static uint64_t rnd(uint64_t *s) {
    *s ^= *s << 13, *s ^= *s >> 7, *s ^= *s << 17;
    return *s;
}
static uint64_t random_page(uint64_t *s) {   /* (a page inside the ranges) */
    const int r = (int)(rnd(s) % NRANGES);
    const uint64_t lo = ranges[r][0] >> 12, hi = ranges[r][1] >> 12;
    return lo + rnd(s) % (hi - lo);
}
static void *marker(void *arg) {
    const int t = (int)(intptr_t)arg;
    while (!__atomic_load_n(&go, __ATOMIC_ACQUIRE)) {}
    for (uint64_t i = (uint64_t)t; i < norder; i += THREADS) {
        const uint32_t p = order[i];
        __atomic_store_n(&data[p], (uint32_t)i, __ATOMIC_RELAXED);
        __atomic_store_n(&a64_dirty[p], 1, __ATOMIC_RELEASE);
        for (volatile int spin = 0; spin < 1000; spin++) {}   /* (the game's own work between stores) */
    }
    __atomic_fetch_add(&finished, 1, __ATOMIC_RELEASE);
    return NULL;
}
static int64_t collect_note(void) {
    uint32_t *pages = 0;
    const int64_t n = collect_in((const uint64_t (*)[2])ranges, NRANGES, &pages);
    for (int64_t i = 0; i < n; i++) {
        if (i && pages[i] <= pages[i - 1]) {
            printf("pages out of order or twice: %u after %u\n", pages[i], pages[i - 1]);
            exit(1);
        }
        found[pages[i]] = 1;
    }
    free(pages);
    return n;
}

int main(void) {
    uint64_t s = 12345;
    uint64_t at = 17;
    for (int r = 0; r < NRANGES; r++) {   /* (sorted, disjoint, some not page-aligned at their ends) */
        const uint64_t len = 2000 + rnd(&s) % 30000;
        ranges[r][0] = at << 12 | (r % 2 ? 100 : 0);
        ranges[r][1] = (at + len) << 12 | (r % 3 ? 0 : 2048);
        at += len + 1 + rnd(&s) % 900;
    }
    /* (1) the marks set before a collection starts: all of them in what it returns */
    static uint8_t before[A64_DIRTY_PAGES];
    for (int i = 0; i < 5000; i++) {
        const uint64_t p = random_page(&s);
        before[p] = 1, a64_dirty[p] = 1;
    }
    collect_note();
    for (uint64_t p = 0; p < A64_DIRTY_PAGES; p++)
        if (before[p] && !found[p]) {
            printf("page %llu was marked before the collection and not returned\n", (unsigned long long)p);
            return 1;
        }
    memset(found, 0, sizeof found);
    /* (2) marks set while collections run: each page marked once, so a mark lost is a page no collection returns */
    for (int r = 0; r < NRANGES; r++)
        for (uint64_t p = ranges[r][0] >> 12; p < (ranges[r][1] + 4095) >> 12; p++) order[norder++] = (uint32_t)p;
    for (uint64_t i = norder - 1; i > 0; i--) {
        const uint64_t j = rnd(&s) % (i + 1);
        const uint32_t x = order[i];
        order[i] = order[j], order[j] = x;
    }
    pthread_t th[THREADS];
    for (int t = 0; t < THREADS; t++) pthread_create(&th[t], NULL, marker, (void *)(intptr_t)t);
    __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
    int64_t collections = 0, during = 0;
    while (__atomic_load_n(&finished, __ATOMIC_ACQUIRE) < THREADS) {
        during += collect_note() > 0;
        collections++;
    }
    for (int t = 0; t < THREADS; t++) pthread_join(th[t], NULL);
    collect_note();
    for (uint64_t i = 0; i < norder; i++)
        if (!found[order[i]]) {
            printf("page %u was marked (by thread %d) and no collection returned it\n", order[i], (int)(i % THREADS));
            return 1;
        }
    for (int r = 0; r < NRANGES; r++)
        for (uint64_t p = ranges[r][0] >> 12; p < (ranges[r][1] + 4095) >> 12; p++)
            if (a64_dirty[p]) {
                printf("page %llu still marked after the last collection\n", (unsigned long long)p);
                return 1;
            }
    printf("%lld collections while %d threads marked, %lld of them found pages\n", (long long)collections, THREADS,
           (long long)during);
    return during ? 0 : 1;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    fixture = (FIXTURE.replace("@MARKS_CLEAR@", block(src, "static inline int marks_clear_256("))
               .replace("@COLLECT_IN@", block(src, "static int64_t collect_in(")))
    with tempfile.TemporaryDirectory(prefix="collect-concurrent-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-O1", "-pthread", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)],
                       check=True)
        for wide in ("1", "0"):
            env = dict(os.environ)
            env.pop("HOS_COLLECT_WIDE", None)
            if wide == "0":
                env["HOS_COLLECT_WIDE"] = "0"
            subprocess.run([str(exe)], check=True, env=env)
    print("ok: every mark set before a collection or while collections ran was returned by one")


if __name__ == "__main__":
    main()
