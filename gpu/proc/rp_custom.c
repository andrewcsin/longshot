/* The renderer process split, phase 3: the members the generator leaves to hand (rp_custom.h), and each side's way in.
   Included after rp_calls_gen.c in the side's one translation unit (its static proxies are called from here). */
#include "rp_custom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../render/render_arena_lookup.h"
#include "rp_rec_copy.h"
#include "rp_font_pack.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

#define RP_SYSTEM_BASE 0x01000000ull   /* host/hos.h HOS_SYSTEM_BASE: nothing of the guest's below it */

#ifndef RP_CUSTOM_ONCE
#define RP_CUSTOM_ONCE

/* (a sequence lock's reader: tries while the writer is in its copy, microseconds, before it asks instead) */
#define SEQ_TRIES 4096
static inline void seq_pause(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}
static void log_stderr(const char *line) { fprintf(stderr, "%s\n", line); }
void (*rpx_log_fn)(const char *line) = log_stderr;

static void rpx_say(const char *fmt, const char *a, const char *b) {
    char line[256];
    snprintf(line, sizeof line, fmt, a, b);
    rpx_log_fn(line);
}

/* which side this process is, for what it says: 0 the game, 1 the renderer */
static int rpx_side;
/* the renderer's process ends at once when the game is gone (rp_stub.c): nothing it does then can matter, and the
   renderer's threads would go on calling a peer that is no more (a shader compile, then a fault, in run 2) */
static int rpx_exit_when_gone;

static int64_t mono_ns(void) {
#ifdef _WIN32
    return (int64_t)GetTickCount64() * 1000000;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}
/* every 5 s, the calls this side made the most since the last report (the round trips that cost frame time) */
static void counts_report(void) {
    static uint64_t last[RPX_COUNTED];
    static int64_t next;
    static int busy;
    const int64_t now = mono_ns();
    if (now < __atomic_load_n(&next, __ATOMIC_RELAXED) || __atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) return;
    if (now >= next) {
        const int first = next == 0;
        next = now + 5000000000ll;
        uint64_t d[RPX_COUNTED];
        uint64_t total = 0;
        for (int i = 0; i < RPX_COUNTED; i++) {
            const uint64_t v = __atomic_load_n(&rpx_counts[i], __ATOMIC_RELAXED);
            d[i] = v - last[i], last[i] = v, total += d[i];
        }
        if (!first && total) {
            char line[700];
            int n = snprintf(line, sizeof line, "rp: calls made in 5 s: %llu; most:", (unsigned long long)total);
            for (int k = 0; k < 10 && n < (int)sizeof line - 60; k++) {
                int best = -1;
                for (int i = 0; i < RPX_COUNTED; i++)
                    if (d[i] && (best < 0 || d[i] > d[best])) best = i;
                if (best < 0) break;
                const uint32_t nn = rpx_side ? RP_CBS : RP_OPS;
                const char *name = (uint32_t)best < nn ? (rpx_side ? rp_cb_names[best] : rp_op_names[best]) : NULL;
                if (!name) name = "?";
                n += snprintf(line + n, sizeof line - (size_t)n, " %s %llu", name, (unsigned long long)d[best]);
                d[best] = 0;
            }
            rpx_log_fn(line);
        }
        /* (diagnosis) the time in them: made (wall us in 5 s / count), and served (handler us / count) */
        static uint64_t lc[RPX_COUNTED], ls[RPX_COUNTED], ln[RPX_COUNTED], lk[RPX_COUNTED];
        uint64_t dc[RPX_COUNTED], ds[RPX_COUNTED], dn[RPX_COUNTED], dk[RPX_COUNTED];
        for (int i = 0; i < RPX_COUNTED; i++) {
            const uint64_t c = __atomic_load_n(&rpx_call_ns[i], __ATOMIC_RELAXED), sv = __atomic_load_n(&rpx_serve_ns[i], __ATOMIC_RELAXED),
                           n2 = __atomic_load_n(&rpx_served[i], __ATOMIC_RELAXED), k = __atomic_load_n(&rpx_counts[i], __ATOMIC_RELAXED);
            dc[i] = c - lc[i], lc[i] = c, ds[i] = sv - ls[i], ls[i] = sv, dn[i] = n2 - ln[i], ln[i] = n2, dk[i] = k - lk[i], lk[i] = k;
        }
        static uint64_t lsl[3];
        uint64_t dsl[3];
        for (int i = 0; i < 3; i++) {
            const uint64_t v = __atomic_load_n(&rp_sleeps[i], __ATOMIC_RELAXED);
            dsl[i] = v - lsl[i], lsl[i] = v;
        }
        if (!first) {
            char sl[160];
            snprintf(sl, sizeof sl, "rp: sleeps in 5 s: for an answer %llu, a twin for a call %llu, the door %llu",
                     (unsigned long long)dsl[0], (unsigned long long)dsl[1], (unsigned long long)dsl[2]);
            rpx_log_fn(sl);
            for (int pass = 0; pass < 2; pass++) {
                uint64_t *t = pass ? ds : dc, *cnt = pass ? dn : dk;
                const int names_cb = pass ? !rpx_side : rpx_side;
                char line[900];
                int n = snprintf(line, sizeof line, "rp: %s us in 5 s:", pass ? "served" : "calls made");
                for (int k = 0; k < 12 && n < (int)sizeof line - 60; k++) {
                    int best = -1;
                    for (int i = 0; i < RPX_COUNTED; i++)
                        if (t[i] && (best < 0 || t[i] > t[best])) best = i;
                    if (best < 0) break;
                    const uint32_t nn = names_cb ? RP_CBS : RP_OPS;
                    const char *name = (uint32_t)best < nn ? (names_cb ? rp_cb_names[best] : rp_op_names[best]) : NULL;
                    if (!name) name = "?";
                    n += snprintf(line + n, sizeof line - (size_t)n, " %s %llu/%llu", name, (unsigned long long)(t[best] / 1000),
                                  (unsigned long long)cnt[best]);
                    t[best] = 0;
                }
                rpx_log_fn(line);
            }
        }
    }
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}

void rpx_failed(const char *what, int status) {
    /* (once a member and status: a renderer gone makes every later call fail) */
    static const char *said[64];
    static int n_said;
    if (status == RP_E_GONE && rpx_side && rpx_exit_when_gone) {   /* (said once by whichever call found it first) */
        static int told;
        if (!__atomic_exchange_n(&told, 1, __ATOMIC_ACQ_REL)) rpx_say("rp: %s: the game is gone%s: this process ends", what, "");
        fflush(stderr);
        _exit(0);
    }
    for (int i = 0; i < n_said && i < 64; i++)
        if (said[i] == what) return;
    if (n_said < 64) said[n_said++] = what;
    if (status == RP_E_GONE && rpx_side) {
        rpx_say("rp: %s: the game is gone%s: this process ends", what, "");
        if (rpx_exit_when_gone) {
            fflush(stderr);
            _exit(0);
        }
    } else if (status == RP_E_GONE)
        rpx_say("rp: %s: the renderer's process is gone: the run ends (the builder ends it; the crash window names the "
                "renderer)", what, "");
    else
        rpx_say("rp: %s failed: %s", what, rp_error_name(status));
}

