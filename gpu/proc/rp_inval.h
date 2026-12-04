/* (longshot) The slow invalidate answered in the game (the renderer's own process): what the game needs to decide, and
   the notes it leaves, shared in the control arena (rp_shared.h RP_INV_OFF). C and C++: the game's side
   (gpu/proc/rp_custom.c), the renderer's (gpu/vk/vk_memory.cpp, vk_replay.cpp) and the tests read this one header.

   An invalidate the in-process renderer would end with no wait and no work of its own (vk_replay.cpp invalidate: no
   texture the GPU wrote there, nothing a catch-up would settle, every page's newest write-back done) does
   only two things: it notes the CPU's read (memory_note_cpu_read: a followed binding written back from then on) and,
   for a page ever written back, the readback (memory_note_readback: the replay refreshes the page from guest memory
   for the work still queued, so a write-back cannot land over the CPU's answer). The game decides that here, from:

   - ok: the renderer allows it (invalidate_quick on, no readback diagnostics), and whether its replay runs on the render
     thread (RP_INV_ASYNC);
   - blocked: the renderer's stopped queues (blocked_n), stored where it changes; with the render thread, q_handed and
     q_done too: replay_behind is either (the jobs handed over and not done, or a queue stopped);
   - completed: the GPU's completed timeline value, the largest the renderer has read (it only grows);
   - wb: each page ever written back with its newest write-back value, stored as the renderer notes it (wb_pages_note,
     under its lock), an open-addressed table that only grows (wb_full: a page left out, which the game then asks for).

   and it leaves the two notes in a ring the renderer takes before anything reads them (memory_rb_refresh, the
   write-back plan): written by the game under one lock of its own, so a note is complete before any later one is,
   and before the invalidate returns, so before the CPU's answer. Anything else, or the ring full, asks the renderer.

   Everything here the game writes is hostile to the renderer: a note outside the guest window, or past 16 KB for a
   readback, is refused; the worst a game can do is make its own picture refresh or write back more. */
#ifndef RP_INVAL_H
#define RP_INVAL_H

#include <stdint.h>

#define RP_INV_NOTES 4096u              /* the notes' ring */
#define RP_INV_WB (1u << 16)            /* the write-back table's slots (a power of two) */
#define RP_INV_NOTE_READ 1u             /* memory_note_cpu_read */
#define RP_INV_NOTE_READBACK 2u         /* memory_note_readback */
#define RP_INV_FQ 256u                  /* the queues' fences */
#define RP_INV_OK 1u                    /* rp_inval.ok: the game may answer */
#define RP_INV_ASYNC 2u                 /* rp_inval.ok: the replay runs on the render thread */

typedef struct rp_inv_note {
    uint64_t guest;
    uint32_t size;
    uint32_t kind;   /* RP_INV_NOTE_* */
    uint64_t seq;    /* the note's place + 1, stored last: written */
} rp_inv_note;

typedef struct rp_inv_wb {
    uint32_t key;    /* the guest page + 1; 0: free */
    uint32_t pad_;
    uint64_t value;  /* its newest write-back value */
} rp_inv_wb;

typedef struct rp_inval {
    uint64_t ok, blocked, completed, wb_full;
    uint64_t note_head;   /* game: the next note's place (its lock) */
    uint64_t note_tail;   /* renderer: the next note to take */
    /* renderer, the render thread's replay (ok's RP_INV_ASYNC): the jobs handed to it and the jobs it has done, each
       stored as it moves (q_mu); behind while they differ, as replay_behind is */
    uint64_t q_handed, q_done;
    rp_inv_note notes[RP_INV_NOTES];
    rp_inv_wb wb[RP_INV_WB];
    /* renderer: nvn_fence_q answered in the game. fence_mode: 0 ask; 1 every queue's is fence() (the render thread);
       2 a queue's last submission's value from fq, fence() for a queue with none. fence_now: fence(), stored as each
       value is handed out (q_values), within the call that takes it. fq: (queue, value), stored where q_last is
       (sync_order_mu: its one writer), the value before the queue; fq_full: a queue left out, which the game asks for */
    uint64_t fence_mode, fence_now, fq_full, pad2_;
    struct { uint64_t queue, value; } fq[RP_INV_FQ];
} rp_inval;

static inline uint32_t rp_inv_slot(uint32_t key) { return (key * 0x9E3779B1u) >> (32 - 16); }

