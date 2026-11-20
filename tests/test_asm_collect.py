"""The write marks' asm walk (host/asm/collect.S lsasm_collect_marks, HOS_COLLECT_ASM) finds what main's walks find.

collect_in, marks_clear_256 and the vector walk's code (with the asm walk's) are cut out of host/rx_backend.c and compiled
in one program with the kernel, through tests/asm_kit.py: at SSE2 and AVX2 (where the CPU has it), in the host's calling
convention and on Windows in the System V one too, and the kernel assembled by clang for ELF and COFF. The source's
collect_in is compiled as the word walk (HOS_MARKS_VECTOR 0) and as built, once a copy for each use below (each copy reads
HOS_COLLECT_VECTOR and HOS_COLLECT_ASM once, through the real getenv, at its first collection):
- the switches, each setting in a process of its own started with that environment: unset, the asm walk;
  HOS_COLLECT_ASM=0 (or off, " No "), the vector walk; =1, yes or 2 (not one of the off words), the asm walk;
  HOS_COLLECT_VECTOR=0 (or false), the word walk whatever HOS_COLLECT_ASM says; =0 again in a new process, the vector
  walk again. The walk is logged once, its line says which walk runs and in which loads, the walk taken is the one said
  (4096 clear marks: the vector walk's 16 tests of 256, the word walk's 16, none of either in the asm walk), and after
  both variables are set the other way in the process the same walk is taken, with no second line (read once);
- the asm walk, the vector walk and the word walk against a plain walk: the same pages, in the same order, and the same
  marks left, for marks none, all, sparse, dense, clustered, of any nonzero value, at every range's first and last page
  and just outside it; ranges empty, under 8, 32 and 256 pages and longer, at unaligned pages and addresses, near the
  array's start (a range ending below page 32) and its end, past the guest's size, in no order and overlapping; more
  marks than collect_in's first list (4096) grow it. The marks lie between two pages that fault: a read before or past
  them fails;
- the kernel alone, for every start and length near the edges and for rooms of 0, 1, 2 and more: it stops at the next
  marked page with its mark left, and the calls after it go on;
- a mark a producer publishes while a page is taken (PR 936's review, as tests/test_collect_wide.py checks main's walks):
  the kernel is run one instruction at a time (the trap flag; Windows' vectored handler, Linux's SIGTRAP), and right after
  the xchg that takes the n-th page the mark of another page is set: it must be taken in this pass if it lies after the
  page just taken and left set if it lies before it, for every page taken in turn; no mark lost, none taken twice;
- a thread writing marks while the asm walk's collections run loses none: each written page is found, or still marked at
  the end, and no page is found more often than it was written.

python -I -B tests/test_asm_collect.py --cxx <compiler>
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

# (the switches in each run's own environment (None: unset): HOS_COLLECT_VECTOR, HOS_COLLECT_ASM, and the walk they select)
SWITCH_RUNS = (
    (None, None, "asm"),
    (None, "0", "vector"),
    (None, "off", "vector"),
    (None, " No ", "vector"),
    (None, "1", "asm"),
    (None, "yes", "asm"),
    (None, "2", "asm"),
    ("0", None, "word"),
    ("false", "1", "word"),
    (None, "0", "vector"),
)
WALKS = ("word", "vector", "asm")

FIXTURE = r"""
#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include "gpu/vk/compat/longshot_env.h"
#include "host/asm/collect.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
#define _Static_assert static_assert   // (the C source's asserts)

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

#define A64_DIRTY_PAGES (1ull << 16)
static uint8_t *a64_dirty;   /* (guarded: A64_DIRTY_PAGES bytes from a faulting page to a faulting page) */
static uint64_t guest_size = A64_DIRTY_PAGES << 12;
static uint64_t hos_guest_size(void) { return guest_size; }
static int logged, wide_calls, vclear_calls;
static char log_line[256];
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(log_line, sizeof log_line, fmt, ap);
    va_end(ap);
    logged++;
}
static int hos_ab_value(const char *name, int normal) { (void)name; return normal; }   /* (host/hos_ab.c: no A/B here) */
static void set_env(const char *name, const char *v) {   /* (the process's own environment, as getenv reads it) */
#ifdef _WIN32
    CHECK(_putenv_s(name, v) == 0);
#else
    CHECK(setenv(name, v, 1) == 0);
#endif
}
static void *hos_xrealloc(void *p, size_t n, const char *what) {   /* (host/mkw_glue.c's: a refusal ends the run) */
    void *q = std::realloc(p, n);
    if (!q) { std::fprintf(stderr, "%s: out of memory\n", what); std::exit(2); }
    return q;
}
#define malloc(n) (uint32_t *)std::malloc(n)
#define realloc(p, n) (uint32_t *)std::realloc(p, n)