static uint64_t atomic_max(uint64_t *p, uint64_t v) {
    uint64_t cur = __atomic_load_n(p, __ATOMIC_RELAXED);
    while (v > cur && !__atomic_compare_exchange_n(p, &cur, v, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    return v > cur ? v : cur;
}

#define PAGES_MAX (1u << 27)   /* (pages of 4 KB in a 512 GB window) */

/* The INIT payload's words (the game's start information for the renderer's process) */
enum { INIT_VERSION, INIT_GUEST, INIT_GUEST_SIZE, INIT_TICKS, INIT_NOW, INIT_TICK_HZ, INIT_CPUS, INIT_AB, INIT_WORDS };

#endif /* RP_CUSTOM_ONCE */

/* =================================================================================================================== */
#ifdef RP_GEN_GAME

rp_endpoint *rp_g_ep;
const MkwVkHost *rp_g_host;
uint64_t (*rp_game_texels_size)(const nvn_tex *t, const NVNcopyRegion *r, uint64_t row, uint64_t img);
static rp_state *g_state;

/* ---- the one-way calls (crossing A): one queue in the game's order, sent before its next call from any thread ---- */
#ifdef _WIN32
static SRWLOCK post_lock = SRWLOCK_INIT;
#define POST_LOCK() AcquireSRWLockExclusive(&post_lock)
#define POST_UNLOCK() ReleaseSRWLockExclusive(&post_lock)
#else
static pthread_mutex_t post_lock;
static pthread_once_t post_once = PTHREAD_ONCE_INIT;
static void post_make(void) {   /* (recursive: a callback the renderer makes inside a batch may post again) */
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&post_lock, &a);
}
#define POST_LOCK() (pthread_once(&post_once, post_make), pthread_mutex_lock(&post_lock))
#define POST_UNLOCK() pthread_mutex_unlock(&post_lock)
#endif
static rp_wr post_q;          /* entries: the op, then its payload as bytes (post_lock) */
static uint64_t post_n;       /* entries in it (atomic reads without the lock) */
static _Thread_local int t_flushing;
#define POST_FLUSH_AT (1u << 20)

void rpx_post(uint32_t op, const rp_wr *payload) {
    if (!rp_g_ep) return;
    if (payload->bad) {
        rpx_failed(op < RP_OPS && rp_op_names[op] ? rp_op_names[op] : "a one-way call", RP_E_TOO_BIG);
        return;
    }
    POST_LOCK();
    rp_wr_u64(&post_q, op);
    rp_wr_bytes(&post_q, payload->len ? (const void *)payload->p : (const void *)"", payload->len);
    __atomic_add_fetch(&post_n, 1, __ATOMIC_RELEASE);
    const int big = post_q.len >= POST_FLUSH_AT;
    POST_UNLOCK();
    if (big) rp_game_flush();
}

/* The queue carried on the game's next call, whatever the thread (rpx_take_batch, rp_marshal.c call_at): taken whole and
   numbered under the lock, so the renderer runs the batches in the order they were made (rpx_attached waits for the
   ones before), and a call runs after every batch numbered before it. What a callback inside a batch posts goes in the
   next one. rp_game_flush: an empty call carrying it, when the queue grows large */
static uint64_t post_seq;   /* (the newest batch's number; post_lock to move on, atomic to read) */
static uint64_t take_batch(rp_endpoint *ep, rp_wr *batch, uint64_t *newest) {
    if (ep != rp_g_ep || !__atomic_load_n(&post_n, __ATOMIC_ACQUIRE)) {
        *newest = __atomic_load_n(&post_seq, __ATOMIC_ACQUIRE);
        return 0;
    }
    POST_LOCK();
    uint64_t seq = 0;
    if (post_n) {
        *batch = post_q;
        rp_wr_init(&post_q);
        __atomic_store_n(&post_n, 0, __ATOMIC_RELEASE);
        seq = __atomic_add_fetch(&post_seq, 1, __ATOMIC_ACQ_REL);
    }
    *newest = __atomic_load_n(&post_seq, __ATOMIC_ACQUIRE);
    POST_UNLOCK();
    return seq;
}
void rp_game_flush(void) {
    if (!rp_g_ep || t_flushing || !__atomic_load_n(&post_n, __ATOMIC_ACQUIRE)) return;
    t_flushing = 1;
    rp_game_before_call();   /* (the shared state published first, as before any call: the batch's ops read it) */
    rp_wr none;
    rp_wr_init(&none);
    rp_rd a;
    const int st = rpx_call(rp_g_ep, RP_OP_BATCH, NULL, &none, &a);
    if (st) rpx_failed("the one-way calls' batch", st);
    t_flushing = 0;
}

/* ---- nvn_invalidate_quick answered here (vk_replay.cpp invalidate_quick, the same rule): no live texture's storage
   (tex_pages, kept here from the game's own texture_created and texture_released, as the renderer keeps it from them), no
   page ever written back, none in a binding write-back learning followed, no texture the GPU wrote ever listed (the
   renderer's marks, copied into the control arena as it sets them: RP_QMARKS_OFF). Anything else, or the renderer not
   letting it (quick_local), asks the renderer ---- */
#define TP_FOLLOWED (1ull << 39)
#define TP_CHUNK (1ull << 20)
static uint16_t *tp_chunks[(TP_FOLLOWED >> 12) / TP_CHUNK];   /* (atomic pointers; counts a page, atomic) */
static void tp_add(const nvn_tex *t, int d) {
    if (!t || !t->gpu || t->gpu >= TP_FOLLOWED || !t->L.size) return;
    const uint64_t p0 = t->gpu >> 12, end = (t->gpu + t->L.size - 1) >> 12;
    const uint64_t p1 = end < (TP_FOLLOWED >> 12) - 1 ? end : (TP_FOLLOWED >> 12) - 1;
    for (uint64_t p = p0; p <= p1; p++) {
        uint16_t **slot = &tp_chunks[p / TP_CHUNK];
        uint16_t *c = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
        if (!c) {
            uint16_t *n = (uint16_t *)calloc(TP_CHUNK, sizeof(uint16_t));
            if (!n) return;
            uint16_t *want = NULL;
            if (__atomic_compare_exchange_n(slot, &want, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) c = n;
            else free(n), c = want;
        }
        uint16_t *v = &c[p % TP_CHUNK];
        if (d > 0) __atomic_add_fetch(v, 1, __ATOMIC_RELAXED);
        else if (__atomic_load_n(v, __ATOMIC_RELAXED)) __atomic_sub_fetch(v, 1, __ATOMIC_RELAXED);
    }
}
static int tp_any(uint64_t gpu, uint64_t size) {
    const uint64_t p0 = gpu >> 12, end = (gpu + size - 1) >> 12;
    const uint64_t p1 = end < (TP_FOLLOWED >> 12) - 1 ? end : (TP_FOLLOWED >> 12) - 1;
    for (uint64_t p = p0; p <= p1; p++) {
        const uint16_t *c = __atomic_load_n(&tp_chunks[p / TP_CHUNK], __ATOMIC_ACQUIRE);
        if (!c) {
            p = (p / TP_CHUNK + 1) * TP_CHUNK - 1;
            continue;
        }
        if (__atomic_load_n(&c[p % TP_CHUNK], __ATOMIC_RELAXED)) return 1;
    }
    return 0;
}
/* whether any of pages first..last is marked in a copy (pages past it: never marked) */
static int qmark_any(const uint64_t *bits, uint64_t first, uint64_t last) {
    const uint64_t pages = (uint64_t)RP_QMARK_BYTES * 8;
    if (last >= pages) last = pages - 1;
    for (uint64_t p = first; p <= last && p < pages;) {
        const uint64_t in = p % 64, end = last - p < 63 - in ? last : p + (63 - in);
        const uint64_t hi = end - p + in;
        const uint64_t m = (hi == 63 ? ~0ull : (2ull << hi) - 1) & ~((1ull << in) - 1);
        if (__atomic_load_n(&bits[p / 64], __ATOMIC_ACQUIRE) & m) return 1;
        p = end + 1;
    }
    return 0;
}
static const uint64_t *g_qmarks;   /* the three copies, RP_QMARKS_OFF */
static rp_inval *g_inv;            /* the slow invalidate's state and notes, RP_INV_OFF (rp_inval.h) */
extern int (*rp_game_ranges_fn)(uint64_t (*out)[2], int max);   /* (below: set by host/rp_game.c) */
uint64_t rp_game_dirty_delta, rp_game_dirty_lo, rp_game_dirty_hi;   /* (set by host/rp_game.c rp_game_map_dirty) */

/* 1: answered here, nothing to wait for (as the renderer would say); 0: not known here */
/* Why the game could not answer (RPQ_*): logged once a reason (rp: ... asks the renderer) */
enum { RPQ_OFF, RPQ_RANGE, RPQ_TEX, RPQ_GPU_WROTE, RPQ_NO_GUEST, RPQ_WB, RPQ_FOLLOWED, RPQ_N };
static int quick_why(uint64_t gpu, uint64_t size) {
    if (!g_state || !g_qmarks || !__atomic_load_n(&g_state->quick_local, __ATOMIC_ACQUIRE)) return RPQ_OFF;
    if (!size) return -1;
    if (gpu >= TP_FOLLOWED || size > TP_FOLLOWED - gpu) return RPQ_RANGE;
    if (tp_any(gpu, size)) return RPQ_TEX;
    const uint64_t words = RP_QMARK_BYTES / 8;
    if (qmark_any(g_qmarks + 2 * words, gpu >> 12, (gpu + size - 1) >> 12)) return RPQ_GPU_WROTE;
    if (!rp_g_host->gpu_guest) return RPQ_NO_GUEST;
    const uint64_t g = rp_g_host->gpu_guest(gpu);
    if (!g) return RPQ_NO_GUEST;
    if (qmark_any(g_qmarks, g >> 12, (g + size - 1) >> 12)) return RPQ_WB;
    if (qmark_any(g_qmarks + words, g >> 12, (g + size - 1) >> 12)) return RPQ_FOLLOWED;
    return -1;
}
static int quick_here(uint64_t gpu, uint64_t size) {
    static const char *const why_text[RPQ_N] = {
        "off (the renderer published no marks: mkwvk_marks_mirror said no)", "past 512 GB", "a live texture's storage",
        "a texture the GPU wrote", "no guest address", "a page written back", "a followed binding's note"};
    static uint32_t told;
    const int why = quick_why(gpu, size);
    if (why < 0) return 1;
    if (!(__atomic_fetch_or(&told, 1u << why, __ATOMIC_RELAXED) & (1u << why))) {
        char line[200];
        snprintf(line, sizeof line, "rp: invalidate_quick %#llx +%#llx goes the slow way: %s (once a reason)",
                 (unsigned long long)gpu, (unsigned long long)size, why_text[why]);
        rpx_log_fn(line);
    }
    return 0;
}
/* 1 kept; 0 not, said here when the game's view is enough: its marks only grow and its texture pages are as new as the
   renderer's (the game's texture_created and _released reach the renderer after it counts them), so whatever it sees
   there the renderer sees too, and the answer is the slow way. Asked only with the marks not published, or no guest
   address for the range (there the renderer may know better) */
int rpw_nvn_invalidate_quick(uint64_t gpu, uint64_t size) {
    if (quick_here(gpu, size)) return 1;
    const int why = quick_why(gpu, size);
    return why == RPQ_OFF || why == RPQ_NO_GUEST ? rpx_nvn_invalidate_quick(gpu, size) : 0;
}
/* ---- the slow invalidate answered here (rp_inval.h): vk_replay.cpp invalidate, when it would neither wait nor act:
   no texture the GPU ever wrote in the range, no stopped queue a catch-up would settle where a texture's storage or a
   page written back is, and each page written back done (its newest write-back value at most the GPU's completed
   one). Then its two notes, left in the ring before this returns (so before the CPU's answer): the read, where a
   binding is followed, and the readback, where a page was written back. Anything else asks the renderer ---- */
enum { RPI_OFF, RPI_RANGE, RPI_NO_GUEST, RPI_GPU_WROTE, RPI_TEX_STOPPED, RPI_WB_STOPPED, RPI_WB_UNKNOWN, RPI_WB_PENDING,
       RPI_RING, RPI_N };
#ifdef _WIN32
static SRWLOCK inv_note_lock = SRWLOCK_INIT;
#define INV_LOCK() AcquireSRWLockExclusive(&inv_note_lock)
#define INV_UNLOCK() ReleaseSRWLockExclusive(&inv_note_lock)
#else
static pthread_mutex_t inv_note_lock = PTHREAD_MUTEX_INITIALIZER;
#define INV_LOCK() pthread_mutex_lock(&inv_note_lock)
#define INV_UNLOCK() pthread_mutex_unlock(&inv_note_lock)
#endif
static uint64_t inv_local_n, inv_asked_n;
static int inv_why(uint64_t gpu, uint64_t size, uint64_t *guest, int *ever, int *followed) {
    const uint64_t ok = g_inv ? __atomic_load_n(&g_inv->ok, __ATOMIC_ACQUIRE) : 0;
    if (!g_qmarks || !(ok & RP_INV_OK) ||
        !__atomic_load_n(&g_state->quick_local, __ATOMIC_ACQUIRE))
        return RPI_OFF;
    if (!size || gpu >= TP_FOLLOWED || size > TP_FOLLOWED - gpu || size > (1u << 20)) return RPI_RANGE;
    const uint64_t words = RP_QMARK_BYTES / 8;
    if (qmark_any(g_qmarks + 2 * words, gpu >> 12, (gpu + size - 1) >> 12)) return RPI_GPU_WROTE;
    if (!rp_g_host->gpu_guest) return RPI_NO_GUEST;
    const uint64_t g = rp_g_host->gpu_guest(gpu);
    if (!g) return RPI_NO_GUEST;
    const uint64_t first = g >> 12, last = (g + size - 1) >> 12;
    /* (replay_behind as the renderer last stored it: a queue stopped, or with the render thread a job handed over and
       not done. Both are stored within the call that makes them, so before it returned to the game) */
    const int stopped = __atomic_load_n(&g_inv->blocked, __ATOMIC_ACQUIRE) != 0;
    const int async = (ok & RP_INV_ASYNC) != 0;
    const int behind = stopped || (async && __atomic_load_n(&g_inv->q_done, __ATOMIC_ACQUIRE) !=
                                                __atomic_load_n(&g_inv->q_handed, __ATOMIC_ACQUIRE));
    /* (a texture's storage: invalidate catches the replay up first when it is behind, settling the stopped work, or on
       the render thread waiting for what was handed over) */
    if (behind && tp_any(gpu, size)) return RPI_TEX_STOPPED;
    *guest = g, *ever = qmark_any(g_qmarks, first, last), *followed = qmark_any(g_qmarks + words, first, last);
    if (*ever) {
        /* (a page written back: the submitting thread's replay settles stopped work first; the render thread's forces
           nothing (the game is a frame ahead by design: it reads what has been written back so far, and the work still
           queued refreshes the page from guest memory after the CPU's answer, the readback note) */
        if (stopped && !async) return RPI_WB_STOPPED;
        const uint64_t done = __atomic_load_n(&g_inv->completed, __ATOMIC_ACQUIRE);
        for (uint64_t p = first; p <= last; p++) {
            if (!qmark_any(g_qmarks, p, p)) continue;
            uint64_t v = 0;
            if (!rp_inv_wb_get(g_inv, p, &v)) return RPI_WB_UNKNOWN;
            if (v > done) return RPI_WB_PENDING;
        }
    }
    return -1;
}
void rpw_nvn_invalidate(uint64_t gpu, uint64_t size) {
    static const char *const text[RPI_N] = {
        "off (the renderer did not allow it: rp: line at its start)", "past 512 GB, or over 1 MB", "no guest address",
        "a texture the GPU wrote", "a texture's storage with the replay behind", "a page written back with a queue stopped",
        "a page written back the renderer's table does not hold", "a write-back not done yet", "the notes' ring full"};
    static uint32_t told;
    uint64_t guest = 0;
    int ever = 0, followed = 0;
    int why = inv_why(gpu, size, &guest, &ever, &followed);
    if (why < 0) {
        INV_LOCK();
        const uint32_t kind = (followed ? RP_INV_NOTE_READ : 0) | (ever && size <= 0x4000 ? RP_INV_NOTE_READBACK : 0);
        const int put = !kind || rp_inv_note_put(g_inv, guest, (uint32_t)size, kind);
        INV_UNLOCK();
        if (put) {
            __atomic_add_fetch(&inv_local_n, 1, __ATOMIC_RELAXED);
            return;
        }
        why = RPI_RING;
    }
    __atomic_add_fetch(&inv_asked_n, 1, __ATOMIC_RELAXED);
    if (!(__atomic_fetch_or(&told, 1u << why, __ATOMIC_RELAXED) & (1u << why))) {
        char line[200];
        snprintf(line, sizeof line, "rp: an invalidate %#llx +%#llx asks the renderer: %s (once a reason)",
                 (unsigned long long)gpu, (unsigned long long)size, text[why]);
        rpx_log_fn(line);
    }
    rpx_nvn_invalidate(gpu, size);
}
/* nvn_fence_q read where the renderer stores it (rp_inval.h fence_mode, fence_now, fq): set within the submit that hands
   the value out, so before it returned to the game */
uint64_t rpw_nvn_fence_q(uint64_t queue) {
    const uint64_t mode = g_inv ? __atomic_load_n(&g_inv->fence_mode, __ATOMIC_ACQUIRE) : 0;
    if (mode == 1 || (mode == 2 && !queue)) return __atomic_load_n(&g_inv->fence_now, __ATOMIC_ACQUIRE);
    if (mode == 2) {
        uint64_t v = 0;
        if (rp_inv_fq_get(g_inv, queue, &v)) return v;
        if (!__atomic_load_n(&g_inv->fq_full, __ATOMIC_ACQUIRE)) return __atomic_load_n(&g_inv->fence_now, __ATOMIC_ACQUIRE);
    }
    return rpx_nvn_fence_q(queue);
}
/* nvn_event_signal one-way (carried on the game's next call from any thread, before it) when the submitting thread's
   replay has no queue stopped: the signal is then only kept for the submits after it (event_signal_queued), all of
   which are calls that carry it first. A queue stopped (which the signal may let on), or the render thread (which
   captures at a signal a stopped wait meets), asks */
void rpw_nvn_event_signal(uint64_t gpu, uint32_t value) {
    const uint64_t ok = g_inv ? __atomic_load_n(&g_inv->ok, __ATOMIC_ACQUIRE) : 0;
    if ((ok & RP_INV_OK) && !(ok & RP_INV_ASYNC) && !__atomic_load_n(&g_inv->blocked, __ATOMIC_ACQUIRE)) {
        rp_wr w;
        rp_wr_init(&w);
        rp_wr_u64(&w, gpu);
        rp_wr_u64(&w, value);
        rpx_post(RP_OP_EVENT_SIGNAL_A, &w);
        rp_wr_free(&w);
        return;
    }
    rpx_nvn_event_signal(gpu, value);
}
void rpw_nvn_texture_created(const nvn_tex *t) {
    tp_add(t, +1);
    rpx_nvn_texture_created(t);
}
void rpw_nvn_texture_released(const nvn_tex *t) {
    tp_add(t, -1);
    rpx_nvn_texture_released(t);
}

void rp_game_note_text(void) {
    if (g_state) __atomic_add_fetch(&g_state->text_seq, 1, __ATOMIC_RELEASE);
}
void rp_game_note_key(unsigned key, int bits) {
    if (g_state && key < 256) __atomic_fetch_or(&g_state->key_press[key], (uint8_t)bits, __ATOMIC_RELEASE);
}

/* ---- the marks the renderer's writes leave (MkwVkHost.mark_written): taken from the state page's ring ---- */
#ifdef _WIN32
static SRWLOCK drain_lock = SRWLOCK_INIT;
#define DRAIN_LOCK() AcquireSRWLockExclusive(&drain_lock)
#define DRAIN_UNLOCK() ReleaseSRWLockExclusive(&drain_lock)
#else
static pthread_mutex_t drain_lock = PTHREAD_MUTEX_INITIALIZER;
#define DRAIN_LOCK() pthread_mutex_lock(&drain_lock)
#define DRAIN_UNLOCK() pthread_mutex_unlock(&drain_lock)
#endif
static void mark_pages(const uint32_t *pages, int64_t n) {
    const uint64_t limit = rp_g_host->guest_size ? rp_g_host->guest_size() >> 12 : 0;
    uint32_t ok[256];
    int k = 0;
    for (int64_t i = 0; i < n; i++) {
        if (pages[i] >= limit) continue;   /* (a page outside the window: refused) */
        ok[k++] = pages[i];
        if (k == 256) rp_g_host->mark_written(ok, k), k = 0;
    }
    if (k) rp_g_host->mark_written(ok, k);
}
/* Every entry written so far, up to the first one reserved and not written yet (whose writer has not called since):
   before the host collects, so a page the renderer wrote before its call is marked by then */
static void marks_drain(void) {
    if (!g_state || !rp_g_host || !rp_g_host->mark_written) return;
    DRAIN_LOCK();
    uint64_t t = __atomic_load_n(&g_state->mark_tail, __ATOMIC_RELAXED);
    const uint64_t h = __atomic_load_n(&g_state->mark_head, __ATOMIC_ACQUIRE);
    uint32_t pages[256];
    int n = 0;
    for (uint64_t k = 0; k < RP_MARKS && t != h; k++, t++) {
        const uint32_t v = __atomic_exchange_n(&g_state->marks[t % RP_MARKS], 0, __ATOMIC_ACQ_REL);
        if (!v) break;
        pages[n++] = v - 1;
        if (n == 256) mark_pages(pages, n), n = 0;
    }
    if (n) mark_pages(pages, n);
    __atomic_store_n(&g_state->mark_tail, t, __ATOMIC_RELEASE);
    DRAIN_UNLOCK();
}
/* (the ring full: the renderer's pages by call, after the ring's) */
int rpd_mark_written(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user, (void)out;
    const uint64_t n = rp_rd_u64(in);
    const uint32_t *pages = (const uint32_t *)rp_rd_exact(in, rpb_mul(n, 4));
    if (rp_rd_done(in) || n > PAGES_MAX || (n && !pages)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->mark_written) return RP_E_OP;
    marks_drain();
    mark_pages(pages, (int64_t)n);
    return 0;
}

/* the GPU-mapped guest ranges, published for the renderer's own collection over the shared write marks (rp_ranges): set
   by host/rp_game.c when the marks are shared; republished at a call whose maps generation moved, so before any submit
   that follows a mapping */
int (*rp_game_ranges_fn)(uint64_t (*out)[2], int max);
static rp_ranges *g_ranges;
static uint64_t g_ranges_gen;
static void ranges_publish(uint64_t gen) {
    static uint64_t buf[RP_RANGES_MAX][2];
    static uint64_t seq;   /* (under the lock below: one writer) */
#ifdef _WIN32
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
#else
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
#endif
    if (gen != g_ranges_gen) {
        int n = rp_game_ranges_fn(buf, RP_RANGES_MAX);
        if (n < 0) n = 0;
        __atomic_store_n(&g_ranges->seq, seq + 1, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        for (int i = 0; i < n; i++)
            __atomic_store_n(&g_ranges->r[i][0], buf[i][0], __ATOMIC_RELAXED),
            __atomic_store_n(&g_ranges->r[i][1], buf[i][1], __ATOMIC_RELAXED);
        __atomic_store_n(&g_ranges->n, (uint64_t)n, __ATOMIC_RELAXED);
        seq += 2;
        __atomic_store_n(&g_ranges->seq, seq, __ATOMIC_RELEASE);
        g_ranges_gen = gen;
    }
#ifdef _WIN32
    ReleaseSRWLockExclusive(&lock);
#else
    pthread_mutex_unlock(&lock);
#endif
}
void rp_game_before_call(void) {
    counts_report();   /* (the one-way calls queued go with the call itself: take_batch) */
    if (g_state && rp_g_host && rp_g_host->maps_generation) {
        const uint64_t gen = rp_g_host->maps_generation();
        if (g_ranges && rp_game_ranges_fn && gen != __atomic_load_n(&g_ranges_gen, __ATOMIC_RELAXED)) ranges_publish(gen);
        atomic_max(&g_state->maps_gen, gen);
    }
}

/* ---- S and L: the counters the renderer publishes, read in place ---- */
uint64_t rpg_nvn_fence(void) { return g_state ? __atomic_load_n(&g_state->fence, __ATOMIC_ACQUIRE) : 0; }
uint64_t rpg_nvn_pushed(void) { return rpg_nvn_fence(); }   /* (the renderer's get_pushed is its fence) */
uint64_t rpg_nvn_replayed(void) { return g_state ? __atomic_load_n(&g_state->replayed, __ATOMIC_ACQUIRE) : 0; }
void rpg_wait_writebacks_reading(const void *p, uint64_t n) { (void)p, (void)n; }   /* (empty in the renderer) */

/* nvn_wait: done already by what the renderer published (replayed only lags), else asked */
int rpg_nvn_wait(uint64_t fence, uint64_t timeout_ns) {
    if (fence <= rpg_nvn_replayed()) return 1;
    /* (the GPU's completed value as the renderer last read it (rp_inval.h): wait's first test, completed() >= f, met;
       it only grows) */
    if (g_inv && (__atomic_load_n(&g_inv->ok, __ATOMIC_ACQUIRE) & RP_INV_OK) &&
        fence <= __atomic_load_n(&g_inv->completed, __ATOMIC_ACQUIRE))
        return 1;
    rp_game_before_call();
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, fence);
    rp_wr_u64(&w, timeout_ns);
    rp_rd a;
    const int st = rpx_call(rp_g_ep, RP_OP_NVN_WAIT, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) {
        rpx_failed("nvn_wait", st);
        return 1;   /* (a renderer gone: nothing will ever be replayed; the game must not wait for it) */
    }
    return (int)rp_rd_u64(&a);
}

/* ---- function pointers: a ticket crosses, the function stays here ---- */
/* (a shot's picture is written by the renderer in a folder of its own and comes back with done, which writes it at the
   path asked here: the game's sandbox decides where a picture may go, as in one process; the plan's C6) */
typedef struct { void (*done)(void *ctx, int64_t present, int ok); void *ctx; uint64_t ticket; char *path; } shot_ticket;
#define SHOT_TICKETS 64
static shot_ticket tickets[SHOT_TICKETS];
static uint64_t ticket_serial;
#ifdef _WIN32
static SRWLOCK ticket_lock = SRWLOCK_INIT;
#define TICKET_LOCK() AcquireSRWLockExclusive(&ticket_lock)
#define TICKET_UNLOCK() ReleaseSRWLockExclusive(&ticket_lock)
#else
static pthread_mutex_t ticket_lock = PTHREAD_MUTEX_INITIALIZER;
#define TICKET_LOCK() pthread_mutex_lock(&ticket_lock)
#define TICKET_UNLOCK() pthread_mutex_unlock(&ticket_lock)
#endif

static uint64_t ticket_take(void (*done)(void *, int64_t, int), void *ctx, const char *path) {
    if (!done) return 0;
    char *copy = path ? strdup(path) : NULL;
    if (path && !copy) return 0;
    uint64_t t = 0;
    TICKET_LOCK();
    for (int i = 0; i < SHOT_TICKETS; i++)
        if (!tickets[i].ticket) {
            t = (++ticket_serial << 6) | (uint64_t)i;
            tickets[i] = (shot_ticket){done, ctx, t, copy};
            break;
        }
    TICKET_UNLOCK();
    if (!t) free(copy);
    return t;
}
static int ticket_give(uint64_t t, shot_ticket *out) {
    int ok = 0;
    TICKET_LOCK();
    shot_ticket *e = &tickets[t & (SHOT_TICKETS - 1)];
    if (t && e->ticket == t) *out = *e, memset(e, 0, sizeof *e), ok = 1;
    TICKET_UNLOCK();
    return ok;
}

static int shot_call(uint32_t op, const char *what, const char *path, int64_t after,
                     void (*done)(void *, int64_t, int), void *ctx) {
    rp_game_before_call();
    const uint64_t t = ticket_take(done, ctx, path);
    if (done && !t) return 0;   /* (64 screenshots in flight: refused, as a busy renderer refuses) */
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, (uint64_t)after);
    rp_wr_u64(&w, t);
    rp_wr_str(&w, path);
    rp_rd a;
    const int st = rpx_call(rp_g_ep, op, NULL, &w, &a);
    rp_wr_free(&w);
    const int r = st ? 0 : (int)rp_rd_u64(&a);
    shot_ticket gone;
    if (!r && t && ticket_give(t, &gone)) free(gone.path);   /* (refused: done is never called) */
    if (st) rpx_failed(what, st);
    return r;
}
int rpg_shot(const char *path, int64_t after, void (*done)(void *ctx, int64_t present, int ok), void *ctx) {
    return shot_call(RP_OP_SHOT, "shot", path, after, done, ctx);
}
int rpg_shot_full(const char *path, void (*done)(void *ctx, int64_t present, int ok), void *ctx) {
    return shot_call(RP_OP_SHOT_FULL, "shot_full", path, 0, done, ctx);
}

static int dec_shot_done(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user, (void)out;
    const uint64_t t = rp_rd_u64(in), present = rp_rd_u64(in);
    uint64_t ok = rp_rd_u64(in), n = 0;
    const void *png = rp_rd_bytes(in, &n, RP_BIG_MAX);
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    shot_ticket e;
    if (!ticket_give(t, &e)) return RP_E_CHECK;   /* (a ticket never issued, or used once already) */
    if (png && ok) {   /* (the picture, written where it was asked) */
        FILE *f = e.path ? fopen(e.path, "wb") : NULL;
        ok = f && fwrite(png, 1, (size_t)n, f) == n;
        if (f && fclose(f)) ok = 0;
    }
    e.done(e.ctx, (int64_t)present, (int)ok);
    free(e.path);
    return 0;
}
int rpc_shot_done(void *user, const rp_msg *in, rp_msg *out) { return rpx_serve(user, in, out, dec_shot_done); }
int rpc_shot_done_check(const rp_msg *in) { return rpx_check(in, dec_shot_done); }

/* output_trial_publish's apply runs nested on the calling thread: the thread keeps it, the renderer names it by depth */
typedef struct { void (*apply)(void *state, uint64_t generation); void *state; } trial_apply_t;
static _Thread_local trial_apply_t trial_stack[8];
static _Thread_local int trial_depth;

int rpg_output_trial_publish(uint64_t serial, void (*apply)(void *state, uint64_t generation), void *state) {
    if (trial_depth >= 8) return 0;
    rp_game_before_call();
    trial_stack[trial_depth++] = (trial_apply_t){apply, state};
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, serial);
    rp_wr_u64(&w, apply ? (uint64_t)trial_depth : 0);
    rp_rd a;
    const int st = rpx_call(rp_g_ep, RP_OP_OUTPUT_TRIAL_PUBLISH, NULL, &w, &a);
    rp_wr_free(&w);
    trial_depth--;
    if (st) rpx_failed("output_trial_publish", st);
    return st ? 0 : (int)rp_rd_u64(&a);
}
static int dec_trial_apply(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user, (void)out;
    const uint64_t token = rp_rd_u64(in), generation = rp_rd_u64(in);
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!token || token != (uint64_t)trial_depth || !trial_stack[token - 1].apply) return RP_E_CHECK;
    trial_stack[token - 1].apply(trial_stack[token - 1].state, generation);
    return 0;
}
int rpc_trial_apply(void *user, const rp_msg *in, rp_msg *out) { return rpx_serve(user, in, out, dec_trial_apply); }
int rpc_trial_apply_check(const rp_msg *in) { return rpx_check(in, dec_trial_apply); }

