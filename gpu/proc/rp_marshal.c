/* The renderer process split's marshalling (rp_marshal.h). Linux and Windows (the Windows build is compiled and run
   under Wine by the checks; the split itself runs on Linux for now). */
#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif
#include "rp_marshal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
static uint64_t rpx_tmono(void);

#include "../render/render_arena.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define ALIGN 16u

/* ---- writing ---- */

void rp_wr_init(rp_wr *w) { memset(w, 0, sizeof *w); }
void rp_wr_free(rp_wr *w) {
    free(w->p);
    memset(w, 0, sizeof *w);
}

size_t rp_wr_alloc(rp_wr *w, size_t n, size_t align) {
    if (w->bad) return 0;
    const size_t at = (w->len + align - 1) & ~(align - 1);
    if (at < w->len || n > RP_BIG_MAX || at > RP_BIG_MAX - n) {
        w->bad = 1;
        return 0;
    }
    if (at + n > w->cap) {
        size_t cap = w->cap ? w->cap : 256;
        while (cap < at + n) cap *= 2;
        uint8_t *p = (uint8_t *)realloc(w->p, cap);
        if (!p) {
            w->bad = 1;
            return 0;
        }
        w->p = p, w->cap = cap;
    }
    memset(w->p + w->len, 0, at + n - w->len);
    w->len = at + n;
    return at;
}

void rp_wr_u64(rp_wr *w, uint64_t v) {
    const size_t at = rp_wr_alloc(w, 8, 8);
    if (!w->bad) memcpy(w->p + at, &v, 8);
}

void rp_wr_bytes(rp_wr *w, const void *p, uint64_t n) {
    if (!p) {
        rp_wr_u64(w, 0);
        return;
    }
    if (n > RP_BIG_MAX) {
        w->bad = 1;
        return;
    }
    rp_wr_u64(w, n + 1);
    const size_t at = rp_wr_alloc(w, (size_t)n, ALIGN);
    if (!w->bad && n) memcpy(w->p + at, p, (size_t)n);
}

void rp_wr_str(rp_wr *w, const char *s) { rp_wr_bytes(w, s, s ? strlen(s) + 1 : 0); }

void rp_wr_strn(rp_wr *w, const char *s, size_t cap) {
    if (!s) {
        rp_wr_u64(w, 0);
        return;
    }
    const size_t n = strnlen(s, cap);
    rp_wr_u64(w, (uint64_t)n + 2);
    const size_t at = rp_wr_alloc(w, n + 1, ALIGN);
    if (!w->bad) memcpy(w->p + at, s, n), w->p[at + n] = 0;
}

size_t rp_wr_bytes_at(rp_wr *w, const void *init, uint64_t n) {
    if (n > RP_BIG_MAX) {
        w->bad = 1;
        return 0;
    }
    rp_wr_u64(w, n + 1);
    const size_t at = rp_wr_alloc(w, (size_t)n, ALIGN);
    if (!w->bad && n && init) memcpy(w->p + at, init, (size_t)n);
    return at;
}

/* ---- reading ---- */

uint64_t rp_rd_u64(rp_rd *r) {
    const size_t at = (r->at + 7) & ~(size_t)7;
    if (r->bad || at < r->at || at > r->len || r->len - at < 8) {
        r->bad = 1;
        return 0;
    }
    uint64_t v;
    memcpy(&v, r->p + at, 8);
    r->at = at + 8;
    return v;
}