/* the word walk: the source with the vector and asm walks left out */
#define HOS_MARKS_VECTOR 0
#define marks_clear_256 word_marks_clear_256
@MARKS_CLEAR_256@
@VECTOR@
#define collect_in word_collect_in
@COLLECT_IN@
#undef collect_in
#undef marks_clear_256
#undef HOS_MARKS_VECTOR
#undef HOS_MARKS_ASM

/* the walks as built here: a copy for each use (the asm walk's, the vector walk's, the switches' run) */
@MARKS_CLEAR_256@
@VECTOR@
#if !HOS_MARKS_ASM
#error "the asm walk is not built here"
#endif
#define marks_clear_256(m) (wide_calls++, marks_clear_256(m))
#define marks_vclear_256(m) (vclear_calls++, marks_vclear_256(m))
@COPIES@
#undef marks_clear_256
#undef marks_vclear_256
#undef malloc
#undef realloc

typedef int64_t (*Walk)(const uint64_t (*)[2], int, uint32_t **);
static const char *const walk_names[3] = {"the word walk", "the vector walk", "the asm walk"};

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd() {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}
static uint8_t mark_value() {   /* (mostly 1, A64_MARK's; any nonzero byte is a mark) */
    const uint64_t r = rnd() % 8;
    return r < 5 ? 1 : r == 5 ? 0x80 : r == 6 ? 0xFF : (uint8_t)(1 + rnd() % 255);
}

/* (the walk a copy takes over 4096 clear marks, from its tests of 256: 0 the word walk's 16, 1 the vector walk's 16, 2 the
   asm walk's none of either; -1 none of these) */
static int walk_taken(Walk walk) {
    std::memset(a64_dirty, 0, A64_DIRTY_PAGES);
    static const uint64_t r4096[1][2] = {{0, 4096ull << 12}};
    wide_calls = vclear_calls = 0;
    uint32_t *pages = nullptr;
    CHECK(walk(r4096, 1, &pages) == 0);
    std::free(pages);
    return wide_calls == 16 && !vclear_calls ? 0 : !wide_calls && vclear_calls == 16 ? 1 : !wide_calls && !vclear_calls ? 2 : -1;
}
/* (a copy's first two collections with the switches the process has: the walk expected (0 word, 1 vector, 2 asm), one log
   line, which says that walk) */
static void start(Walk walk, const char *name, int expect) {
    const int before = logged;
    for (int call = 0; call < 2; call++) {
        const int t = walk_taken(walk);
        if (t != expect || logged != before + 1) {
            std::fprintf(stderr, "%s: 4096 clear marks: %s taken, %s expected, %d lines logged\n", name,
                         t < 0 ? "no known walk" : walk_names[t], walk_names[expect], logged - before);
            std::exit(1);
        }
    }
    const char *said = expect == 2 ? "mem: the write marks' walk: lsasm_collect_marks: 256 marks a test, else 32, in " MARKS_LOADS
                     : expect == 1 ? "mem: the write marks' walk: 256 marks a test, else 64, in " MARKS_LOADS
                                   : "mem: the write marks' walk: word loads (HOS_COLLECT_VECTOR=0)";
    if (std::strncmp(log_line, said, std::strlen(said))) {
        std::fprintf(stderr, "%s: the walk's line: \"%s\", expected \"%s...\"\n", name, log_line, said);
        std::exit(1);
    }
}

/* (the plain walk: every page of every range, in order) */
static size_t plain(const uint64_t (*ranges)[2], int n, const uint8_t *marks, uint8_t *left, uint32_t *out) {
    size_t k = 0;
    std::memcpy(left, marks, A64_DIRTY_PAGES);
    for (int r = 0; r < n; r++) {
        const uint64_t hi = ranges[r][1] < guest_size ? ranges[r][1] : guest_size;
        uint64_t p1 = (hi + 4095) >> 12;
        if (p1 > A64_DIRTY_PAGES) p1 = A64_DIRTY_PAGES;
        for (uint64_t p = ranges[r][0] >> 12; p < p1; p++)
            if (left[p]) left[p] = 0, out[k++] = (uint32_t)p;
    }
    return k;
}