/* ---- texels: the guest buffer by address (the renderer reads or writes it there); another buffer copied ---- */
static void texels_call(uint32_t op, const char *what, const nvn_tex *t, unsigned level, unsigned layer0,
                        const NVNcopyRegion *r, const void *data, uint64_t row, uint64_t img, int write) {
    rp_game_before_call();
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, level);
    rp_wr_u64(&w, layer0);
    rp_wr_u64(&w, row);
    rp_wr_u64(&w, img);
    rp_wr_shared(&w, t, sizeof *t);
    rp_wr_shared(&w, r, sizeof *r);
    const uint64_t n = t && r && rp_game_texels_size ? rp_game_texels_size(t, r, row, img) : 0;
    if (data && n && rp_mem_holds(&rp_shared_mem, (uint64_t)(uintptr_t)data, n)) {
        rp_wr_u64(&w, 1);
        rp_wr_u64(&w, (uint64_t)(uintptr_t)data);
    } else if (data && n && write) {
        rp_wr_u64(&w, 2);
        rp_wr_bytes(&w, data, n);
    } else {
        /* (a read into a buffer outside the guest window: none in the game today, nvn_native.c reads into guest memory) */
        if (data) rpx_failed(write ? "nvn_write_texels (a buffer neither shared nor sized)" : "nvn_read_texels (a buffer outside the guest window)", RP_E_CHECK);
        rp_wr_free(&w);
        return;
    }
    rp_rd a;
    const int st = rpx_call(rp_g_ep, op, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) rpx_failed(what, st);
}
void rpg_nvn_read_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst,
                         uint64_t row_pitch, uint64_t image_pitch) {
    texels_call(RP_OP_NVN_READ_TEXELS, "nvn_read_texels", t, level, layer0, r, dst, row_pitch, image_pitch, 0);
}
void rpg_nvn_write_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src,
                          uint64_t row_pitch, uint64_t image_pitch) {
    texels_call(RP_OP_NVN_WRITE_TEXELS, "nvn_write_texels", t, level, layer0, r, src, row_pitch, image_pitch, 1);
}

/* ---- the callbacks whose answers are lists, files and pictures: served here ---- */

static int write_pages(rp_wr *out, int64_t n, uint32_t *pages) {
    if (n < 0 || (uint64_t)n > PAGES_MAX) n = 0;
    rp_wr_u64(out, (uint64_t)n);
    rp_wr_bytes(out, pages ? (const void *)pages : (const void *)"", pages ? (uint64_t)n * 4 : 0);
    if (pages && rp_g_host->free_pages) rp_g_host->free_pages(pages);
    return out->bad ? RP_E_TOO_BIG : 0;
}
/* The game's scans of its written pages, its own before a submit (precollect) and those asked (collect_written_in), one at
   a time: a page one takes, the other cannot, and the pages precollect took reach the renderer in the order taken */
#ifdef _WIN32
static SRWLOCK scan_lock = SRWLOCK_INIT;
#define SCAN_LOCK() AcquireSRWLockExclusive(&scan_lock)
#define SCAN_UNLOCK() ReleaseSRWLockExclusive(&scan_lock)
#else
static pthread_mutex_t scan_lock = PTHREAD_MUTEX_INITIALIZER;
#define SCAN_LOCK() pthread_mutex_lock(&scan_lock)
#define SCAN_UNLOCK() pthread_mutex_unlock(&scan_lock)
#endif
int rpd_collect_written(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->collect_written) return RP_E_OP;
    marks_drain();
    uint32_t *pages = NULL;
    const int64_t n = rp_g_host->collect_written(&pages);
    return write_pages(out, n, pages);
}
int rpd_collect_written_in(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t n = rp_rd_u64(in);
    const void *ranges = rp_rd_exact(in, rpb_mul(n, 16));
    if (n > (1u << 20) || rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->collect_written_in) return RP_E_OP;
    SCAN_LOCK();
    marks_drain();
    uint32_t *pages = NULL;
    const int64_t k = rp_g_host->collect_written_in((const uint64_t(*)[2])ranges, (int)n, &pages);
    SCAN_UNLOCK();
    return write_pages(out, k, pages);
}
int rpd_romfs_read(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t limit = rp_rd_u64(in);
    const char *rel = rp_rd_str(in, 4096);
    if (!rel || rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->romfs_read) return RP_E_OP;
    size_t n = 0;
    uint8_t *p = rp_g_host->romfs_read(rel, &n, (size_t)(limit < RP_BIG_MAX - 64 ? limit : RP_BIG_MAX - 64));
    rp_wr_bytes(out, p, p ? n : 0);
    if (p && rp_g_host->romfs_free) rp_g_host->romfs_free(p);
    return out->bad ? RP_E_TOO_BIG : 0;
}
int rpd_game_texture_replacement_image(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t id = rp_rd_u64(in), max_side = rp_rd_u64(in);
    if (id > UINT32_MAX || max_side > UINT32_MAX) return RP_E_CHECK;
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->game_texture_replacement_image) return RP_E_OP;
    uint32_t wd = 0, ht = 0;
    void *p = rp_g_host->game_texture_replacement_image((uint32_t)id, (uint32_t)max_side, &wd, &ht);
    const uint64_t n = rpb_mul(rpb_mul(wd, ht), 4);
    rp_wr_u64(out, wd);
    rp_wr_u64(out, ht);
    rp_wr_bytes(out, p && n <= RP_BIG_MAX - 64 ? p : NULL, n);
    if (p && rp_g_host->game_texture_replacement_free) rp_g_host->game_texture_replacement_free(p);
    return out->bad ? RP_E_TOO_BIG : 0;
}
int rpd_engine_text(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const char *lang = rp_rd_str(in, 256), *english = rp_rd_str(in, RP_STR_MAX);
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->engine_text) return RP_E_OP;
    const char *r = rp_g_host->engine_text(lang, english);
    rp_wr_u64(out, r == english);   /* (its argument by identity: no translation) */
    rp_wr_str(out, r == english ? NULL : r);
    return out->bad ? RP_E_TOO_BIG : 0;
}
int rpd_ab_value(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t normal = rp_rd_u64(in);
    const char *name = rp_rd_str(in, 256);
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_g_host->ab_value) return RP_E_OP;
    rp_wr_u64(out, (uint64_t)(int64_t)rp_g_host->ab_value(name, (int)(int64_t)normal));
    return 0;
}

/* ---- the game's way in ---- */
static MkwVkRenderer g_proxy;

const MkwVkRenderer *rp_game_open(void *arena, size_t size, const MkwVkHost *host, const rp_game_start *st) {
    rp_g_host = host;
    rp_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena, cfg.size = size, cfg.side = RP_SIDE_GAME;
    cfg.ops = rp_gen_game_ops, cfg.n_ops = RP_CBS;
    cfg.calls_hash = RP_CALLS_HASH;
    cfg.spin_ns = -1, cfg.peer = -1;   /* (the renderer's death: the builder marks it gone) */
#ifdef _WIN32
    cfg.wake = st->wake, cfg.peer = st->peer;   /* (Windows: the events, and the renderer's process waited on too) */
#endif
    rp_endpoint *ep;
    const int r = rp_endpoint_open(&cfg, &ep);
    if (r) {
        rpx_say("rp: the control arena refused (%s%s)", rp_error_name(r), "");
        return NULL;
    }
    rp_g_ep = ep;
    rpx_take_batch = take_batch;
    g_state = rp_endpoint_state(ep);
    g_qmarks = (const uint64_t *)(const void *)((const uint8_t *)arena + RP_QMARKS_OFF);
    g_inv = (rp_inval *)(void *)((uint8_t *)arena + RP_INV_OFF);
    g_ranges = (rp_ranges *)(void *)((uint8_t *)arena + RP_RANGES_OFF);
    if (rp_game_ranges_fn) {   /* (before the renderer starts) */
        __atomic_store_n(&g_state->dirty_delta, rp_game_dirty_delta, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->dirty_lo, rp_game_dirty_lo, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->dirty_hi, rp_game_dirty_hi, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->dirty_shared, 1, __ATOMIC_RELEASE);
    }
    uint8_t *base = host->guest_base ? host->guest_base() : NULL;
    const uint64_t gsize = host->guest_size ? host->guest_size() : 0;
    rp_shared_mem.guest_lo = (uint64_t)(uintptr_t)base;
    rp_shared_mem.guest_hi = (uint64_t)(uintptr_t)base + gsize;
    rp_shared_mem.arena = 1;
    rp_game_before_call();
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, MKWVK_API_VERSION);
    rp_wr_u64(&w, (uint64_t)(uintptr_t)base);
    rp_wr_u64(&w, gsize);
    rp_wr_u64(&w, host->ticks ? host->ticks() : 0);
    rp_wr_u64(&w, host->now_ns ? (uint64_t)host->now_ns() : 0);
    rp_wr_u64(&w, st ? st->tick_hz : 0);
    rp_wr_u64(&w, host->reserved_cpus ? host->reserved_cpus() : 0);
    rp_wr_u64(&w, st ? (uint64_t)st->ab_planned : 0);
    rp_rd a;
    const int s = rpx_call(ep, RP_OP_INIT, NULL, &w, &a);
    rp_wr_free(&w);
    const uint64_t version = s ? 0 : rp_rd_u64(&a);
    if (s || version != MKWVK_API_VERSION) {
        rpx_say("rp: the renderer's process did not start the renderer (%s%s)", s ? rp_error_name(s) : "its mkwvk_init failed",
                "");
        rp_endpoint_close(ep);
        rp_g_ep = NULL, g_state = NULL, rpx_take_batch = NULL;
        return NULL;
    }
    rp_gen_game_renderer(&g_proxy);
    return &g_proxy;
}

#define DECODE_SIDE 16384u   /* (vk_api.h: the decoder takes no side past it) */

int rp_game_texture_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t block_height_log2,
                           const void *data, uint64_t size, uint8_t *rgba) {
    if (!rp_g_ep) return -3;
    rp_game_before_call();
    if (!data || !rgba || width > DECODE_SIDE || height > DECODE_SIDE || size > RP_BIG_MAX - 4096) return -1;
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, format), rp_wr_u64(&w, width), rp_wr_u64(&w, height), rp_wr_u64(&w, block_height_log2);
    rp_wr_bytes(&w, data, size);
    rp_rd a;
    const int st = rpx_call(rp_g_ep, RP_OP_TEXTURE_DECODE, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) {
        rpx_failed("mkwvk_texture_decode", st);
        return -3;
    }
    const int r = (int)(int64_t)rp_rd_u64(&a);
    const uint64_t n = rpb_mul(rpb_mul(width, height), 4);
    const void *px = rp_rd_exact(&a, r == 1 ? n : 0);
    if (rp_rd_done(&a) || (r == 1 && !px)) return -1;
    if (r == 1) memcpy(rgba, px, (size_t)n);
    return r;
}

void rp_game_close_asked(void) {
    if (!rp_g_ep) return;
    rp_game_before_call();
    rp_wr w;
    rp_wr_init(&w);
    rp_rd a;
    const int st = rpx_call(rp_g_ep, RP_OP_CLOSE_ASKED, NULL, &w, &a);
    if (st) rpx_failed("mkwvk_close_asked", st);
}


/* ---- capabilities and renderer_status read where the renderer publishes them (rp_state pub_seq, RP_PUB_OFF); asked
   while it has not yet, or the copy is torn a few thousand times running (being written: a copy of a few KB at most), or not the shape it must be ---- */
static int pub_read(uint64_t bit, size_t at, void *out, size_t n, const int64_t *ret, int *r) {
    if (!g_state || !g_qmarks) return 0;
    if (!(__atomic_load_n(&g_state->pub_want, __ATOMIC_RELAXED) & bit))
        __atomic_fetch_or(&g_state->pub_want, bit, __ATOMIC_RELEASE);
    const uint8_t *pub = (const uint8_t *)g_qmarks + 3 * RP_QMARK_BYTES + at;   /* (RP_PUB_OFF: just after the marks) */
    for (int i = 0; i < SEQ_TRIES; i++) {
        const uint64_t s1 = __atomic_load_n(&g_state->pub_seq, __ATOMIC_ACQUIRE);
        if (!(s1 & (bit << 2))) return 0;
        if (s1 & 1) {
            seq_pause();
            continue;
        }
        memcpy(out, pub, n);
        const int64_t v = __atomic_load_n(ret, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_state->pub_seq, __ATOMIC_RELAXED) != s1) continue;
        *r = (int)v;
        return 1;
    }
    return 0;
}
int rpw_capabilities(LsCapabilities *out) {
    LsCapabilities c;
    int r = 0;
    if (out && pub_read(1, 0, &c, sizeof c, &g_state->caps_ret, &r) && c.size == sizeof c && c.layout == LS_CAPS_LAYOUT) {
        *out = c;
        return r;
    }
    return rpx_capabilities(out);
}
int rpw_renderer_status(LsRendererStatus *out) {
    LsRendererStatus c;
    int r = 0;
    if (out && pub_read(2, RP_PUB_STATUS, &c, sizeof c, &g_state->status_ret, &r) && c.size == sizeof c &&
        c.layout == LS_CAPS_LAYOUT) {
        *out = c;
        return r;
    }
    return rpx_renderer_status(out);
}

