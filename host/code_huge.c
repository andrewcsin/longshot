/* (longshot) The game's code that runs in play in anonymous huge pages (Linux, HOS_CODE_HUGE): at the start, the 2 MB
   pages of the text from its start to longshot_code_ran_end (code_huge_end.c: the Linux link puts first the functions
   the guest profile's call graph orders, then the rest of the lifted units of the functions it saw run, the lift's
   runtime and the host's, then that marker's object, and the units of the functions it saw never run after it:
   build-compile's game_link_order) are copied into anonymous memory asked for in 2 MB pages (MADV_HUGEPAGE, then
   MADV_COLLAPSE), made read and execute, and moved over the file's pages with mremap. The code is the same bytes at
   the same addresses: nothing in the game or the renderer sees a difference (the crash record names the moved range
   by hos_code_huge_at; the samplers use dladdr, which reads the program headers, not the mappings). The copy is made
   on a thread of its own while the game starts from the file's pages, and put in their place in one call (mremap
   holds the process's mappings while it moves the copy: a thread that runs there meanwhile waits for it, then runs
   the same bytes).

   Why: the executable's text is 740 MB, read from the game folder's file a 4 KB page at a time as the game first runs
   it. Under memory pressure (a 16 GB PC: the RX 580 lab, the game on a hard drive) the kernel drops those pages first,
   as page cache, and the game's threads stop on reading them back, for milliseconds each on a hard drive: frames of
   100-500 ms. The code a tour runs is spread over all of what the profile saw run, not the hot units alone (about 200
   MB of it present in one tour, against 65 MB of hot units), so all of it is moved. Anonymous memory is reclaimed after
   the page cache, to swap, and 2 MB pages take one TLB entry each for what took 512.

   The cost: that code's size in RAM (about 260 MB), held as the game's own memory instead of the page cache's, which
   holds most of the same pages while the game plays; the copy at the start. Below kMinRam of RAM, with transparent huge
   pages off, or when the markers are not around a sensible span (not a link in the builder's order), nothing is moved.
   HOS_CODE_HUGE=0: the code stays in the file's pages, as before. HOS_CODE_WARM (host/code_warm.c), which keeps the
   file's code pages in the page cache, reads only file mappings: the moved part is no longer one. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "code_huge.h"
#include <stdint.h>

#if defined(__linux__)
#include "../gpu/vk/compat/longshot_env.h"
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

void hos_log(const char *fmt, ...);   /* (hos_thread.c) */

/* (the end of the code that ran: code_huge_end.c) */
void longshot_code_ran_end(void);

static const uint64_t kMinRam = 12ull << 30;   /* (MemTotal; a 16 GB PC reports ~15 GB) */

/* (what was moved, for the crash record: read in a signal handler, so plain words) */
static volatile uintptr_t moved_lo, moved_hi, moved_base;

int hos_code_huge_at(uintptr_t pc, uint64_t *offset) {
    const uintptr_t lo = moved_lo, hi = moved_hi;
    if (!lo || pc < lo || pc >= hi) return 0;
    *offset = pc - moved_base;
    return 1;
}

typedef struct { uint64_t lo, hi, base; } TextSpan;

static int main_text(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    TextSpan *t = (TextSpan *)data;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X)) {
            t->lo = info->dlpi_addr + p->p_vaddr, t->hi = t->lo + p->p_memsz, t->base = info->dlpi_addr;
            return 1;
        }
    }
    return 1;   /* (the first object is the program: only it) */
}

/* the 2 MB pages wholly inside [begin, end), the code that ran, when it is a sensible span of the text
   [text_lo, text_hi): 1 and *lo, *hi; else 0 */
int hos_code_huge_span(uint64_t begin, uint64_t end, uint64_t text_lo, uint64_t text_hi, uint64_t *lo, uint64_t *hi) {
    const uint64_t huge = 2ull << 20;
    if (begin < text_lo || end > text_hi || end <= begin || end - begin > (1ull << 30)) return 0;
    *lo = (begin + huge - 1) & ~(huge - 1);
    *hi = end & ~(huge - 1);
    return *hi > *lo;
}

static int thp_off(void) {
    char s[128] = {0};
    FILE *f = fopen("/sys/kernel/mm/transparent_hugepage/enabled", "re");
    if (!f) return 1;
    const size_t n = fread(s, 1, sizeof s - 1, f);
    fclose(f);
    s[n] = 0;
    return strstr(s, "[never]") != NULL;
}

/* (kB of the mapping at lo that smaps counts as AnonHugePages) */
static uint64_t huge_kb(uint64_t lo) {
    FILE *f = fopen("/proc/self/smaps", "re");
    if (!f) return 0;
    char line[512];
    int in = 0;
    uint64_t kb = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        /* (a mapping's first line; its fields are "Name:") */
        if (sscanf(line, "%llx-%llx ", &a, &b) == 2) in = a == lo;
        else if (in && !strncmp(line, "AnonHugePages:", 14)) {
            kb = strtoull(line + 14, NULL, 10);
            break;
        }
    }
    fclose(f);
    return kb;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