const void *rp_rd_bytes(rp_rd *r, uint64_t *n, uint64_t max) {
    *n = 0;
    const uint64_t h = rp_rd_u64(r);
    if (r->bad || !h) return NULL;
    const uint64_t k = h - 1;
    const size_t at = (r->at + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    if (k > max || k > RP_BIG_MAX || at < r->at || at > r->len || r->len - at < k) {
        r->bad = 1;
        return NULL;
    }
    r->at = at + (size_t)k;
    *n = k;
    return r->p + at;
}

const void *rp_rd_exact(rp_rd *r, uint64_t n) {
    uint64_t got;
    const void *p = rp_rd_bytes(r, &got, n);
    if (p && got != n) r->bad = 1;
    return r->bad ? NULL : p;
}

const char *rp_rd_str(rp_rd *r, uint64_t max) {
    uint64_t n;
    const char *s = (const char *)rp_rd_bytes(r, &n, max);
    if (!s) return NULL;
    if (!n || s[n - 1] != 0) {
        r->bad = 1;
        return NULL;
    }
    return s;
}

/* ---- shared memory ---- */

rp_mem rp_shared_mem;

int rp_mem_holds(const rp_mem *m, uint64_t p, uint64_t n) {
    if (m->guest_hi > m->guest_lo && p >= m->guest_lo && p < m->guest_hi && n <= m->guest_hi - p) return 1;
    return m->arena && render_arena_holds((const void *)(uintptr_t)p, (size_t)n);
}

enum { SH_NONE = 0, SH_ADDR = 1, SH_COPY = 2 };

void rp_wr_shared(rp_wr *w, const void *p, uint64_t n) {
    if (!p) {
        rp_wr_u64(w, SH_NONE);
    } else if (rp_mem_holds(&rp_shared_mem, (uint64_t)(uintptr_t)p, n)) {
        rp_wr_u64(w, SH_ADDR);
        rp_wr_u64(w, (uint64_t)(uintptr_t)p);
    } else {
        rp_wr_u64(w, SH_COPY);
        rp_wr_bytes(w, p, n);
    }
}

void rp_wr_shared_copy(rp_wr *w, const void *p, uint64_t n) {
    if (!p) {
        rp_wr_u64(w, SH_NONE);
        return;
    }
    rp_wr_u64(w, SH_COPY);
    rp_wr_bytes(w, p, n);
}

const void *rp_rd_shared(rp_rd *r, uint64_t n) {
    const uint64_t kind = rp_rd_u64(r);
    if (r->bad || kind == SH_NONE) return NULL;
    if (kind == SH_ADDR) {
        const uint64_t p = rp_rd_u64(r);
        if (r->bad || !rp_mem_holds(&rp_shared_mem, p, n)) {
            r->bad = 1;
            return NULL;
        }
        return (const void *)(uintptr_t)p;
    }
    if (kind == SH_COPY) return rp_rd_exact(r, n);
    r->bad = 1;
    return NULL;
}

/* ---- the thread's buffers ---- */

/* A side's per-thread state: the pieces of a request being put (by the peer, before its call), and the rest of an
   answer that did not fit (asked by the peer with GET right after). Each logical thread makes one call at a time, so
   one of each is enough; a handler takes the staged request away from here before it runs (a nested call may stage
   another). */
typedef struct {
    uint8_t *staged;
    size_t staged_len, staged_got;
    uint8_t *rest;
    size_t rest_len;
    uint8_t *ans[RP_MAX_DEPTH + 1];   /* this thread's answer buffers for its own calls, one a nesting level (a call
                                         made while this thread waits in another, from a handler, must not move the
                                         outer one's) */
    size_t ans_cap[RP_MAX_DEPTH + 1];
    int depth;
    uint64_t extra[4];
} rpx_tls;
static _Thread_local rpx_tls t_x;

static void free_staged(void) {
    free(t_x.staged);
    t_x.staged = NULL, t_x.staged_len = t_x.staged_got = 0;
}

int rpx_op_put(void *user, const rp_msg *in, rp_msg *out) {
    (void)user, (void)out;
    const uint64_t at = in->arg[0], total = in->arg[1];
    if (total > RP_BIG_MAX || at > total || in->len > total - at) return RP_E_CHECK;
    if (at == 0) {
        free_staged();
        t_x.staged = (uint8_t *)malloc(total ? (size_t)total : 1);
        if (!t_x.staged) return RP_E_SYS;
        t_x.staged_len = (size_t)total;
    }
    if (!t_x.staged || total != t_x.staged_len || at != t_x.staged_got) {
        free_staged();
        return RP_E_CHECK;
    }
    memcpy(t_x.staged + at, in->data, in->len);
    t_x.staged_got += in->len;
    return RP_OK;
}

int rpx_op_get(void *user, const rp_msg *in, rp_msg *out) {
    (void)user;
    const uint64_t at = in->arg[0];
    if (!t_x.rest || at > t_x.rest_len) return RP_E_CHECK;
    size_t n = t_x.rest_len - (size_t)at;
    if (n > out->cap) n = out->cap;
    memcpy(out->data, t_x.rest + at, n);
    out->len = (uint32_t)n;
    if (at + n == t_x.rest_len) free(t_x.rest), t_x.rest = NULL, t_x.rest_len = 0;
    return RP_OK;
}

uint64_t rpx_extra(int i) { return i >= 0 && i < 4 ? t_x.extra[i] : 0; }

uint64_t (*rpx_take_batch)(rp_endpoint *ep, rp_wr *batch, uint64_t *newest);
int (*rpx_attached)(void *user, rp_rd *batch, uint64_t seq, uint64_t min, int run);

int rpx_check(const rp_msg *in, rpx_fn fn) {
    if (in->arg[0] == RP_REQ_STAGED) return in->len == 0 && in->arg[1] <= RP_BIG_MAX ? 0 : RP_E_CHECK;
    if (in->arg[0] != RP_REQ_INLINE) return RP_E_CHECK;
    const uint64_t bl = in->arg[6];
    const uint64_t at = (bl + 63) & ~63ull;   /* (the call's own bytes) */
    if (bl && (!rpx_attached || bl > RP_BIG_MAX || at > in->len || !in->arg[7])) return RP_E_CHECK;
    rp_rd r;   /* (the batch is checked whole where it runs: refused there, its number is still passed, so none waits) */
    rp_rd_init(&r, (const uint8_t *)in->data + at, in->len - (size_t)at);
    return fn(NULL, &r, NULL, 0) ? RP_E_CHECK : 0;
}

void (*rpx_after_serve)(void);
void (*rpx_dropped)(uint64_t seq);

/* (a call refused before its batch ran: the batch's number is still passed, as one dropped, so the calls after it do
   not wait for it) */
static void dropped(const rp_msg *in) {
    if (rpx_dropped && in->arg[6] && in->arg[7]) rpx_dropped(in->arg[7]);
}
void rpx_install_refused(void) { rp_on_refused = dropped; }

static int rpx_serve_(void *user, const rp_msg *in, rp_msg *out, rpx_fn fn);
int rpx_serve(void *user, const rp_msg *in, rp_msg *out, rpx_fn fn) {
    const uint64_t t0 = rpx_tmono();
    const int st = rpx_serve_(user, in, out, fn);
    const uint32_t i = in->op < RPX_COUNTED ? in->op : RPX_COUNTED - 1;
    __atomic_add_fetch(&rpx_serve_ns[i], rpx_tmono() - t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&rpx_served[i], 1, __ATOMIC_RELAXED);
    return st;
}
static int rpx_serve_(void *user, const rp_msg *in, rp_msg *out, rpx_fn fn) {
    uint8_t *mine = NULL;
    rp_rd r;
    if (in->arg[0] == RP_REQ_STAGED) {
        if (!t_x.staged || t_x.staged_got != t_x.staged_len || in->arg[1] != t_x.staged_len) {
            free_staged();
            return RP_E_CHECK;
        }
        mine = t_x.staged, t_x.staged = NULL;   /* (this handler's now: a nested call may stage another) */
        rp_rd_init(&r, mine, t_x.staged_len);
        t_x.staged_len = t_x.staged_got = 0;
    } else {
        rp_rd_init(&r, in->data, in->len);
    }
    {   /* (the one-way calls carried on it first, in their order; or the wait for the ones sent before it) */
        const uint64_t bl = in->arg[6];
        const uint64_t at = (bl + 63) & ~63ull;
        if (bl && (!rpx_attached || bl > RP_BIG_MAX || at > r.len || !in->arg[7])) {
            free(mine);
            dropped(in);
            return RP_E_CHECK;
        }
        if (rpx_attached && (bl || in->arg[7])) {
            rp_rd b;
            rp_rd_init(&b, r.p, (size_t)bl);
            const int st = rpx_attached(user, bl ? &b : NULL, bl ? in->arg[7] : 0, bl ? in->arg[7] - 1 : in->arg[7], 1);
            if (st) {
                free(mine);
                return st;
            }
            rp_rd_init(&r, r.p + at, r.len - (size_t)at);
        }
    }
    uint64_t saved[4];
    memcpy(saved, t_x.extra, sizeof saved);
    memcpy(t_x.extra, &in->arg[2], sizeof t_x.extra);
    rp_wr w;
    rp_wr_init(&w);
    int status = fn(user, &r, &w, 1);
    memcpy(t_x.extra, saved, sizeof saved);
    free(mine);
    if (status == RP_OK && w.bad) status = RP_E_TOO_BIG;
    if (status == RP_OK) {
        const size_t n = w.len < out->cap ? w.len : out->cap;
        if (n) memcpy(out->data, w.p, n);
        out->len = (uint32_t)n;
        out->arg[0] = w.len;
        free(t_x.rest), t_x.rest = NULL, t_x.rest_len = 0;
        if (w.len > n) {   /* (the rest kept for GET: the buffer's own, given over) */
            t_x.rest = w.p, t_x.rest_len = w.len;
            w.p = NULL;
        }
    }
    rp_wr_free(&w);
    if (rpx_after_serve) rpx_after_serve();
    return status;
}

static int ans_room(int d, size_t n) {
    if (t_x.ans_cap[d] >= n) return 1;
    uint8_t *p = (uint8_t *)realloc(t_x.ans[d], n);
    if (!p) return 0;
    t_x.ans[d] = p, t_x.ans_cap[d] = n;
    return 1;
}

static int call_at(rp_endpoint *ep, int d, uint32_t op, const uint64_t extra[4], const rp_wr *req, rp_rd *ans);
uint64_t rpx_counts[RPX_COUNTED];
uint64_t rpx_call_ns[RPX_COUNTED], rpx_serve_ns[RPX_COUNTED], rpx_served[RPX_COUNTED];
static uint64_t rpx_tmono(void) {
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}
int rpx_call(rp_endpoint *ep, uint32_t op, const uint64_t extra[4], const rp_wr *req, rp_rd *ans) {
    __atomic_add_fetch(&rpx_counts[op < RPX_COUNTED ? op : RPX_COUNTED - 1], 1, __ATOMIC_RELAXED);
    rp_rd_init(ans, NULL, 0);
    if (req->bad) return RP_E_TOO_BIG;
    const int d = t_x.depth;
    if (d > RP_MAX_DEPTH) return RP_E_DEPTH;
    t_x.depth++;
    const uint64_t t0 = rpx_tmono();
    const int r = call_at(ep, d, op, extra, req, ans);
    __atomic_add_fetch(&rpx_call_ns[op < RPX_COUNTED ? op : RPX_COUNTED - 1], rpx_tmono() - t0, __ATOMIC_RELAXED);
    t_x.depth--;
    return r;
}
static int call_req(rp_endpoint *ep, int d, uint32_t op, rp_msg *mp, const rp_wr *req, rp_rd *ans);
static int call_at(rp_endpoint *ep, int d, uint32_t op, const uint64_t extra[4], const rp_wr *req, rp_rd *ans) {
    rpx_thread_hook(ep);
    rp_msg m;
    memset(&m, 0, sizeof m);
    if (extra) memcpy(&m.arg[2], extra, 4 * sizeof(uint64_t));
    rp_wr both;   /* (the game's queued one-way calls, then the call's own bytes; none nested: a call made inside a callback of
                     one that carried a batch would wait for it, as the old flush skipped them) */
    rp_wr_init(&both);
    if (rpx_take_batch && d == 0 && op != RP_OP_PUT && op != RP_OP_GET) {
        uint64_t newest = 0;
        const uint64_t seq = rpx_take_batch(ep, &both, &newest);
        if (seq) {
            if (both.bad) {
                rp_wr_free(&both);
                return RP_E_TOO_BIG;
            }
            m.arg[6] = both.len, m.arg[7] = seq;
            rp_wr_alloc(&both, 0, 64);   /* (the call's bytes from the next 64 on: as aligned as a slot's payload) */
            const size_t at = rp_wr_alloc(&both, req->len, 1);
            if (!both.bad && req->len) memcpy(both.p + at, req->p, req->len);
            if (both.bad) {
                rp_wr_free(&both);
                return RP_E_TOO_BIG;
            }
            req = &both;
        } else {
            m.arg[7] = newest;
        }
    }
    const int st = call_req(ep, d, op, &m, req, ans);
    rp_wr_free(&both);
    return st;
}
static int call_req(rp_endpoint *ep, int d, uint32_t op, rp_msg *mp, const rp_wr *req, rp_rd *ans) {
    rp_msg m = *mp, rep;
    if (req->len > RP_SLOT_PAYLOAD) {
        for (size_t at = 0; at < req->len;) {
            const size_t n = req->len - at < RP_SLOT_PAYLOAD ? req->len - at : RP_SLOT_PAYLOAD;
            rp_msg put;
            memset(&put, 0, sizeof put);
            put.op = RP_OP_PUT, put.arg[0] = at, put.arg[1] = req->len, put.data = req->p + at, put.len = (uint32_t)n;
            memset(&rep, 0, sizeof rep);
            const int r = rp_call(ep, &put, &rep);
            if (r) return r;
            if (rep.status) return rep.status;
            at += n;
        }
        m.arg[0] = RP_REQ_STAGED, m.arg[1] = req->len;
    } else {
        m.arg[0] = RP_REQ_INLINE, m.data = req->p, m.len = (uint32_t)req->len;
    }
    m.op = op;
    if (!ans_room(d, RP_SLOT_PAYLOAD)) return RP_E_SYS;
    memset(&rep, 0, sizeof rep);
    rep.data = t_x.ans[d], rep.cap = RP_SLOT_PAYLOAD;
    int r = rp_call(ep, &m, &rep);
    if (r) return r;
    if (rep.status) return rep.status;
    const uint64_t total = rep.arg[0];
    if (total < rep.len || total > RP_BIG_MAX) return RP_E_PROTO;
    if (total > rep.len) {
        if (!ans_room(d, (size_t)total)) return RP_E_SYS;
        for (size_t at = rep.len; at < total;) {
            rp_msg get;
            memset(&get, 0, sizeof get);
            get.op = RP_OP_GET, get.arg[0] = at;
            rp_msg got;
            memset(&got, 0, sizeof got);
            got.data = t_x.ans[d] + at, got.cap = (uint32_t)(total - at < RP_SLOT_PAYLOAD ? total - at : RP_SLOT_PAYLOAD);
            r = rp_call(ep, &get, &got);
            if (r) return r;
            if (got.status) return got.status;
            if (!got.len) return RP_E_PROTO;
            at += got.len;
        }
    }
    rp_rd_init(ans, t_x.ans[d], (size_t)total);
    return RP_OK;
}

/* ---- a thread's end frees its slot ---- */

#ifdef _WIN32
static DWORD fls = FLS_OUT_OF_INDEXES;
static INIT_ONCE fls_once = INIT_ONCE_STATIC_INIT;
static void WINAPI thread_gone(void *ep) {
    if (ep) rp_thread_end((rp_endpoint *)ep);
}
static BOOL CALLBACK fls_make(PINIT_ONCE o, void *p, void **c) {
    (void)o, (void)p, (void)c;
    fls = FlsAlloc(thread_gone);
    return TRUE;
}
void rpx_thread_hook(rp_endpoint *ep) {
    InitOnceExecuteOnce(&fls_once, fls_make, NULL, NULL);
    if (fls != FLS_OUT_OF_INDEXES && FlsGetValue(fls) != ep) FlsSetValue(fls, ep);
}
#else
static pthread_key_t key;
static pthread_once_t key_once = PTHREAD_ONCE_INIT;
static void thread_gone(void *ep) { rp_thread_end((rp_endpoint *)ep); }
static void key_make(void) { pthread_key_create(&key, thread_gone); }
void rpx_thread_hook(rp_endpoint *ep) {
    pthread_once(&key_once, key_make);
    if (pthread_getspecific(key) != ep) pthread_setspecific(key, ep);
}
#endif

/* ---- kept answers ---- */

#ifdef _WIN32
static SRWLOCK keep_lock = SRWLOCK_INIT;
#define KEEP_LOCK() AcquireSRWLockExclusive(&keep_lock)
#define KEEP_UNLOCK() ReleaseSRWLockExclusive(&keep_lock)
#else
static pthread_mutex_t keep_lock = PTHREAD_MUTEX_INITIALIZER;
#define KEEP_LOCK() pthread_mutex_lock(&keep_lock)
#define KEEP_UNLOCK() pthread_mutex_unlock(&keep_lock)
#endif

#define INTERN_MAX (16u << 20)
typedef struct { char **slot; size_t cap, n, bytes; } intern_set;
static intern_set interned;

static uint64_t hash_bytes(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

const char *rpx_intern(const char *s) {
    if (!s) return NULL;
    const size_t n = strlen(s);
    const uint64_t h = hash_bytes(s, n);
    const char *out = "";
    KEEP_LOCK();
    if (interned.n * 2 >= interned.cap) {   /* (grown: every entry placed again) */
        const size_t cap = interned.cap ? interned.cap * 2 : 256;
        char **slot = (char **)calloc(cap, sizeof *slot);
        if (slot) {
            for (size_t i = 0; i < interned.cap; i++) {
                char *e = interned.slot[i];
                if (!e) continue;
                size_t k = (size_t)hash_bytes(e, strlen(e)) & (cap - 1);
                while (slot[k]) k = (k + 1) & (cap - 1);
                slot[k] = e;
            }
            free(interned.slot);
            interned.slot = slot, interned.cap = cap;
        }
    }
    if (interned.cap && interned.n * 2 < interned.cap) {
        size_t k = (size_t)h & (interned.cap - 1);
        while (interned.slot[k] && strcmp(interned.slot[k], s)) k = (k + 1) & (interned.cap - 1);
        if (interned.slot[k]) {
            out = interned.slot[k];
        } else if (interned.bytes + n + 1 <= INTERN_MAX) {
            char *e = (char *)malloc(n + 1);
            if (e) {
                memcpy(e, s, n + 1);
                interned.slot[k] = e, interned.n++, interned.bytes += n + 1;
                out = e;
            }
        }
    }
    KEEP_UNLOCK();
    return out;
}

typedef struct {
    uint32_t member;
    uint64_t key;
    void *ring[RPX_KEEP_DEPTH];   /* ring[0] the latest */
    size_t len[RPX_KEEP_DEPTH];
} keep_entry;
static keep_entry *kept;
static size_t n_kept, cap_kept;

void *rpx_keep(uint32_t member, uint64_t key, const void *bytes, size_t n, rpb_unpack_fn unpack) {
    void *out = NULL;
    KEEP_LOCK();
    keep_entry *e = NULL;
    for (size_t i = 0; i < n_kept; i++)
        if (kept[i].member == member && kept[i].key == key) e = &kept[i];
    if (!e) {
        if (n_kept == cap_kept) {
            const size_t cap = cap_kept ? cap_kept * 2 : 64;
            keep_entry *k = (keep_entry *)realloc(kept, cap * sizeof *k);
            if (!k) goto done;
            kept = k, cap_kept = cap;
        }
        e = &kept[n_kept++];
        memset(e, 0, sizeof *e);
        e->member = member, e->key = key;
    }
    {
        /* (the same bytes as the latest: the latest. Its raw bytes are kept after its unpacked copy, to compare) */
        if (e->ring[0] && e->len[0] == n && !memcmp((uint8_t *)e->ring[0] + ((n + 15) & ~(size_t)15), bytes, n)) {
            out = e->ring[0];
            goto done;
        }
        const size_t at = (n + 15) & ~(size_t)15;
        uint8_t *copy = (uint8_t *)malloc(at + n + 1);
        if (!copy) goto done;
        memcpy(copy, bytes, n);
        memcpy(copy + at, bytes, n);
        if (unpack && unpack(copy, n)) {
            free(copy);
            goto done;
        }
        free(e->ring[RPX_KEEP_DEPTH - 1]);
        memmove(&e->ring[1], &e->ring[0], (RPX_KEEP_DEPTH - 1) * sizeof e->ring[0]);
        memmove(&e->len[1], &e->len[0], (RPX_KEEP_DEPTH - 1) * sizeof e->len[0]);
        e->ring[0] = copy, e->len[0] = n;
        out = copy;
    }
done:
    KEEP_UNLOCK();
    return out;
}

typedef struct {
    uint32_t member;
    int arg;
    void *latest;
    size_t len;
} keep_in_entry;
static keep_in_entry kept_in[64];
static size_t n_kept_in;

const void *rpx_keep_in(uint32_t member, int arg, const void *bytes, size_t n) {
    if (!bytes) return NULL;
    void *out = NULL;
    KEEP_LOCK();
    keep_in_entry *e = NULL;
    for (size_t i = 0; i < n_kept_in; i++)
        if (kept_in[i].member == member && kept_in[i].arg == arg) e = &kept_in[i];
    if (!e && n_kept_in < sizeof kept_in / sizeof kept_in[0]) {
        e = &kept_in[n_kept_in++];
        memset(e, 0, sizeof *e);
        e->member = member, e->arg = arg;
    }
    if (e && e->latest && e->len == n && !memcmp(e->latest, bytes, n)) {
        out = e->latest;
    } else if (e) {
        out = malloc(n ? n : 1);   /* (never freed: the receiver may hold it for the run) */
        if (out) {
            memcpy(out, bytes, n);
            e->latest = out, e->len = n;
        }
    }
    KEEP_UNLOCK();
    return out;
}

/* ---- blobs ---- */

size_t rpb_put(rp_wr *w, size_t field_off, const void *src, uint64_t count, size_t elem) {
    uint64_t v = 0;
    size_t at = (size_t)-1;
    if (src) {
        const uint64_t n = rpb_mul(count, elem);
        if (n > RP_BIG_MAX) {
            w->bad = 1;
            return (size_t)-1;
        }
        at = rp_wr_alloc(w, (size_t)n, ALIGN);
        if (w->bad) return (size_t)-1;
        if (n) memcpy(w->p + at, src, (size_t)n);
        v = (uint64_t)at + 1;
    }
    if (!w->bad) memcpy(w->p + field_off, &v, 8);
    return at;
}

size_t rpb_put_str(rp_wr *w, size_t field_off, const char *s) {
    return rpb_put(w, field_off, s, s ? strlen(s) + 1 : 0, 1);
}

static size_t take_at(rp_bu *u, void *field, uint64_t need) {
    uint64_t v;
    memcpy(&v, field, 8);
    if (u->bad) return (size_t)-1;
    if (!v) return (size_t)-1;
    const size_t want = (u->cursor + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    if (v - 1 != want || want > u->n || need > u->n - want) {
        u->bad = 1;
        return (size_t)-1;
    }
    u->cursor = want + (size_t)need;
    void *p = u->base + want;
    memcpy(field, &p, 8);
    return want;
}

size_t rpb_take(rp_bu *u, void *field, uint64_t count, size_t elem) {
    const uint64_t n = rpb_mul(count, elem);
    if (n > RP_BIG_MAX) {
        uint64_t v;
        memcpy(&v, field, 8);
        if (v) u->bad = 1;
        return (size_t)-1;
    }
    return take_at(u, field, n);
}

size_t rpb_take_str(rp_bu *u, void *field) {
    uint64_t v;
    memcpy(&v, field, 8);
    if (u->bad || !v) return (size_t)-1;
    const size_t want = (u->cursor + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    if (v - 1 != want || want >= u->n) {
        u->bad = 1;
        return (size_t)-1;
    }
    const uint8_t *z = (const uint8_t *)memchr(u->base + want, 0, u->n - want);
    if (!z) {
        u->bad = 1;
        return (size_t)-1;
    }
    return take_at(u, field, (uint64_t)(z - (u->base + want)) + 1);
}