int rpw_startup_view(LsStartupView *out) {
    LsStartupView c;
    int r = 0;
    if (out && pub_read(4, RP_PUB_VIEW, &c, sizeof c, &g_state->view_ret, &r) && c.size == sizeof c &&
        c.layout == LS_CAPS_LAYOUT) {
        c.version[sizeof c.version - 1] = c.run_name[sizeof c.run_name - 1] = c.step[sizeof c.step - 1] = 0;
        c.title[sizeof c.title - 1] = c.pct[sizeof c.pct - 1] = c.left[sizeof c.left - 1] = 0;
        c.right[sizeof c.right - 1] = c.hint[sizeof c.hint - 1] = c.menu_lang[sizeof c.menu_lang - 1] = 0;
        *out = c;
        return r;
    }
    return rpx_startup_view(out);
}
void rpw_jitter_sample(MkwVkJitter *out) {
    static const int64_t none = 0;
    int r = 0;
    if (out && pub_read(8, RP_PUB_JITTER, out, sizeof *out, &none, &r)) return;
    rpx_jitter_sample(out);
}

/* ---- what the renderer reads each present, published before the present (rp_state present_seq) ---- */
static uint64_t list_key(const void *l, uint64_t generation) { return l ? generation + 1 : 0; }
void rpw_nvn_present(const nvn_tex *t, const int crop[4]) {
    if (g_state && rp_g_host) {
        int64_t slept[2] = {0, 0}, mt[4] = {0, 0, 0, 0};
        int64_t mt_ret = 0;
        if (rp_g_host->slept_ns) rp_g_host->slept_ns(slept);
        if (rp_g_host->main_thread_times && __atomic_load_n(&g_state->mt_want, __ATOMIC_ACQUIRE))
            mt_ret = rp_g_host->main_thread_times(mt);
        const GamePassList *pp = rp_g_host->game_post_passes ? rp_g_host->game_post_passes() : NULL;
        const GameWorldList *wd = rp_g_host->game_world_draws ? rp_g_host->game_world_draws() : NULL;
        const GameProgramHookList *ph = rp_g_host->game_program_hooks ? rp_g_host->game_program_hooks() : NULL;
        uint32_t mp = 0;
        uint64_t mc = 0;
        if (rp_g_host->mods_state) rp_g_host->mods_state(&mp, &mc);
        const uint32_t pad = rp_g_host->pad_raw ? rp_g_host->pad_raw() : 0;
        const float aspect = rp_g_host->aspect_ratio ? rp_g_host->aspect_ratio() : 0.0f;
        uint32_t aspect_bits;
        memcpy(&aspect_bits, &aspect, 4);
        static uint64_t seq;   /* (the presenting thread's: one present at a time) */
        __atomic_store_n(&g_state->present_seq, (seq + 1) | 1, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        for (int i = 0; i < 2; i++) __atomic_store_n(&g_state->slept[i], slept[i], __ATOMIC_RELAXED);
        for (int i = 0; i < 4; i++) __atomic_store_n(&g_state->mt[i], mt[i], __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->mt_ret, mt_ret, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->list_gen[0], list_key(pp, pp ? pp->generation : 0), __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->list_gen[1], list_key(wd, wd ? wd->generation : 0), __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->list_gen[2], list_key(ph, ph ? ph->generation : 0), __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->mods_prompt, (uint64_t)mp, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->mods_changed, mc, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->pad_raw, (uint64_t)pad, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->aspect_bits, (uint64_t)aspect_bits, __ATOMIC_RELAXED);
        seq += 2;
        __atomic_store_n(&g_state->present_seq, seq | 2, __ATOMIC_RELEASE);   /* (bit 1: published at least once) */
    }
    rpx_nvn_present(t, crop);
}

/* nvn_submit, nvn_submit_q, the game side: the recordings as arena offsets (rp_rec_copy.h; the renderer's side is below) */
/* Before a submit: the captured ranges the renderer last asked for (rp_state cap_ranges) scanned here and the pages sent
   with the submit (RP_OP_PAGES, one-way, carried on the submit's own message), so its capture asks nothing back. Unsure
   (the renderer then asks as well) when a collection of the renderer's ran meanwhile, which may have taken a page of
   them and not yet marked it again (rp_state collect_seq) */
static void pre_skip(int why) {   /* (once a reason: why the game did not scan before a submit) */
    static const char *const text[] = {"no captured ranges published yet", "the published ranges torn or too many",
                                       "a collection of the renderer's running"};
    static uint32_t told;
    if (__atomic_fetch_or(&told, 1u << why, __ATOMIC_RELAXED) & (1u << why)) return;
    char line[160];
    snprintf(line, sizeof line, "rp: a submit's capture asks the renderer's way: %s (once a reason)", text[why]);
    rpx_log_fn(line);
}
static void precollect(void) {
    /* (the write marks shared: the renderer scans them itself, under its own lock, as in one process) */
    if (!g_state || !rp_g_host->collect_written_in || __atomic_load_n(&g_state->dirty_shared, __ATOMIC_RELAXED)) return;
    uint64_t r[RP_CAP_RANGES][2], gen = 0, n = 0;
    int got = 0;
    for (int i = 0; i < SEQ_TRIES && !got; i++) {
        const uint64_t s1 = __atomic_load_n(&g_state->cap_seq, __ATOMIC_ACQUIRE);
        if (!s1) {   /* (none asked yet) */
            pre_skip(0);
            return;
        }
        if (s1 & 1) {
            seq_pause();
            continue;
        }
        n = __atomic_load_n(&g_state->cap_n, __ATOMIC_RELAXED);
        gen = __atomic_load_n(&g_state->cap_gen, __ATOMIC_RELAXED);
        if (n > RP_CAP_RANGES) break;
        for (uint64_t k = 0; k < n; k++)
            r[k][0] = __atomic_load_n(&g_state->cap_ranges[k][0], __ATOMIC_RELAXED),
            r[k][1] = __atomic_load_n(&g_state->cap_ranges[k][1], __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        got = __atomic_load_n(&g_state->cap_seq, __ATOMIC_RELAXED) == s1;
    }
    if (!got || !n || n > RP_CAP_RANGES) {
        pre_skip(1);
        return;
    }
    SCAN_LOCK();
    const uint64_t c1 = __atomic_load_n(&g_state->collect_seq, __ATOMIC_ACQUIRE);
    if (c1 & 1) {   /* (a collection running: the capture asks, as in one process, under its lock) */
        SCAN_UNLOCK();
        pre_skip(2);
        return;
    }
    marks_drain();
    uint32_t *pages = NULL;
    int64_t k = rp_g_host->collect_written_in((const uint64_t(*)[2])r, (int)n, &pages);
    if (k < 0 || (uint64_t)k > PAGES_MAX) k = 0;
    const uint64_t c2 = __atomic_load_n(&g_state->collect_seq, __ATOMIC_ACQUIRE);
    rp_wr w;
    rp_wr_init(&w);
    (void)gen;
    rp_wr_u64(&w, n);   /* (the ranges scanned: a capture takes the pages only for ranges inside them) */
    rp_wr_bytes(&w, r, n * 16);
    rp_wr_u64(&w, c2 != c1);
    rp_wr_u64(&w, (uint64_t)k);
    rp_wr_bytes(&w, pages ? (const void *)pages : (const void *)"", pages ? (uint64_t)k * 4 : 0);
    if (pages && rp_g_host->free_pages) rp_g_host->free_pages(pages);
    rpx_post(RP_OP_PAGES, &w);   /* (inside the lock: the pages reach the renderer in the order they were taken) */
    rp_wr_free(&w);
    SCAN_UNLOCK();
}
static void submit_call(uint32_t op, const char *what, const uint64_t *handles, int n, uint64_t queue) {
    precollect();
    rp_game_before_call();
    rp_wr w;
    rp_wr_init(&w);
    const uint64_t count = rpb_count((int64_t)n);
    rp_wr_u64(&w, count);
    rp_wr_u64(&w, queue);
    for (uint64_t i = 0; i < count && !w.bad; i++)
        rp_wr_u64(&w, rp_rec_offset(handles[i], RENDER_ARENA_BASE, RENDER_ARENA_SIZE));
    rp_rd a;
    const int st = rpx_call(rp_g_ep, op, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) rpx_failed(what, st);
    else if (rp_rd_done(&a)) rpx_failed(what, RP_E_PROTO);
}
void rpg_nvn_submit(const uint64_t *handles, int n) { submit_call(RP_OP_NVN_SUBMIT, "nvn_submit", handles, n, 0); }
void rpg_nvn_submit_q(const uint64_t *handles, int n, uint64_t queue) {
    submit_call(RP_OP_NVN_SUBMIT_Q, "nvn_submit_q", handles, n, queue);
}
#endif /* RP_GEN_GAME */

/* =================================================================================================================== */
#ifdef RP_GEN_RENDER

rp_endpoint *rp_r_ep;
const MkwVkRenderer *rp_r_vk;
static rp_state *r_state;
static const rp_render_start *r_start;
static void *r_arena;
static uint64_t r_words[INIT_WORDS];   /* the game's start information (rps_init) */
static volatile int r_inited;
static MkwVkHost r_host;

/* ---- I: from the start information ---- */
uint8_t *rpr_guest_base(void) { return (uint8_t *)(uintptr_t)r_words[INIT_GUEST]; }
uint64_t rpr_guest_size(void) { return r_words[INIT_GUEST_SIZE]; }
uint64_t rpr_reserved_cpus(void) { return r_words[INIT_CPUS]; }

/* ---- R: answered here, from the guest window and the render arena this process maps ---- */
/* (a lookup gave up on the virtual pools' table: its generation left odd or never still, which the host's writer never
   does. The game broke the protocol: the endpoint stops trusting it, and every lookup answers 0 from now on) */
static void ra_broke(void) {
    static int said;
    if (!__atomic_load_n(&ra_gave_up, __ATOMIC_ACQUIRE) || __atomic_exchange_n(&said, 1, __ATOMIC_ACQ_REL)) return;
    rpx_failed("the virtual pools' table (its generation left odd: the game broke the protocol)", RP_E_PROTO);
    if (rp_r_ep) rp_endpoint_break(rp_r_ep);
}
uint64_t rpr_gpu_guest(uint64_t gpu) {
    const uint64_t g = ra_gpu_guest(gpu, RP_SYSTEM_BASE, r_words[INIT_GUEST_SIZE]);
    if (!g) ra_broke();
    return g;
}
uint8_t *rpr_gpu_ptr(uint64_t gpu, uint64_t *avail) {
    const uint64_t size = r_words[INIT_GUEST_SIZE], g = rpr_gpu_guest(gpu);
    if (!g || g >= size) return NULL;
    *avail = gpu < size ? size - g : ra_gpu_contiguous(gpu, 1ull << 30, RP_SYSTEM_BASE, size);
    return rpr_guest_base() + g;
}
int rpr_gpu_read(uint64_t gpu, void *dst, uint64_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n) {
        const uint64_t k = ra_gpu_contiguous(gpu, n, RP_SYSTEM_BASE, r_words[INIT_GUEST_SIZE]);
        const uint64_t g = k ? rpr_gpu_guest(gpu) : 0;
        if (!g) return ra_broke(), 0;
        memcpy(d, rpr_guest_base() + g, k);
        d += k, gpu += k, n -= k;
    }
    return 1;
}
int rpr_gpu_write(uint64_t gpu, const void *src, uint64_t n) {
    const uint8_t *s = (const uint8_t *)src;
    while (n) {
        const uint64_t k = ra_gpu_contiguous(gpu, n, RP_SYSTEM_BASE, r_words[INIT_GUEST_SIZE]);
        const uint64_t g = k ? rpr_gpu_guest(gpu) : 0;
        if (!g) return ra_broke(), 0;
        memcpy(rpr_guest_base() + g, s, k);
        /* (the marks are the game's: its pages, by call; the plan's 6.3) */
        uint32_t pages[64];
        int np = 0;
        for (uint64_t p = g >> 12; p <= (g + k - 1) >> 12; p++) {
            pages[np++] = (uint32_t)p;
            if (np == 64) rpr_mark_written(pages, np), np = 0;
        }
        if (np) rpr_mark_written(pages, np);
        s += k, gpu += k, n -= k;
    }
    return 1;
}
uint64_t rpr_ticks(void) {
    const uint64_t hz = r_words[INIT_TICK_HZ];
    const int64_t dt = rpr_now_ns() - (int64_t)r_words[INIT_NOW];
    return r_words[INIT_TICKS] + (uint64_t)((unsigned __int128)(uint64_t)(dt > 0 ? dt : 0) * hz / 1000000000u);
}
int64_t rpr_now_ns(void) {   /* (the host's: QueryPerformanceCounter, CLOCK_MONOTONIC on Linux, host/posix/windows.h) */
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((c.QuadPart / f.QuadPart) * 1000000000LL + (c.QuadPart % f.QuadPart) * 1000000000LL / f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}
/* (S) published by the game before each call it makes */
uint32_t rpr_maps_generation(void) { return r_state ? (uint32_t)__atomic_load_n(&r_state->maps_gen, __ATOMIC_ACQUIRE) : 0; }
/* (R) the virtual pools' table's own generation: it moves with every change the host's nvn_vmap_generation counts */
uint32_t rpr_vmap_generation(void) { return (uint32_t)(__atomic_load_n(&RENDER_ARENA->gen, __ATOMIC_ACQUIRE) >> 1); }
void rpr_free_pages(uint32_t *pages) { free(pages); }
/* (the ReShade list crossed as a blob the proxy keeps until the next list; the game's own was given back as it crossed) */
void rpr_game_reshade_release(const struct GameReshadeList *list) { (void)list; }
/* The pop-out windows are the window's: gpu/proc/rp_window.c and rp_window_win.c put the window module's own in the
   table when this process has the window. Without one (headless), none */
int rpr_popouts_able(void) { return 0; }
int rpr_popouts(const struct MkwUiPopoutAsk *want, uint32_t nwant, MkwVkPopout *got, uint32_t max) {
    return (void)want, (void)nwant, (void)got, (void)max, 0;
}
void rpr_popout_show(uint64_t key, const void *bgra, uint32_t w, uint32_t h, uint32_t stride) {
    (void)key, (void)bgra, (void)w, (void)h, (void)stride;
}

/* mark_written: the pages into the state page's ring, which the game takes before it collects (no call); a ring full
   sends the rest by call */
static int dirty_on(void);
static uint8_t *dirty_marks(void);
static void dirty_span(uint64_t *lo, uint64_t *hi);
static _Thread_local uint32_t ends_buf[4096];   /* (the marks at the table's ends, sent by the ring) */
static void ends_buf_put(uint32_t page, int64_t *w) {
    if (*w < 4096) ends_buf[(*w)++] = page;
}
static int64_t dirty_walk(const uint64_t (*r)[2], uint64_t nr, uint32_t **pages);
void rpr_mark_written(const uint32_t *pages, int64_t n) {
    if (!pages && !n) {   /* (vk_memory.cpp memory_collect_written: its marks all set again) */
        if (r_state) {
            const uint64_t s = __atomic_load_n(&r_state->collect_seq, __ATOMIC_RELAXED);
            if (s & 1) __atomic_store_n(&r_state->collect_seq, s + 1, __ATOMIC_RELEASE);
        }
        return;
    }
    if (dirty_on()) {   /* (the marks set again in place, as hos_mark_written does: a release store; the ends' by the ring) */
        uint8_t *const m = dirty_marks();
        uint64_t lo, hi;
        dirty_span(&lo, &hi);
        const uint64_t limit = r_words[INIT_GUEST_SIZE] >> 12;
        int64_t w = 0;
        for (int64_t k = 0; k < n; k++) {
            if (pages[k] >= limit) continue;
            if (pages[k] >= lo && pages[k] < hi) __atomic_store_n(&m[pages[k]], 1, __ATOMIC_RELEASE);
            else ends_buf_put(pages[k], &w);
        }
        if (!w) return;
        pages = ends_buf, n = w;
    }
    int64_t i = 0;
    for (; r_state && i < n; i++) {
        uint64_t h = __atomic_load_n(&r_state->mark_head, __ATOMIC_RELAXED);
        for (int tries = 0;; tries++) {   /* (a head the game keeps moving: sent by call, as a full ring) */
            if (tries == SEQ_TRIES || h - __atomic_load_n(&r_state->mark_tail, __ATOMIC_ACQUIRE) >= RP_MARKS) goto full;
            if (__atomic_compare_exchange_n(&r_state->mark_head, &h, h + 1, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) break;
        }
        __atomic_store_n(&r_state->marks[h % RP_MARKS], pages[i] + 1, __ATOMIC_RELEASE);
    }
    return;
full:
    {
        rp_wr w;
        rp_wr_init(&w);
        rp_wr_u64(&w, (uint64_t)(n - i));
        rp_wr_bytes(&w, pages + i, (uint64_t)(n - i) * 4);
        rp_rd a;
        const int st = rpx_call(rp_r_ep, RP_CB_MARK_WRITTEN, NULL, &w, &a);
        rp_wr_free(&w);
        if (st) rpx_failed("mark_written", st);
    }
}

/* ---- the wrappers: values kept a short time (they change on a player's act, which 50 ms later is still that act),
   answered here when nothing can differ, or read from the state page ---- */
#define KEPT_NS 50000000ll
typedef struct { int64_t at; int64_t v[3]; } held_value;
static int kept_fresh(const held_value *k, int64_t now) { return k->at && now - k->at < KEPT_NS; }
int rpw_screen_size(int *width, int *height) {
    static held_value k;
    const int64_t now = mono_ns();
    KEEP_LOCK();
    const int fresh = kept_fresh(&k, now);
    const held_value c = k;
    KEEP_UNLOCK();
    int w = 0, h = 0, r;
    if (fresh) r = (int)c.v[0], w = (int)c.v[1], h = (int)c.v[2];
    else {
        r = rpx_screen_size(&w, &h);
        KEEP_LOCK();
        k = (held_value){now, {r, w, h}};
        KEEP_UNLOCK();
    }
    if (width) *width = w;
    if (height) *height = h;
    return r;
}
static int kept_int(held_value *k, int (*ask)(void)) {
    const int64_t now = mono_ns();
    KEEP_LOCK();
    const int fresh = kept_fresh(k, now);
    const int v = (int)k->v[0];
    KEEP_UNLOCK();
    if (fresh) return v;
    const int r = ask();
    KEEP_LOCK();
    *k = (held_value){now, {r, 0, 0}};
    KEEP_UNLOCK();
    return r;
}
int rpw_scene_rgba16f(void) {
    static held_value k;
    return kept_int(&k, rpx_scene_rgba16f);
}
int rpw_prompts_live(void) {
    static held_value k;
    return kept_int(&k, rpx_prompts_live);
}
static int present_mods(uint64_t *prompt, uint64_t *changed);
/* (host/nn_hid.c keyboard_counts: the mouse's buttons always count; every other key the same policy, kept once for all) */
int rpw_keyboard_counts(int key) {
    if (key >= 0x01 && key <= 0x06 && key != 0x03) return 1;
    static held_value k;
    const int64_t now = mono_ns();
    KEEP_LOCK();
    const int fresh = kept_fresh(&k, now);
    const int v = (int)k.v[0];
    KEEP_UNLOCK();
    if (fresh) return v;
    const int r = rpx_keyboard_counts(key);
    KEEP_LOCK();
    k = (held_value){now, {r, 0, 0}};
    KEEP_UNLOCK();
    return r;
}
/* take_text with no field focused, again, and nothing typed or composed since: nothing to take, nothing to clear */
int rpw_take_text(int focus, uint32_t *out, int max) {
    static int last = -1;
    static uint64_t seen = ~0ull;
    const uint64_t now = r_state ? __atomic_load_n(&r_state->text_seq, __ATOMIC_ACQUIRE) : ~0ull;
    KEEP_LOCK();
    const int skip = r_state && focus == HOS_TEXT_OFF && last == HOS_TEXT_OFF && now == seen;
    KEEP_UNLOCK();
    if (skip) return 0;
    const int n = rpx_take_text(focus, out, max);
    KEEP_LOCK();
    last = focus, seen = now;
    KEEP_UNLOCK();
    return n;
}
/* mic_test while no test runs: the same answer for 50 ms (the gain the same) */
int rpw_mic_test(int enabled, int gain, int *levels) {
    static held_value k;
    const int64_t now = mono_ns();
    if (!enabled) {
        KEEP_LOCK();
        const int fresh = kept_fresh(&k, now) && k.v[1] == gain;
        const int v = (int)k.v[0];
        KEEP_UNLOCK();
        if (fresh) {
            if (levels) levels[0] = levels[1] = 0;
            return v;
        }
    }
    const int r = rpx_mic_test(enabled, gain, levels);
    KEEP_LOCK();
    k = enabled ? (held_value){0, {0, 0, 0}} : (held_value){now, {r, gain, 0}};
    KEEP_UNLOCK();
    return r;
}
/* mods_state: as the game published it before the present */
void rpw_mods_state(uint32_t *prompt, uint64_t *changed) {
    uint64_t p = 0, c = 0;
    if (present_mods(&p, &c)) {
        if (prompt) *prompt = (uint32_t)p;
        if (changed) *changed = c;
        return;
    }
    rpx_mods_state(prompt, changed);
}
/* bindings: held_value by (set, button, slot) (the game owns them: a rebind is the game's, seen once a value ages) */
#define BINDS 128
static held_value binds[BINDS];
int rpw_binding(int set, int button, int slot) {
    const uint64_t key = ((uint64_t)(uint32_t)set << 40) ^ ((uint64_t)(uint32_t)button << 16) ^ (uint32_t)slot;
    held_value *e = &binds[(key * 0x9E3779B97F4A7C15ull) >> 57];
    const int64_t now = mono_ns();
    KEEP_LOCK();
    const int fresh = kept_fresh(e, now) && (uint64_t)e->v[1] == key;
    const int v = (int)e->v[0];
    KEEP_UNLOCK();
    if (fresh) return v;
    const int r = rpx_binding(set, button, slot);
    KEEP_LOCK();
    *e = (held_value){now, {r, (int64_t)key, 0}};
    KEEP_UNLOCK();
    return r;
}
const char *rpw_mic_name(int index) {
    static held_value k[16];
    if (index < 0 || index >= 16) return rpx_mic_name(index);
    const int64_t now = mono_ns();
    KEEP_LOCK();
    const int fresh = kept_fresh(&k[index], now);
    const char *v = (const char *)(uintptr_t)k[index].v[0];
    KEEP_UNLOCK();
    if (fresh) return v;
    const char *r = rpx_mic_name(index);   /* (interned: held_value for the run) */
    KEEP_LOCK();
    k[index] = (held_value){now, {(int64_t)(uintptr_t)r, 0, 0}};
    KEEP_UNLOCK();
    return r;
}
/* the presses the game noted in the state page (rp_game_note_key): the bridge's counts whatever had the focus */
int rpw_take_key_press(int key) {
    if (!r_state || key < 0 || key >= 256) return rpx_take_key_press(key);   /* (no state page: asked) */
    const int got = __atomic_exchange_n(&r_state->key_press[key], 0, __ATOMIC_ACQ_REL);
    return got & MKW_VK_KEY_PRESS_BRIDGE ? MKW_VK_KEY_PRESS_BRIDGE : got & MKW_VK_KEY_PRESS_OWN;
}
/* no A/B planned: the host answers -1 (no side) for every frame */
int rpw_ab_frame(int64_t from_ns, int64_t to_ns) {
    if (!r_words[INIT_AB]) return -1;
    return rpx_ab_frame(from_ns, to_ns);
}
uintptr_t rpr_vulkan_loader_proc(void) { return 0; }   /* (the process loads its own Vulkan loader) */
int rpr_guest_memfd(void) { return r_start ? r_start->guest_fd : -1; }
/* (the renderer's files are its own process's, in its own sandbox: nothing to ask the builder through the game) */
int rpr_builder_file_fd(int op, uint32_t flags, uint32_t mode, const char *path, const char *path2, int *err, int *fd) {
    (void)op, (void)flags, (void)mode, (void)path, (void)path2;
    if (err) *err = 0;
    if (fd) *fd = -1;
    return -1;
}
void rpr_romfs_free(void *p) { free(p); }
void rpr_game_texture_replacement_free(void *pixels) { free(pixels); }

/* ---- T by hand: lists and pictures copied into this process's heap ---- */
static int64_t read_pages(rp_rd *a, uint32_t **pages) {
    const uint64_t n = rp_rd_u64(a);
    const void *p = rp_rd_exact(a, rpb_mul(n, 4));
    *pages = NULL;
    if (rp_rd_done(a) || n > PAGES_MAX || (n && !p)) return 0;
    uint32_t *copy = (uint32_t *)malloc(n ? (size_t)n * 4 : 4);
    if (!copy) return 0;
    if (n) memcpy(copy, p, (size_t)n * 4);
    *pages = copy;
    return (int64_t)n;
}
static int64_t ask_collect_written(uint32_t **pages) {
    rp_wr w;
    rp_wr_init(&w);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_COLLECT_WRITTEN, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) {
        rpx_failed("collect_written", st);
        *pages = NULL;
        return 0;
    }
    return read_pages(&a, pages);
}
static int64_t ask_collect_written_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) {
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, n > 0 ? (uint64_t)n : 0);
    rp_wr_bytes(&w, ranges ? (const void *)ranges : "", n > 0 ? (uint64_t)n * 16 : 0);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_COLLECT_WRITTEN_IN, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) {
        rpx_failed("collect_written_in", st);
        *pages = NULL;
        return 0;
    }
    return read_pages(&a, pages);
}
/* ---- the pages the game took before a submit (RP_OP_PAGES): kept for that submit's capture ---- */
#ifdef _WIN32
static SRWLOCK pg_lock = SRWLOCK_INIT;
#define PG_LOCK() AcquireSRWLockExclusive(&pg_lock)
#define PG_UNLOCK() ReleaseSRWLockExclusive(&pg_lock)
#else
static pthread_mutex_t pg_lock = PTHREAD_MUTEX_INITIALIZER;
#define PG_LOCK() pthread_mutex_lock(&pg_lock)
#define PG_UNLOCK() pthread_mutex_unlock(&pg_lock)
#endif
typedef struct { uint32_t *p; uint64_t n, cap; } pg_list;
static pg_list pg_kept, pg_left;   /* (the newest submit's pages, for its capture; any not taken by a capture) */
static uint64_t pg_ranges[RP_CAP_RANGES][2], pg_nranges;   /* (the ranges the game scanned for them) */
static int pg_has, pg_unsure;
static uint64_t cap_published[RP_CAP_RANGES][2], cap_published_n;   /* (the publisher's copy: cap_ranges) */
static int pg_add(pg_list *l, const uint32_t *p, uint64_t n) {
    if (!n) return 1;
    if (l->n + n > l->cap) {
        const uint64_t cap = (l->n + n) * 2;
        if (cap > PAGES_MAX) return 0;
        uint32_t *q = (uint32_t *)realloc(l->p, (size_t)cap * 4);
        if (!q) return 0;
        l->p = q, l->cap = cap;
    }
    memcpy(l->p + l->n, p, (size_t)n * 4);
    l->n += n;
    return 1;
}
int rpd_event_signal_a(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user, (void)out;
    const uint64_t gpu = rp_rd_u64(in), value = rp_rd_u64(in);
    if (value > 0xffffffffull || rp_rd_done(in)) return RP_E_CHECK;
    if (run && rp_r_vk && rp_r_vk->nvn_event_signal) rp_r_vk->nvn_event_signal(gpu, (uint32_t)value);
    return 0;
}
int rpd_pages(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user, (void)out;
    const uint64_t nr = rp_rd_u64(in);
    uint64_t rn = 0;
    const void *rr = rp_rd_bytes(in, &rn, RP_CAP_RANGES * 16);
    const uint64_t unsure = rp_rd_u64(in), n = rp_rd_u64(in);
    const void *p = rp_rd_exact(in, rpb_mul(n, 4));
    if (nr > RP_CAP_RANGES || !rr || rn != nr * 16 || n > PAGES_MAX || (n && !p) || unsure > 1 || rp_rd_done(in))
        return RP_E_CHECK;
    if (!run) return 0;
    const uint64_t limit = r_words[INIT_GUEST_SIZE] >> 12;
    PG_LOCK();
    if (pg_has) pg_add(&pg_left, pg_kept.p, pg_kept.n);   /* (a submit whose capture did not ask: for the collection) */
    pg_kept.n = 0;
    const uint32_t *q = (const uint32_t *)p;
    for (uint64_t i = 0; i < n; i++)
        if (q[i] < limit) pg_add(&pg_kept, q + i, 1);   /* (a page outside the window: refused) */
    memcpy(pg_ranges, rr, (size_t)rn), pg_nranges = nr;
    pg_unsure = (int)unsure, pg_has = 1;
    PG_UNLOCK();
    return 0;
}
/* whether every range of `a` lies inside one of `b` */
static int ranges_inside(const uint64_t (*a)[2], uint64_t na, const uint64_t (*b)[2], uint64_t nb) {
    for (uint64_t i = 0; i < na; i++) {
        int in = 0;
        for (uint64_t j = 0; j < nb && !in; j++) in = a[i][0] >= b[j][0] && a[i][1] <= b[j][1];
        if (!in && a[i][0] < a[i][1]) return 0;
    }
    return 1;
}
static int range_cmp(const void *x, const void *y) {
    const uint64_t *a = (const uint64_t *)x, *b = (const uint64_t *)y;
    return a[0] < b[0] ? -1 : a[0] > b[0];
}
/* the published ranges grown to hold these as well (sorted, joined where they touch, the closest joined past
   RP_CAP_RANGES): a submit's capture asks for its own pools' ranges, which differ from one submit to the next, so the
   game scans the union of those asked and each capture takes the pages of its own */
