/* The render arena (gpu/render/render_arena.h): the reserved range at RENDER_ARENA_BASE the host allocates recording copies,
   texture copies, the virtual pools' page tables and the early registrations from, so that every host pointer a record
   holds lies in the guest window or here (the renderer process plan's 6.5, phase 0c: still one process).

   Two ways to allocate:
   - render_arena_alloc: bytes for the session, never given back (the texture copies, the page tables). A bump of top.
   - render_arena_get / render_arena_put: power-of-two blocks on free lists, for the recording copies and the command
     buffers' segments, ~13,000 a frame. As nvn_native.c's pool_get did from the process heap: one SRW lock and a pop;
     only a class with nothing free bumps top. A class keeps at most RENDER_ARENA_KEEP bytes resident; a block put back
     past that has its pages after the first given back (MEM_RESET, madvise) and goes on the class's cold list, used
     after the warm one. NVN_NO_POOL=1: every block put back goes cold (the old "the heap" switch's nearest).

   Linux: the whole range mapped readable and writable at once, MAP_NORESERVE (pages made on first touch). Windows: reserved,
   then committed in RENDER_ARENA_STEP steps as top reaches them; top is published only once its pages are committed, so
   anything below top can be read. */
#include "hos.h"
#include "../gpu/render/render_arena.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#ifndef _WIN32
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#define RENDER_ARENA_STEP (4ull << 20)   /* (Windows) committed this much at a time */
#define RENDER_ARENA_KEEP (64ull << 20)  /* resident bytes a class keeps on its warm list */
#define RA_MIN 6                          /* 64 bytes */
#define RA_MAX 32                         /* 4 GiB: no recording is larger (stream_check.h kRecCopyMax) */

static volatile LONG reserved;   /* 1 reserved, -1 refused */
static SRWLOCK bump_lock = SRWLOCK_INIT;
static uint64_t bump_top = RENDER_ARENA_HEAD, committed;   /* (bump_lock) */

