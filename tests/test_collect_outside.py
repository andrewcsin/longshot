"""The collection outside ranges leaves out the given ranges' whole pages and nothing else (host/rx_backend.c
host_collect_outside, MkwVkHost collect_written_outside, version 42: the renderer's one scan a submit, RX_VK_COLLECT_ONCE=1,
gpu/vk/vk_memory.cpp).

collect_ranges_now, host_collect, host_collect_outside and host_collect_in are cut out of the source and compiled in C with
stand-ins for the GPU-visible ranges (hos_gpu_guest_ranges, which fails the check when handed no list) and for the marks'
walk (collect_in: a plain walk over a small mark array, which tests/test_collect_wide.py checks against the real one). In
the cut code malloc and realloc always fail: the lists come from the host's checked allocation (hos_xmalloc, hos_xrealloc,
which never return NULL) or the check fails. For random marks, GPU-visible ranges and ranges to leave out (whole pages or
not, over a range's edge, inside one, outside all) every marked page of those ranges that is not wholly inside a range
given is found, in order, and no other mark is cleared; a list that is out of order leaves less out, never more; a range
whose far endpoint would wrap when rounded leaves nothing out it does not cover; a count below 0, above
MKWVK_COLLECT_SKIP_MAX or with no list is refused, -1 with no page and no mark read; host_collect_in is the ranges
themselves. RX_VK_COLLECT_ONCE is read as the source reads it (on unless 0, off or empty; on only with a host of version 42
with the callback), in fresh processes.

python -I -B tests/test_collect_outside.py [--cc <C compiler>] [--cxx <C++ compiler>]
  (defaults: CC, else clang, gcc or cc; CXX, else clang++, g++ or c++)
"""
import argparse
import re
import os
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
import srccut   # noqa: E402
from compiler_command import compiler_command   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define kPages (1u << 16)
#define MKWVK_COLLECT_SKIP_MAX @SKIP_MAX@
static uint8_t marks_now[kPages];
/* (the marks' walk, a plain one: every page of every range, in order, its mark taken) */
static int64_t collect_in(const uint64_t (*ranges)[2], int nranges, uint32_t **pages) {
    uint32_t *out = malloc(kPages * sizeof *out);
    int64_t n = 0;
    for (int r = 0; r < nranges; r++)
        for (uint64_t p = ranges[r][0] >> 12; p < (ranges[r][1] + 4095) >> 12 && p < kPages; p++)
            if (marks_now[p]) marks_now[p] = 0, out[n++] = (uint32_t)p;
    *pages = out;
    return n;
}
/* (the GPU-visible ranges, as host/nvdrv.c hands them out: sorted, apart, whole pages) */
static uint64_t gpu_list[16][2];
static int gpu_n;
static int hos_gpu_guest_ranges(uint64_t (*out)[2], int max) {
    if (!out) {
        printf("FAIL: the GPU-visible ranges handed no list (an allocation not checked)\n");
        exit(1);
    }
    const int n = gpu_n < max ? gpu_n : max;
    memcpy(out, gpu_list, (size_t)n * sizeof *gpu_list);
    return n;
}
/* (the host's checked allocation: never NULL) */
static int checked;
static void *hos_xmalloc(size_t size, const char *what) { (void)what; checked++; return malloc(size); }
static void *hos_xrealloc(void *old, size_t size, const char *what) { (void)what; checked++; return realloc(old, size); }
/* (in the code cut below, the plain allocation always fails: the commit limit reached) */
static void *no_malloc(size_t n) { (void)n; return NULL; }
static void *no_realloc(void *p, size_t n) { (void)p, (void)n; return NULL; }
#define malloc(n) no_malloc(n)
#define realloc(p, n) no_realloc(p, n)
@OUTSIDE@
#undef malloc
#undef realloc

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}
/* (the plain walk outside ranges: every page of every GPU-visible range that is not wholly inside a range of skip) */
static size_t plain_outside(const uint64_t (*skip)[2], int nskip, const uint8_t *marks, uint8_t *left, uint32_t *out) {
    size_t k = 0;
    memcpy(left, marks, kPages);
    for (int r = 0; r < gpu_n; r++)
        for (uint64_t p = gpu_list[r][0] >> 12; p < gpu_list[r][1] >> 12 && p < kPages; p++) {
            int inside = 0;
            for (int s = 0; s < nskip && !inside; s++)
                inside = ((skip[s][0] + 4095) >> 12) <= p && p + 1 <= (skip[s][1] >> 12);
            if (!inside && left[p]) left[p] = 0, out[k++] = (uint32_t)p;
        }
    return k;
}
static void random_marks(uint8_t *marks, int round) {
    memset(marks, 0, kPages);
    const int density = round % 8;   /* (0: no mark at all; then sparse to dense) */
    const uint64_t count = density == 0 ? 0 : (1ull << (density * 2));
    for (uint64_t i = 0; i < count; i++) marks[rnd() % kPages] = 1;
}

