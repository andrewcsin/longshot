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
  64 KiB, grown by doubling); every recording is copied and its segment stays with the command buffer, either way;
- a copy's block either way as before: a 24-byte prefix, so that a 65,504-byte recording's copy is in the 64 KiB pool
  class (a 48-byte prefix put it in the 128 KiB one, review of #1812);
- a called recording let go while the recording that called it lives on: the caller's bytes are its own and unchanged,
  the handle is refused, and its block goes back only once the replay has passed the submits made before it was let go;
- the sweep lets go exactly the copies whose mark in control memory the game overwrote, in slices and batches, and the
  count it hands EndRecording's log line is theirs;
- the ticket a copy let go is freed after covers the submits made before its mark was seen overwritten (review of #1812),
  run deterministically: the sweep paused once it has read the ticket (in rx_nvn_pushed) while a producer submits the
  copy at N + 1 and then overwrites its mark, and paused between the ticket's two reads while a flush moves a held submit
  naming the copy to the pushed ones; the copy must not be freed when the replay is at N;
- six threads at once (3,000 recordings each; their draw contexts call their eight model recordings; orphans whose
  control memory is then overwritten, swept while the others record): every call's bytes are the callee's as last
  recorded, every handle called is live, and at the end, every copy let go and freed, nothing is left (copies, live
  handles, dead list, their bytes, segments).

Then broken variants of the new code (no size hint, a hint that never shrinks, copies freed before the replay passed them,
a sweep's batches at its first buckets, the sweep's ticket taken before its marks are read, the held count read after the
pushed one, a 48-byte prefix) must each fail.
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
static volatile uint64_t pushed, replayed, held;   /* (the submits queued, replayed so far, and held: HOS_NVN_HOLD) */
/* (tickets below) a producer's step run once, right after the next read of pushed (pause_any: of pushed or held) once it is
   armed: where the sweep is paused, waiting for copy_lock once it has read the ticket, or between the ticket's two reads */
static void (*volatile pause_hook)(void);
static volatile int pause_any;
static void pause_point(int of_pushed) {
    if (!of_pushed && !pause_any) return;
    void (*f)(void) = __atomic_exchange_n(&pause_hook, (void (*)(void))NULL, __ATOMIC_SEQ_CST);
    if (f) f();
}
/* (rx_nvn.h declares these two: not static, so gcc takes them as well) */
uint64_t rx_nvn_pushed(void) { const uint64_t v = __atomic_load_n(&pushed, __ATOMIC_ACQUIRE); pause_point(1); return v; }
uint64_t rx_nvn_replayed(void) { return __atomic_load_n(&replayed, __ATOMIC_ACQUIRE); }
static uint64_t held_count(void) { const uint64_t v = __atomic_load_n(&held, __ATOMIC_ACQUIRE); pause_point(0); return v; }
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
    frees f = {NULL, NULL};
    AcquireSRWLockExclusive(&copy_lock);
    take_dead_copies(&f);
    ReleaseSRWLockExclusive(&copy_lock);
    frees_run(&f);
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
        if (f == 0)
            require(slot_of(model_obj(0))->seg != NULL && slot_of(model_obj(1))->seg != NULL, "a model recording's segment was not kept");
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
        require(h != (uint64_t)(uintptr_t)seg && r->seg == seg, "a segment became a handle");
        if (old_mode) {
            require(cap0 == 64u << 10, "old: a segment started at other than 64 KiB");
        } else {
            const size_t want = f == 0 || f == 7 ? 64u << 10 : 512u << 10;
            require(cap0 == want, "the draw context's first segment is not the size its last life needed");
            if (f >= 1 && f <= 5) require(cap1 == cap0, "a hinted segment grew");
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
    blob(C1, 40u << 10, 77);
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

static int node_at(uint64_t ctl, uint64_t h) {   /* the copy h is in the bucket of its control position, with that position */
    AcquireSRWLockShared(&copy_lock);
    int found = 0;
    for (const rec_node *n = rec_buckets[rec_bucket(ctl)]; n; n = n->next) found |= n->ctl == ctl && n->copy == (uint8_t *)(uintptr_t)h;
    ReleaseSRWLockShared(&copy_lock);
    return found;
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
        require(node_at(S1_CTL + (uint64_t)i * 64, hs[i]), "a copy's control position");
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

/* ---- a copy's block: the 24-byte prefix and the pool class as before, either way ---- */
#define Z1 0x23000ull
static void sizes(void) {
    INIT(Z1), CMDMEM(Z1), CTLMEM(Z1, 0x530000, 0x1000);
    BEGIN(Z1);
    blob(Z1, 65504 - 8 - (8 + sizeof(nvn_p_update_ub)) - 8, 5);   /* (BEGIN, the update, END: 65,504 bytes) */
    const uint64_t h = END(Z1);
    const copy_prefix *pre = (const copy_prefix *)(uintptr_t)h - 1;
    require(rec_len(h) == 65504, "the test's recording is not 65,504 bytes");
    require(sizeof(copy_prefix) == 24 && pre->bytes == 24 + 65504 && pre->cls == 16,
            "a 65,504-byte recording's copy is not a 24-byte prefix and the recording in the 64 KiB class");
    printf("sizes: a %zu-byte recording, a %llu-byte copy in class %llu\n", rec_len(h), (unsigned long long)pre->bytes,
           (unsigned long long)pre->cls);
}

/* ---- the ticket a copy let go is freed after: the submits made before its mark was seen overwritten ---- */
#define T1 0x24000ull
#define T1_CTL 0x540000ull
#define T2 0x25000ull
#define T2_CTL 0x550000ull
static void sweep_at(unsigned from) {   /* a sweep's slice from bucket `from`, as EndRecording runs it */
    if (old_mode) {
        AcquireSRWLockExclusive(&copy_lock);
        sweep_next = from;
        sweep_overwritten_copies();
        ReleaseSRWLockExclusive(&copy_lock);
    } else {
        size_t live = 0;
        sweep_slice(from, &live);
    }
}
static void later_submit(void) {   /* a producer: a submit naming T1's copy (N + 1), then T1's mark overwritten */
    __atomic_add_fetch(&pushed, 1, __ATOMIC_SEQ_CST);
    memset(GP(T1_CTL), 0xee, 16);
}
static void flush_held(void) {   /* held_flush: the held submit counted up in pushed first, the held count cleared after */
    __atomic_add_fetch(&pushed, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&held, 0, __ATOMIC_SEQ_CST);
}
static uint64_t record_one(uint64_t g, uint64_t ctl) {
    INIT(g), CMDMEM(g), CTLMEM(g, ctl, 0x1000);
    BEGIN(g);
    draw(g, 5, 5, 5, 5);
    return END(g);
}
static void tickets(void) {
    __atomic_store_n(&replayed, pushed, __ATOMIC_SEQ_CST);
    take_due();
    require(ndead == 0, "copies the replay passed were not freed");
    /* a sweep paused at its ticket while a producer submits the copy at N + 1 and then overwrites its mark */
    const uint64_t h1 = record_one(T1, T1_CTL), n0 = pushed;
    const LONG64 bytes = copy_bytes, b1 = (LONG64)((const copy_prefix *)(uintptr_t)h1 - 1)->bytes;
    __atomic_store_n(&pause_hook, later_submit, __ATOMIC_SEQ_CST);
    sweep_at(rec_bucket(T1_CTL));
    if (__atomic_exchange_n(&pause_hook, (void (*)(void))NULL, __ATOMIC_SEQ_CST)) later_submit();   /* (no ticket read: after it) */
    require(pushed == n0 + 1, "the producer's submit");
    sweep_at(rec_bucket(T1_CTL));
    require(!live_handle_has(h1), "the copy whose mark was overwritten was not let go");
    require(replayed == n0, "the replay is not at N");   /* (not yet at the submit that names the copy: every sweep, and this) */
    take_due();
    require(ndead == 1 && copy_bytes == bytes,
            "a copy submitted at N + 1 and then overwritten was freed with the replay at N (the ticket read before the marks)");
    __atomic_store_n(&replayed, n0 + 1, __ATOMIC_SEQ_CST);
    take_due();
    require(ndead == 0 && copy_bytes == bytes - b1, "a copy the replay passed was not freed");
    /* a held submit names the copy, the game overwrites its mark; the flush runs between the ticket's two reads */
    const uint64_t h2 = record_one(T2, T2_CTL), n1 = pushed;
    const LONG64 bytes2 = copy_bytes, b2 = (LONG64)((const copy_prefix *)(uintptr_t)h2 - 1)->bytes;
    __atomic_store_n(&held, 1, __ATOMIC_SEQ_CST);
    memset(GP(T2_CTL), 0xee, 16);
    pause_any = 1;
    __atomic_store_n(&pause_hook, flush_held, __ATOMIC_SEQ_CST);
    sweep_at(rec_bucket(T2_CTL));
    pause_any = 0;
    require(pause_hook == NULL && pushed == n1 + 1 && held == 0, "the sweep read no ticket for an overwritten mark");
    require(!live_handle_has(h2), "the copy whose mark was overwritten was not let go");
    require(replayed == n1, "the replay is not at N");
    take_due();
    require(ndead == 1 && copy_bytes == bytes2,
            "a copy a held submit named was freed before the replay passed it (the held count read after pushed)");
    __atomic_store_n(&replayed, n1 + 2, __ATOMIC_SEQ_CST);   /* (counted once or twice: by n1 + 2 at most) */
    take_due();
    require(ndead == 0 && copy_bytes == bytes2 - b2, "a copy the replay passed was not freed");
    printf("tickets: a later submit and a held flush beside a paused sweep, both copies kept until the replay passed them\n");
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
            const uint64_t h = END(orphan), at = obj(orphan)->ctl + obj(orphan)->ctl_used - 64;   /* (the last 64 bytes taken) */
            require(node_at(at, h), "an orphan's control position");
            memset(GP(at), 0xab, 16);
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
    FINAL(P1), FINAL(C1), FINAL(S1), FINAL(Z1), FINAL(T1), FINAL(T2);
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
    sizes();
    tickets();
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
    if "gcc" in Path(cc).name:   # (gcc 13: a memset of a slot or object that an inlined lookup may leave NULL)
        flags += ["-Wno-array-bounds", "-Wno-stringop-overflow"]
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
        ("no-hint", [("r->hint = seg_hints[seg_hint_at(me)].cap;", "(void)0;")],
         "a command buffer's first segment ignores the size its last life needed"),
        ("never-shrinks", [("seg_hints[k].cap = seg_cap_for(r->peak);",
                            "seg_hints[k].cap = seg_cap_for(r->peak > seg_hints[k].cap ? r->peak : seg_hints[k].cap);")],
         "the size hint keeps a big life's size after a life that needed little"),
        ("free-early", [("const uint64_t done = rx_nvn_replayed();", "const uint64_t done = UINT64_MAX - 1;")],
         "a copy let go goes back to the pool before the replay has passed the submits made before it"),
        ("batch-from", [("swept += sweep_buckets(from + s, count, &f);", "swept += sweep_buckets(from, count, &f);")],
         "a sweep's batches all sweep the slice's first buckets"),
        # (as at b8d2204b: the ticket read before the batch had the lock and had read its marks)
        ("ticket-early", [("    rec_node *found = NULL;\n    size_t swept = 0;\n",
                           "    rec_node *found = NULL;\n    size_t swept = 0;\n    const uint64_t early = rx_nvn_pushed() + held_count();\n"),
                          ("    const uint64_t after = retire_ticket();\n    while (found) {",
                           "    const uint64_t after = early;\n    while (found) {")],
         "the sweep's ticket taken before its marks are read: a later submit's copy freed too soon"),
        ("pushed-first", [("    const uint64_t held_now = held_count();\n    __atomic_thread_fence(__ATOMIC_SEQ_CST);\n"
                           "    return rx_nvn_pushed() + held_now;",
                           "    const uint64_t pushed_now = rx_nvn_pushed();\n    __atomic_thread_fence(__ATOMIC_SEQ_CST);\n"
                           "    return pushed_now + held_count();")],
         "the ticket reads the held count after pushed: a flush between them is counted nowhere"),
        ("prefix-48", [("typedef struct { uint64_t magic, bytes, cls; } copy_prefix;",
                        "typedef struct { uint64_t magic, bytes, cls, ctl, next, marked; } copy_prefix;")],
         "a 48-byte prefix: a 65,504-byte recording's copy in the 128 KiB class"),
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
        for name, changes, what in BROKEN:
            text = nvn
            for old, new in changes:
                if text.count(old) != 1:
                    raise SystemExit("FAIL: host/nvn_native.c no longer has the line the broken variant '%s' changes" % name)
                text = text.replace(old, new)
            broken = build(path, "broken-" + name, text)
            result = subprocess.run([str(broken), "new"], capture_output=True, text=True, timeout=120)
            if result.returncode == 0 or "FAIL" not in result.stderr:
                raise SystemExit("FAIL: broken variant '%s' passed: %s" % (name, what))
            print("broken variant %s: caught (%s)" % (name, result.stderr.strip().splitlines()[-1]))
        print("PASS: the same recordings either way; size hints, the copies' blocks, lifetimes, the sweep and its tickets, "
              "six threads")


if __name__ == "__main__":
    main()