static void cap_publish(const uint64_t (*ranges)[2], int n) {
    if (!r_state || n <= 0) return;
    if (ranges_inside(ranges, (uint64_t)n, (const uint64_t(*)[2])cap_published, cap_published_n)) return;
    static uint64_t u[RP_CAP_RANGES * 2 + 1024][2];
    uint64_t m = 0;
    for (uint64_t k = 0; k < cap_published_n; k++) u[m][0] = cap_published[k][0], u[m][1] = cap_published[k][1], m++;
    for (int k = 0; k < n && m < sizeof u / sizeof u[0]; k++)
        if (ranges[k][0] < ranges[k][1]) u[m][0] = ranges[k][0], u[m][1] = ranges[k][1], m++;
    qsort(u, (size_t)m, sizeof u[0], range_cmp);
    uint64_t w = 0;
    for (uint64_t k = 0; k < m; k++) {
        if (w && u[k][0] <= u[w - 1][1]) {
            if (u[k][1] > u[w - 1][1]) u[w - 1][1] = u[k][1];
        } else {
            u[w][0] = u[k][0], u[w][1] = u[k][1], w++;
        }
    }
    while (w > RP_CAP_RANGES) {   /* (the two with the smallest gap joined) */
        uint64_t best = 0;
        for (uint64_t k = 1; k + 1 < w; k++)
            if (u[k + 1][0] - u[k][1] < u[best + 1][0] - u[best][1]) best = k;
        u[best][1] = u[best + 1][1];
        memmove(u[best + 1], u[best + 2], (size_t)(w - best - 2) * 16);
        w--;
    }
    ranges = (const uint64_t(*)[2])u, n = (int)w;
    const uint64_t s = __atomic_load_n(&r_state->cap_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&r_state->cap_seq, s | 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    for (int k = 0; k < n; k++)
        __atomic_store_n(&r_state->cap_ranges[k][0], ranges[k][0], __ATOMIC_RELAXED),
        __atomic_store_n(&r_state->cap_ranges[k][1], ranges[k][1], __ATOMIC_RELAXED);
    __atomic_store_n(&r_state->cap_n, (uint64_t)n, __ATOMIC_RELAXED);
    __atomic_store_n(&r_state->cap_gen, __atomic_load_n(&r_state->cap_gen, __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&r_state->cap_seq, (s | 1) + 1, __ATOMIC_RELEASE);
    memcpy(cap_published, ranges, (size_t)n * 16), cap_published_n = (uint64_t)n;
}
static int64_t pg_out(pg_list *l, uint32_t **pages) {
    *pages = l->p ? l->p : (uint32_t *)malloc(4);
    const int64_t n = (int64_t)l->n;
    l->p = NULL, l->n = l->cap = 0;
    return n;
}
/* (a submit's capture, the collection's lock held) its pages from the game's scan before the submit when they are for
   these very ranges, sure; else asked, with any it sent besides */
int64_t rpr_collect_written_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) {
    if (dirty_on()) return dirty_walk(ranges, n > 0 ? (uint64_t)n : 0, pages);   /* (taken here: collect_mu is held) */
    PG_LOCK();
    pg_list mine = {0, 0, 0};
    int sure = 0, why = 0;
    if (!pg_has) why = 1;
    else if (n <= 0 || !ranges_inside(ranges, (uint64_t)n, (const uint64_t(*)[2])pg_ranges, pg_nranges)) why = 2;
    else {
        /* (the pages in these ranges this capture's; the rest, in the ranges scanned besides, for the collection) */
        for (uint64_t i = 0; i < pg_kept.n; i++) {
            const uint64_t a = (uint64_t)pg_kept.p[i] << 12;
            int in = 0;
            for (int k = 0; k < n && !in; k++) in = a + 4096 > ranges[k][0] && a < ranges[k][1];
            pg_add(in ? &mine : &pg_left, pg_kept.p + i, 1);
        }
        pg_kept.n = 0, pg_has = 0;
        sure = !pg_unsure;
        if (!sure) why = 3;
    }
    PG_UNLOCK();
    if (why) {   /* (once a reason: why the capture asked the game) */
        static const char *const text[] = {"", "no pages came with the submit (the game's log says why)",
                                           "its ranges not inside those the game scanned", "a collection ran during the game's scan"};
        static uint32_t told;
        if (!(__atomic_fetch_or(&told, 1u << why, __ATOMIC_RELAXED) & (1u << why)))
            rpx_say("rp: a submit's capture asked the game: %s%s (once a reason)", text[why], "");
    }
    if (!sure) {
        uint32_t *asked = NULL;
        const int64_t k = ask_collect_written_in(ranges, n, &asked);
        if (k > 0 && asked) pg_add(&mine, asked, (uint64_t)k);
        free(asked);
        cap_publish(ranges, n);
    }
    return pg_out(&mine, pages);
}
/* ---- the game's write marks shared (rp_state dirty_shared, RP_DIRTY_OFF): the renderer takes them itself, as the host's
   collect_in does (host/rx_backend.c): a page's mark read relaxed and taken by an acquire exchange, so the data it
   marks is seen; 32 and 8 marks a load while none is set. The ranges are the game's (rp_ranges), bounded to the guest
   window here: a hostile game only hides or shows its own pages ---- */
static int dirty_on(void) { return r_state && r_arena && __atomic_load_n(&r_state->dirty_shared, __ATOMIC_ACQUIRE); }
static uint8_t *dirty_marks(void) {
    const uint64_t d = __atomic_load_n(&r_state->dirty_delta, __ATOMIC_RELAXED);
    return (uint8_t *)r_arena + RP_DIRTY_OFF + (d < 4096 ? d : 0);
}
/* the marks shared: [lo, hi) of the table, bounded (a hostile game's numbers only hide or show its own pages) */
static void dirty_span(uint64_t *lo, uint64_t *hi) {
    *lo = __atomic_load_n(&r_state->dirty_lo, __ATOMIC_RELAXED), *hi = __atomic_load_n(&r_state->dirty_hi, __ATOMIC_RELAXED);
    if (*hi > RP_DIRTY_BYTES) *hi = RP_DIRTY_BYTES;
    if (*lo > *hi) *lo = *hi;
}
static int64_t ask_collect_written_in(const uint64_t (*ranges)[2], int n, uint32_t **pages);
/* the parts of the ranges outside the shared marks, asked of the game (its own marks there), added to `out` */
static void dirty_ask_ends(const uint64_t (*r)[2], uint64_t nr, uint64_t lo, uint64_t hi, uint32_t **out, uint64_t *n,
                           uint64_t *cap) {
    uint64_t ends[2 * 64][2];
    int k = 0;
    for (uint64_t i = 0; i < nr; i++) {
        const uint64_t a = r[i][0], b = r[i][1];
        if (a >= b) continue;
        if (a < (lo << 12) && k < 128) ends[k][0] = a, ends[k][1] = b < (lo << 12) ? b : lo << 12, k++;
        if (b > (hi << 12) && k < 128) ends[k][0] = a > (hi << 12) ? a : hi << 12, ends[k][1] = b, k++;
    }
    if (!k) return;
    static uint32_t told;
    if (!__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED))
        rpx_say("rp: a range reaches the write marks the game kept, at its table's ends: asked by call%s%s (once)", "", "");
    uint32_t *asked = NULL;
    const int64_t m = ask_collect_written_in((const uint64_t(*)[2])ends, k, &asked);
    for (int64_t i = 0; i < m && asked; i++) {
        if (*n == *cap) {
            uint32_t *q = (uint32_t *)realloc(*out, (size_t)(*cap *= 2) * 4);
            if (!q) break;
            *out = q;
        }
        (*out)[(*n)++] = asked[i];
    }
    free(asked);
}
static int64_t dirty_walk(const uint64_t (*r)[2], uint64_t nr, uint32_t **pages) {
    uint8_t *const m = dirty_marks();
    uint64_t span_lo, span_hi;
    dirty_span(&span_lo, &span_hi);
    const uint64_t gsize = r_words[INIT_GUEST_SIZE];
    uint64_t n = 0, cap = 4096;
    uint32_t *out = (uint32_t *)malloc(cap * 4);
    if (!out) return *pages = NULL, 0;
    for (uint64_t i = 0; i < nr; i++) {
        const uint64_t lo = r[i][0], hi = r[i][1] < gsize ? r[i][1] : gsize;
        if (lo >= hi) continue;
        uint64_t p = lo >> 12, p1 = (hi + 4095) >> 12;
        if (p < span_lo) p = span_lo;   /* (the ends, the game's: asked below) */
        if (p1 > span_hi) p1 = span_hi;
        while (p < p1) {
            if (!(p & 255) && p + 256 <= p1) {   /* (256 marks a test while none is set: the host's widest step) */
                uint64_t w[32], any = 0;
                memcpy(w, m + p, sizeof w);
                for (int k = 0; k < 32; k++) any |= w[k];
                if (!any) {
                    p += 256;
                    continue;
                }
            }
            if (!(p & 31) && p + 32 <= p1) {
                uint64_t w[4];
                memcpy(w, m + p, 32);
                if (!(w[0] | w[1] | w[2] | w[3])) {
                    p += 32;
                    continue;
                }
            }
            if (!(p & 7) && p + 8 <= p1) {
                uint64_t w;
                memcpy(&w, m + p, 8);
                if (!w) {
                    p += 8;
                    continue;
                }
            }
            if (__atomic_load_n(&m[p], __ATOMIC_RELAXED) && __atomic_exchange_n(&m[p], 0, __ATOMIC_ACQUIRE)) {
                if (n == cap) {
                    uint32_t *q = (uint32_t *)realloc(out, (size_t)(cap *= 2) * 4);
                    if (!q) break;
                    out = q;
                }
                out[n++] = (uint32_t)p;
            }
            p++;
        }
    }
    dirty_ask_ends(r, nr, span_lo, span_hi, &out, &n, &cap);
    *pages = out;
    return (int64_t)n;
}
/* the game's published ranges, copied (its sequence lock); 0 when torn too long or none */
static uint64_t dirty_ranges(uint64_t (*out)[2]) {
    const rp_ranges *g = (const rp_ranges *)(const void *)((const uint8_t *)r_arena + RP_RANGES_OFF);
    for (int i = 0; i < SEQ_TRIES; i++) {
        const uint64_t s1 = __atomic_load_n(&g->seq, __ATOMIC_ACQUIRE);
        if (s1 & 1) {
            seq_pause();
            continue;
        }
        uint64_t n = __atomic_load_n(&g->n, __ATOMIC_RELAXED);
        if (n > RP_RANGES_MAX) n = RP_RANGES_MAX;
        for (uint64_t k = 0; k < n; k++)
            out[k][0] = __atomic_load_n(&g->r[k][0], __ATOMIC_RELAXED), out[k][1] = __atomic_load_n(&g->r[k][1], __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g->seq, __ATOMIC_RELAXED) == s1) return n;
    }
    return 0;
}

