/* The renderer process split's transport (rp_transport.h). Linux and Windows. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "rp_transport.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <linux/futex.h>
#include <poll.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

/* Every word of the arena goes through these: the peer writes it at any time, so it is read once into a local. */
#define LD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define LDR(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define ST(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define STR(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)
#define SC_LD(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define SC_ST(p, v) __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)

#define WAIT_TICK_MS 100   /* the longest sleep before the peer's process and the flags are looked at again */
#define RP_CLOSED (-100)   /* (internal) a twin's slot was freed by its owner */

#ifdef _WIN32
typedef HANDLE rp_thread;
#else
typedef pthread_t rp_thread;
#endif

typedef struct rp_chan {
    rp_endpoint *ep;
    uint32_t slot;
    uint32_t bound;    /* the owner word this channel holds or serves */
    int twin;
    int64_t last_ns;   /* (a twin's: when its last message came) */
    int level;         /* this logical thread's nesting on this side: calls made plus calls being run */
    uint8_t *buf_in[RP_MAX_DEPTH + 1];
    uint8_t *buf_out[RP_MAX_DEPTH + 1];
} rp_chan;

typedef struct rp_twin {
    rp_chan *ch;
    rp_thread th;
    uint32_t bound;
    int has_thread;
    int live;          /* atomic: the thread has not finished */
} rp_twin;

struct rp_endpoint {
    rp_header *h;
    rp_slot *slots;
    uint8_t *payload;
    int me, peer;
    const rp_op *ops;
    uint32_t n_ops;
    void *user;
    int64_t spin_ns;
    int64_t hot_spin_ns;   /* atomic: a twin whose slot had a message within RP_HOT_WINDOW_NS spins this long (0: off) */
    intptr_t peer_obj;
    rp_wake wake;
    void (*twin_begin)(void *user, uint32_t slot);
    void (*twin_end)(void *user, uint32_t slot);
    uint64_t id;
    int stop;          /* atomic */
    int broken;        /* atomic: the peer broke the protocol */
    int dead;          /* atomic: the peer's process ended */
    rp_thread listener;
    int has_listener;
    rp_twin twins[RP_SLOTS];
    rp_chan *own[RP_SLOTS];   /* atomic pointers: the slots this side's threads hold */
};

void (*rp_on_refused)(const rp_msg *in);
static _Thread_local rp_chan *t_chan;
static _Thread_local uint64_t t_chan_ep;
static uint64_t g_ep_ids;

/* ---- the platform ---- */

static inline void cpu_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

static int64_t now_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}

static int cpu_count(void) {
#ifdef _WIN32
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (int)n : 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

#ifndef _WIN32
static void futex_wait(uint32_t *w, uint32_t v, int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000l};
    syscall(SYS_futex, w, FUTEX_WAIT, v, &ts, NULL, 0);
}
static void futex_wake(uint32_t *w) { syscall(SYS_futex, w, FUTEX_WAKE, INT_MAX, NULL, NULL, 0); }
#endif

/* Wake side `side`'s waiter on slot `slot`, or (slot == RP_SLOTS) its listener. */
static void wake_one(const rp_wake *wk, rp_header *h, rp_slot *slots, int side, uint32_t slot) {
#ifdef _WIN32
    (void)h, (void)slots;
    if (!wk) return;
    HANDLE e = slot < RP_SLOTS ? wk->slot_ev[side][slot] : wk->door_ev[side];
    if (e) SetEvent(e);
#else
    (void)wk, (void)side;
    futex_wake(slot < RP_SLOTS ? &slots[slot].state : &h->door[side]);
#endif
}

static void wake_side(const rp_wake *wk, rp_header *h, rp_slot *slots, int side) {
    for (uint32_t i = 0; i <= RP_SLOTS; i++) wake_one(wk, h, slots, side, i);
}

static void peer_process_check(rp_endpoint *ep) {
#ifdef _WIN32
    if (ep->peer_obj && WaitForSingleObject((HANDLE)ep->peer_obj, 0) == WAIT_OBJECT_0) SC_ST(&ep->dead, 1);
#else
    if (ep->peer_obj >= 0) {
        struct pollfd p = {(int)ep->peer_obj, POLLIN, 0};
        if (poll(&p, 1, 0) > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) SC_ST(&ep->dead, 1);
    }
#endif
}