void hos_code_huge_move(void) {
    if (!env_on_or("HOS_CODE_HUGE", 1)) {
        hos_log("code: the game's code stays in the executable file's pages (HOS_CODE_HUGE=0)");
        return;
    }
    const int forced = getenv("HOS_CODE_HUGE") != NULL;
    TextSpan t = {0, 0, 0};
    dl_iterate_phdr(main_text, &t);
    uint64_t lo, hi;
    const uint64_t begin = t.lo;   /* (the text's start: the call-graph sort's functions first) */
    const uint64_t end = (uint64_t)(uintptr_t)&longshot_code_ran_end;
    if (!hos_code_huge_span(begin, end, t.lo, t.hi, &lo, &hi)) {
        hos_log("code: no span of the code that ran to move to huge pages (the text from +%#llx to its marker at +%#llx: not a "
                "link in the builder's order)", (unsigned long long)(begin - t.base),
                (unsigned long long)(end - t.base));
        return;
    }
    struct sysinfo si;
    const uint64_t ram = sysinfo(&si) ? 0 : (uint64_t)si.totalram * si.mem_unit;
    if (!forced && ram < kMinRam) {
        hos_log("code: the game's code stays in the file's pages: %llu MB of RAM, under %llu "
                "(HOS_CODE_HUGE=1 moves it)",
                (unsigned long long)(ram >> 20), (unsigned long long)(kMinRam >> 20));
        return;
    }
    if (thp_off()) {
        hos_log("code: the game's code stays in the file's pages: transparent huge pages are off "
                "(/sys/kernel/mm/transparent_hugepage/enabled)");
        return;
    }
    const double t0 = now_ms();
    const size_t len = (size_t)(hi - lo), huge = 2u << 20;
    /* (a 2 MB-aligned stretch of fresh anonymous memory: the kernel's huge pages need it aligned) */
    char *raw = (char *)mmap(NULL, len + huge, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) {
        hos_log("code: the game's code stays in the file's pages: no %zu MB of memory to copy it to (%s)", len >> 20,
                strerror(errno));
        return;
    }
    char *copy = (char *)(((uintptr_t)raw + huge - 1) & ~(uintptr_t)(huge - 1));
    if (copy > raw) munmap(raw, (size_t)(copy - raw));
    munmap(copy + len, (size_t)(raw + huge - copy));   /* (the rest of the slack, after it: never empty) */
    madvise(copy, len, MADV_HUGEPAGE);
    madvise((void *)(uintptr_t)lo, len, MADV_SEQUENTIAL);   /* (one read of the file's pages, not one a fault) */
    memcpy(copy, (const void *)(uintptr_t)lo, len);
    madvise((void *)(uintptr_t)lo, len, MADV_NORMAL);
    const double t_copy = now_ms();
    const int collapsed = madvise(copy, len, MADV_COLLAPSE) == 0;   /* (what the faults could not get in 2 MB pages) */
    const double t_collapse = now_ms();
    if (mprotect(copy, len, PROT_READ | PROT_EXEC)) {
        hos_log("code: the game's code stays in the file's pages: its copy cannot be made executable (%s)",
                strerror(errno));
        munmap(copy, len);
        return;
    }
    /* (the copy takes the code's place in one call, the game's threads running beside it: one that faults on the
       range meanwhile waits for the mappings, then runs the same bytes from the copy) */
    if (mremap(copy, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(uintptr_t)lo) == MAP_FAILED) {
        hos_log("code: the game's code stays in the file's pages: it could not be moved (%s)", strerror(errno));
        munmap(copy, len);
        return;
    }
    moved_base = (uintptr_t)t.base, moved_hi = (uintptr_t)hi, moved_lo = (uintptr_t)lo;
    const uint64_t kb = huge_kb(lo);
    hos_log("code: %zu MB of the game's code that runs in play (text +%#llx to +%#llx) moved to anonymous memory, "
            "%llu MB of it in 2 MB pages%s, in %.0f ms (the copy %.0f, the collapse %.0f) (HOS_CODE_HUGE=0: left in "
            "the file's pages)", len >> 20, (unsigned long long)(lo - t.base), (unsigned long long)(hi - t.base),
            (unsigned long long)(kb >> 10), collapsed ? "" : " (MADV_COLLAPSE failed)", now_ms() - t0, t_copy - t0,
            t_collapse - t_copy);
}

static void *move_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "code huge");
    hos_code_huge_move();
    return NULL;
}

/* (on a thread of its own: the copy reads the code from the file, 0.5-1.5 s here when the page cache has let it go and
   seconds from a hard drive, while the game starts from the file's pages beside it; the move itself is one call) */
void hos_code_huge_start(void) {
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 << 10);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, move_thread, NULL)) hos_code_huge_move();
    pthread_attr_destroy(&a);
}
#else
int hos_code_huge_at(uintptr_t pc, uint64_t *offset) {
    (void)pc, (void)offset;
    return 0;
}
void hos_code_huge_move(void) {}
void hos_code_huge_start(void) {}
#endif