/* (renderer) a page's newest write-back value; 0 when the table is full (wb_full set) */
static inline void rp_inv_wb_set(rp_inval *s, uint64_t page, uint64_t value) {
    if (!s || page >= 0xffffffffull) return;
    const uint32_t key = (uint32_t)page + 1;
    for (uint32_t i = 0, at = rp_inv_slot(key); i < 64; i++, at = (at + 1) & (RP_INV_WB - 1)) {
        uint32_t k = __atomic_load_n(&s->wb[at].key, __ATOMIC_ACQUIRE);
        if (!k) {
            /* (the value first, then the key: a reader that finds the key reads a value at least this old's) */
            __atomic_store_n(&s->wb[at].value, value, __ATOMIC_RELAXED);
            uint32_t none = 0;
            if (__atomic_compare_exchange_n(&s->wb[at].key, &none, key, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) return;
            k = none;
        }
        if (k == key) {
            uint64_t v = __atomic_load_n(&s->wb[at].value, __ATOMIC_RELAXED);
            while (v < value && !__atomic_compare_exchange_n(&s->wb[at].value, &v, value, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            }
            return;
        }
    }
    __atomic_store_n(&s->wb_full, 1, __ATOMIC_RELEASE);
}
/* (game) a page's newest write-back value: 1 found, 0 not in the table */
static inline int rp_inv_wb_get(const rp_inval *s, uint64_t page, uint64_t *value) {
    if (page >= 0xffffffffull) return 0;
    const uint32_t key = (uint32_t)page + 1;
    for (uint32_t i = 0, at = rp_inv_slot(key); i < 64; i++, at = (at + 1) & (RP_INV_WB - 1)) {
        const uint32_t k = __atomic_load_n(&s->wb[at].key, __ATOMIC_ACQUIRE);
        if (!k) return 0;
        if (k == key) {
            *value = __atomic_load_n(&s->wb[at].value, __ATOMIC_ACQUIRE);
            return 1;
        }
    }
    return 0;
}
/* (game, under its notes' lock) a note: 0 when the ring is full (the renderer then asked to do it) */
static inline int rp_inv_note_put(rp_inval *s, uint64_t guest, uint32_t size, uint32_t kind) {
    const uint64_t h = __atomic_load_n(&s->note_head, __ATOMIC_RELAXED);
    if (h - __atomic_load_n(&s->note_tail, __ATOMIC_ACQUIRE) >= RP_INV_NOTES) return 0;
    rp_inv_note *n = &s->notes[h % RP_INV_NOTES];
    __atomic_store_n(&n->guest, guest, __ATOMIC_RELAXED);
    __atomic_store_n(&n->size, size, __ATOMIC_RELAXED);
    __atomic_store_n(&n->kind, kind, __ATOMIC_RELAXED);
    __atomic_store_n(&n->seq, h + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s->note_head, h + 1, __ATOMIC_RELEASE);
    return 1;
}
/* (renderer, one taker at a time) the notes written since the last take, in order, each handed to `take` as it was
   written (the caller checks it: hostile). A head the game moved past the ring, or a note not written where the head
   says, ends the take: what is behind it waits for the next one. The count taken */
static inline uint64_t rp_inv_note_take(rp_inval *s, void (*take)(void *ctx, uint64_t guest, uint32_t size, uint32_t kind),
                                        void *ctx) {
    uint64_t t = __atomic_load_n(&s->note_tail, __ATOMIC_RELAXED), got = 0;
    const uint64_t h = __atomic_load_n(&s->note_head, __ATOMIC_ACQUIRE);
    if (h - t > RP_INV_NOTES) return 0;   /* (a head no game of ours writes) */
    for (; t < h; t++, got++) {
        rp_inv_note *n = &s->notes[t % RP_INV_NOTES];
        if (__atomic_load_n(&n->seq, __ATOMIC_ACQUIRE) != t + 1) break;
        const uint64_t g = __atomic_load_n(&n->guest, __ATOMIC_RELAXED);
        const uint32_t z = __atomic_load_n(&n->size, __ATOMIC_RELAXED), k = __atomic_load_n(&n->kind, __ATOMIC_RELAXED);
        /* (read again: a note rewritten while read, by a game past the ring, is left for the next take) */
        if (__atomic_load_n(&n->seq, __ATOMIC_ACQUIRE) != t + 1) break;
        take(ctx, g, z, k);
    }
    __atomic_store_n(&s->note_tail, t, __ATOMIC_RELEASE);
    return got;
}

/* (renderer, one writer) a queue's last submission's value */
static inline void rp_inv_fq_set(rp_inval *s, uint64_t queue, uint64_t value) {
    if (!s || !queue) return;
    for (uint32_t i = 0, at = (uint32_t)((queue * 0x9E3779B97F4A7C15ull) >> 56); i < RP_INV_FQ; i++, at = (at + 1) % RP_INV_FQ) {
        const uint64_t q = __atomic_load_n(&s->fq[at].queue, __ATOMIC_ACQUIRE);
        if (q == queue || !q) {
            __atomic_store_n(&s->fq[at].value, value, __ATOMIC_RELEASE);
            if (!q) __atomic_store_n(&s->fq[at].queue, queue, __ATOMIC_RELEASE);
            return;
        }
    }
    __atomic_store_n(&s->fq_full, 1, __ATOMIC_RELEASE);
}
/* (game) a queue's value: 1 found, 0 none there */
static inline int rp_inv_fq_get(const rp_inval *s, uint64_t queue, uint64_t *value) {
    for (uint32_t i = 0, at = (uint32_t)((queue * 0x9E3779B97F4A7C15ull) >> 56); i < RP_INV_FQ; i++, at = (at + 1) % RP_INV_FQ) {
        const uint64_t q = __atomic_load_n(&s->fq[at].queue, __ATOMIC_ACQUIRE);
        if (!q) return 0;
        if (q == queue) {
            *value = __atomic_load_n(&s->fq[at].value, __ATOMIC_ACQUIRE);
            return 1;
        }
    }
    return 0;
}

#endif
