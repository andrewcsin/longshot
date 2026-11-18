"""The command buffers' segments and their recordings' copies (host/nvn_native.c), with HOS_NVN_REC_OLD=1 and without.

Compiles the real code of host/nvn_native.c from the command buffers' pool to nvnCommandBufferCopyCommands (the segment
pool, the slot table and its size hints, BeginRecording / EndRecording and the copy a handle is, the copies' buckets, the
dead list, release_copies, the sweep, check_handle, CallCommands) and its record writer against a guest window of test
memory, the real object layouts of gpu/render/rx_nvn.h and the platform's own locks and threads, and runs it twice: as
before 18 Nov (HOS_NVN_REC_OLD=1) and as now. Checks:

- the same bytes either way: eight frames of a draw context made anew every frame at one address that calls 41 cached
  model recordings (re-recorded when "dirty", some over 32 KiB), and the command and control memory the game is told it
  used, digest for digest;
- the size hint: from its second life on, the draw context's first segment is the size it needed in its last life and
  never grows; after a life that needed little it starts at 64 KiB again; another address starts at 64 KiB (old: always
  64 KiB, grown by doubling);
- a recording that fills over half of its segment becomes its handle, in place (old: copied; the segment stays), a small
  one is copied and its segment stays;
- a called recording let go while the recording that called it lives on: the caller's bytes are its own and unchanged,
  the handle is refused, and its block goes back only once the replay has passed the submits made before it was let go;
- the sweep lets go exactly the copies whose mark in control memory the game overwrote, in slices and batches, and the
  count it hands EndRecording's log line is theirs;
- six threads at once (3,000 recordings each; their draw contexts call their eight model recordings; orphans whose
  control memory is then overwritten, swept while the others record): every call's bytes are the callee's as last
  recorded, every handle called is live, and at the end, every copy let go and freed, nothing is left (copies, live
  handles, dead list, their bytes, segments).

Then six broken variants of the new code (records over the handle's room, no size hint, a hint that never shrinks, small
recordings handed over, copies freed before the replay passed them, a sweep's batches at its first buckets) must each fail.
No game or GPU is involved.

python -I -B tests/test_nvn_recording_copies.py [--cc clang]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, head):
    """The source text of the function starting at head, braces balanced"""
    at = text.index(head)
    depth, i = 0, text.index("{", at)
    for j in range(i, len(text)):
        depth += {"{": 1, "}": -1}.get(text[j], 0)
        if depth == 0:
            return text[at:j + 1]
    raise SystemExit("FAIL: unbalanced: " + head)


def region(text, first, last_head):
    """From first to the end of the function starting at last_head"""
    start = text.index(first)
    end_block = block(text, last_head)
    end = text.index(last_head, start) + len(end_block)
    return text[start:end]


FIXTURE = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <setjmp.h>
#ifdef _WIN32
#include <windows.h>
typedef HANDLE thread_t;
#else
#include <pthread.h>
/* (the Win32 calls the code uses, on pthreads and the compiler's atomics) */
typedef pthread_rwlock_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
static void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_wrlock(l); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_unlock(l); }
static void AcquireSRWLockShared(SRWLOCK *l) { pthread_rwlock_rdlock(l); }
static void ReleaseSRWLockShared(SRWLOCK *l) { pthread_rwlock_unlock(l); }
typedef int32_t LONG;
typedef int64_t LONG64;
static LONG InterlockedIncrement(volatile LONG *v) { return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST); }
static LONG64 InterlockedAdd64(volatile LONG64 *v, LONG64 d) { return __atomic_add_fetch(v, d, __ATOMIC_SEQ_CST); }
static LONG64 InterlockedIncrement64(volatile LONG64 *v) { return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST); }
static LONG64 InterlockedDecrement64(volatile LONG64 *v) { return __atomic_sub_fetch(v, 1, __ATOMIC_SEQ_CST); }
typedef pthread_t thread_t;
#endif
#include "rx_nvn.h"

#define WINDOW (64u << 20)
static uint8_t *A64_MEM;
#define GP(a) ((void *)(A64_MEM + (uint64_t)(a)))
#define HOS_SPACE_END ((uint64_t)WINDOW)
typedef struct { uint64_t x[32]; } Ctx;
#define NV(name) static void n_##name(Ctx *c, void *u_)
#define NVN_OBJ_MIN 1u
#define P(i) ((void *)(c->x[i] ? gw(c->x[i], NVN_OBJ_MIN) : NULL))
#define PN(i, n) ((void *)(c->x[i] ? gw(c->x[i], (n)) : NULL))
#define I(i) ((int)c->x[i])
#define U64(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define G64(a) (*(uint64_t *)GP(a))
enum { HOS_LOG_ERROR, HOS_LOG_WARN, HOS_LOG_INFO, HOS_LOG_DEBUG, HOS_LOG_TRACE };
static int old_mode;
static int env_on(const char *name) { return !strcmp(name, "HOS_NVN_REC_OLD") ? old_mode : 0; }
static int hos_ab_value(const char *name, int normal) { (void)name; return normal; }   /* (host/hos_ab.c: no A/B) */
static void hos_log(const char *f, ...) { (void)f; }
static void hos_log_at(int level, const char *f, ...) { (void)level; (void)f; }
static int64_t hos_now_ns(void) { return 0; }
static int hos_vcore_away(void) { return 0; }   /* (EndRecording's log lines: no virtual core held here) */
static void hos_vcore_back(void) {}
static jmp_buf died;
static int dying;
static void die(const char *fmt, ...) {
    if (dying) longjmp(died, 1);
    va_list a;
    va_start(a, fmt);
    fprintf(stderr, "FAIL: die: ");
    vfprintf(stderr, fmt, a);
    fprintf(stderr, "\n");
    va_end(a);
    exit(3);
}
static uint64_t h2g(const void *p) { return p ? (uint64_t)((const uint8_t *)p - A64_MEM) : 0; }
static volatile uint64_t pushed, replayed;   /* (the submits queued and replayed so far) */
static uint64_t rx_nvn_pushed(void) { return __atomic_load_n(&pushed, __ATOMIC_ACQUIRE); }
static uint64_t rx_nvn_replayed(void) { return __atomic_load_n(&replayed, __ATOMIC_ACQUIRE); }
static uint64_t held_count(void) { return 0; }
static void *hos_xmalloc(size_t s, const char *what) { void *p = malloc(s); if (!p) { fprintf(stderr, "%s\n", what); exit(3); } return p; }
static void *hos_xcalloc(size_t n, size_t s, const char *what) { void *p = calloc(n, s); if (!p) { fprintf(stderr, "%s\n", what); exit(3); } return p; }
static void *hos_xrealloc(void *o, size_t s, const char *what) { void *p = realloc(o, s); if (!p) { fprintf(stderr, "%s\n", what); exit(3); } return p; }
@PIECES@

static void require(int ok, const char *m) { if (!ok) { fprintf(stderr, "FAIL: %s\n", m); exit(1); } }
static nvn_cmd *obj(uint64_t g) { return (nvn_cmd *)GP(g); }
static cmd_rec *slot_of(uint64_t g) { return cmd_slot(obj(g)->slot); }
static uint64_t nv(void (*f)(Ctx *, void *), uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = a0, c.x[1] = a1, c.x[2] = a2, c.x[3] = a3;
    f(&c, NULL);
    return c.x[0];
}
#define INIT(g) nv(n_nvnCommandBufferInitialize, (g), 0, 0, 0)
#define FINAL(g) nv(n_nvnCommandBufferFinalize, (g), 0, 0, 0)
#define CMDMEM(g) nv(n_nvnCommandBufferAddCommandMemory, (g), 0, 0, 1u << 20)
#define CTLMEM(g, at, n) nv(n_nvnCommandBufferAddControlMemory, (g), (at), (n), 0)
#define BEGIN(g) nv(n_nvnCommandBufferBeginRecording, (g), 0, 0, 0)
#define END(g) nv(n_nvnCommandBufferEndRecording, (g), 0, 0, 0)
#define CALL(g, n, arr) nv(n_nvnCommandBufferCallCommands, (g), (n), (arr), 0)
#define CMD_USED(g) nv(n_nvnCommandBufferGetCommandMemoryUsed, (g), 0, 0, 0)
#define CTL_USED(g) nv(n_nvnCommandBufferGetControlMemoryUsed, (g), 0, 0, 0)

static void draw(uint64_t g, int a, int b, int n, int d) {
    nvn_p_draw *p = (nvn_p_draw *)rec(obj(g), NOP_DRAW, sizeof(nvn_p_draw));
    p->prim = a, p->first = b, p->count = n, p->base_instance = d, p->instances = 0x5157;
}
static uint8_t blob_byte(uint32_t seed, size_t i) { return (uint8_t)(seed * 31u + i * 7u); }
static void blob(uint64_t g, size_t n, uint32_t seed) {
    nvn_p_update_ub *u = (nvn_p_update_ub *)rec(obj(g), NOP_UPDATE_UB, sizeof(nvn_p_update_ub) + n);
    u->dst = seed, u->size = n;
    uint8_t *d = (uint8_t *)(u + 1);
    for (size_t i = 0; i < n; i++) d[i] = blob_byte(seed, i);
}
static size_t rec_len(uint64_t h) {   /* BEGIN to END, walked */
    const uint8_t *p = (const uint8_t *)(uintptr_t)h;
    for (size_t n = 0;;) {
        nvn_op_hdr hd;
        memcpy(&hd, p + n, sizeof hd);
        require(hd.size >= 8 && !(hd.size & 7) && hd.op < NOP_COUNT_, "a recording's records are corrupt");
        n += hd.size;
        if (hd.op == NOP_END) return n;
    }
}
static uint64_t fnv(uint64_t s, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) s = (s ^ b[i]) * 0x100000001b3ull;
    return s;
}
static uint64_t digest(uint64_t h) {
    const copy_prefix *pre = (const copy_prefix *)(uintptr_t)h - 1;
    const size_t n = rec_len(h);
    require(pre->magic == COPY_MAGIC && pre->bytes == sizeof *pre + n, "a handle's prefix does not match its records");
    return fnv(0xcbf29ce484222325ull, (const void *)(uintptr_t)h, n);
}
static int refused(uint64_t h) {
    dying = 1;
    if (setjmp(died)) { dying = 0; return 1; }
    check_handle(h);
    dying = 0;
    return 0;
}
static void take_due(void) {   /* the dead copies the replay has passed, back to the pool */
    AcquireSRWLockExclusive(&copy_lock);
    copy_prefix *gone = take_dead_copies();
    ReleaseSRWLockExclusive(&copy_lock);
    copies_free(gone);
}

/* ---- eight frames: a draw context made anew every frame at one address calls the cached model recordings ---- */
#define NMODEL 41
#define CTX_OBJ 0x20000ull
#define CTX_CTL 0x500000ull
#define HARR 0x30000ull   /* (the handles the draw context calls, guest memory) */
static uint64_t model_obj(int m) { return 0x10000 + (uint64_t)m * 0x200; }
static uint64_t model_ctl(int m) { return 0x400000 + (uint64_t)m * 0x1000; }
static void record_model(int m, int f) {
    const uint64_t g = model_obj(m);
    CTLMEM(g, model_ctl(m), 0x1000);   /* (its copy before let go, as the game does when it records it again) */
    BEGIN(g);
    for (int r = 0; r < 3 + m % 5; r++) draw(g, m, f, r, 1);
    if (m % 7 == 0) blob(g, 40u << 10, (uint32_t)(m * 100 + f));
    G64(HARR + 8 * (uint64_t)m) = END(g);
}
static void frames(void) {
    for (int m = 0; m < NMODEL; m++) INIT(model_obj(m)), CMDMEM(model_obj(m));
    for (int f = 0; f < 8; f++) {
        for (int m = 0; m < NMODEL; m++)
            if (f == 0 || m % (f + 1) == 0) record_model(m, f);
        if (f == 0) {
            require(old_mode ? slot_of(model_obj(0))->seg != NULL : slot_of(model_obj(0))->seg == NULL,
                    "a 40 KiB model recording: its segment handed over (old: kept)");
            require(slot_of(model_obj(1))->seg != NULL, "a small model recording's segment was handed over");
        }
        INIT(CTX_OBJ);
        CMDMEM(CTX_OBJ);
        CTLMEM(CTX_OBJ, CTX_CTL + (uint64_t)(f & 1) * 0x1000, 0x1000);
        BEGIN(CTX_OBJ);
        cmd_rec *r = slot_of(CTX_OBJ);
        const size_t cap0 = (size_t)(r->end - r->seg);
        draw(CTX_OBJ, -1, f, 0, 2);
        const int big = f < 6;
        if (big) {
            CALL(CTX_OBJ, NMODEL, HARR);
            blob(CTX_OBJ, 200u << 10, 1000u + (uint32_t)f);
        }
        draw(CTX_OBJ, -2, f, 0, 2);
        const size_t cap1 = (size_t)(r->end - r->seg);
        uint8_t *seg = r->seg;
        const uint64_t h = END(CTX_OBJ);
        printf("frame %d: %016llx command memory used %llu control memory used %llu\n", f, (unsigned long long)digest(h),
               (unsigned long long)CMD_USED(CTX_OBJ), (unsigned long long)CTL_USED(CTX_OBJ));
        const int in_place = h == (uint64_t)(uintptr_t)(seg + REC_HEAD);
        if (old_mode) {
            require(cap0 == 64u << 10, "old: a segment started at other than 64 KiB");
            require(!in_place && r->seg == seg, "old: a segment became a handle");
        } else {
            const size_t want = f == 0 || f == 7 ? 64u << 10 : 512u << 10;
            require(cap0 == want, "the draw context's first segment is not the size its last life needed");
            if (f >= 1 && f <= 5) require(cap1 == cap0, "a hinted segment grew");
            if (big) require(in_place && r->seg == NULL, "a recording filling its segment was copied");
            else require(!in_place && r->seg == seg, "a small recording's 512 KiB segment became its handle");
        }
        __atomic_add_fetch(&pushed, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&replayed, pushed - 1, __ATOMIC_SEQ_CST);
        FINAL(CTX_OBJ);
    }
    /* another command buffer at another address: no hint */
    INIT(0x28000);
    CMDMEM(0x28000);
    CTLMEM(0x28000, 0x502000, 0x1000);
    BEGIN(0x28000);
    require(slot_of(0x28000)->end - slot_of(0x28000)->seg == 64 << 10, "another address got the draw context's hint");
    END(0x28000);
    FINAL(0x28000);
}

/* ---- a called recording let go while the recording that called it lives on ---- */
#define P1 0x21000ull
#define C1 0x21200ull
#define HARR2 0x31000ull
static void lifetime(void) {
    __atomic_store_n(&replayed, pushed, __ATOMIC_SEQ_CST);
    take_due();
    require(ndead == 0, "copies the replay passed were not freed");
    INIT(P1), CMDMEM(P1), CTLMEM(P1, 0x510000, 0x1000);
    INIT(C1), CMDMEM(C1), CTLMEM(C1, 0x511000, 0x1000);
    BEGIN(C1);
    draw(C1, 7, 7, 7, 7);
    blob(C1, 40u << 10, 77);   /* (handed over, but with HOS_NVN_REC_OLD) */
    const uint64_t hc = END(C1);
    G64(HARR2) = hc;
    BEGIN(P1);
    draw(P1, 1, 1, 1, 1);
    CALL(P1, 1, HARR2);
    draw(P1, 2, 2, 2, 2);
    const uint64_t hp = END(P1);
    const uint64_t d = digest(hp), dc_bytes = ((const copy_prefix *)(uintptr_t)hc - 1)->bytes;
    printf("caller: %016llx callee: %016llx\n", (unsigned long long)d, (unsigned long long)digest(hc));
    const LONG64 bytes = copy_bytes;
    __atomic_add_fetch(&pushed, 1, __ATOMIC_SEQ_CST);   /* (the caller submitted; the replay is not there yet) */
    CTLMEM(C1, 0x511000, 0x1000);   /* (the callee's control memory added again: its copy let go) */
    require(!live_handle_has(hc) && ((const copy_prefix *)(uintptr_t)hc - 1)->magic == 0, "a copy let go is still live");
    require(refused(hc), "a handle let go was accepted");
    require(ndead == 1 && copy_bytes == bytes, "a copy let go was freed before the replay passed it");
    require(digest(hp) == d, "the caller's recording changed when its callee was let go");
    CTLMEM(P1, 0x510000 + 0x800, 0x100);   /* (another release: the replay has not passed the caller's submit yet) */
    require(ndead == 1 && copy_bytes == bytes, "a copy let go was freed before the replay passed it");
    __atomic_store_n(&replayed, pushed, __ATOMIC_SEQ_CST);
    CTLMEM(P1, 0x510000 + 0x800, 0x100);
    require(ndead == 0 && copy_bytes == bytes - (LONG64)dc_bytes, "a copy the replay passed was not freed");
    require(!refused(hp) && digest(hp) == d, "the caller's recording changed when its callee was freed");
}

/* ---- the sweep: the copies whose mark the game overwrote, and only those ---- */
#define S1 0x22000ull
#define S1_CTL 0x520000ull
static void sweep(void) {
    static uint64_t hs[200];
    INIT(S1), CMDMEM(S1), CTLMEM(S1, S1_CTL, 256 * 64);
    for (int i = 0; i < 200; i++) {
        BEGIN(S1);
        draw(S1, 9, i, 0, 0);
        hs[i] = END(S1);
        require(((const copy_prefix *)(uintptr_t)hs[i] - 1)->ctl == S1_CTL + (uint64_t)i * 64, "a copy's control position");
    }
    for (int i = 0; i < 200; i += 3) memset(GP(S1_CTL + (uint64_t)i * 64), 0xee, 16);   /* (reused by the game) */
    size_t logged = 0;   /* (the counts EndRecording would log: the first sweeps of the run, so every one) */
    for (int k = 0; k < 25; k++) {   /* (25 slices: every bucket) */
        if (old_mode) {
            AcquireSRWLockExclusive(&copy_lock);
            logged += sweep_overwritten_copies();
            ReleaseSRWLockExclusive(&copy_lock);
        } else {
            AcquireSRWLockExclusive(&copy_lock);
            const unsigned from = sweep_next;
            sweep_next = (sweep_next + SWEEP_SLICE) % REC_BUCKETS;
            ReleaseSRWLockExclusive(&copy_lock);
            size_t live = 0;
            logged += sweep_slice(from, &live);
            require(live == ncopies, "a sweep's count of the copies live after it");
        }
    }
    int swept = 0;
    for (int i = 0; i < 200; i++) {
        require(live_handle_has(hs[i]) == (i % 3 != 0), "the sweep let go a copy whose mark was not overwritten, or kept one");
        swept += !live_handle_has(hs[i]);
    }
    require(logged == (size_t)swept, "the sweeps' counts for the log are not the copies they let go");
    printf("sweep: %d of 200 let go\n", swept);
}

/* ---- six recording threads at once ---- */
#define THREADS 6
#define MODELS 8
#define ITERS 3000
typedef struct { int t, orphans; int stamp[MODELS], nrec[MODELS], blob[MODELS]; uint64_t calls; } worker_arg;
static uint64_t area(int t) { return 0x1000000 + (uint64_t)t * 0x100000; }
static void check_child(const uint8_t **pp, int t, int j, const worker_arg *w) {
    const uint8_t *p = *pp;
    for (int r = 0; r < w->nrec[j]; r++) {
        nvn_op_hdr hd;
        nvn_p_draw d;
        memcpy(&hd, p, sizeof hd);
        memcpy(&d, p + 8, sizeof d);
        require(hd.op == NOP_DRAW && d.prim == t && d.first == j && d.count == w->stamp[j] && d.base_instance == r &&
                d.instances == 0x5157, "a call's records are not the callee's as last recorded");
        p += hd.size;
    }
    if (w->blob[j]) {
        nvn_op_hdr hd;
        nvn_p_update_ub u;
        memcpy(&hd, p, sizeof hd);
        memcpy(&u, p + 8, sizeof u);
        require(hd.op == NOP_UPDATE_UB && u.dst == (uint64_t)w->stamp[j] && u.size == 36u << 10, "a call's update record");
        const uint8_t *b = p + 8 + sizeof u;
        for (size_t i = 0; i < u.size; i += 509) require(b[i] == blob_byte((uint32_t)w->stamp[j], i), "a call's update bytes");
        p += hd.size;
    }
    *pp = p;
}
static void worker(worker_arg *w) {
    const int t = w->t;
    const uint64_t base = area(t), ctx = base + 0x2000, orphan = base + 0x2200, arr = base + 0x8000;
    for (int j = 0; j < MODELS; j++) INIT(base + (uint64_t)j * 0x200), CMDMEM(base + (uint64_t)j * 0x200);
    INIT(orphan), CMDMEM(orphan), CTLMEM(orphan, base + 0x40000, 0x10000);
    for (int it = 0; it < ITERS; it++) {
        const int j = it % MODELS;
        const uint64_t g = base + (uint64_t)j * 0x200;
        CTLMEM(g, base + 0x10000 + (uint64_t)j * 0x1000, 0x1000);
        BEGIN(g);
        const int nrec = 2 + it % 3, with_blob = it % 50 == 0;
        for (int r = 0; r < nrec; r++) draw(g, t, j, it, r);
        if (with_blob) blob(g, 36u << 10, (uint32_t)it);
        G64(arr + 8 * (uint64_t)j) = END(g);
        w->stamp[j] = it, w->nrec[j] = nrec, w->blob[j] = with_blob;
        if (it % 4 == 3 && it >= MODELS) {   /* (every model recorded once) */
            INIT(ctx);
            CMDMEM(ctx);
            CTLMEM(ctx, base + 0x30000 + (uint64_t)(it & 4) * 0x400, 0x1000);
            BEGIN(ctx);
            draw(ctx, t, -1, it, 0);
            CALL(ctx, MODELS, arr);
            draw(ctx, t, -2, it, 0);
            const uint64_t hc = END(ctx);
            check_handle(hc);
            const uint8_t *p = (const uint8_t *)(uintptr_t)hc + 8;   /* (after BEGIN) */
            nvn_op_hdr hd;
            nvn_p_draw d;
            memcpy(&hd, p, sizeof hd), memcpy(&d, p + 8, sizeof d);
            require(hd.op == NOP_DRAW && d.prim == t && d.first == -1 && d.count == it, "a draw context's first record");
            p += hd.size;
            for (int k = 0; k < MODELS; k++) check_child(&p, t, k, w);
            memcpy(&hd, p, sizeof hd), memcpy(&d, p + 8, sizeof d);
            require(hd.op == NOP_DRAW && d.first == -2 && d.count == it, "a draw context's last record");
            p += hd.size;
            memcpy(&hd, p, sizeof hd);
            require(hd.op == NOP_END && (size_t)(p + 8 - (const uint8_t *)(uintptr_t)hc) == rec_len(hc), "a draw context's END");
            w->calls += MODELS;
            /* (submitted: the replay follows a few submits behind) */
            const uint64_t q = __atomic_add_fetch(&pushed, 1, __ATOMIC_SEQ_CST);
            uint64_t seen = __atomic_load_n(&replayed, __ATOMIC_ACQUIRE);
            while (q > 3 && seen < q - 3 &&
                   !__atomic_compare_exchange_n(&replayed, &seen, q - 3, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {}
            FINAL(ctx);
        }
        if (it % 16 == 0) {   /* an orphan: recorded, its control memory then reused by the game for other data */
            BEGIN(orphan);
            draw(orphan, t, -3, it, 0);
            const uint64_t h = END(orphan);
            memset(GP(((const copy_prefix *)(uintptr_t)h - 1)->ctl), 0xab, 16);
            w->orphans++;
        }
    }
}
#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID a) { worker((worker_arg *)a); return 0; }
static thread_t thread_start(worker_arg *a) { return CreateThread(NULL, 0, thread_main, a, 0, NULL); }
static void thread_join(thread_t t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
static void *thread_main(void *a) { worker((worker_arg *)a); return NULL; }
static thread_t thread_start(worker_arg *a) { pthread_t t; pthread_create(&t, NULL, thread_main, a); return t; }
static void thread_join(thread_t t) { pthread_join(t, NULL); }
#endif
static void threads(void) {
    static worker_arg w[THREADS];
    thread_t th[THREADS];
    for (int t = 0; t < THREADS; t++) w[t].t = t, th[t] = thread_start(&w[t]);
    uint64_t calls = 0;
    int orphans = 0;
    for (int t = 0; t < THREADS; t++) thread_join(th[t]), calls += w[t].calls, orphans += w[t].orphans;
    printf("threads: %d x %d recordings, %llu calls checked, %d orphans\n", THREADS, ITERS, (unsigned long long)calls, orphans);
}

/* ---- the end: every copy let go and freed, every command buffer finalized: nothing left ---- */
static void finish(void) {
    __atomic_store_n(&replayed, pushed + 1, __ATOMIC_SEQ_CST);
    release_copies(0, WINDOW);
    take_due();
    require(ncopies == 0 && nlive == 0 && ndead == 0 && copy_bytes == 0, "copies left after every one was let go and freed");
    for (int m = 0; m < NMODEL; m++) FINAL(model_obj(m));
    FINAL(P1), FINAL(C1), FINAL(S1);
    for (int t = 0; t < THREADS; t++) {
        for (int j = 0; j < MODELS; j++) FINAL(area(t) + (uint64_t)j * 0x200);
        FINAL(area(t) + 0x2200);
    }
    require(seg_count == 0 && seg_bytes == 0, "command buffer segments left after every one was finalized");
}

int main(int argc, char **argv) {
    old_mode = argc > 1 && !strcmp(argv[1], "old");
    A64_MEM = (uint8_t *)calloc(1, WINDOW);
    require(A64_MEM != NULL, "test window");
    frames();
    lifetime();
    sweep();
    threads();
    finish();
    printf("PASS (%s)\n", old_mode ? "HOS_NVN_REC_OLD=1" : "default");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--source", type=Path, default=ROOT / "host/nvn_native.c")
    args = parser.parse_args()
    nvn = args.source.read_text(encoding="utf-8")
    hos = (ROOT / "host/hos.h").read_text(encoding="utf-8")
    cc = shutil.which(args.cc)
    if not cc:
        raise SystemExit("test_nvn_recording_copies: no C compiler %r (pass --cc)" % args.cc)
    flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-parameter",
             "-Wno-sign-compare", "-Wno-missing-field-initializers", "-D_CRT_SECURE_NO_WARNINGS"]   # (getenv on Windows)
    libs = [] if os.name == "nt" else ["-lpthread"]

    def build(path, name, text):
        pieces = [
            block(hos, "static inline void *hos_guest_range("),
            block(text, "static void *gw("),
            # (the pool, the slot table, BeginRecording / EndRecording, the copies, the sweep, check_handle, CallCommands)
            region(text, "#define CB(p) ((nvn_cmd *)(p))", "NV(nvnCommandBufferCopyCommands)"),
            block(text, "static void *rec(nvn_cmd *o, uint32_t op, size_t payload)"),
        ]
        source, executable = path / (name + ".c"), path / (name + ".exe")
        source.write_text(FIXTURE.replace("@PIECES@", "\n".join(pieces)), encoding="utf-8")
        subprocess.run([cc] + flags + ["-I", str(ROOT / "gpu/render"), str(source), "-o", str(executable)] + libs,
                       check=True)
        return executable

    # broken variants of the new code: each must fail the run without HOS_NVN_REC_OLD (the check it names)
    BROKEN = [
        ("no-head", "r->cur = r->seg ? r->seg + REC_HEAD : NULL;", "r->cur = r->seg;",
         "a reused segment's records start at its head, over the room the handle's prefix takes"),
        ("no-hint", "r->hint = seg_hints[seg_hint_at(me)].cap;", "(void)0;",
         "a command buffer's first segment ignores the size its last life needed"),
        ("never-shrinks", "seg_hints[k].cap = seg_cap_for(r->peak);",
         "seg_hints[k].cap = seg_cap_for(r->peak > seg_hints[k].cap ? r->peak : seg_hints[k].cap);",
         "the size hint keeps a big life's size after a life that needed little"),
        ("hand-over-small", " || cls != pool_class(sizeof(copy_prefix) + n))", ")",
         "a recording using under half of its segment becomes its handle (a 512 KiB block for a few bytes)"),
        ("free-early", "const uint64_t done = rx_nvn_replayed();", "const uint64_t done = UINT64_MAX - 1;",
         "a copy let go goes back to the pool before the replay has passed the submits made before it"),
        ("batch-from", "swept += sweep_buckets(from + s, count, after);", "swept += sweep_buckets(from, count, after);",
         "a sweep's batches all sweep the slice's first buckets"),
    ]
    with tempfile.TemporaryDirectory(prefix="nvn-recording-copies-") as temporary:
        path = Path(temporary)
        executable = build(path, "fixture", nvn)
        outputs = {}
        for mode in ("old", "new"):
            result = subprocess.run([str(executable), mode], capture_output=True, text=True, timeout=120)
            print(result.stdout, end="")
            if result.returncode:
                print(result.stderr, end="")
                raise SystemExit("test_nvn_recording_copies: failed (%s, exit %d)" % (mode, result.returncode))
            outputs[mode] = [line for line in result.stdout.splitlines() if not line.startswith("PASS")]
        if outputs["old"] != outputs["new"]:
            raise SystemExit("FAIL: the recordings or what the game is told differ from HOS_NVN_REC_OLD=1's")
        for name, old, new, what in BROKEN:
            if nvn.count(old) != 1:
                raise SystemExit("FAIL: host/nvn_native.c no longer has the line the broken variant '%s' changes" % name)
            broken = build(path, "broken-" + name, nvn.replace(old, new))
            result = subprocess.run([str(broken), "new"], capture_output=True, text=True, timeout=120)
            if result.returncode == 0 or "FAIL" not in result.stderr:
                raise SystemExit("FAIL: broken variant '%s' passed: %s" % (name, what))
            print("broken variant %s: caught (%s)" % (name, result.stderr.strip().splitlines()[-1]))
        print("PASS: the same recordings either way; size hints, segments as handles, lifetimes, the sweep, six threads")


if __name__ == "__main__":
    main()
