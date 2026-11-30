"""The AVX2 vpmovmskb + ctz dirty-mark collector matches the plain walk (host/rx_backend.c collect_in).

Extracts marks_clear_256 and collect_in from host/rx_backend.c, compiles with -mavx2 -mbmi -Wall -Wextra -Werror,
and compares pages found, order, and leftover marks against a plain byte-by-byte walk over 400 randomized rounds
both with HOS_COLLECT_AVX2=1 and HOS_COLLECT_AVX2=0.

python -I -B tests/test_collect_avx2.py [--cc clang]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#define _POSIX_C_SOURCE 200112L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__AVX2__)
#include <immintrin.h>
#endif

#if !defined(__AVX2__)
#error "test_collect_avx2 requires __AVX2__"
#endif

#define A64_DIRTY_PAGES (1ull << 16)
static uint8_t a64_dirty[A64_DIRTY_PAGES];
static uint64_t guest_size = A64_DIRTY_PAGES << 12;
static uint64_t hos_guest_size(void) { return guest_size; }

@MARKS_CLEAR@
@COLLECT_IN@

static uint64_t rng = 0xD1B54A32D192ED03ull;
static uint64_t rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}

static size_t plain(const uint64_t (*ranges)[2], int n, const uint8_t *marks, uint8_t *left, uint32_t *out) {
    size_t k = 0;
    memcpy(left, marks, A64_DIRTY_PAGES);
    for (int r = 0; r < n; r++) {
        const uint64_t hi = ranges[r][1] < guest_size ? ranges[r][1] : guest_size;
        uint64_t p1 = (hi + 4095) >> 12;
        if (p1 > A64_DIRTY_PAGES) p1 = A64_DIRTY_PAGES;
        for (uint64_t p = ranges[r][0] >> 12; p < p1; p++)
            if (left[p]) left[p] = 0, out[k++] = (uint32_t)p;
    }
    return k;
}

int main(void) {
    static uint8_t marks[A64_DIRTY_PAGES], left[A64_DIRTY_PAGES];
    static uint32_t expect[A64_DIRTY_PAGES];
    static uint64_t ranges[64][2];
    for (int round = 0; round < 400; round++) {
        memset(marks, 0, sizeof marks);
        const int density = round % 8;
        const uint64_t count = density == 0 ? 0 : (1ull << (density * 2));
        for (uint64_t i = 0; i < count; i++) {
            const uint64_t at = rnd() % A64_DIRTY_PAGES;
            marks[at] = (uint8_t)(1 + (at & 3));
            if (density == 5) {
                marks[(at + 1) % A64_DIRTY_PAGES] = 1;
                marks[(at + 31) % A64_DIRTY_PAGES] = 1;
                marks[(at + 127) % A64_DIRTY_PAGES] = 1;
            }
        }
        /* Vector and range boundary stress edges (31/32, 127/128, 255/256, end). */
        if (round % 4 == 1) {
            marks[0] = marks[31] = marks[32] = marks[127] = marks[128] = 1;
            marks[255] = marks[256] = marks[511] = marks[A64_DIRTY_PAGES - 1] = 1;
        }
        guest_size = round % 7 == 3 ? (rnd() % A64_DIRTY_PAGES) << 12 | (rnd() & 4095) : A64_DIRTY_PAGES << 12;
        int n = (int)(rnd() % 14);
        uint64_t at = rnd() % 137;
        for (int r = 0; r < n; r++) {
            const uint64_t len = round % 3 == 0 ? rnd() % 160 : rnd() % 40000;
            ranges[r][0] = at << 12 | (round % 2 ? rnd() & 4095 : 0);
            ranges[r][1] = (at + len) << 12 | (round % 2 ? rnd() & 4095 : 0);
            if (ranges[r][1] < ranges[r][0]) ranges[r][1] = ranges[r][0];
            at += len + 1 + rnd() % 300;
            if (round % 11 == 7 && r == n - 1) ranges[r][1] = (A64_DIRTY_PAGES + 5000) << 12;
        }
        const size_t k = plain(ranges, n, marks, left, expect);
        memcpy(a64_dirty, marks, sizeof marks);
        uint32_t *pages = 0;
        const int64_t got = collect_in(ranges, n, &pages);
        if ((size_t)got != k || (k && memcmp(pages, expect, k * sizeof *pages)) || memcmp(a64_dirty, left, sizeof left)) {
            printf("round %d: got %lld pages, expected %zu\n", round, (long long)got, k);
            return 1;
        }
        free(pages);
    }
    return 0;
}
"""


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang")
    a = p.parse_args()
    src = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    fixture = (FIXTURE.replace("@MARKS_CLEAR@", block(src, "static inline int marks_clear_256("))
               .replace("@COLLECT_IN@", block(src, "static int64_t collect_in(")))
    with tempfile.TemporaryDirectory(prefix="collect-avx2-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-O2", "-mavx2", "-mbmi", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        for avx2 in ("1", "0"):
            env = dict(os.environ)
            env["HOS_COLLECT_AVX2"] = avx2
            subprocess.run([str(exe)], check=True, env=env)
    print("ok: collect_in AVX2 matches plain walk across 400 rounds")


if __name__ == "__main__":
    main()
