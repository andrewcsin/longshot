/* The render arena's virtual pools' table read without a lock (render_arena.h): GPU address -> guest address. One copy
   for both readers: the host (host/nvn_native.c nvn_gpu_guest, nvn_gpu_contiguous) and the renderer's own process
   (gpu/proc/rp_stub.c, MkwVkHost.gpu_ptr, gpu_guest, gpu_read and gpu_write answered there, the plan's R crossing), which
   maps the same arena read-only at the same address and cannot take the host's lock.

   A lookup reads the generation, the entry and its page, the generation again, and again from the start when it changed.
   Whatever the table holds, torn or hostile, a lookup answers only a guest address inside [system_base, space_end) whose
   whole 64 KiB page lies there, or 0. C only (a thread-local hint per thread).

   Every read is bounded: a generation left odd, or one that never stops moving, is what a writer that stopped in its
   change or a hostile one (a hijacked game, with the renderer in its own process) leaves. After RA_TRIES the lookup
   answers 0 and ra_gave_up is set for good (each translation unit its own): the renderer's side takes it as the game
   breaking the protocol and answers 0 at once from then on. The host's own writer holds the generation odd for
   microseconds; RA_TRIES is seconds of spinning. */
#pragma once
#include <stdint.h>

#include "render_arena.h"

#define RA_VPAGE 0x10000ull           /* NVN virtual mapping granularity (64 KiB) */
#define RA_VBASE 0x10000000000ull     /* virtual pools' GPU addresses start at 1 TB: past the 512 GB guest window */

static inline void ra_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

#ifndef RA_TRIES
#define RA_TRIES (1u << 26)
#endif
#define RA_GAVE_UP UINT64_MAX   /* (ra_read_begin: no even generation within RA_TRIES; odd, so never a read's) */
static int ra_gave_up;          /* (atomic) a read gave up: the table's writer broke the protocol */
static inline uint64_t ra_give_up(void) {
    __atomic_store_n(&ra_gave_up, 1, __ATOMIC_RELEASE);
    return RA_GAVE_UP;
}
/* the generation to read under (even), or RA_GAVE_UP: left odd past RA_TRIES, or given up before */
static inline uint64_t ra_read_begin(void) {
    if (__atomic_load_n(&ra_gave_up, __ATOMIC_ACQUIRE)) return RA_GAVE_UP;
    for (uint32_t i = 0; i < RA_TRIES; i++) {
        const uint64_t g = __atomic_load_n(&RENDER_ARENA->gen, __ATOMIC_ACQUIRE);
        if (!(g & 1)) return g;
        ra_relax();
    }
    return ra_give_up();
}
static inline int ra_read_changed(uint64_t g) {
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&RENDER_ARENA->gen, __ATOMIC_RELAXED) != g;
}
#define RA_LOAD(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
/* whether n bytes at off from the arena's base lie in what it handed out */
static inline int ra_in_arena(uint64_t off, uint64_t n) {
    const uint64_t top = __atomic_load_n(&RENDER_ARENA->top, __ATOMIC_ACQUIRE);
    return off >= RENDER_ARENA_HEAD && off <= top && n <= top - off;
}
/* (inside a read) the live map holding gpu, read once into *m, its arrays checked to lie in the arena; 0: none */
static inline int ra_vmap_entry(uint64_t gpu, render_arena_vmap *m) {
    static _Thread_local uint64_t last;   /* (the entry found last, + 1: most lookups ask the same pool again) */
    const render_arena_vmap *t = RENDER_ARENA->vmap;
    uint64_t n = __atomic_load_n(&RENDER_ARENA->count, __ATOMIC_ACQUIRE), i = last - 1;
    if (n > RENDER_ARENA_VMAPS) n = RENDER_ARENA_VMAPS;
    if (!(i < n && gpu - RA_LOAD(t[i].gpu) < RA_LOAD(t[i].size))) {
        uint64_t lo = 0, hi = n;   /* (the first entry past gpu) */
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2;
            if (RA_LOAD(t[mid].gpu) <= gpu) lo = mid + 1;
            else hi = mid;
        }
        if (!lo) return 0;
        last = i = lo, i--;
    }
    m->gpu = RA_LOAD(t[i].gpu), m->size = RA_LOAD(t[i].size), m->page_off = RA_LOAD(t[i].page_off);
    m->run_off = RA_LOAD(t[i].run_off), m->live = RA_LOAD(t[i].live);
    const uint64_t pages = m->size / RA_VPAGE;
    return m->live && gpu - m->gpu < m->size && !(m->size % RA_VPAGE) && pages && pages < RA_VBASE / RA_VPAGE &&
           ra_in_arena(m->page_off, pages * 8) && ra_in_arena(m->run_off, pages * 4);
}
#define RA_VMAP_PAGE(m, i) RA_LOAD(((const uint64_t *)(uintptr_t)(RENDER_ARENA_BASE + (m)->page_off))[i])
#define RA_VMAP_RUN(m, i) RA_LOAD(((const uint32_t *)(uintptr_t)(RENDER_ARENA_BASE + (m)->run_off))[i])
/* a guest page a map names, 0 unless the whole 64 KiB page lies in the guest window */
static inline uint64_t ra_guest_page(uint64_t p, uint64_t system_base, uint64_t space_end) {
    return p >= system_base && p < space_end && RA_VPAGE <= space_end - p && !(p % RA_VPAGE) ? p : 0;
}

