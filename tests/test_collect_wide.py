"""The write marks' collection finds the same pages whichever way it walks the marks (host/rx_backend.c collect_in).

On macOS (arm64, and x86_64 under Rosetta) collect_in, its byte mark test and the vector walk's are cut out of the source
and compiled twice against a small mark array: as the byte walk (HOS_MARKS_VECTOR 0: macOS's walk before the vector one,
and its walk with HOS_COLLECT_VECTOR=0) and as built here (the vector walk: 64 marks a test in 16-byte loads). For random
marks and ranges (aligned or not, short, empty, overlapping, near page 0, at and past the array's end, past the guest's
end, marks just outside each range, dense runs) each walk's pages found, their order and the marks it leaves must be a
plain walk's, and the two walks' must be the same, with HOS_COLLECT_WIDE and HOS_COLLECT_VECTOR on and off. The fixture
also checks that the steps are really taken (4096 clear marks: 16 tests of 256 in the byte walk, 64 vector tests; 4096
set marks: 64 vector tests, each window's marks taken from one read), and that the vector walk is the one built.
Elsewhere there is no vector walk and the marks are read with word loads (marks_clear_256): collect_in is compiled once
and checked against the plain walk as before, with the wide step on and with HOS_COLLECT_WIDE=0 (4096 clear marks walked
in 16 steps of 256).

python -I -B tests/test_collect_wide.py [--cc gcc] [--arch arm64|x86_64 ...] [--source host/rx_backend.c]
On macOS --arch picks the slices (default: this Mac's own; x86_64 on Apple silicon runs under Rosetta).
"""
import argparse
import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#define _POSIX_C_SOURCE 200112L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A64_DIRTY_PAGES (1ull << 16)
static uint8_t a64_dirty[A64_DIRTY_PAGES];
static uint64_t guest_size = A64_DIRTY_PAGES << 12;
static uint64_t hos_guest_size(void) { return guest_size; }
static int byte_wide_calls, wide_calls, vector_calls, logged;
static void hos_fatal(void *ctx, const char *message) {
    (void)ctx; fprintf(stderr, "%s\n", message); abort();
}
void hos_log(const char *fmt, ...) { (void)fmt; logged++; }   /* (not static: unused where the vector walk is not built) */

/* the byte walk: the source with the vector walk left out */
#define HOS_MARKS_VECTOR 0
#define marks_clear byte_marks_clear
@MARKS_CLEAR@
#undef marks_clear
#define marks_clear(m, n) (byte_wide_calls += (n) == 256, byte_marks_clear(m, n))
@VECTOR@
#define collect_in byte_collect_in
@COLLECT_IN@
#undef collect_in
#undef marks_clear
#undef HOS_MARKS_VECTOR

/* the walk as built here */
@MARKS_CLEAR@
#define marks_clear(m, n) (wide_calls += (n) == 256, marks_clear(m, n))
@VECTOR@
#if defined(HOS_MARKS_VECTOR) && HOS_MARKS_VECTOR
#define BUILT 1
#define marks_from(p, p1) (vector_calls++, marks_from(p, p1))
#else
#define BUILT 0
#endif
@COLLECT_IN@
#undef marks_clear
#undef marks_from

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}

/* (the plain walk: every page of every range, in order) */
static size_t plain(const uint64_t (*ranges)[2], int n, const uint8_t *marks, uint8_t *left, uint32_t *out) {
    size_t k = 0;
    memcpy(left, marks, A64_DIRTY_PAGES);
    for (int r = 0; r < n; r++) {
        const uint64_t hi = ranges[r][1] < guest_size ? ranges[r][1] : guest_size;
        if (ranges[r][0] >= hi) continue;
        uint64_t p1 = (hi + 4095) >> 12;
        if (p1 > A64_DIRTY_PAGES) p1 = A64_DIRTY_PAGES;
        for (uint64_t p = ranges[r][0] >> 12; p < p1; p++)
            if (left[p]) left[p] = 0, out[k++] = (uint32_t)p;
    }
    return k;
}