/* (the collection: its lock held from here until mark_written(NULL, 0)) asked, with the pages a submit sent that no
   capture took */
int64_t rpr_collect_written(uint32_t **pages) {
    if (dirty_on()) {   /* (taken here, from every GPU-mapped range the game published) */
        static uint64_t r[RP_RANGES_MAX][2];   /* (the collection's: collect_mu) */
        return dirty_walk((const uint64_t(*)[2])r, dirty_ranges(r), pages);
    }
    if (r_state) {
        const uint64_t s = __atomic_load_n(&r_state->collect_seq, __ATOMIC_RELAXED);
        if (!(s & 1)) __atomic_store_n(&r_state->collect_seq, s + 1, __ATOMIC_SEQ_CST);
    }
    uint32_t *asked = NULL;
    const int64_t k = ask_collect_written(&asked);
    PG_LOCK();
    pg_list mine = pg_left;
    pg_left = (pg_list){0, 0, 0};
    PG_UNLOCK();
    if (!mine.n) {
        *pages = asked;
        return k;
    }
    if (k > 0 && asked) pg_add(&mine, asked, (uint64_t)k);
    free(asked);
    return pg_out(&mine, pages);
}

/* The renderer's process reads no file the game hands it (the plan's section 9, fonts): what romfs_read brings it are the
   game's menu fonts, which vk_paint.cpp and vk_ui.cpp unpack (zstd, SARC) and parse (stb_truetype) in this process. They
   come from the builder instead, which reads them from its own index of the .nup and passes them with the start message
   (rp_font_pack.h): romfs_read answers from that pack, read with its bounds, and asks the game nothing. Without a pack the
   answer is none, and the menu draws with Libertinus, compiled in */
uint8_t *rpr_romfs_read(const char *rel, size_t *n, size_t limit) {
    *n = 0;
    uint64_t size = 0;
    const uint8_t *p = r_start ? rp_font_pack_find(r_start->fonts, r_start->fonts_size, rel, &size) : NULL;
    if (!p || (limit && size > limit)) {
        static int said;
        if (!__atomic_exchange_n(&said, 1, __ATOMIC_ACQ_REL))
            rpx_say("rp: romfs_read %s: not among the builder's fonts%s (never asked of the game)", rel ? rel : "",
                    r_start && r_start->fonts ? "" : ": none given");
        return NULL;
    }
    uint8_t *copy = (uint8_t *)malloc(size ? (size_t)size : 1);
    if (copy) memcpy(copy, p, (size_t)size), *n = (size_t)size;
    return copy;
}
void *rpr_game_texture_replacement_image(uint32_t id, uint32_t max_side, uint32_t *w_, uint32_t *h_) {
    *w_ = *h_ = 0;
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, id);
    rp_wr_u64(&w, max_side);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_GAME_TEXTURE_REPLACEMENT_IMAGE, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) {
        rpx_failed("game_texture_replacement_image", st);
        return NULL;
    }
    const uint64_t wd = rp_rd_u64(&a), ht = rp_rd_u64(&a);
    if (wd > 65536 || ht > 65536 || (max_side && (wd > max_side || ht > max_side))) return NULL;
    const void *p = rp_rd_exact(&a, rpb_mul(rpb_mul(wd, ht), 4));
    if (!p || rp_rd_done(&a)) return NULL;
    void *copy = malloc((size_t)(wd * ht * 4));
    if (copy) memcpy(copy, p, (size_t)(wd * ht * 4)), *w_ = (uint32_t)wd, *h_ = (uint32_t)ht;
    return copy;
}
const char *rpr_engine_text(const char *lang, const char *english) {
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_str(&w, lang);
    rp_wr_str(&w, english);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_ENGINE_TEXT, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) {
        rpx_failed("engine_text", st);
        return english;
    }
    const uint64_t same = rp_rd_u64(&a);
    const char *r = rp_rd_str(&a, RP_STR_MAX);
    if (rp_rd_done(&a) || same) return english;
    return rpx_intern(r);
}
int rpr_ab_value(const char *name, int normal) {
    if (!r_words[INIT_AB]) return normal;   /* (no A/B planned: the host would answer `normal` too) */
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, (uint64_t)(int64_t)normal);
    rp_wr_str(&w, name);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_AB_VALUE, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) return normal;
    return (int)(int64_t)rp_rd_u64(&a);
}

/* ---- the calls served by hand ---- */
int rpd_nvn_wait(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t fence = rp_rd_u64(in), timeout = rp_rd_u64(in);
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_r_vk || !rp_r_vk->nvn_wait) return RP_E_OP;
    rp_wr_u64(out, (uint64_t)(int64_t)rp_r_vk->nvn_wait(fence, timeout));
    return 0;
}

/* where the renderer writes a shot's picture: its own folder, the ticket's name (none: the path asked, as in one process) */
static int spool_path(uint64_t ticket, char *out, size_t cap) {
    const char *dir = r_start ? r_start->spool_dir : NULL;
    if (!dir || !*dir || !ticket) return 0;
    return (size_t)snprintf(out, cap, "%s/rp-shot-%016llx.png", dir, (unsigned long long)ticket) < cap;
}
static uint8_t *read_spool(const char *path, uint64_t *n) {
    FILE *f = fopen(path, "rb");
    uint8_t *p = NULL;
    *n = 0;
    if (f && !fseek(f, 0, SEEK_END)) {
        const long len = ftell(f);
        if (len > 0 && (uint64_t)len < RP_BIG_MAX - 4096 && !fseek(f, 0, SEEK_SET) && (p = (uint8_t *)malloc((size_t)len)) &&
            fread(p, 1, (size_t)len, f) == (size_t)len)
            *n = (uint64_t)len;
        else
            free(p), p = NULL;
    }
    if (f) fclose(f);
    remove(path);
    return p;
}
static void shot_done_tramp(void *ctx, int64_t present, int ok) {
    char spool[4200];
    uint64_t n = 0;
    uint8_t *png = ok && spool_path((uint64_t)(uintptr_t)ctx, spool, sizeof spool) ? read_spool(spool, &n) : NULL;
    if (ok && spool_path((uint64_t)(uintptr_t)ctx, spool, sizeof spool) && !png) ok = 0;
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, (uint64_t)(uintptr_t)ctx);
    rp_wr_u64(&w, (uint64_t)present);
    rp_wr_u64(&w, (uint64_t)(int64_t)ok);
    rp_wr_bytes(&w, png, n);
    free(png);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_SHOT_DONE, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) rpx_failed("shot's done", st);
}
static int shot_serve(rp_rd *in, rp_wr *out, int run, int full) {
    const uint64_t after = rp_rd_u64(in), ticket = rp_rd_u64(in);
    const char *path = rp_rd_str(in, 4096);
    if (rp_rd_done(in)) return RP_E_CHECK;
    if (!run) return 0;
    void (*done)(void *, int64_t, int) = ticket ? shot_done_tramp : NULL;
    void *ctx = (void *)(uintptr_t)ticket;
    char spool[4200];
    if (spool_path(ticket, spool, sizeof spool)) path = spool;
    int r;
    if (full) r = rp_r_vk && rp_r_vk->shot_full ? rp_r_vk->shot_full(path, done, ctx) : 0;
    else r = rp_r_vk && rp_r_vk->shot ? rp_r_vk->shot(path, (int64_t)after, done, ctx) : 0;
    rp_wr_u64(out, (uint64_t)(int64_t)r);
    return 0;
}
int rpd_shot(void *user, rp_rd *in, rp_wr *out, int run) { (void)user; return shot_serve(in, out, run, 0); }
int rpd_shot_full(void *user, rp_rd *in, rp_wr *out, int run) { (void)user; return shot_serve(in, out, run, 1); }

static void trial_apply_tramp(void *state, uint64_t generation) {
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, (uint64_t)(uintptr_t)state);
    rp_wr_u64(&w, generation);
    rp_rd a;
    const int st = rpx_call(rp_r_ep, RP_CB_TRIAL_APPLY, NULL, &w, &a);
    rp_wr_free(&w);
    if (st) rpx_failed("output_trial_publish's apply", st);
}
int rpd_output_trial_publish(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t serial = rp_rd_u64(in), token = rp_rd_u64(in);
    if (rp_rd_done(in) || token > 8) return RP_E_CHECK;
    if (!run) return 0;
    if (!rp_r_vk || !rp_r_vk->output_trial_publish) return RP_E_OP;
    const int r = rp_r_vk->output_trial_publish(serial, token ? trial_apply_tramp : NULL, (void *)(uintptr_t)token);
    rp_wr_u64(out, (uint64_t)(int64_t)r);
    return 0;
}

/* texels: the buffer's address checked to hold what the copy may reach (every row at most 16 bytes a texel, as the
   widest format's), or the copy padded to that much */
