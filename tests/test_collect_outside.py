"""The collection outside ranges leaves out the given ranges' whole pages and nothing else (host/rx_backend.c
host_collect_outside, the renderer's one scan a submit: RX_VK_COLLECT_ONCE, gpu/vk/vk_memory.cpp).

host_collect_in and host_collect_outside are cut out of the source and compiled in C with stand-ins for the GPU-visible
ranges (hos_gpu_guest_ranges) and for the marks' walk (collect_in: a plain walk over a small mark array, which
tests/test_collect_wide.py checks against the real one). For random marks, GPU-visible ranges and ranges to leave out
(whole pages or not, over a range's edge, inside one, outside all) every marked page of those ranges that is not wholly
inside a range given is found, in order, and no other mark is cleared; a list that is out of order leaves less out, never
more; the count that asks whether the host knows the form is answered with no pages; a count of 0 or more is the ranges
themselves, as before. The renderer's two numbers for that form are the host's, and it asks before it uses it.

python -I -B tests/test_collect_outside.py [--cc gcc]
"""
import argparse
import re
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
import srccut   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define kPages (1u << 16)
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
    const int n = gpu_n < max ? gpu_n : max;
    memcpy(out, gpu_list, (size_t)n * sizeof *gpu_list);
    return n;
}
static int64_t host_collect(uint32_t **pages) {   /* (rx_backend.c's whole collection: the fallback when no list) */
    *pages = NULL;
    return 0;
}
@OUTSIDE@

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
        const int64_t got = host_collect_in((const uint64_t (*)[2])skip, -nskip - 1, &found);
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
    /* (the question a renderer asks once: answered with no pages; a count of 0 or more is the ranges themselves, as before) */
    uint32_t *pages = (uint32_t *)marks;
    if (host_collect_in(NULL, COLLECT_OUTSIDE_ASK, &pages) != COLLECT_OUTSIDE_YES || pages) {
        printf("the host does not answer the question for the collection outside ranges\n");
        return 1;
    }
    memset(marks_now, 0, sizeof marks_now);
    marks_now[100] = marks_now[300] = 1;
    skip[0][0] = 100ull << 12, skip[0][1] = 101ull << 12;
    if (host_collect_in((const uint64_t (*)[2])skip, 1, &pages) != 1 || pages[0] != 100 || !marks_now[300]) {
        printf("collect_written_in with a count above 0 is no longer the ranges themselves\n");
        return 1;
    }
    free(pages);
    printf("ok: outside ranges, their whole pages left out and no others; the question answered\n");
    return 0;
}
"""


def default_cxx():
    """The C++ compiler with no --cxx: CXX, then the configured llvm-mingw (LONGSHOT_MINGW), then clang++, g++ or c++"""
    if os.environ.get("CXX"):
        return os.environ["CXX"]
    mingw = os.environ.get("LONGSHOT_MINGW")
    for name in ("clang++.exe", "clang++"):
        if mingw and os.path.isfile(os.path.join(mingw, "bin", name)):
            return os.path.join(mingw, "bin", name)
    return next(filter(None, map(shutil.which, ("clang++", "g++", "c++"))), "c++")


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
ATTEMPT_OFF = ((None, 0), ("0", 0), ("1", 1), ("2", 1), ("off", 0))   # (unset: off)


def check_switch_read(cxx, source, marker, call, name, cases, stubs=""):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = srccut.block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@STUBS@", stubs).replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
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
constexpr int kCollectOutsideAsk = -2147483647 - 1;
constexpr int64_t kCollectOutsideYes = -1;
static int64_t outside(const uint64_t (*)[2], int n, uint32_t** p) { *p = nullptr; return n == kCollectOutsideAsk ? kCollectOutsideYes : 0; }
struct Host { int64_t (*collect_written_in)(const uint64_t (*)[2], int, uint32_t**) = outside; void free_pages(uint32_t*) {} } host_obj, *host = &host_obj;
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=None)
    a = p.parse_args()
    a.cc = a.cc or default_cxx()
    check_switch_read(a.cc, "gpu/vk/vk_memory.cpp", "bool collect_once_on() {", "collect_once_on()", "RX_VK_COLLECT_ONCE", KILL_ON, HOST_STUB)
    where = "host/rx_backend.c"
    src = (ROOT / where).read_text(encoding="utf-8")
    memory = (ROOT / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
    # (the soft write watch's definitions, not the stubs of the builds without it, which come after them)
    real_in = "static int64_t host_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) {\n"
    stub_in = "static int64_t host_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) { (void)ranges"
    if not src.index("static int64_t host_collect_outside(") < src.index(real_in) < src.index(stub_in):
        raise SystemExit("rx_backend.c: the collection outside ranges is no longer among the soft write watch's functions")
    ask = re.search(r"#define COLLECT_OUTSIDE_ASK \(([^)]*)\)", src)
    yes = re.search(r"#define COLLECT_OUTSIDE_YES \(([^)]*)\)", src)
    if not ask or not yes:
        raise SystemExit("rx_backend.c: no COLLECT_OUTSIDE_ASK / COLLECT_OUTSIDE_YES")
    outside = "\n".join([ask.group(0), yes.group(0), block(src, "static int64_t host_collect_outside(", where),
                         block(src, real_in, where)])
    # (the renderer's side of the outside form: the same two numbers, asked once, and the full scan where it is not known)
    if ("constexpr int kCollectOutsideAsk = %s;" % ask.group(1)) not in memory or \
            ("constexpr int64_t kCollectOutsideYes = %s;" % yes.group(1)) not in memory:
        raise SystemExit("vk_memory.cpp: the count that asks for the collection outside ranges, or its answer, is not the host's")
    once = block(memory, "bool collect_once_on() {", "gpu/vk/vk_memory.cpp")
    for needle in ("host->collect_written_in(nullptr, kCollectOutsideAsk, &none) == kCollectOutsideYes",
                   'env_on_or("RX_VK_COLLECT_ONCE", 1)', "return want && can;"):
        if needle not in once:
            raise SystemExit("vk_memory.cpp collect_once_on no longer has: " + needle)
    collect = block(memory, "void memory_collect_written() {", "gpu/vk/vk_memory.cpp")
    for needle in ("once = collect_once_on();", "once = !ranges.empty();", "-(int)skip.size() - 1, &pages);",
                   "if (!once) n = host->collect_written(&pages);"):
        if needle not in collect:
            raise SystemExit("vk_memory.cpp memory_collect_written no longer has: " + needle)
    fixture = FIXTURE.replace("@OUTSIDE@", outside)
    with tempfile.TemporaryDirectory(prefix="collect-outside-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-x", "c", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