typedef int64_t (*Walk)(const uint64_t (*)[2], int, uint32_t **);
static uint8_t marks[A64_DIRTY_PAGES], left[A64_DIRTY_PAGES], left_byte[A64_DIRTY_PAGES];
static uint32_t expect[A64_DIRTY_PAGES], got_byte[A64_DIRTY_PAGES], got[A64_DIRTY_PAGES];
/* (one walk over a copy of the marks: its pages kept in out, its marks left in a64_dirty) */
static int64_t walk(Walk w, const uint64_t (*ranges)[2], int n, uint32_t *out) {
    memcpy(a64_dirty, marks, sizeof marks);
    uint32_t *pages = 0;
    const int64_t k = w(ranges, n, &pages);
    if (k > 0) memcpy(out, pages, (size_t)k * sizeof *out);
    free(pages);
    return k;
}

int main(int argc, char **argv) {
    const int want_wide = argc > 2 && argv[1][0] == '1', want_vector = argc > 2 && argv[2][0] == '1';
    static uint64_t ranges[64][2];
    printf("vector walk: %s\n", BUILT ? "built" : "not built");
    for (int round = 0; round < 1600; round++) {
        memset(marks, 0, sizeof marks);
        const int density = round % 8;   /* (0: no mark at all; then sparse to dense, some in clusters) */
        const uint64_t count = density == 0 ? 0 : (1ull << (density * 2));
        for (uint64_t i = 0; i < count; i++) {
            const uint64_t at = rnd() % A64_DIRTY_PAGES;
            marks[at] = (uint8_t)(1 + rnd() % 255);   /* (any value but 0 is a mark) */
            if (density == 5) marks[(at + 1) % A64_DIRTY_PAGES] = marks[(at + 255) % A64_DIRTY_PAGES] = 1;
        }
        if (round % 5 == 1) marks[255] = marks[256] = marks[511] = marks[A64_DIRTY_PAGES - 1] = 1;   /* (the steps' edges) */
        if (round % 19 == 3) {   /* (a dense run) */
            const uint64_t at = rnd() % A64_DIRTY_PAGES, len = 1 + rnd() % 3000;
            for (uint64_t i = 0; i < len && at + i < A64_DIRTY_PAGES; i++) marks[at + i] = 1;
        }
        guest_size = round % 7 == 3 ? (rnd() % A64_DIRTY_PAGES) << 12 | (rnd() & 4095) : A64_DIRTY_PAGES << 12;
        int n = (int)(rnd() % 12);
        const int shape = round % 13;   /* (4: near page 0; 9: at the array's end; 11: anywhere, overlapping) */
        uint64_t at = shape == 4 ? rnd() % 70 : shape == 9 ? A64_DIRTY_PAGES - 1 - rnd() % 400 : rnd() % 4096;
        for (int r = 0; r < n; r++) {   /* (sorted, disjoint, as hos_gpu_guest_ranges gives them, but for shape 11) */
            const uint64_t len = shape == 4 ? rnd() % 100 : round % 3 == 0 ? rnd() % 300 : rnd() % 40000;
            if (shape == 11) at = rnd() % A64_DIRTY_PAGES;
            ranges[r][0] = at << 12 | (round % 2 ? rnd() & 4095 : 0);
            ranges[r][1] = (at + len) << 12 | (round % 2 ? rnd() & 4095 : 0);
            if (ranges[r][1] < ranges[r][0]) ranges[r][1] = ranges[r][0];
            if (shape == 9 && r == n - 1) ranges[r][1] = rnd() % 2 ? A64_DIRTY_PAGES << 12 : (A64_DIRTY_PAGES + rnd() % 70) << 12;
            at += len + 1 + rnd() % 600;
            if (round % 11 == 7 && r == n - 1) ranges[r][1] = (A64_DIRTY_PAGES + 5000) << 12;   /* (past the array) */
        }
        if (round % 4 == 2) {   /* (marks just outside each range, and at its ends) */
            for (int r = 0; r < n; r++) {
                const uint64_t p0 = ranges[r][0] >> 12, p1 = (ranges[r][1] + 4095) >> 12;
                if (p0 > 0 && p0 - 1 < A64_DIRTY_PAGES) marks[p0 - 1] = 1;
                if (p0 < A64_DIRTY_PAGES) marks[p0] = 1;
                if (p1 > 0 && p1 - 1 < A64_DIRTY_PAGES) marks[p1 - 1] = 1;
                if (p1 < A64_DIRTY_PAGES) marks[p1] = 1;
            }
        }
        const size_t k = plain((const uint64_t (*)[2])ranges, n, marks, left, expect);
        const int64_t byte = walk(byte_collect_in, (const uint64_t (*)[2])ranges, n, got_byte);
        memcpy(left_byte, a64_dirty, sizeof left_byte);
        const int64_t built = walk(collect_in, (const uint64_t (*)[2])ranges, n, got);
        if ((size_t)byte != k || (k && memcmp(got_byte, expect, k * sizeof *got_byte)) || memcmp(left_byte, left, sizeof left)) {
            printf("round %d: the byte walk found %lld pages, %zu expected, or other pages, or left other marks\n", round, (long long)byte, k);
            return 1;
        }
        if (built != byte || (k && memcmp(got, got_byte, k * sizeof *got))) {
            printf("round %d: the walk built here found %lld pages, the byte walk %lld, or other pages or in another order\n",
                   round, (long long)built, (long long)byte);
            return 1;
        }
        if (memcmp(a64_dirty, left_byte, sizeof left_byte)) {
            printf("round %d: the walk built here left other marks than the byte walk\n", round);
            return 1;
        }
    }
    /* (the steps are taken: 4096 clear marks in 16 tests of 256, or in 64 vector tests; none with their switch off) */
    memset(marks, 0, sizeof marks);
    guest_size = A64_DIRTY_PAGES << 12;
    ranges[0][0] = 0, ranges[0][1] = 4096ull << 12;
    byte_wide_calls = wide_calls = vector_calls = 0;
    if (walk(byte_collect_in, (const uint64_t (*)[2])ranges, 1, got_byte) != 0) return 1;
    if (walk(collect_in, (const uint64_t (*)[2])ranges, 1, got) != 0) return 1;
    const int vector_on = BUILT && want_vector;
    if (byte_wide_calls != (want_wide ? 16 : 0) || wide_calls != (want_wide && !vector_on ? 16 : 0) ||
        vector_calls != (vector_on ? 64 : 0)) {
        printf("4096 clear marks: %d and %d tests of 256, %d vector tests\n", byte_wide_calls, wide_calls, vector_calls);
        return 1;
    }
    /* (and a dense run too: 4096 set marks in 64 vector tests, each window's marks taken from one read) */
    memset(marks, 1, 4096);
    vector_calls = 0;
    if (walk(collect_in, (const uint64_t (*)[2])ranges, 1, got) != 4096) return 1;
    if (vector_calls != (vector_on ? 64 : 0)) {
        printf("4096 set marks: %d vector tests\n", vector_calls);
        return 1;
    }
    if (logged != BUILT) {
        printf("the walk was logged %d times\n", logged);
        return 1;
    }
    return 0;
}
"""

# Elsewhere (no vector walk; the marks read with word loads, marks_clear_256): one walk against the plain one, as before
# the vector walk, the wide step counted through its memcpy of 256 bytes. (Its macOS branches are the byte walk's.)
FIXTURE_WORDS = r"""
#define _POSIX_C_SOURCE 200112L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A64_DIRTY_PAGES (1ull << 16)
static uint8_t a64_dirty[A64_DIRTY_PAGES];
static uint64_t guest_size = A64_DIRTY_PAGES << 12;
static uint64_t hos_guest_size(void) { return guest_size; }
static int clear_calls;
#if defined(__APPLE__)
static void hos_fatal(void *ctx, const char *message) {
    (void)ctx; fprintf(stderr, "%s\n", message); abort();
}