static int down(rp_endpoint *ep) {
    return LD(&ep->stop) || LD(&ep->broken) || LD(&ep->dead) || LD(&ep->h->gone[ep->peer]);
}

/* Wait until *word is no longer `old`, the peer is down, or a tick passed. `slot` == RP_SLOTS: the door. */
#define RP_SPIN_ASLEEP_NS 12000
#define RP_HOT_WINDOW_NS 2000000   /* (a twin's slot hot: a message within the last 2 ms) */
#define RP_ANSWER_SPIN_NS 300000   /* (the game's thread spinning for an answer, the twins spinning too) */
static void wait_change_for(rp_endpoint *ep, uint32_t *word, uint32_t old, uint32_t slot, int64_t spin);
uint64_t rp_sleeps[3];   /* (diagnosis) waits that went to sleep: [0] for an answer, [1] a twin's for a call, [2] the door */
static _Thread_local int t_wait_kind = 2;
static void wait_change(rp_endpoint *ep, uint32_t *word, uint32_t old, uint32_t slot) {
    wait_change_for(ep, word, old, slot, ep->spin_ns);
}
/* (spin: how long to spin first; the peer asleep caps it at RP_SPIN_ASLEEP_NS. Negative: -spin, never capped) */
static void wait_change_for(rp_endpoint *ep, uint32_t *word, uint32_t old, uint32_t slot, int64_t spin) {
    const int capped = spin >= 0;
    if (spin < 0) spin = -spin;
    /* (a slot's: this side's awake flag, and the peer's, which says whether spinning can be answered soon) */
    uint32_t *mine = slot < RP_SLOTS ? &ep->slots[slot].awake[ep->me] : NULL;
    const uint32_t *theirs = slot < RP_SLOTS ? &ep->slots[slot].awake[ep->peer] : NULL;
    if (spin > 0) {
        /* (the peer asleep: a short spin, the time a wake-up takes on an idle core; then the CPU is given up, which the
           peer, just woken on a busy machine, may need) */
        const int64_t t0 = now_ns(), budget = capped && theirs && !LD(theirs) && spin > RP_SPIN_ASLEEP_NS ? RP_SPIN_ASLEEP_NS : spin;
        for (unsigned n = 1;; n++) {
            if (LD(word) != old || down(ep)) return;
            cpu_relax();
            if (!(n & 63) && now_ns() - t0 > budget) break;
        }
    }
    if (LD(word) != old || down(ep)) return;
    if (mine) SC_ST(mine, 0);
    if (SC_LD(word) != old || down(ep)) {   /* (a message came as it said so: the peer may have seen it asleep) */
        if (mine) ST(mine, 1);
        return;
    }
#ifdef _WIN32
    __atomic_add_fetch(&rp_sleeps[t_wait_kind], 1, __ATOMIC_RELAXED);
    HANDLE hs[2];
    DWORD n = 0;
    hs[n++] = slot < RP_SLOTS ? ep->wake.slot_ev[ep->me][slot] : ep->wake.door_ev[ep->me];
    if (ep->peer_obj) hs[n++] = (HANDLE)ep->peer_obj;
    const DWORD r = WaitForMultipleObjects(n, hs, FALSE, WAIT_TICK_MS);
    if (n == 2 && r == WAIT_OBJECT_0 + 1) SC_ST(&ep->dead, 1);
    if (r == WAIT_TIMEOUT) peer_process_check(ep);
#else
    __atomic_add_fetch(&rp_sleeps[t_wait_kind], 1, __ATOMIC_RELAXED);
    futex_wait(word, old, WAIT_TICK_MS);
    if (LD(word) == old) peer_process_check(ep);
#endif
    if (mine) ST(mine, 1);
}

typedef struct { void (*fn)(void *); void *arg; } thread_start;

#ifdef _WIN32
static DWORD WINAPI thread_tramp(LPVOID a) {
    thread_start s = *(thread_start *)a;
    free(a);
    s.fn(s.arg);
    return 0;
}
#else
static void *thread_tramp(void *a) {
    thread_start s = *(thread_start *)a;
    free(a);
    s.fn(s.arg);
    return NULL;
}
#endif

static int thread_start_(rp_thread *th, void (*fn)(void *), void *arg) {
    thread_start *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn, s->arg = arg;
#ifdef _WIN32
    *th = CreateThread(NULL, 0, thread_tramp, s, 0, NULL);
    if (*th) return 1;
#else
    if (pthread_create(th, NULL, thread_tramp, s) == 0) return 1;
#endif
    free(s);
    return 0;
}