static uint64_t texels_reach(const NVNcopyRegion *r, uint64_t row, uint64_t img) {
    if (!r || r->width <= 0 || r->height <= 0 || r->depth < 0) return 0;
    const uint64_t wb = (uint64_t)r->width * 16, depth = r->depth > 1 ? (uint64_t)r->depth : 1;
    const uint64_t rows = rpb_mul((uint64_t)r->height, row ? row : wb), slices = rpb_mul(depth, img ? img : rows);
    const uint64_t n = slices + rows + wb;
    return n > RP_BIG_MAX ? 0 : n;
}
static int texels_serve(rp_rd *in, rp_wr *out, int run, int write) {
    (void)out;
    const uint64_t level = rp_rd_u64(in), layer0 = rp_rd_u64(in), row = rp_rd_u64(in), img = rp_rd_u64(in);
    const nvn_tex *ts = (const nvn_tex *)rp_rd_shared(in, sizeof(nvn_tex));
    const NVNcopyRegion *rs = (const NVNcopyRegion *)rp_rd_shared(in, sizeof(NVNcopyRegion));
    /* (rule 0: the texture and the region copied once, here; the reach below and the renderer's copy read these copies. The
       region read twice in the game's memory let a game grow it between the reach and the copy, past the padded buffer) */
    nvn_tex tc;
    NVNcopyRegion rc;
    const nvn_tex *t = ts ? (memcpy(&tc, ts, sizeof tc), &tc) : NULL;
    const NVNcopyRegion *r = rs ? (memcpy(&rc, rs, sizeof rc), &rc) : NULL;
    const uint64_t kind = rp_rd_u64(in);
    const uint64_t reach = texels_reach(r, row, img);
    void *data = NULL;
    uint8_t *padded = NULL;
    if (kind == 1) {
        const uint64_t p = rp_rd_u64(in);
        if (!reach || !rp_mem_holds(&rp_shared_mem, p, reach)) in->bad = 1;
        data = (void *)(uintptr_t)p;
    } else if (kind == 2 && write) {
        uint64_t n = 0;
        const void *p = rp_rd_bytes(in, &n, RP_BIG_MAX);
        if (!p || !reach) in->bad = 1;
        else if (run) {
            padded = (uint8_t *)calloc(1, (size_t)(n > reach ? n : reach));
            if (padded) memcpy(padded, p, (size_t)n);
            data = padded;
        }
    } else {
        in->bad = 1;
    }
    if (rp_rd_done(in) || !t || !r) {
        free(padded);
        return RP_E_CHECK;
    }
    if (!run) return 0;
    if (!data || !rp_r_vk) {
        free(padded);
        return RP_E_SYS;
    }
    if (write && rp_r_vk->nvn_write_texels)
        rp_r_vk->nvn_write_texels(t, (unsigned)level, (unsigned)layer0, r, (const uint8_t *)data, row, img);
    else if (!write && rp_r_vk->nvn_read_texels)
        rp_r_vk->nvn_read_texels(t, (unsigned)level, (unsigned)layer0, r, (uint8_t *)data, row, img);
    free(padded);
    return 0;
}
int rpd_nvn_read_texels(void *user, rp_rd *in, rp_wr *out, int run) { (void)user; return texels_serve(in, out, run, 0); }
int rpd_nvn_write_texels(void *user, rp_rd *in, rp_wr *out, int run) { (void)user; return texels_serve(in, out, run, 1); }

/* ---- nvn_submit, nvn_submit_q: the recordings as arena offsets, copied by the renderer before anything reads them
   (rp_rec_copy.h, the plan's rule 0). A copy lives until the replay has passed its submit, as the host keeps its own
   (host/nvn_native.c free_dead_copies: after the values handed out by then) ---- */
#define REC_SUBMIT_MAX 0x10000u   /* (command buffers in one submit: the game's are a handful) */

#define REC_KEPT_MAX (1u << 20)   /* (copies not yet let go: past this many the replay is not passing them) */
typedef struct { uint8_t *block; uint64_t after; } rec_kept;
static rec_kept *rec_keep;
static size_t rec_nkeep, rec_cap;
#ifdef _WIN32
static SRWLOCK rec_lock = SRWLOCK_INIT;
#define REC_LOCK() AcquireSRWLockExclusive(&rec_lock)
#define REC_UNLOCK() ReleaseSRWLockExclusive(&rec_lock)
#else
static pthread_mutex_t rec_lock = PTHREAD_MUTEX_INITIALIZER;
#define REC_LOCK() pthread_mutex_lock(&rec_lock)
#define REC_UNLOCK() pthread_mutex_unlock(&rec_lock)
#endif
static void rec_let_go(uint64_t done) {   /* (rec_lock) */
    for (size_t i = 0; i < rec_nkeep;)
        if (rec_keep[i].after <= done) free(rec_keep[i].block), rec_keep[i] = rec_keep[--rec_nkeep];
        else i++;
}
static int rec_add(uint8_t *block, uint64_t after) {   /* (rec_lock) */
    if (rec_nkeep == rec_cap) {
        if (rec_cap >= REC_KEPT_MAX) return 0;
        const size_t cap = rec_cap ? rec_cap * 2 : 1024;
        rec_kept *k = (rec_kept *)realloc(rec_keep, cap * sizeof *k);
        if (!k) return 0;
        rec_keep = k, rec_cap = cap;
    }
    rec_keep[rec_nkeep].block = block, rec_keep[rec_nkeep].after = after, rec_nkeep++;
    return 1;
}
static int submit_serve(rp_rd *in, int run, int with_queue) {
    const uint64_t n = rp_rd_u64(in), queue = rp_rd_u64(in);
    if (n > REC_SUBMIT_MAX) in->bad = 1;
    uint64_t offs[64], *offp = in->bad || n <= 64 ? offs : (uint64_t *)malloc((size_t)n * 8);   /* (sized once n is bounded) */
    if (!offp) return RP_E_SYS;
    for (uint64_t i = 0; i < n && !in->bad; i++) offp[i] = rp_rd_u64(in);
    int st = rp_rd_done(in) || (!with_queue && queue) ? RP_E_CHECK : 0;
    if (!st && run && (!rp_r_vk || (with_queue ? !rp_r_vk->nvn_submit_q : !rp_r_vk->nvn_submit))) st = RP_E_OP;
    if (st || !run) {
        if (offp != offs) free(offp);
        return st;
    }
    uint64_t *handles = (uint64_t *)calloc(n ? (size_t)n : 1, 8);
    uint8_t **blocks = (uint8_t **)calloc(n ? (size_t)n : 1, sizeof *blocks);
    if (!handles || !blocks) {
        free(handles), free(blocks);
        if (offp != offs) free(offp);
        return RP_E_SYS;
    }
    uint64_t top = __atomic_load_n(&RENDER_ARENA->top, __ATOMIC_ACQUIRE);
    if (top > RENDER_ARENA_SIZE) top = RENDER_ARENA_SIZE;
    int refused = 0;
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t *c = rp_rec_copy((const uint8_t *)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_HEAD, top, offp[i], &blocks[i]);
        handles[i] = (uint64_t)(uintptr_t)c;
        if (offp[i] && !c) refused++;
    }
    if (offp != offs) free(offp);
    if (refused) {
        static int said;
        if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 8)
            rpx_say("rp: a submit's recording refused (%s%s)", "not a recording's copy in the render arena", "");
    }
    if (with_queue) rp_r_vk->nvn_submit_q(handles, (int)n, queue);
    else rp_r_vk->nvn_submit(handles, (int)n);
    /* (the copies stay until the replay has passed every value handed out by now, this submit's among them) */
    const uint64_t after = rp_r_vk->nvn_pushed ? rp_r_vk->nvn_pushed() : 0;
    const uint64_t done = rp_r_vk->nvn_replayed ? rp_r_vk->nvn_replayed() : 0;
    int lost = 0;
    REC_LOCK();
    rec_let_go(done);
    for (uint64_t i = 0; i < n; i++)
        if (blocks[i] && !rec_add(blocks[i], after)) lost = 1;   /* (kept nowhere: left allocated, never freed under the replay) */
    REC_UNLOCK();
    if (lost) rpx_failed("nvn_submit (more recording copies held than the replay can be behind)", RP_E_PROTO);
    free(handles), free(blocks);
    return 0;
}
int rpd_nvn_submit(void *user, rp_rd *in, rp_wr *out, int run) { (void)user, (void)out; return submit_serve(in, run, 0); }
int rpd_nvn_submit_q(void *user, rp_rd *in, rp_wr *out, int run) { (void)user, (void)out; return submit_serve(in, run, 1); }

/* ---- the start: mkwvk_init with this process's proxy host, run on the twin of the game's thread that asked ---- */
/* The game never reads a fence lower than in one process: the values nvn_fence and nvn_pushed answer only move inside a
   call of the game's (gpu/vk/vk_replay.cpp: q_values is handed out when a submit or a present is taken from the caller,
   enqueue's ++q_values and the synchronous paths', and an async present reuses its job's value; pushed, read only with
   the render thread and the sync waits off, moves in run_submit on the submitting thread), and this is run after each
   call this process serves, before its answer is posted (rpx_serve). A value the game reads is then at least what its
   own calls made, as in one process; the publisher only adds what moved since. replayed may lag (by up to its tick),
   which only makes the game wait or keep a recording a little longer: nvn_wait asks when the published value is short */
static volatile int r_started;   /* the renderer's start answered yes: its counters may be asked from then on */
static void publish(void) {
    /* (not before the start: in one process nothing asks nvn_replayed before it, and NVIDIA's driver faults when it is) */
    if (!r_state || !r_inited || !rp_r_vk || !__atomic_load_n(&r_started, __ATOMIC_ACQUIRE)) return;
    if (rp_r_vk->nvn_fence) atomic_max(&r_state->fence, rp_r_vk->nvn_fence());
    if (rp_r_vk->nvn_replayed) atomic_max(&r_state->replayed, rp_r_vk->nvn_replayed());
}

/* (phase 4: the window is this process's, gpu/proc/rp_window.c; weak, for a stub built without it. Windows: no weak
   symbols (the MSVC route's linker has none to give a null): always linked, rp_window_win.c or, built with RP_NO_WINDOW,
   rp_main.c's stand-ins) */
#ifdef _WIN32
#define RP_WINDOW_WEAK
#define RP_WINDOW_HAS(f) 1
#else
#define RP_WINDOW_WEAK __attribute__((weak))
#define RP_WINDOW_HAS(f) ((f) != NULL)
#endif
void *rp_window_hwnd(void) RP_WINDOW_WEAK;
void rp_window_started(int ok, const MkwVkRenderer *vk) RP_WINDOW_WEAK;
void rp_window_host(MkwVkHost *h) RP_WINDOW_WEAK;

/* capabilities and renderer_status, as the game asked for them, published for it to read in place (rp_state pub_seq):
   renderer_status every millisecond, capabilities every 10 (its generation moves on a card, monitor or HDR change) */
static void publish_pub(int caps_too) {
    if (!r_state || !r_arena || !r_inited || !rp_r_vk || !__atomic_load_n(&r_started, __ATOMIC_ACQUIRE)) return;
    const uint64_t want = __atomic_load_n(&r_state->pub_want, __ATOMIC_ACQUIRE);
    if (!(want & 15) || (!(want & 14) && !caps_too)) return;
    static LsCapabilities caps;   /* (the publisher's thread alone) */
    static LsRendererStatus status;
    static LsStartupView view;
    static MkwVkJitter jit;
    int cr = 0, sr = 0, vr = 0;
    const int do_caps = (want & 1) && caps_too && rp_r_vk->capabilities, do_status = (want & 2) && rp_r_vk->renderer_status;
    const int do_view = (want & 4) && rp_r_vk->startup_view, do_jit = (want & 8) && rp_r_vk->jitter_sample;
    if (do_caps) memset(&caps, 0, sizeof caps), cr = rp_r_vk->capabilities(&caps);
    if (do_status) memset(&status, 0, sizeof status), sr = rp_r_vk->renderer_status(&status);
    if (do_view) memset(&view, 0, sizeof view), vr = rp_r_vk->startup_view(&view);
    if (do_jit) memset(&jit, 0, sizeof jit), rp_r_vk->jitter_sample(&jit);
    uint8_t *pub = (uint8_t *)r_arena + RP_PUB_OFF;
    const uint64_t seq = __atomic_load_n(&r_state->pub_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&r_state->pub_seq, seq | 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (do_caps) memcpy(pub, &caps, sizeof caps), __atomic_store_n(&r_state->caps_ret, (int64_t)cr, __ATOMIC_RELAXED);
    if (do_status)
        memcpy(pub + RP_PUB_STATUS, &status, sizeof status),
            __atomic_store_n(&r_state->status_ret, (int64_t)sr, __ATOMIC_RELAXED);
    if (do_view) memcpy(pub + RP_PUB_VIEW, &view, sizeof view), __atomic_store_n(&r_state->view_ret, (int64_t)vr, __ATOMIC_RELAXED);
    if (do_jit) memcpy(pub + RP_PUB_JITTER, &jit, sizeof jit);
    /* (a value once published stays: bits 2 to 5 capabilities, renderer_status, startup_view, jitter_sample there, beside
       the count from 256 up) */
    const uint64_t has = (seq & 60) | (do_caps ? 4 : 0) | (do_status ? 8 : 0) | (do_view ? 16 : 0) | (do_jit ? 32 : 0);
    __atomic_store_n(&r_state->pub_seq, ((seq >> 8) + 1) << 8 | has, __ATOMIC_RELEASE);
}

/* the real renderer's table, its start wrapped to say when the counters may be published */
static MkwVkRenderer r_vk_copy;
static int (*r_real_start)(void *hwnd);
static int start_then_publish(void *hwnd) {
    if (RP_WINDOW_HAS(rp_window_hwnd)) hwnd = rp_window_hwnd();   /* (this process's window, made now; NULL: none, headless) */
    const int ok = r_real_start ? r_real_start(hwnd) : 0;
    if (RP_WINDOW_HAS(rp_window_started)) rp_window_started(ok, &r_vk_copy);
    if (ok) __atomic_store_n(&r_started, 1, __ATOMIC_RELEASE);
    else rpx_say("the renderer did not start%s%s", "", "");
    return ok;
}

/* LONGSHOT_RP_HOT_SPIN: how long (us) a twin whose game thread called within the last 2 ms spins for its next call
   (rp_endpoint_hot_spin). Unset: 1000 where 8 or more logical CPUs are left after the game's reserved ones (the spinning
   twins have cores of their own), else 0; 0: off */
static void hot_spin_choose(uint64_t reserved) {
    int64_t us = -1;
    const char *e = getenv("LONGSHOT_RP_HOT_SPIN");
    if (e && *e) us = strtoll(e, NULL, 10);
    int left = cpu_count() - __builtin_popcountll(reserved);
    if (us < 0) us = left >= 8 ? 1000 : 0;
    if (us > 100000) us = 100000;
    rp_endpoint_hot_spin(rp_r_ep, us * 1000);
    char line[160];
    snprintf(line, sizeof line, "rp: the twins of hot slots spin %lld us for the next call (%d logical CPUs left to the "
             "renderer; LONGSHOT_RP_HOT_SPIN)", (long long)us, left);
    rpx_log_fn(line);
}
static int dec_init(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    uint64_t w[INIT_WORDS];
    for (int i = 0; i < INIT_WORDS; i++) w[i] = rp_rd_u64(in);
    if (rp_rd_done(in) || w[INIT_VERSION] != MKWVK_API_VERSION) return RP_E_CHECK;
    /* (the guest window must be where this process mapped it, no larger) */
    if (!r_start || w[INIT_GUEST] != (uint64_t)(uintptr_t)r_start->guest || !w[INIT_GUEST_SIZE] ||
        w[INIT_GUEST_SIZE] > r_start->guest_size)
        return RP_E_CHECK;
    if (!run) return 0;
    if (__atomic_load_n(&r_inited, __ATOMIC_ACQUIRE)) return RP_E_CHECK;   /* (once a run) */
    memcpy(r_words, w, sizeof r_words);
    hot_spin_choose(w[INIT_CPUS]);
    rp_shared_mem.guest_lo = w[INIT_GUEST];
    rp_shared_mem.guest_hi = w[INIT_GUEST] + w[INIT_GUEST_SIZE];
    rp_shared_mem.arena = 1;
    rp_gen_render_host(&r_host);
    if (RP_WINDOW_HAS(rp_window_host)) rp_window_host(&r_host);   /* (the window's input answered by the window here: phase 4) */
    const MkwVkRenderer *vk = r_start->init ? r_start->init(&r_host) : NULL;
    if (vk && vk->version != MKWVK_API_VERSION) vk = NULL;
    if (vk) {
        r_vk_copy = *vk;
        r_real_start = vk->start;
        r_vk_copy.start = start_then_publish;
        vk = &r_vk_copy;
    } else {
        rpx_say("mkwvk_init gave no renderer (its log lines say why)%s%s", "", "");
    }
    rp_r_vk = vk;
    /* (invalidate_quick's marks copied where the game reads them: before the first mark, which comes after the start) */
    if (vk && r_start->inval_share && r_arena) {   /* (the slow invalidate answered in the game: rp_inval.h) */
        const int ok = r_start->inval_share((uint8_t *)r_arena + RP_INV_OFF, RP_INV_BYTES);
        rpx_say("rp: the slow invalidate answered in the game where nothing is to be done: %s%s",
                ok ? "yes" : "no (invalidate_quick off, the render thread, or readback diagnostics)", "");
    }
    if (vk && r_start->marks_mirror && r_arena) {
        uint8_t *q = (uint8_t *)r_arena + RP_QMARKS_OFF;
        const int ok = r_start->marks_mirror(q, q + RP_QMARK_BYTES, q + 2 * RP_QMARK_BYTES, RP_QMARK_BYTES);
        __atomic_store_n(&r_state->quick_local, (uint64_t)ok, __ATOMIC_RELEASE);
        rpx_say("rp: invalidate_quick answered in the game: %s%s",
                ok ? "yes" : "no (invalidate_quick off, or the write-back marks not kept: RX_VK_WB_LEARN_FAST=0)", "");
    } else if (vk) {
        rpx_say("rp: invalidate_quick answered in the game: no (%s%s)",
                r_start->marks_mirror ? "no control arena" : "longshot_vk has no mkwvk_marks_mirror", "");
    }
    __atomic_store_n(&r_inited, 1, __ATOMIC_RELEASE);
    if (vk) __atomic_store_n(&r_state->serving, 1, __ATOMIC_RELEASE);
    publish();
    rp_wr_u64(out, vk ? vk->version : 0);
    return 0;
}
int rps_init(void *user, const rp_msg *in, rp_msg *out) { return rpx_serve(user, in, out, dec_init); }
int rpk_init(const rp_msg *in) { return rpx_check(in, dec_init); }
static int dec_texture_decode(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user;
    const uint64_t format = rp_rd_u64(in), w = rp_rd_u64(in), h = rp_rd_u64(in), bhl2 = rp_rd_u64(in);
    uint64_t size = 0;
    const void *data = rp_rd_bytes(in, &size, RP_BIG_MAX);
    if (rp_rd_done(in) || !data || w > 16384 || h > 16384 || bhl2 > 5 || format > 0xFFFFFFFFu) return RP_E_CHECK;
    if (!run) return 0;
    if (!r_start || !r_start->texture_decode) {
        rp_wr_u64(out, (uint64_t)(int64_t)-3);
        rp_wr_bytes(out, NULL, 0);
        return 0;
    }
    const uint64_t n = w * h * 4;
    const size_t at_r = rp_wr_alloc(out, 8, 8);
    const size_t at_px = rp_wr_bytes_at(out, NULL, n);
    if (out->bad) return RP_E_TOO_BIG;
    const int r = r_start->texture_decode((uint32_t)format, (uint32_t)w, (uint32_t)h, (uint32_t)bhl2, data, size,
                                          out->p + at_px);
    const uint64_t rw = (uint64_t)(int64_t)r;
    memcpy(out->p + at_r, &rw, 8);
    if (r != 1) {   /* (no picture: the answer is the result alone, its bytes dropped) */
        out->len = at_r + 8;
        rp_wr_bytes(out, NULL, 0);
    }
    return 0;
}
int rps_texture_decode(void *user, const rp_msg *in, rp_msg *out) { return rpx_serve(user, in, out, dec_texture_decode); }
int rpk_texture_decode(const rp_msg *in) { return rpx_check(in, dec_texture_decode); }

/* RP_OP_BATCH: the game's one-way calls, in its order, each checked before any runs; their structs' copies trusted
   where the renderer asks where a struct lies (descriptor_ok), for this thread, while they run */
static int dec_batch(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)out;
    for (int pass = run ? 0 : 1; pass < 2; pass++) {   /* (run: checked whole first, then run) */
        rp_rd r = *in;
        while (r.at < r.len) {
            const uint64_t op = rp_rd_u64(&r);
            uint64_t n = 0;
            const void *p = rp_rd_bytes(&r, &n, RP_BIG_MAX);
            if (r.bad || !p || op >= RP_OPS || !rp_gen_async[op]) return RP_E_CHECK;
            rp_rd sub;
            rp_rd_init(&sub, p, (size_t)n);
            if (pass == 0) {
                if (rp_gen_async[op](user, &sub, NULL, 0)) return RP_E_CHECK;
            } else if (run) {
                rp_wr scratch;
                rp_wr_init(&scratch);
                if (r_start && r_start->trust_copies) r_start->trust_copies(in->p, in->len);
                rp_gen_async[op](user, &sub, &scratch, 1);
                if (r_start && r_start->trust_copies) r_start->trust_copies(NULL, 0);
                rp_wr_free(&scratch);
            }
        }
        if (r.bad) return RP_E_CHECK;
        if (!run) return 0;
    }
    return 0;
}
/* The batches carried on the game's calls (rp_marshal.c rpx_attached), run in their numbers' order: a call waits until
   the batch before its own (or the newest given out before it was made) ran. 10 s without it: the game is broken */