@MARKS_CLEAR@
#define marks_clear(m, n) (clear_calls += (n) == 256, marks_clear(m, n))
#else
#define memcpy(d, s, n) (clear_calls += (n) == 256, memcpy(d, s, n))

@MARKS_CLEAR_256@
#endif
@COLLECT_IN@

#if defined(__APPLE__)
#undef marks_clear
#else
#undef memcpy
#endif

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}

/* (the plain walk: every page of every range, in order) */
static size_t plain(const uint64_t (*ranges)[2], int n, const uint8_t *marks, uint8_t *left, uint32_t *out) {
    size_t k = 0;
    memcpy(left, marks, A64_DIRTY_PAGES);
    for (int r = 0; r < n; r++) {
        const uint64_t hi = ranges[r][1] < guest_size ? ranges[r][1] : guest_size;
#if defined(__APPLE__)
        if (ranges[r][0] >= hi) continue;
#endif
        uint64_t p1 = (hi + 4095) >> 12;
        if (p1 > A64_DIRTY_PAGES) p1 = A64_DIRTY_PAGES;
        for (uint64_t p = ranges[r][0] >> 12; p < p1; p++)
            if (left[p]) left[p] = 0, out[k++] = (uint32_t)p;
    }
    return k;
}

int main(int argc, char **argv) {
    const int want_wide = argc > 1 && argv[1][0] == '1';
    static uint8_t marks[A64_DIRTY_PAGES], left[A64_DIRTY_PAGES];
    static uint32_t expect[A64_DIRTY_PAGES];
    static uint64_t ranges[64][2];
    for (int round = 0; round < 400; round++) {
        memset(marks, 0, sizeof marks);
        const int density = round % 8;   /* (0: no mark at all; then sparse to dense, some in clusters) */
        const uint64_t count = density == 0 ? 0 : (1ull << (density * 2));
        for (uint64_t i = 0; i < count; i++) {
            const uint64_t at = rnd() % A64_DIRTY_PAGES;
            marks[at] = 1;
            if (density == 5) marks[(at + 1) % A64_DIRTY_PAGES] = marks[(at + 255) % A64_DIRTY_PAGES] = 1;
        }
        if (round % 5 == 1) marks[255] = marks[256] = marks[511] = marks[A64_DIRTY_PAGES - 1] = 1;   /* (the steps' edges) */
        guest_size = round % 7 == 3 ? (rnd() % A64_DIRTY_PAGES) << 12 | (rnd() & 4095) : A64_DIRTY_PAGES << 12;
        int n = (int)(rnd() % 12);
        uint64_t at = rnd() % 4096;
        for (int r = 0; r < n; r++) {   /* (sorted, disjoint, as hos_gpu_guest_ranges gives them) */
            const uint64_t len = round % 3 == 0 ? rnd() % 300 : rnd() % 40000;
            ranges[r][0] = at << 12 | (round % 2 ? rnd() & 4095 : 0);
            ranges[r][1] = (at + len) << 12 | (round % 2 ? rnd() & 4095 : 0);
            if (ranges[r][1] < ranges[r][0]) ranges[r][1] = ranges[r][0];
            at += len + 1 + rnd() % 600;
            if (round % 11 == 7 && r == n - 1) ranges[r][1] = (A64_DIRTY_PAGES + 5000) << 12;   /* (past the array) */
        }
        const size_t k = plain(ranges, n, marks, left, expect);
        memcpy(a64_dirty, marks, sizeof marks);
        uint32_t *pages = 0;
        const int64_t got = collect_in(ranges, n, &pages);
        if ((size_t)got != k || (k && memcmp(pages, expect, k * sizeof *pages)) || memcmp(a64_dirty, left, sizeof left)) {
            printf("round %d: %lld pages found, %zu expected, or other pages, or other marks left\n", round, (long long)got, k);
            return 1;
        }
        free(pages);
    }
    /* (the wide step is taken: 4096 clear marks in 16 steps; and not with the switch off) */
    memset(a64_dirty, 0, sizeof a64_dirty);
    guest_size = A64_DIRTY_PAGES << 12;
    ranges[0][0] = 0, ranges[0][1] = 4096ull << 12;
    uint32_t *pages = 0;
    clear_calls = 0;
    if (collect_in(ranges, 1, &pages) != 0) return 1;
    free(pages);
    if (clear_calls != (want_wide ? 16 : 0)) {
        printf("4096 clear marks: %d steps of 256, %d expected\n", clear_calls, want_wide ? 16 : 0);
        return 1;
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


def fixture(src):
    clear = block(src, "static inline int marks_clear(")
    if sys.platform != "darwin":
        return (FIXTURE_WORDS.replace("@MARKS_CLEAR@", clear)
                .replace("@MARKS_CLEAR_256@", block(src, "static inline int marks_clear_256("))
                .replace("@COLLECT_IN@", block(src, "static int64_t collect_in(")))
    # (the vector walk: its comment up to collect_in, after the marks' tests and their #endif; none in a source without it)
    at = src.find("/* (macOS, arm64 and the x86_64 build under Rosetta: the walk reads the marks 64 to a test")
    return (FIXTURE.replace("@MARKS_CLEAR@", clear)
            .replace("@VECTOR@", src[at:src.index("static int64_t collect_in(", at)] if at >= 0 else "")
            .replace("@COLLECT_IN@", block(src, "static int64_t collect_in(")))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--arch", choices=("arm64", "x86_64"), action="append", help="macOS only: a slice to build and run")
    p.add_argument("--source", type=Path, default=ROOT / "host" / "rx_backend.c")
    a = p.parse_args()
    darwin = sys.platform == "darwin"
    if a.arch and not darwin:
        p.error("--arch is for macOS")
    arches = a.arch or ([platform.machine()] if darwin else [None])
    src = a.source.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="collect-wide-") as tmp:
        c = Path(tmp) / "fixture.c"
        c.write_text(fixture(src), encoding="utf-8")
        for arch in arches:
            exe = Path(tmp) / ("fixture-" + (arch or "native"))
            subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", *(["-arch", arch] if arch else []),
                            str(c), "-o", str(exe)], check=True)
            for wide, vector in (("1", "1"), ("0", "1"), ("1", "0"), ("0", "0")):
                env = dict(os.environ)
                env.pop("HOS_COLLECT_WIDE", None)
                env.pop("HOS_COLLECT_VECTOR", None)
                if wide == "0":
                    env["HOS_COLLECT_WIDE"] = "0"
                if vector == "0":
                    env["HOS_COLLECT_VECTOR"] = "0"
                run = subprocess.run((["arch", "-" + arch] if arch else []) + [str(exe), wide, vector], env=env,
                                     stdout=subprocess.PIPE, text=True)
                sys.stdout.write(run.stdout)
                if run.returncode:
                    raise SystemExit("FAIL: %s, HOS_COLLECT_WIDE=%s HOS_COLLECT_VECTOR=%s" % (arch or "native", wide, vector))
                if darwin and "vector walk: built" not in run.stdout:
                    raise SystemExit("FAIL: %s: the vector walk is not built on macOS" % arch)
    print("ok: the same pages, order and marks left in the byte walk and the walk built here (%s)"
          % ", ".join(x or "native" for x in arches) if darwin else "ok: the same pages 256 marks a step as 32 (word loads)")


if __name__ == "__main__":
    main()