static void thread_join(rp_thread th) {
#ifdef _WIN32
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
}

/* ---- the wake-ups' handles (Windows) ---- */

void rp_wake_from(void *const *flat, rp_wake *w) {
    w->door_ev[0] = flat[0];
    w->door_ev[1] = flat[1];
    for (uint32_t s = 0; s < 2; s++)
        for (uint32_t i = 0; i < RP_SLOTS; i++) w->slot_ev[s][i] = flat[2 + s * RP_SLOTS + i];
}

int rp_wake_parse(const char *text, rp_wake *w) {
    enum { N = 2 + 2 * RP_SLOTS };
    void *flat[N];
    memset(w, 0, sizeof *w);
    const char *p = text;
    for (uint32_t k = 0; k < N; k++) {
        if (!p || p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) return RP_E_LAYOUT;
        p += 2;
        unsigned long long v = 0;
        int digits = 0;
        for (;; p++, digits++) {
            const char c = *p;
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) break;
            if (digits >= 16) return RP_E_LAYOUT;
            v = v << 4 | (unsigned)d;
        }
        if (!digits || !v) return RP_E_LAYOUT;
        flat[k] = (void *)(uintptr_t)v;
        if (k + 1 < N) {
            if (*p != ',') return RP_E_LAYOUT;
            p++;
        } else if (*p) {
            return RP_E_LAYOUT;
        }
    }
    rp_wake_from(flat, w);
    return RP_OK;
}

/* ---- the arena ---- */

size_t rp_arena_size(void) { return RP_ARENA_SIZE; }

int rp_arena_init(void *arena, size_t size) {
    if (!arena || size < RP_ARENA_SIZE) return RP_E_LAYOUT;
    rp_header *h = arena;
    memset(h, 0, sizeof *h);
    memset((uint8_t *)arena + RP_STATE_OFF, 0, (size_t)RP_STATE_PAGES * RP_PAGE);
    memset((uint8_t *)arena + RP_SLOTS_OFF, 0, RP_SLOTS * sizeof(rp_slot));
    h->version = RP_VERSION;
    h->layout_hash = rp_layout_hash();
    h->size = RP_ARENA_SIZE;
    h->slots = RP_SLOTS;
    h->slot_payload = RP_SLOT_PAYLOAD;
    SC_ST(&h->magic, RP_MAGIC);
    return RP_OK;
}

void rp_arena_mark_gone(void *arena, int side, const rp_wake *wake) {
    rp_header *h = arena;
    rp_slot *slots = (rp_slot *)((uint8_t *)arena + RP_SLOTS_OFF);
    SC_ST(&h->gone[side & 1], 1);
    wake_side(wake, h, slots, 0);
    wake_side(wake, h, slots, 1);
}

/* ---- messages ---- */

static int latch(rp_endpoint *ep) {
    SC_ST(&ep->broken, 1);
    wake_side(&ep->wake, ep->h, ep->slots, ep->me);   /* (this side's other waiters see it now, not at a tick) */
    return RP_E_PROTO;
}

void rp_endpoint_break(rp_endpoint *ep) {
    if (ep) latch(ep);
}

static uint8_t *slot_payload(rp_endpoint *ep, uint32_t slot) {
    return ep->payload + (size_t)(slot & RP_SLOT_MASK) * RP_SLOT_PAYLOAD;
}

/* Copy, then check, then use: the slot's words are read once each, the payload bounds are checked on those copies,
   and the payload is copied into `buf` before anyone looks at it. */
static int read_msg(rp_endpoint *ep, uint32_t slot, rp_msg *m, uint8_t *buf, uint32_t cap) {
    rp_slot *s = &ep->slots[slot & RP_SLOT_MASK];
    m->op = LDR(&s->op);
    m->status = LDR(&s->status);
    for (int i = 0; i < RP_ARGS; i++) m->arg[i] = LDR(&s->arg[i]);
    const uint32_t off = LDR(&s->off), len = LDR(&s->len);
    if (len > RP_SLOT_PAYLOAD || off > RP_SLOT_PAYLOAD - len) return RP_E_PROTO;
    if (len > cap) return RP_E_TOO_BIG;
    if (len) memcpy(buf, slot_payload(ep, slot) + off, len);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    m->data = buf;
    m->len = len;
    m->cap = cap;
    return RP_OK;
}