int main(void) {
    (void)no_malloc, (void)no_realloc;   /* (used only where the cut code calls malloc or realloc) */
    static uint8_t marks[kPages], left[kPages];
    static uint32_t expect[kPages];
    static uint64_t skip[32][2];
    for (int round = 0; round < 600; round++) {
        random_marks(marks, round);
        gpu_n = (int)(rnd() % 10);
        uint64_t at = rnd() % 2000;
        for (int r = 0; r < gpu_n; r++) {
            const uint64_t len = 1 + rnd() % 6000;
            gpu_list[r][0] = at << 12, gpu_list[r][1] = (at + len) << 12;
            at += len + 1 + rnd() % 500;
        }
        const int nskip = (int)(rnd() % 14);
        at = rnd() % 3000;
        for (int s = 0; s < nskip; s++) {   /* (sorted, apart; whole pages or not; over a range's edge, inside one, outside all) */
            const uint64_t len = rnd() % 3000;
            skip[s][0] = at << 12 | (round % 2 ? rnd() & 4095 : 0);
            skip[s][1] = (at + len) << 12 | (round % 2 ? rnd() & 4095 : 0);
            if (skip[s][1] < skip[s][0]) skip[s][1] = skip[s][0];
            at += len + 1 + rnd() % 800;
        }
        const size_t k = plain_outside((const uint64_t (*)[2])skip, nskip, marks, left, expect);
        const int shuffled = round % 4 == 3 && nskip > 1;
        if (shuffled)   /* (out of order: less may be left out, never more) */
            for (int s = 0; s < nskip / 2; s++) {
                uint64_t t0 = skip[s][0], t1 = skip[s][1];
                skip[s][0] = skip[nskip - 1 - s][0], skip[s][1] = skip[nskip - 1 - s][1];
                skip[nskip - 1 - s][0] = t0, skip[nskip - 1 - s][1] = t1;
            }
        memcpy(marks_now, marks, sizeof marks);
        uint32_t *found = 0;
        const int64_t got = host_collect_outside((const uint64_t (*)[2])skip, nskip, &found);
        if (!shuffled) {
            if ((size_t)got != k || (k && memcmp(found, expect, k * sizeof *found)) || memcmp(marks_now, left, sizeof left)) {
                printf("outside, round %d: %lld pages found, %zu expected, or other pages, or other marks left\n", round, (long long)got, k);
                return 1;
            }
        } else {
            if ((size_t)got < k) { printf("outside, round %d: a list out of order left more out\n", round); return 1; }
            for (size_t i = 0; i < k; i++)
                if (marks_now[expect[i]]) { printf("outside, round %d: page %u not collected\n", round, expect[i]); return 1; }
            for (int64_t i = 0; i < got; i++)
                if (!marks[found[i]]) { printf("outside, round %d: page %u found with no mark\n", round, found[i]); return 1; }
        }
        free(found);
    }
    /* (a count it refuses: -1, no page and no mark read) */
    gpu_n = 1, gpu_list[0][0] = 0, gpu_list[0][1] = 1000ull << 12;
    memset(marks_now, 0, sizeof marks_now);
    marks_now[5] = 1;
    skip[0][0] = 100ull << 12, skip[0][1] = 101ull << 12;
    const int refused[3] = {-1, MKWVK_COLLECT_SKIP_MAX + 1, -2147483647 - 1};
    uint32_t *pages = (uint32_t *)marks;
    for (int i = 0; i < 4; i++) {
        pages = (uint32_t *)marks;
        const int64_t got = i < 3 ? host_collect_outside((const uint64_t (*)[2])skip, refused[i], &pages)
                                  : host_collect_outside(NULL, 1, &pages);
        if (got != -1 || pages || !marks_now[5]) {
            printf("a count the host must refuse (case %d) was not refused, or a mark was read\n", i);
            return 1;
        }
    }
    /* (a range whose start rounded up to a page would wrap past 2^64: nothing it does not cover is left out) */
    skip[0][0] = ~0ull - 10, skip[0][1] = ~0ull;
    if (host_collect_outside((const uint64_t (*)[2])skip, 1, &pages) != 1 || pages[0] != 5 || marks_now[5]) {
        printf("a range near the end of the address space left out pages it does not cover\n");
        return 1;
    }
    free(pages);
    marks_now[5] = marks_now[999] = 1;   /* (one far end clamped to the GPU-visible range: its whole pages left out) */
    skip[0][0] = 990ull << 12, skip[0][1] = ~0ull;
    if (host_collect_outside((const uint64_t (*)[2])skip, 1, &pages) != 1 || pages[0] != 5 || !marks_now[999]) {
        printf("a range reaching past the GPU-visible range did not leave out its whole pages inside it\n");
        return 1;
    }
    free(pages);
    /* (no range given: every range, as host_collect) */
    marks_now[999] = 0, marks_now[7] = 1;
    if (host_collect_outside(NULL, 0, &pages) != 1 || pages[0] != 7) {
        printf("no range left out is not the whole collection\n");
        return 1;
    }
    free(pages);
    marks_now[8] = 1;
    if (host_collect(&pages) != 1 || pages[0] != 8) {
        printf("host_collect does not collect every GPU-visible range\n");
        return 1;
    }
    free(pages);
    if (!checked) {
        printf("the lists did not come from the host's checked allocation\n");
        return 1;
    }
    /* (host_collect_in: the ranges themselves, as before) */
    memset(marks_now, 0, sizeof marks_now);
    marks_now[100] = marks_now[300] = 1;
    skip[0][0] = 100ull << 12, skip[0][1] = 101ull << 12;
    if (host_collect_in((const uint64_t (*)[2])skip, 1, &pages) != 1 || pages[0] != 100 || !marks_now[300]) {
        printf("collect_written_in with a count above 0 is no longer the ranges themselves\n");
        return 1;
    }
    free(pages);
    printf("ok: outside ranges, their whole pages left out and no others; refused counts; the host's checked lists\n");
    return 0;
}
"""


SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@STUBS@
@FN@
int main(int, char** argv) {
    const long long first = (long long)(@CALL@);
#ifdef _WIN32
    _putenv_s(argv[1], argv[2]);
#else
    setenv(argv[1], argv[2], 1);
#endif
    const long long again = (long long)(@CALL@);   // (read once: the variable changed after the first read changes nothing)
    std::printf("%lld %lld\n", first, again);
    return 0;
}
"""
KILL_ON = ((None, 1), ("0", 0), ("1", 1), ("2", 1), ("off", 0))      # (unset: on; 0 or off: off; any other value: on)


