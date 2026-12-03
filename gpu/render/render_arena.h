/* The render arena (the renderer process plan's 6.5): one reserved range at a fixed address beside the guest window, from
   which the host allocates everything a recording points at that is not guest memory: the recording copies a submit hands
   the renderer, the texture copies (pins) the records name, the virtual pools' page tables, the registrations kept from
   before the renderer started. Every host pointer in a record then lies in the guest window or here, so the renderer can
   refuse any other, and a second process mapping the same range at the same address finds them unchanged.

   The range is reserved whole when the host starts (host/render_arena.c) and its pages are made as the allocator reaches
   them. The first page is this head: how far the allocator has reached (top, from the base), published only once the
   pages up to it are committed, and the virtual pools' table. Shared by the host (C) and the renderer (C++). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RENDER_ARENA_BASE 0x108100000000ULL   /* A64_HOST_BASE (0x100000000000) + the 512 GB guest window + 4 GB left
                                                  unmapped: a host overrun past the window faults, never writes here */
#define RENDER_ARENA_SIZE (64ULL << 30)       /* reserved, not committed: pages are made as they are reached */
#define RENDER_ARENA_HEAD (64ULL << 10)       /* the head below; allocations start after it */

/* A virtual pool's map: GPU addresses [gpu, gpu + size), size / 64 KiB pages; page[i] (uint64_t, guest address, 0
   unmapped) at page_off from the arena's base, run[i] (uint32_t: pages from i on contiguous in guest memory) at run_off.
   live: 0 once the pool is finalized (its entry stays: GPU ranges are never reused, and entries stay sorted by gpu). */
typedef struct { uint64_t gpu, size, page_off, run_off, live; } render_arena_vmap;
#define RENDER_ARENA_VMAPS 1600   /* (as many as fit in the head: a pool's range is never reused, so this many in a run) */

typedef struct {
    uint64_t magic;   /* RENDER_ARENA_MAGIC once reserved */
    uint64_t top;     /* bytes from the base handed out and committed (atomic; only grows) */
    /* the virtual pools' maps, read without a lock: gen is odd while the host changes them; a reader reads gen, then the
       entries and the pages they name, then gen again, and reads again if it changed or was odd. count only grows */
    uint64_t gen;
    uint64_t count;
    render_arena_vmap vmap[RENDER_ARENA_VMAPS];
} render_arena_head;
#define RENDER_ARENA_MAGIC 0x414e4552414e4552ull   /* "RENARENA" */

#ifdef __cplusplus
static_assert(sizeof(render_arena_head) <= RENDER_ARENA_HEAD, "the render arena's head fits its page");
#else
_Static_assert(sizeof(render_arena_head) <= RENDER_ARENA_HEAD, "the render arena's head fits its page");
#endif

#define RENDER_ARENA ((render_arena_head *)(uintptr_t)RENDER_ARENA_BASE)

/* Whether the n bytes at p lie wholly in what the arena has handed out (past its head, below its top): what a pointer
   taken from a record must satisfy before it is read, when it is not a guest address. Reads the head: only after the
   host reserved the arena (it does before the renderer starts). */
static inline int render_arena_holds(const void *p, size_t n) {
    const uint64_t q = (uint64_t)(uintptr_t)p, lo = RENDER_ARENA_BASE + RENDER_ARENA_HEAD;
    if (q < lo || q >= RENDER_ARENA_BASE + RENDER_ARENA_SIZE) return 0;
    const uint64_t top = __atomic_load_n(&RENDER_ARENA->top, __ATOMIC_ACQUIRE);
    const uint64_t hi = RENDER_ARENA_BASE + (top < RENDER_ARENA_SIZE ? top : RENDER_ARENA_SIZE);
    return q <= hi && n <= hi - q;
}

/* The host's side (host/render_arena.c) */
int render_arena_reserve(void);                                    /* at start: 0 when the range is taken */
void *render_arena_alloc(size_t n, const char *what);              /* zeroed bytes for the session */
unsigned render_arena_class(size_t n);                             /* the free lists' class of n bytes */
void *render_arena_get(size_t n, unsigned *cls, const char *what); /* a block of the class, from its free list */
void render_arena_put(void *b, unsigned cls);                      /* back to its free list */

#ifdef __cplusplus
}
#endif