static uint64_t att_done;   /* (the newest batch run; att_lock to move on, atomic to read) */
static int att_over;
#ifdef _WIN32
static SRWLOCK att_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE att_cv = CONDITION_VARIABLE_INIT;
#else
static pthread_mutex_t att_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t att_cv = PTHREAD_COND_INITIALIZER;
#endif
static int att_wait(uint64_t min) {
    if (__atomic_load_n(&att_done, __ATOMIC_ACQUIRE) >= min) return 0;
    const int64_t until = mono_ns() + 10000000000ll;
#ifdef _WIN32
    AcquireSRWLockExclusive(&att_lock);
    while (att_done < min && !att_over && mono_ns() < until) SleepConditionVariableSRW(&att_cv, &att_lock, 100, 0);
    const int ok = att_done >= min;
    ReleaseSRWLockExclusive(&att_lock);
#else
    pthread_mutex_lock(&att_lock);
    while (att_done < min && !att_over && mono_ns() < until) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += 100000000;
        if (t.tv_nsec >= 1000000000) t.tv_sec++, t.tv_nsec -= 1000000000;
        pthread_cond_timedwait(&att_cv, &att_lock, &t);
    }
    const int ok = att_done >= min;
    pthread_mutex_unlock(&att_lock);
#endif
    if (!ok) rpx_say("rp: a call waited for the one-way calls before it, and they never came%s%s", "", "");
    return ok ? 0 : RP_E_CHECK;
}
static void att_set(uint64_t seq) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&att_lock);
    if (seq > att_done) __atomic_store_n(&att_done, seq, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&att_lock);
    WakeAllConditionVariable(&att_cv);
#else
    pthread_mutex_lock(&att_lock);
    if (seq > att_done) __atomic_store_n(&att_done, seq, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&att_cv);
    pthread_mutex_unlock(&att_lock);
#endif
}
static void attached_end(void) {
    __atomic_store_n(&att_over, 1, __ATOMIC_RELEASE);
    att_set(0);
}
/* (a call refused before its batch ran: its number passed once those before it are done, so the next waits for nothing
   that will never come; the one-way calls in it are lost, as a refused call's own) */
static void att_dropped(uint64_t seq) {
    (void)att_wait(seq - 1);
    if (__atomic_load_n(&att_done, __ATOMIC_ACQUIRE) < seq) {
        char n[24];
        snprintf(n, sizeof n, "%llu", (unsigned long long)seq);
        rpx_say("rp: a call was refused, and the one-way calls it carried (batch %s%s) dropped", n, "");
    }
    att_set(seq);
}
static int attached(void *user, rp_rd *batch, uint64_t seq, uint64_t min, int run) {
    if (!run) return batch ? dec_batch(user, batch, NULL, 0) : 0;
    if (batch && seq != min + 1) return RP_E_CHECK;
    const int w = att_wait(min);
    if (w) return w;
    if (!batch) return 0;
    if (__atomic_load_n(&att_done, __ATOMIC_ACQUIRE) >= seq) return RP_E_CHECK;   /* (a number twice) */
    const int st = dec_batch(user, batch, NULL, 1);
    att_set(seq);   /* (even refused: the game ends on it, and nothing must wait on) */
    return st ? RP_E_CHECK : 0;
}
int rps_batch(void *user, const rp_msg *in, rp_msg *out) { return rpx_serve(user, in, out, dec_batch); }
int rpk_batch(const rp_msg *in) { return rpx_check(in, dec_batch); }

/* (no arguments of its own, but like every call it carries the game's queued one-way calls, which run first: with
   none allowed it was refused whenever one was waiting, as when a texture release came just before the close) */
static int dec_close_asked(void *user, rp_rd *in, rp_wr *out, int run) {
    (void)user, (void)out;
    if (rp_rd_done(in)) return -1;
    if (run && r_start && r_start->close_asked) r_start->close_asked();
    return 0;
}
int rps_close_asked(void *user, const rp_msg *in, rp_msg *out) { return rpx_serve(user, in, out, dec_close_asked); }
int rpk_close_asked(const rp_msg *in) { return rpx_check(in, dec_close_asked); }

/* the publisher: replayed moves on its own (the replay thread), so it is published every 100 us besides after each
   call; nvn_replayed also runs the renderer's queue_flush_poll, which the game's polls used to drive */
static volatile int pub_stop;
#ifdef _WIN32
static DWORD WINAPI publisher(LPVOID a) {
    (void)a;
    for (unsigned i = 0; !pub_stop; i++) {
        publish(), publish_pub(i % 10 == 0);
        if (r_start->inval_tick && __atomic_load_n(&r_started, __ATOMIC_ACQUIRE)) r_start->inval_tick();
        Sleep(1);
    }
    return 0;
}
#else
static void *publisher(void *a) {
    (void)a;
    /* (every millisecond, as on Windows: the counters are also published after each call served (rpx_after_serve),
       and every value the game reads in place falls back to a call while it is not there yet, so a slower tick only
       sends a few more of those calls. At 100 us it woke a core 10,000 times a second) */
    const struct timespec tick = {0, 1000000};
    for (unsigned i = 0; !__atomic_load_n(&pub_stop, __ATOMIC_ACQUIRE); i++) {
        publish();
        publish_pub(i % 10 == 0);
        if (r_start->inval_tick && __atomic_load_n(&r_started, __ATOMIC_ACQUIRE)) r_start->inval_tick();
        counts_report();
        nanosleep(&tick, NULL);
    }
    return NULL;
}
#endif

static void log_render(const char *line) { fprintf(stderr, "render: %s\n", line); }

int rp_render_run(void *arena, size_t size, intptr_t peer, const rp_render_start *st) {
    r_start = st;
    rpx_side = 1;
    rpx_exit_when_gone = st->exit_when_gone;
    rpx_log_fn = log_render;   /* (its stderr: the builder tees it into the run's log) */
    rp_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.arena = arena, cfg.size = size, cfg.side = RP_SIDE_RENDER;
    cfg.ops = rp_gen_render_ops, cfg.n_ops = RP_OPS;
    cfg.calls_hash = RP_CALLS_HASH;
    cfg.spin_ns = -1, cfg.peer = peer;
    cfg.wake = st->wake;   /* (Windows; NULL and unused on Linux) */
    rp_endpoint *ep;
    const int r = rp_endpoint_open(&cfg, &ep);
    if (r) {
        rpx_say("the control arena refused (%s%s)", rp_error_name(r), "");
        return 3;
    }
    rp_r_ep = ep;
    r_state = rp_endpoint_state(ep);
    r_arena = arena;
    rpx_after_serve = publish;
    rpx_attached = attached;
    rpx_dropped = att_dropped;
    rpx_install_refused();
#ifdef _WIN32
    HANDLE pub = CreateThread(NULL, 0, publisher, NULL, 0, NULL);
#else
    pthread_t pub;
    const int has_pub = pthread_create(&pub, NULL, publisher, NULL) == 0;
#endif
    while (!rp_peer_gone(ep) && !(st->should_end && st->should_end())) {
#ifdef _WIN32
        Sleep(50);
#else
        const struct timespec t = {0, 50000000};
        nanosleep(&t, NULL);
#endif
    }
    __atomic_store_n(&pub_stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    if (pub) WaitForSingleObject(pub, INFINITE), CloseHandle(pub);
#else
    if (has_pub) pthread_join(pub, NULL);
#endif
    rpx_after_serve = NULL;
    attached_end();
    rpx_say("%s: serving ends", rp_peer_gone(ep) ? "the game is gone" : "the builder said the run ends", "");
    if (st->exit_when_gone) {   /* (now: the renderer's threads must not run on into a peer that is gone) */
        fflush(stderr);
        _exit(0);
    }
    /* (the endpoint stays open: the renderer's threads may still be inside a callback, and the process ends next) */
    return 0;
}


/* ---- the game's per-present values (rp_state present_seq): read in place; asked while it has published none, or
   the copy is torn a few thousand times running (being written: a copy of a few KB at most) ---- */
static int present_read(int64_t slept[2], int64_t mt[4], int64_t *mt_ret, uint64_t gen[3]) {
    if (!r_state) return 0;
    for (int i = 0; i < SEQ_TRIES; i++) {
        const uint64_t s1 = __atomic_load_n(&r_state->present_seq, __ATOMIC_ACQUIRE);
        if (!(s1 & 2)) return 0;
        if (s1 & 1) {
            seq_pause();
            continue;
        }
        if (slept) for (int k = 0; k < 2; k++) slept[k] = __atomic_load_n(&r_state->slept[k], __ATOMIC_RELAXED);
        if (mt) for (int k = 0; k < 4; k++) mt[k] = __atomic_load_n(&r_state->mt[k], __ATOMIC_RELAXED);
        if (mt_ret) *mt_ret = __atomic_load_n(&r_state->mt_ret, __ATOMIC_RELAXED);
        if (gen) for (int k = 0; k < 3; k++) gen[k] = __atomic_load_n(&r_state->list_gen[k], __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&r_state->present_seq, __ATOMIC_RELAXED) == s1) return 1;
    }
    return 0;
}
static int present_mods(uint64_t *prompt, uint64_t *changed) {
    for (int i = 0; r_state && i < SEQ_TRIES; i++) {
        const uint64_t s1 = __atomic_load_n(&r_state->present_seq, __ATOMIC_ACQUIRE);
        if (!(s1 & 2)) return 0;
        if (s1 & 1) {
            seq_pause();
            continue;
        }
        *prompt = __atomic_load_n(&r_state->mods_prompt, __ATOMIC_RELAXED);
        *changed = __atomic_load_n(&r_state->mods_changed, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&r_state->present_seq, __ATOMIC_RELAXED) == s1) return 1;
    }
    return 0;
}
/* pad_raw and aspect_ratio as the game published them before the present (a frame old at most: the menu takes a press
   as the raw state against its last one, which a frame later is still that press) */
static int present_pad(uint64_t *pad, uint64_t *aspect) {
    for (int i = 0; r_state && i < SEQ_TRIES; i++) {
        const uint64_t s1 = __atomic_load_n(&r_state->present_seq, __ATOMIC_ACQUIRE);
        if (!(s1 & 2)) return 0;
        if (s1 & 1) {
            seq_pause();
            continue;
        }
        *pad = __atomic_load_n(&r_state->pad_raw, __ATOMIC_RELAXED);
        *aspect = __atomic_load_n(&r_state->aspect_bits, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&r_state->present_seq, __ATOMIC_RELAXED) == s1) return 1;
    }
    return 0;
}
uint32_t rpw_pad_raw(void) {
    uint64_t pad = 0, aspect = 0;
    return present_pad(&pad, &aspect) ? (uint32_t)pad : rpx_pad_raw();
}
float rpw_aspect_ratio(void) {
    uint64_t pad = 0, aspect = 0;
    if (!present_pad(&pad, &aspect)) return rpx_aspect_ratio();
    const uint32_t bits = (uint32_t)aspect;
    float f;
    memcpy(&f, &bits, 4);
    return f == f ? f : 0.0f;   /* (a NaN from a hostile game: none) */
}
void rpw_slept_ns(int64_t out[2]) {
    if (!present_read(out, NULL, NULL, NULL)) rpx_slept_ns(out);
}
int rpw_main_thread_times(int64_t out[4]) {
    int64_t r = 0;
    /* (the game reads them for each present only once asked: the first ask, and any before it publishes, cross) */
    if (r_state && __atomic_load_n(&r_state->mt_want, __ATOMIC_RELAXED) && present_read(NULL, out, &r, NULL)) return (int)r;
    if (r_state) __atomic_store_n(&r_state->mt_want, 1, __ATOMIC_RELEASE);
    return rpx_main_thread_times(out);
}
/* a list kept while its generation stays (the game's lists are valid until theirs changes twice; the kept copy is
   this process's own, rpx_keep's, until 8 more of its kind are taken) */
typedef struct { uint64_t key; const void *l; int has; } kept_list;
static const void *list_cached(int k, kept_list *c, const void *(*ask)(void)) {
    uint64_t gen[3];
    if (present_read(NULL, NULL, NULL, gen)) {
        KEEP_LOCK();
        const int hit = c->has && c->key == gen[k];
        const void *l = c->l;
        KEEP_UNLOCK();
        if (hit) return l;
        if (!gen[k]) return NULL;
    }
    const void *l = ask();
    /* (what was asked is the list as the game has it now: kept under the newest key read after, if still that one) */
    uint64_t now[3];
    KEEP_LOCK();
    if (present_read(NULL, NULL, NULL, now)) c->key = now[k], c->l = l, c->has = 1;
    KEEP_UNLOCK();
    return l;
}
static const void *ask_post(void) { return rpx_game_post_passes(); }
static const void *ask_world(void) { return rpx_game_world_draws(); }
static const void *ask_hooks(void) { return rpx_game_program_hooks(); }
const GamePassList *rpw_game_post_passes(void) {
    static kept_list c;
    return (const GamePassList *)list_cached(0, &c, ask_post);
}
const GameWorldList *rpw_game_world_draws(void) {
    static kept_list c;
    return (const GameWorldList *)list_cached(1, &c, ask_world);
}
const GameProgramHookList *rpw_game_program_hooks(void) {
    static kept_list c;
    return (const GameProgramHookList *)list_cached(2, &c, ask_hooks);
}

#endif /* RP_GEN_RENDER */