def check_switch_read(cxx, source, marker, call, name, cases, stubs=""):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = srccut.block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@STUBS@", stubs).replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run(cxx + ["-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
        for value, want in cases:
            env = {k: v for k, v in os.environ.items() if k.upper() != name}
            if value is not None:
                env[name] = value
            for _ in range(2):
                out = subprocess.run([str(exe), name, "0" if want else "1"], env=env, capture_output=True, text=True,
                                     check=True).stdout.split()
                if out != [str(want), str(want)]:
                    raise SystemExit("%s=%r: read %s, want %d at both reads (fresh process, read once)" % (name, value, out, want))
    print("PASS: %s read once: %s" % (name, ", ".join("unset" if v is None else v for v, _ in cases)))


HOST_STUB = r"""
static int64_t outside(const uint64_t (*)[2], int, uint32_t** p) { *p = nullptr; return 0; }
struct Host { uint32_t version = @VERSION@; int64_t (*collect_written_outside)(const uint64_t (*)[2], int, uint32_t**) = @FN@; } host_obj, *host = &host_obj;
"""
NEVER = ((None, 0), ("0", 0), ("1", 0), ("off", 0))   # (a host that cannot: off whatever the switch says)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=None)
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    cc = [a.cc] if a.cc else compiler_command("CC", "clang", "gcc", "cc")
    cxx = [a.cxx] if a.cxx else compiler_command("CXX", "clang++", "g++", "c++")
    memory_name, once_marker = "gpu/vk/vk_memory.cpp", "bool collect_once_on() {"
    for version, fn, cases in (("42", "outside", KILL_ON), ("42", "nullptr", NEVER), ("41", "outside", NEVER)):
        stub = HOST_STUB.replace("@VERSION@", version).replace("@FN@", fn)
        check_switch_read(cxx, memory_name, once_marker, "collect_once_on()", "RX_VK_COLLECT_ONCE", cases, stub)
    where = "host/rx_backend.c"
    src = (ROOT / where).read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    # (the soft write watch's definitions, not the stubs of the builds without it, which come after them)
    real_in = "static int64_t host_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) { return collect_in("
    stub_in = "static int64_t host_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) { (void)ranges"
    real_out = "static int64_t host_collect_outside(const uint64_t (*skip)[2], int nskip, uint32_t **pages) {\n"
    if not src.index(real_out) < src.index(real_in) < src.index(stub_in):
        raise SystemExit("rx_backend.c: the collection outside ranges is no longer among the soft write watch's functions")
    skip_max = re.search(r"enum \{ MKWVK_COLLECT_SKIP_MAX = ([^ ]+ << [0-9]+) \};", api)
    if not skip_max:
        raise SystemExit("vk_api.h: no MKWVK_COLLECT_SKIP_MAX")
    decl = "static uint64_t (*collect_ranges)[2];"
    if src.count(decl) != 1:
        raise SystemExit("rx_backend.c: no one list of the GPU-visible ranges (collect_ranges)")
    outside = "\n".join([decl, block(src, "static int collect_ranges_now(void) {", where),
                         block(src, "static int64_t host_collect(uint32_t **pages) {", where, unique=False),
                         block(src, real_out, where), block(src, real_in, where)])
    fixture = FIXTURE.replace("@OUTSIDE@", outside).replace("@SKIP_MAX@", "(%s)" % skip_max.group(1))
    with tempfile.TemporaryDirectory(prefix="collect-outside-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run(cc + ["-x", "c", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