static void write_msg(rp_endpoint *ep, uint32_t slot, uint32_t op, int32_t status, const uint64_t *arg,
                      const void *data, uint32_t len) {
    rp_slot *s = &ep->slots[slot & RP_SLOT_MASK];
    STR(&s->op, op);
    STR(&s->status, status);
    for (int i = 0; i < RP_ARGS; i++) STR(&s->arg[i], arg ? arg[i] : 0);
    STR(&s->off, 0u);
    STR(&s->len, len);
    if (len) memcpy(slot_payload(ep, slot), data, len);
}

static void post(rp_endpoint *ep, uint32_t slot, uint32_t kind) {
    rp_slot *s = &ep->slots[slot & RP_SLOT_MASK];
    const uint32_t cur = LDR(&s->state);
    SC_ST(&s->state, RP_STATE((cur >> RP_SEQ_SHIFT) + 1, ep->peer, kind));
    /* (the peer awake, spinning or running: it sees the state without a wake-up, which is a system call on each message.
       Its flag is cleared, sequentially consistent, before it looks at the state a last time and sleeps
       (wait_change_for), so either it sees this state or this sees its flag cleared) */
    if (SC_LD(&s->awake[ep->peer])) return;
    wake_one(&ep->wake, ep->h, ep->slots, ep->peer, slot);
}

/* Wait for a message for this side on the channel's slot. */
static int wait_msg(rp_chan *ch, uint32_t *state) {
    rp_endpoint *ep = ch->ep;
    rp_slot *s = &ep->slots[ch->slot];
    for (;;) {
        if (down(ep)) return LD(&ep->broken) && !LD(&ep->stop) ? RP_E_PROTO : RP_E_GONE;
        if (SC_LD(&s->owner) != ch->bound) {
            if (ch->twin) return RP_CLOSED;
            return latch(ep);   /* the peer took this side's slot */
        }
        const uint32_t st = LD(&s->state);
        if (RP_STATE_DIR(st) == (uint32_t)ep->me && RP_STATE_KIND(st) != RP_K_IDLE) {
            *state = st;
            if (ch->twin) ch->last_ns = now_ns();
            return RP_OK;
        }
        /* (a twin of a hot slot, its thread calling every few hundred us: awake for the next call, so it is answered
           in a microsecond, not after a wake-up; the slot cooling, it sleeps as before) */
        int64_t spin = ep->spin_ns;
        const int64_t hot = __atomic_load_n(&ep->hot_spin_ns, __ATOMIC_RELAXED);
        const int answer = ch->level > 0;   /* (waiting for the answer to a call of this logical thread's) */
        if (ch->twin && hot > spin && ch->last_ns && now_ns() - ch->last_ns < RP_HOT_WINDOW_NS) spin = hot;
        /* (the game's thread waiting for its answer, the twins spinning: it spins up to RP_ANSWER_SPIN_NS, whatever the
           twin's flag says (it was just woken for the call), so a call the renderer runs in a few hundred us (a submit)
           is not answered after a wake-up on the game's critical path. Its core is its own: in one process it ran the
           call itself. Only the game's side: the renderer's many threads spinning so took the game's cores) */
        int uncapped = 0;
        if (answer && ep->me == RP_SIDE_GAME && hot > 0) {
            const int64_t a = hot < RP_ANSWER_SPIN_NS ? hot : RP_ANSWER_SPIN_NS;
            if (a > spin) spin = a;
            uncapped = 1;
        }
        t_wait_kind = answer ? 0 : 1;
        wait_change_for(ep, &s->state, st, ch->slot, uncapped ? -spin : spin);
    }
}

static int bufs(rp_chan *ch, int level) {
    if (!ch->buf_in[level]) ch->buf_in[level] = malloc(RP_SLOT_PAYLOAD);
    if (!ch->buf_out[level]) ch->buf_out[level] = malloc(RP_SLOT_PAYLOAD);
    return ch->buf_in[level] && ch->buf_out[level];
}