/* GPU address -> guest address (0: unmapped). Under RA_VBASE a GPU address is the guest address. */
static inline uint64_t ra_gpu_guest(uint64_t gpu, uint64_t system_base, uint64_t space_end) {
    /* (mkw-recomp: nothing is mapped below the system region at 16 MB: a small address is an unbound buffer, which
       TOTK's fully committed 4 GB window read as zeros and MKW's sparse window faults on) */
    if (gpu < RA_VBASE) return gpu >= system_base && gpu < space_end ? gpu : 0;
    for (uint32_t tries = 0;; tries++) {
        const uint64_t g = tries < RA_TRIES ? ra_read_begin() : ra_give_up();
        if (g == RA_GAVE_UP) return 0;
        render_arena_vmap m = {0, 0, 0, 0, 0};
        uint64_t p = 0;
        if (ra_vmap_entry(gpu, &m)) p = RA_VMAP_PAGE(&m, (gpu - m.gpu) / RA_VPAGE);
        if (ra_read_changed(g)) continue;
        p = ra_guest_page(p, system_base, space_end);
        return p ? p + (gpu - m.gpu) % RA_VPAGE : 0;
    }
}
/* How many of the n bytes from gpu on are contiguous in guest memory (0: gpu unmapped) */
static inline uint64_t ra_gpu_contiguous(uint64_t gpu, uint64_t n, uint64_t system_base, uint64_t space_end) {
    if (gpu < RA_VBASE) {   /* (longshot: up to the guest window's end, not past it) */
        if (gpu < system_base || gpu >= space_end) return 0;
        return n < space_end - gpu ? n : space_end - gpu;
    }
    for (uint32_t tries = 0;; tries++) {
        const uint64_t g = tries < RA_TRIES ? ra_read_begin() : ra_give_up();
        if (g == RA_GAVE_UP) return 0;
        render_arena_vmap m = {0, 0, 0, 0, 0};
        uint64_t p = 0, run = 0, i = 0;
        if (ra_vmap_entry(gpu, &m)) {
            i = (gpu - m.gpu) / RA_VPAGE;
            p = RA_VMAP_PAGE(&m, i), run = RA_VMAP_RUN(&m, i);
        }
        if (ra_read_changed(g)) continue;
        p = ra_guest_page(p, system_base, space_end);
        if (!p || !run) return 0;
        const uint64_t room = (m.size / RA_VPAGE - i) < run ? m.size / RA_VPAGE - i : run;   /* (pages, inside the map) */
        const uint64_t in = (gpu - m.gpu) % RA_VPAGE, window = space_end - p;   /* (bytes to the window's end) */
        uint64_t have = room * RA_VPAGE;
        if (have > window) have = window;
        have -= in;
        return have < n ? have : n;
    }
}