int render_arena_reserve(void) {
    if (reserved) return reserved > 0;
    AcquireSRWLockExclusive(&bump_lock);
    if (!reserved) {
        int ok;
#ifdef _WIN32
        /* (the renderer in its own process: a view of the builder's SEC_RESERVE section, which the renderer maps read-only
           at the same address; committed below as the reservation is, the commit the section's; host/rp_game.c) */
        int rp_game_map_arena(void *at, uint64_t size);
        void *p = rp_game_map_arena((void *)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_SIZE) >= 0
                      ? (void *)(uintptr_t)RENDER_ARENA_BASE
                      : VirtualAlloc((void *)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_SIZE, MEM_RESERVE, PAGE_NOACCESS);
        ok = p == (void *)(uintptr_t)RENDER_ARENA_BASE &&
             VirtualAlloc(p, RENDER_ARENA_HEAD, MEM_COMMIT, PAGE_READWRITE) == p;
        if (ok) committed = RENDER_ARENA_HEAD;
        else hos_log("mem: the render arena could not be reserved at %#llx (error %lu)",
                     (unsigned long long)RENDER_ARENA_BASE, GetLastError());
#else
        /* (the renderer in its own process: the builder's memfd, which it maps read-only at the same address;
           host/rp_game.c) */
        int rp_game_map_arena(void *at, uint64_t size);
        void *p = rp_game_map_arena((void *)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_SIZE) >= 0
                      ? (void *)(uintptr_t)RENDER_ARENA_BASE
                      : mmap((void *)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_SIZE, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
        ok = p == (void *)(uintptr_t)RENDER_ARENA_BASE;
        if (!ok) {
            const int err = errno;
            if (p != MAP_FAILED) munmap(p, RENDER_ARENA_SIZE);   /* (a kernel without MAP_FIXED_NOREPLACE placed it elsewhere) */
            hos_log("mem: the render arena could not be reserved at %#llx (errno %d)", (unsigned long long)RENDER_ARENA_BASE,
                    err);
        }
        committed = RENDER_ARENA_SIZE;
#endif
        if (ok) {
            RENDER_ARENA->magic = RENDER_ARENA_MAGIC;
            __atomic_store_n(&RENDER_ARENA->top, (uint64_t)RENDER_ARENA_HEAD, __ATOMIC_RELEASE);
            hos_log("mem: the render arena is at %#llx (%llu GB reserved)", (unsigned long long)RENDER_ARENA_BASE,
                    (unsigned long long)(RENDER_ARENA_SIZE >> 30));
        }
        InterlockedExchange(&reserved, ok ? 1 : -1);
    }
    ReleaseSRWLockExclusive(&bump_lock);
    return reserved > 0;
}

/* n bytes for the session (64-byte aligned; page-aligned from 4 KB up), zero. Never NULL: the arena full ends the run */
void *render_arena_alloc(size_t n, const char *what) {
    if (reserved <= 0 && !render_arena_reserve()) hos_fatal(NULL, "%s: no render arena", what);
    const uint64_t align = n >= 4096 ? 4096 : 64;
    AcquireSRWLockExclusive(&bump_lock);
    const uint64_t at = (bump_top + align - 1) & ~(align - 1);
    if (!n || n > RENDER_ARENA_SIZE - at) {
        ReleaseSRWLockExclusive(&bump_lock);
        hos_fatal(NULL, "%s: the render arena is full (%llu bytes asked, %llu used)", what, (unsigned long long)n,
                  (unsigned long long)bump_top);
    }
    const uint64_t end = at + n;
#ifdef _WIN32
    if (end > committed) {
        uint64_t want = (end + RENDER_ARENA_STEP - 1) & ~(RENDER_ARENA_STEP - 1);
        if (want > RENDER_ARENA_SIZE) want = RENDER_ARENA_SIZE;
        if (!VirtualAlloc((void *)(uintptr_t)(RENDER_ARENA_BASE + committed), want - committed, MEM_COMMIT, PAGE_READWRITE)) {
            const DWORD err = GetLastError();
            ReleaseSRWLockExclusive(&bump_lock);
            hos_fatal(NULL, "%s: the render arena's pages could not be committed (error %lu)", what, err);
        }
        committed = want;
    }
#endif
    bump_top = end;
    __atomic_store_n(&RENDER_ARENA->top, end, __ATOMIC_RELEASE);   /* (after the commit: below top is readable) */
    ReleaseSRWLockExclusive(&bump_lock);
    return (void *)(uintptr_t)(RENDER_ARENA_BASE + at);
}

/* ---- the free lists ---- */
static SRWLOCK list_lock = SRWLOCK_INIT;
static void *warm[RA_MAX + 1], *cold[RA_MAX + 1];
static uint64_t warm_bytes[RA_MAX + 1];
static int keep_none(void) {
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("NVN_NO_POOL");
        off = e && *e && strcmp(e, "0") != 0;
    }
    return off;
}
unsigned render_arena_class(size_t n) {
    unsigned c = RA_MIN;
    while (c <= RA_MAX && ((size_t)1 << c) < n) c++;
    return c;
}
/* a block of at least n bytes, its class in *cls (what render_arena_put takes back). Never NULL */
void *render_arena_get(size_t n, unsigned *cls, const char *what) {
    const unsigned c = render_arena_class(n);
    if (c > RA_MAX) hos_fatal(NULL, "%s: %llu bytes asked of the render arena", what, (unsigned long long)n);
    *cls = c;
    AcquireSRWLockExclusive(&list_lock);
    void *b = warm[c];
    if (b) {
        warm[c] = *(void **)b;
        warm_bytes[c] -= (uint64_t)1 << c;
    } else if ((b = cold[c]) != NULL) {
        cold[c] = *(void **)b;
    }
    ReleaseSRWLockExclusive(&list_lock);
    return b ? b : render_arena_alloc((size_t)1 << c, what);
}
/* the pages of a block past its first (which holds the list's link) given back; they read as zero when next touched */
static void discard_tail(void *b, unsigned cls) {
    if (cls <= 12) return;   /* (a block of a page or less: kept whole) */
    void *from = (uint8_t *)b + 4096;
    const SIZE_T n = ((SIZE_T)1 << cls) - 4096;
#ifdef _WIN32
    /* (a view of the renderer process's section: MEM_RESET there is [U] on real Windows, and nothing reads a reset page
       as zero on Windows in any case: a failure only keeps the pages) */
    VirtualAlloc(from, n, MEM_RESET, PAGE_READWRITE);
#else
    madvise(from, n, MADV_DONTNEED);
#endif
}
void render_arena_put(void *b, unsigned cls) {
    if (!b || cls < RA_MIN || cls > RA_MAX) return;
    AcquireSRWLockExclusive(&list_lock);
    const int keep = !keep_none() && warm_bytes[cls] + ((uint64_t)1 << cls) <= RENDER_ARENA_KEEP;
    if (keep) {
        *(void **)b = warm[cls];
        warm[cls] = b;
        warm_bytes[cls] += (uint64_t)1 << cls;
    }
    ReleaseSRWLockExclusive(&list_lock);
    if (keep) return;
    discard_tail(b, cls);   /* (outside the lock: a system call. The block is no one's until it is on the list) */
    AcquireSRWLockExclusive(&list_lock);
    *(void **)b = cold[cls];
    cold[cls] = b;
    ReleaseSRWLockExclusive(&list_lock);
}