/* Run the call the peer sent on this channel, and answer it. */
static int run_incoming(rp_chan *ch) {
    rp_endpoint *ep = ch->ep;
    const int level = ch->level;
    int32_t status = RP_OK;
    rp_msg in, out;
    memset(&out, 0, sizeof out);
    if (level >= RP_MAX_DEPTH || !bufs(ch, level)) {
        status = level >= RP_MAX_DEPTH ? RP_E_DEPTH : RP_E_SYS;
        in.op = LDR(&ep->slots[ch->slot].op);
    } else {
        const int r = read_msg(ep, ch->slot, &in, ch->buf_in[level], RP_SLOT_PAYLOAD);
        if (r) return latch(ep);
        out.op = in.op;
        out.data = ch->buf_out[level];
        out.cap = RP_SLOT_PAYLOAD;
        const rp_op *op = in.op < ep->n_ops ? &ep->ops[in.op] : NULL;
        if (!op || !op->fn) status = RP_E_OP;
        else if (in.len > op->max_len || (op->check && op->check(&in) != 0)) status = RP_E_CHECK;
        if (status && rp_on_refused) rp_on_refused(&in);   /* (refused unrun: what it carried is dropped, not waited on) */
        if (!status) {
            ch->level++;
            status = op->fn(ep->user, &in, &out);
            ch->level--;
            if (out.len > RP_SLOT_PAYLOAD) out.len = 0, status = RP_E_TOO_BIG;
        }
    }
    if (down(ep)) return LD(&ep->broken) && !LD(&ep->stop) ? RP_E_PROTO : RP_E_GONE;
    write_msg(ep, ch->slot, in.op, status, out.arg, out.data, out.len);
    post(ep, ch->slot, RP_K_DONE);
    return RP_OK;
}

/* ---- slots and twins ---- */

static rp_chan *chan_new(rp_endpoint *ep, uint32_t slot, uint32_t bound, int twin) {
    rp_chan *ch = calloc(1, sizeof *ch);
    if (!ch) return NULL;
    ch->ep = ep;
    ch->slot = slot & RP_SLOT_MASK;
    ch->bound = bound;
    ch->twin = twin;
    return ch;
}

static void chan_free(rp_chan *ch) {
    if (!ch) return;
    for (int i = 0; i <= RP_MAX_DEPTH; i++) free(ch->buf_in[i]), free(ch->buf_out[i]);
    free(ch);
}