/* (the kernel's (asm), main's vector and word walks against the plain one: the same pages, in order, the same marks left) */
static void compare(const uint64_t (*ranges)[2], int n, const uint8_t *marks) {
    static uint8_t left[A64_DIRTY_PAGES];
    static uint32_t want[A64_DIRTY_PAGES];
    const size_t k = plain(ranges, n, marks, left, want);
    const Walk walks[3] = {asm_collect_in, vector_collect_in, word_collect_in};
    static const char *const names[3] = {"the asm walk", "the vector walk", "the word walk"};
    for (int w = 0; w < 3; w++) {
        std::memcpy(a64_dirty, marks, A64_DIRTY_PAGES);
        uint32_t *got = nullptr;
        const int64_t g = walks[w](ranges, n, &got);
        if (g != (int64_t)k || (k && std::memcmp(got, want, k * sizeof *got)) || std::memcmp(a64_dirty, left, A64_DIRTY_PAGES)) {
            std::fprintf(stderr, "%s: %lld pages, %zu expected, or other pages or marks left (%d ranges)\n", names[w], (long long)g,
                         k, n);
            std::exit(1);
        }
        std::free(got);
    }
}

/* (ranges' marks: kind 0 none, 1 all, 2 sparse, 3 dense, 4 clusters, 5 at each range's first and last page and just
   outside both, 6 random any value) */
static void fill(uint8_t *m, int kind, const uint64_t (*ranges)[2], int n) {
    std::memset(m, 0, A64_DIRTY_PAGES);
    if (kind == 1) std::memset(m, 1, A64_DIRTY_PAGES);
    if (kind == 2) for (int i = 0; i < 300; i++) m[rnd() % A64_DIRTY_PAGES] = 1;
    if (kind == 3) for (uint64_t i = 0; i < A64_DIRTY_PAGES; i++) m[i] = rnd() % 4 == 0;
    if (kind == 4) for (int i = 0; i < 40; i++) {
        const uint64_t at = rnd() % A64_DIRTY_PAGES, len = 1 + rnd() % 70;
        for (uint64_t k = at; k < at + len && k < A64_DIRTY_PAGES; k++) m[k] = 1;
    }
    if (kind == 5) for (int r = 0; r < n; r++) {
        const uint64_t p0 = ranges[r][0] >> 12, p1 = (ranges[r][1] + 4095) >> 12;
        for (uint64_t p : {p0 - 1, p0, p1 - 1, p1}) if (p < A64_DIRTY_PAGES) m[p] = 1;
    }
    if (kind == 6) for (int i = 0; i < 3000; i++) m[rnd() % A64_DIRTY_PAGES] = mark_value();
}

/* (the kernel alone over [p0, p1), its rooms from rooms[] in turn: what a plain walk finds, stopping at each next one) */
static void direct(uint64_t p0, uint64_t p1, const uint8_t *marks, const size_t *rooms, int nrooms) {
    const uint64_t lo = p0 > 300 ? p0 - 300 : 0, hi = p1 + 300 < A64_DIRTY_PAGES ? p1 + 300 : A64_DIRTY_PAGES;
    std::memcpy(a64_dirty + lo, marks + lo, hi - lo);
    static uint32_t want[A64_DIRTY_PAGES], got[A64_DIRTY_PAGES];
    static uint8_t left[A64_DIRTY_PAGES];
    std::memcpy(left + lo, marks + lo, hi - lo);
    size_t k = 0;
    for (uint64_t p = p0; p < p1; p++)
        if (left[p]) left[p] = 0, want[k++] = (uint32_t)p;
    size_t n = 0;
    uint64_t p = p0;
    int call = 0;
    do {
        const size_t room = rooms[call++ % nrooms];
        const uint64_t was = p;
        const size_t r = lsasm_collect_marks(a64_dirty, &p, p1, got + n, room);
        CHECK(r <= room);
        n += r;
        if (was >= p1) CHECK(p == was && r == 0);
        else if (p < p1) CHECK(r == room && n < k && p == want[n] && a64_dirty[p]);   /* (out full: at the next one, still marked) */
        else CHECK(p == p1);
        CHECK(call < 1000000);
    } while (p < p1);
    CHECK(n == k && (!k || !std::memcmp(got, want, k * sizeof *got)) && !std::memcmp(a64_dirty + lo, left + lo, hi - lo));
}

/* ---- a mark published while the kernel takes a page: the kernel run one instruction at a time (the trap flag); right
   after the instruction that cleared seam_take's mark (the take, its xchg), seam_page's mark is set ---- */
static volatile int seam_on;
static uint64_t seam_take, seam_page;
static long seam_steps;
static int seam_step() {   /* (one step taken: whether to go on stepping) */
    if (seam_on && a64_dirty[seam_take] == 0) {
        a64_dirty[seam_page] = 1;
        seam_on = 0;
    }
    if (seam_on && ++seam_steps > 2000000) seam_on = 0;
    return seam_on;
}
#ifdef _WIN32
static LONG CALLBACK on_step(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    if (seam_step()) e->ContextRecord->EFlags |= 0x100u;
    else e->ContextRecord->EFlags &= ~0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#else
static void on_step(int, siginfo_t *, void *ctx) {
    ucontext_t *u = (ucontext_t *)ctx;
    if (!seam_step()) u->uc_mcontext.gregs[REG_EFL] &= ~(greg_t)0x100;
}
#endif
/* (the kernel over [lo, hi) with seam_page published right after seam_take is taken: the pages found) */
static size_t stepped(uint64_t lo, uint64_t hi, uint64_t take, uint64_t q, uint32_t *out) {
    seam_take = take, seam_page = q, seam_steps = 0;
    seam_on = 1;
    uint64_t p = lo;
    __asm__ volatile("pushfq\n\torq $0x100, (%%rsp)\n\tpopfq" ::: "memory", "cc");
    const size_t n = lsasm_collect_marks(a64_dirty, &p, hi, out, (size_t)1 << 20);
    __asm__ volatile("pushfq\n\tandq $-257, (%%rsp)\n\tpopfq" ::: "memory", "cc");
    const int missed = seam_on;
    seam_on = 0;
    CHECK(p == hi && !missed && seam_steps < 2000000);   /* (the take was seen: the page published) */
    return n;
}
static void interleaving() {
#ifdef _WIN32
    CHECK(AddVectoredExceptionHandler(1, on_step) != nullptr);
#else
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_step;
    sa.sa_flags = SA_SIGINFO;
    CHECK(sigaction(SIGTRAP, &sa, nullptr) == 0);
#endif
    static uint8_t marks[2048];
    static uint32_t found[2048], want[2048];
    std::memset(a64_dirty, 0, A64_DIRTY_PAGES);
    {   /* (the review's case: pages 1 and 63 marked in [1,65), page 2 published when page 1 is taken) */
        std::memset(marks, 0, sizeof marks);
        marks[1] = marks[63] = 1;
        std::memcpy(a64_dirty, marks, sizeof marks);
        const size_t n = stepped(1, 65, 1, 2, found);
        if (!(n == 3 && found[0] == 1 && found[1] == 2 && found[2] == 63 && !a64_dirty[1] && !a64_dirty[2] && !a64_dirty[63])) {
            std::fprintf(stderr, "pages 1 and 63 marked in [1,65), page 2 published when page 1 is taken: %zu pages found, "
                         "1, 2 and 63 expected, page 2 %s\n", n, a64_dirty[2] ? "left marked" : "not left marked");
            std::exit(1);
        }
    }
    long schedules = 0;
    for (int round = 0; round < 150; round++) {   /* (ranges below page 1100: the first 2048 marks are copied and checked) */
        std::memset(marks, 0, sizeof marks);
        const uint64_t lo = rnd() % 300, hi = lo + 1 + rnd() % 700;
        for (int i = 1 + (int)(rnd() % 6); i > 0; i--) marks[lo + rnd() % (hi - lo)] = 1;
        if (round % 3 == 0)
            for (uint64_t s = lo + rnd() % (hi - lo), i = 0; i < 24 && s + i < hi; i++) marks[s + i] = 1;
        uint64_t at[64];
        int nm = 0;
        for (uint64_t p = lo; p < hi && nm < 64; p++)
            if (marks[p]) at[nm++] = p;
        for (int j = 1; j <= nm; j++) {
            for (int c = 0; c < 4; c++) {
                const uint64_t q = c == 0 ? at[j - 1] + 1 : lo + rnd() % (hi - lo);
                if (q >= hi || marks[q]) continue;
                size_t w = 0;
                for (int i = 0; i < nm; i++) want[w++] = (uint32_t)at[i];
                if (q > at[j - 1]) {   /* (after the page just taken: this pass takes it, in address order) */
                    size_t i = w++;
                    while (i && want[i - 1] > q) want[i] = want[i - 1], i--;
                    want[i] = (uint32_t)q;
                }
                std::memcpy(a64_dirty, marks, sizeof marks);
                const size_t n = stepped(lo, hi, at[j - 1], q, found);
                const int left_q = a64_dirty[q] != 0;
                int left_other = 0;
                for (uint64_t p = 0; p < 2048; p++)
                    if (a64_dirty[p] && p != q) left_other = 1;
                if (n != w || (w && std::memcmp(found, want, w * sizeof *found)) || left_other || left_q != (q < at[j - 1])) {
                    std::fprintf(stderr, "the asm walk: pages [%llu,%llu), %d marks, page %llu published after page %llu was taken: "
                                 "%zu pages found, %zu expected, page %llu %s\n", (unsigned long long)lo, (unsigned long long)hi,
                                 nm, (unsigned long long)q, (unsigned long long)at[j - 1], n, w, (unsigned long long)q,
                                 left_q ? "left marked" : "not left marked");
                    std::exit(1);
                }
                schedules++;
            }
        }
    }
    std::memset(a64_dirty, 0, 2048);
    std::printf("a mark published after each page taken: %ld schedules, the asm walk takes it in the pass if it lies after "
                "the page, else leaves it\n", schedules);
}

static void race() {
    /* (a thread writes marks over the ranges while the asm walk's collections run: none is lost) */
    static uint64_t ranges[40][2];
    uint64_t at = 3;
    for (int r = 0; r < 40; r++) {
        const uint64_t len = 1 + rnd() % 1500;
        ranges[r][0] = at << 12, ranges[r][1] = (at + len) << 12;
        at += len + rnd() % 40;
    }
    const uint64_t end = at < A64_DIRTY_PAGES ? at : A64_DIRTY_PAGES;
    std::memset(a64_dirty, 0, A64_DIRTY_PAGES);
    static uint32_t writes[A64_DIRTY_PAGES], found[A64_DIRTY_PAGES];
    std::atomic<bool> done{false};
    std::thread writer([&] {
        uint64_t s = 0x2545F4914F6CDD1Dull;
        for (int i = 0; i < 3000000; i++) {
            s ^= s << 13, s ^= s >> 7, s ^= s << 17;
            const uint64_t p = s % end;
            writes[p]++;   /* (before the mark: a collection that finds it finds it counted) */
            __atomic_store_n(&a64_dirty[p], 1, __ATOMIC_RELEASE);
            if (i % 64 == 0) std::this_thread::yield();
        }
        done = true;
    });
    int collections = 0;
    for (bool last = false; !last; collections++) {
        last = done.load();
        uint32_t *pages = nullptr;
        const int64_t n = asm_collect_in(ranges, 40, &pages);
        for (int64_t i = 0; i < n; i++) found[pages[i]]++;
        std::free(pages);
    }
    writer.join();
    for (uint64_t p = 0; p < end; p++) {
        bool inside = false;
        for (int r = 0; r < 40 && !inside; r++) inside = (ranges[r][0] >> 12) <= p && p < (ranges[r][1] >> 12);
        if (inside) CHECK(found[p] <= writes[p] && (writes[p] == 0 || found[p] > 0) && !a64_dirty[p]);
        else CHECK(found[p] == 0 && a64_dirty[p] == (writes[p] != 0));
    }
    CHECK(collections > 1);
    std::printf("a thread writing marks during %d collections: none lost, none found twice\n", collections);
}

int main(int argc, char **argv) {
    a64_dirty = guarded(A64_DIRTY_PAGES);
    if (argc == 3 && !std::strcmp(argv[1], "switches")) {
        /* (one run of the switches, in the environment this process was started with: the walk argv[2] names (0 word, 1
           vector, 2 asm), logged once; then both variables set the other way: the same walk, no second line (read once)) */
        const int expect = std::atoi(argv[2]);
        CHECK(expect >= 0 && expect <= 2);
        start(switches_collect_in, "collect_in", expect);
        set_env("HOS_COLLECT_VECTOR", expect ? "0" : "1");
        set_env("HOS_COLLECT_ASM", expect == 2 ? "0" : "1");
        const int before = logged, t = walk_taken(switches_collect_in);
        if (t != expect || logged != before) {
            std::fprintf(stderr, "collect_in, the switches set the other way after its first collection: %s taken, %s expected, "
                         "%d lines logged\n", t < 0 ? "no known walk" : walk_names[t], walk_names[expect], logged - before);
            std::exit(1);
        }
        std::printf("%s, logged once (\"%s\"); the same after the switches were set the other way\n", walk_names[expect],
                    log_line);
        return 0;
    }
    std::printf("the walks built here in %s\n", MARKS_LOADS);
    /* (the copies the comparisons run, each started with the switches it needs, set in this process: the check starts it
       with neither) */
    start(asm_collect_in, "the asm walk's copy", 2);
    set_env("HOS_COLLECT_ASM", "0");
    start(vector_collect_in, "the vector walk's copy", 1);
    static uint8_t marks[A64_DIRTY_PAGES];
    static uint64_t ranges[64][2];
    /* ---- the asm walk, the vector walk and the word walk against the plain one ---- */
    for (int round = 0; round < 1400; round++) {
        const int n = (int)(rnd() % 24);
        guest_size = round % 7 == 3 ? (rnd() % A64_DIRTY_PAGES) << 12 | (rnd() & 4095) : A64_DIRTY_PAGES << 12;
        const int sizes = round % 5;   /* (lengths under 8, 32, 256 pages, longer, any) */
        uint64_t at = round % 9 == 0 ? 0 : rnd() % 4096;
        for (int r = 0; r < n; r++) {
            const uint64_t len = sizes == 0 ? rnd() % 8 : sizes == 1 ? rnd() % 32 : sizes == 2 ? rnd() % 256
                               : sizes == 3 ? 256 + rnd() % 5000 : rnd() % 20000;
            ranges[r][0] = at << 12 | (round % 2 ? rnd() & 4095 : 0);
            ranges[r][1] = (at + len) << 12 | (round % 3 == 1 ? rnd() & 4095 : 0);
            if (ranges[r][1] < ranges[r][0]) ranges[r][1] = ranges[r][0];
            at += len + (round % 4 == 0 ? 0 : 1 + rnd() % 600);
            if (round % 11 == 7 && r == n - 1) ranges[r][1] = (A64_DIRTY_PAGES + 5000) << 12;   /* (past the array) */
            if (round % 13 == 5 && r == n - 1) ranges[r][0] = (A64_DIRTY_PAGES - rnd() % 300) << 12, ranges[r][1] = A64_DIRTY_PAGES << 12;
        }
        if (round % 17 == 4)   /* (ranges in no order, overlapping: each walk takes each mark once, the first time) */
            for (int r = 0; r < n; r++) {
                ranges[r][0] = rnd() % (A64_DIRTY_PAGES << 12);
                ranges[r][1] = ranges[r][0] + rnd() % (3000ull << 12);
            }
        fill(marks, round % 7, ranges, n);
        compare(ranges, n, marks);
    }
    guest_size = A64_DIRTY_PAGES << 12;
    /* (more marks than the first list holds: it grows, from the C and from the kernel's stops) */
    ranges[0][0] = 100ull << 12, ranges[0][1] = 30000ull << 12;
    ranges[1][0] = 30001ull << 12, ranges[1][1] = A64_DIRTY_PAGES << 12;
    for (int kind : {1, 3}) {
        fill(marks, kind, ranges, 2);
        compare(ranges, 2, marks);
    }
    std::memset(marks, 0, sizeof marks);
    for (uint64_t p = 100; p < 4096 + 100; p++) marks[p] = 1;   /* (exactly the list's 4096, then one more far on) */
    compare(ranges, 2, marks);
    marks[50000] = 1;
    compare(ranges, 2, marks);

    /* ---- the kernel alone: every start and length near the edges, rooms from 0 up ---- */
    static const size_t rooms_any[] = {1000000}, rooms_small[] = {0, 1, 2, 0, 3, 1, 7}, rooms_one[] = {1}, rooms_zero[] = {0, 0, 5};
    const uint64_t starts[] = {0, 1, 2, 7, 8, 9, 31, 32, 33, 63, 255, 256, 257, 1000, 1001,
                               A64_DIRTY_PAGES - 600, A64_DIRTY_PAGES - 300, A64_DIRTY_PAGES - 257, A64_DIRTY_PAGES - 33,
                               A64_DIRTY_PAGES - 32, A64_DIRTY_PAGES - 31, A64_DIRTY_PAGES - 8, A64_DIRTY_PAGES - 1};
    int cases = 0;
    for (uint64_t p0 : starts)
        for (uint64_t len = 0; len <= 600 && p0 + len <= A64_DIRTY_PAGES; len += len < 300 ? 1 : 37) {
            const uint64_t p1 = p0 + len;
            const uint64_t lo = p0 > 300 ? p0 - 300 : 0, hi = p1 + 300 < A64_DIRTY_PAGES ? p1 + 300 : A64_DIRTY_PAGES;
            const int kind = (int)((p0 + len) % 6);
            for (uint64_t p = lo; p < hi; p++)
                marks[p] = kind == 0 ? 0 : kind == 1 ? 1 : kind == 2 ? (rnd() % 64 == 0) : kind == 3 ? (rnd() % 3 == 0)
                         : kind == 4 ? (p == p0 || p + 1 == p1 || p + 1 == p0 || p == p1) : (rnd() % 16 == 0 ? mark_value() : 0);
            direct(p0, p1, marks, rooms_any, 1);
            direct(p0, p1, marks, rooms_small, 7);
            direct(p0, p1, marks, rooms_one, 1);
            direct(p0, p1, marks, rooms_zero, 3);
            if (len) direct(p1, p0, marks, rooms_any, 1);   /* (p past p1: nothing, p as it was) */
            cases++;
        }
    std::printf("collect: 1400 rounds of the three walks against the plain one, %d kernel ranges near the edges\n", cases);

    interleaving();
    race();
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    src = (asm_kit.ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    collect = block(src, "static int64_t collect_in(")
    if "lsasm_collect_marks(a64_dirty, &p, p1, out + n, cap - n);" not in collect:
        raise SystemExit("rx_backend.c collect_in no longer walks with lsasm_collect_marks")
    copies = "".join("#define collect_in %s\n%s\n#undef collect_in\n" % (name, collect)
                     for name in ("asm_collect_in", "vector_collect_in", "switches_collect_in"))
    fixture = (FIXTURE.replace("@MARKS_CLEAR_256@", block(src, "static inline int marks_clear_256("))
               .replace("@VECTOR@", between(src, "/* (the vector walk, on x86-64 and arm64:", "static int64_t collect_in("))
               .replace("@COLLECT_IN@", collect).replace("@COPIES@", copies))
    switches = ("HOS_COLLECT_VECTOR", "HOS_COLLECT_ASM", "HOS_COLLECT_WIDE")
    for name in switches:   # (none set: the fixture sets its copies' own; the word walk at its default counts its tests)
        os.environ.pop(name, None)
    kernels = [asm_kit.ROOT / "host/asm/collect.S"]
    extra = ["-I" + str(asm_kit.ROOT / "host")]
    with tempfile.TemporaryDirectory(prefix="asm-collect-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_collect", fixture, kernels, tmp, extra=extra, clang=args.clang)
        source = Path(tmp) / "asm_collect_switches.cpp"
        source.write_text(fixture, encoding="utf-8")
        exe = asm_kit.build(args.cxx, source, kernels, Path(tmp) / "asm_collect_switches", "x86-64", [], extra)
        for vector, asm, walk in SWITCH_RUNS:   # (each in a process of its own, started with exactly these switches)
            env = dict(os.environ)
            for name, value in zip(switches, (vector, asm)):
                if value is not None:
                    env[name] = value
            r = subprocess.run([str(exe), "switches", str(WALKS.index(walk))], env=env, capture_output=True, text=True,
                               timeout=120)
            said = "HOS_COLLECT_VECTOR %s, HOS_COLLECT_ASM %s" % tuple("unset" if v is None else "=%r" % v
                                                                         for v in (vector, asm))
            if r.returncode:
                sys.stderr.write(r.stderr)
                raise SystemExit("FAIL asm_collect: %s: exit %d" % (said, r.returncode))
            print("%s: %s" % (said, r.stdout.strip()))
        print("PASS asm_collect: the switches, %d runs each in a process of its own" % len(SWITCH_RUNS))


if __name__ == "__main__":
    main()