static rp_chan *chan_of(rp_endpoint *ep) {
    if (t_chan && t_chan_ep == ep->id) return t_chan;
    for (uint32_t i = 0; i < RP_SLOTS; i++) {
        rp_slot *s = &ep->slots[i];
        const uint32_t o = SC_LD(&s->owner);
        /* (this side's twin of an earlier owner may still be ending: it must be gone before the slot is ours) */
        if (!RP_OWNER_FREE(o) || SC_LD(&ep->twins[i].live)) continue;
        const uint32_t mine = RP_OWNER((o >> 2) + 1, ep->me);
        rp_chan *ch = chan_new(ep, i, mine, 0);
        if (!ch) return NULL;
        uint32_t want = o;
        if (!__atomic_compare_exchange_n(&s->owner, &want, mine, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            chan_free(ch);
            continue;
        }
        SC_ST(&ep->own[i], ch);
        t_chan = ch;
        t_chan_ep = ep->id;
        __atomic_fetch_add(&ep->h->door[ep->peer], 1, __ATOMIC_SEQ_CST);
        wake_one(&ep->wake, ep->h, ep->slots, ep->peer, RP_SLOTS);
        return ch;
    }
    return NULL;
}

/* Free a slot this side holds: idle first, then the owner word (the generation stays), then wake its twin. */
static void slot_release(rp_endpoint *ep, rp_chan *ch) {
    rp_slot *s = &ep->slots[ch->slot];
    const uint32_t cur = LDR(&s->state);
    SC_ST(&s->state, RP_STATE((cur >> RP_SEQ_SHIFT) + 1, ep->peer, RP_K_IDLE));
    uint32_t want = ch->bound;
    __atomic_compare_exchange_n(&s->owner, &want, ch->bound & ~3u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    wake_one(&ep->wake, ep->h, ep->slots, ep->peer, ch->slot);
}

static void twin_main(void *arg) {
    rp_chan *ch = arg;
    rp_endpoint *ep = ch->ep;
    t_chan = ch;
    t_chan_ep = ep->id;
    if (ep->twin_begin) ep->twin_begin(ep->user, ch->slot);
    for (;;) {
        uint32_t st;
        if (wait_msg(ch, &st)) break;
        if (RP_STATE_KIND(st) == RP_K_CALL) {
            if (run_incoming(ch)) break;
        } else {   /* an answer nobody asked for, or no kind at all */
            latch(ep);
            break;
        }
    }
    if (ep->twin_end) ep->twin_end(ep->user, ch->slot);
    t_chan = NULL;
    SC_ST(&ep->twins[ch->slot].live, 0);
}

/* Start a twin for every slot the peer holds that has none. */
static void listener_scan(rp_endpoint *ep) {
    for (uint32_t i = 0; i < RP_SLOTS && !down(ep); i++) {
        const uint32_t o = SC_LD(&ep->slots[i].owner);
        if (RP_OWNER_SIDE(o) != ep->peer) continue;
        rp_twin *t = &ep->twins[i];
        if (t->has_thread && t->bound == o) continue;   /* serving it, or it ended on this owner already */
        if (t->has_thread) {   /* an earlier owner's twin: it ends on seeing the owner change */
            thread_join(t->th);
            chan_free(t->ch);
            t->has_thread = 0;
            t->ch = NULL;
        }
        rp_chan *ch = chan_new(ep, i, o, 1);
        if (!ch) return;
        t->ch = ch;
        t->bound = o;
        SC_ST(&t->live, 1);
        if (!thread_start_(&t->th, twin_main, ch)) {
            SC_ST(&t->live, 0);
            chan_free(ch);
            t->ch = NULL;
            return;
        }
        t->has_thread = 1;
    }
}

static void listener_main(void *arg) {
    rp_endpoint *ep = arg;
    uint32_t seen = LD(&ep->h->door[ep->me]) - 1;
    while (!down(ep)) {
        const uint32_t d = LD(&ep->h->door[ep->me]);
        if (d != seen) {
            seen = d;
            listener_scan(ep);
            continue;
        }
        wait_change(ep, &ep->h->door[ep->me], d, RP_SLOTS);
    }
}

/* ---- the endpoint ---- */

int rp_endpoint_open(const rp_config *cfg, rp_endpoint **out) {
    *out = NULL;
    if (!cfg || !cfg->arena || cfg->size < RP_ARENA_SIZE || (cfg->side != 0 && cfg->side != 1)) return RP_E_LAYOUT;
    rp_header *h = cfg->arena;
    if (SC_LD(&h->magic) != RP_MAGIC || LDR(&h->version) != RP_VERSION || LDR(&h->layout_hash) != rp_layout_hash() ||
        LDR(&h->size) != RP_ARENA_SIZE || LDR(&h->slots) != RP_SLOTS || LDR(&h->slot_payload) != RP_SLOT_PAYLOAD)
        return RP_E_LAYOUT;
#ifdef _WIN32
    if (!cfg->wake) return RP_E_LAYOUT;
#endif
    rp_endpoint *ep = calloc(1, sizeof *ep);
    if (!ep) return RP_E_SYS;
    ep->h = h;
    ep->slots = (rp_slot *)((uint8_t *)cfg->arena + RP_SLOTS_OFF);
    ep->payload = (uint8_t *)cfg->arena + RP_PAYLOAD_OFF;
    ep->me = cfg->side;
    ep->peer = cfg->side ^ 1;
    ep->ops = cfg->ops;
    ep->n_ops = cfg->ops ? cfg->n_ops : 0;
    ep->user = cfg->user;
    ep->spin_ns = cfg->spin_ns >= 0 ? cfg->spin_ns : cpu_count() >= 6 ? 50000 : 0;
    ep->peer_obj = cfg->peer;
    if (cfg->wake) ep->wake = *cfg->wake;
    ep->twin_begin = cfg->twin_begin;
    ep->twin_end = cfg->twin_end;
    ep->id = __atomic_add_fetch(&g_ep_ids, 1, __ATOMIC_RELAXED);
    if (cfg->calls_hash) {
        SC_ST(&h->calls_hash[ep->me], cfg->calls_hash);
        const uint64_t theirs = SC_LD(&h->calls_hash[ep->peer]);
        if (theirs && theirs != cfg->calls_hash) {
            rp_arena_mark_gone(cfg->arena, ep->me, cfg->wake);   /* (the peer stops waiting for this side) */
            free(ep);
            return RP_E_LAYOUT;
        }
    }
    SC_ST(&h->attached[ep->me], 1);
    if (!thread_start_(&ep->listener, listener_main, ep)) {
        free(ep);
        return RP_E_SYS;
    }
    ep->has_listener = 1;
    *out = ep;
    return RP_OK;
}

void rp_endpoint_close(rp_endpoint *ep) {
    if (!ep) return;
    for (uint32_t i = 0; i < RP_SLOTS; i++) {
        rp_chan *ch = SC_LD(&ep->own[i]);
        if (!ch) continue;
        slot_release(ep, ch);
        SC_ST(&ep->own[i], NULL);
        chan_free(ch);
    }
    rp_arena_mark_gone(ep->h, ep->me, &ep->wake);
    SC_ST(&ep->stop, 1);
    wake_side(&ep->wake, ep->h, ep->slots, ep->me);
    if (ep->has_listener) thread_join(ep->listener);
    for (uint32_t i = 0; i < RP_SLOTS; i++) {
        rp_twin *t = &ep->twins[i];
        if (t->has_thread) thread_join(t->th);
        chan_free(t->ch);
    }
    if (t_chan_ep == ep->id) t_chan = NULL;
    free(ep);
}

int rp_call(rp_endpoint *ep, const rp_msg *req, rp_msg *rep) {
    if (down(ep)) return RP_E_GONE;
    if (req->len > RP_SLOT_PAYLOAD || (req->len && !req->data)) return RP_E_TOO_BIG;
    rp_chan *ch = chan_of(ep);
    if (!ch) return RP_E_NOSLOT;
    if (ch->level >= RP_MAX_DEPTH) return RP_E_DEPTH;
    write_msg(ep, ch->slot, req->op, 0, req->arg, req->data, req->len);
    post(ep, ch->slot, RP_K_CALL);
    ch->level++;
    int r;
    for (;;) {
        uint32_t st;
        r = wait_msg(ch, &st);
        if (r) break;
        const uint32_t kind = RP_STATE_KIND(st);
        if (kind == RP_K_CALL) {   /* the twin calls back before it answers: run it here, on this thread */
            r = run_incoming(ch);
            if (r) break;
            continue;
        }
        if (kind != RP_K_DONE) {
            r = latch(ep);
            break;
        }
        rp_msg got;
        uint8_t none;
        r = read_msg(ep, ch->slot, &got, rep && rep->data ? rep->data : &none, rep && rep->data ? rep->cap : 0);
        if (r == RP_E_PROTO) r = latch(ep);
        else if (r == RP_OK && rep) {
            rep->op = got.op;
            rep->status = got.status;
            memcpy(rep->arg, got.arg, sizeof rep->arg);
            rep->len = got.len;
        }
        break;
    }
    ch->level--;
    if (r == RP_CLOSED) r = RP_E_GONE;
    return r;
}

void rp_thread_end(rp_endpoint *ep) {
    rp_chan *ch = t_chan;
    if (!ch || t_chan_ep != ep->id || ch->twin || ch->level) return;
    slot_release(ep, ch);
    SC_ST(&ep->own[ch->slot], NULL);
    t_chan = NULL;
    chan_free(ch);
}

int rp_peer_gone(rp_endpoint *ep) {
    if (!down(ep)) peer_process_check(ep);
    return down(ep);
}

void rp_endpoint_hot_spin(rp_endpoint *ep, int64_t ns) {
    if (ep) __atomic_store_n(&ep->hot_spin_ns, ns > 0 ? ns : 0, __ATOMIC_RELAXED);
}
rp_state *rp_endpoint_state(rp_endpoint *ep) { return (rp_state *)((uint8_t *)ep->h + RP_STATE_OFF); }

int rp_thread_slot(rp_endpoint *ep) { return t_chan && t_chan_ep == ep->id ? (int)t_chan->slot : -1; }

const char *rp_error_name(int code) {
    switch (code) {
    case RP_OK: return "ok";
    case RP_E_GONE: return "peer gone";
    case RP_E_PROTO: return "protocol broken by the peer";
    case RP_E_OP: return "no such op";
    case RP_E_CHECK: return "arguments refused";
    case RP_E_TOO_BIG: return "too big";
    case RP_E_DEPTH: return "nested too deep";
    case RP_E_NOSLOT: return "no free slot";
    case RP_E_LAYOUT: return "arena layout mismatch";
    case RP_E_SYS: return "system error";
    default: return "unknown";
    }
}
