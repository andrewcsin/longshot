"""nn::os events, semaphores, queues, reader/writer locks, timers and multi-wait (host/nn_os_sync.c) on real threads: what a
signal costs when nobody waits, and that no wake-up is lost.

The fixture compiles the real code cut out of the source (the object, wait_until and its counted sleep, the multi-wait's
watch table and poke_multiwait, event_*, sema_*, queue_*, rw_*, the timer HLEs, holder_ready, Link/Unlink, wait_any) with
the Linux Win32 layer (host/posix/win32_posix.c: real SRW locks, condition variables and threads), a real clock, and counters
in front of the locks and the wakes of the objects and of the multi-wait. Every case is its own process under a watchdog (a
lost wake-up is a stall, reported as one), and a sleep of WaitAny is a minute long where the case says so, so that only a
poke can end it (the code's own 5 ms re-scan would hide a lost one). What must hold:

By counts (not timing; these failed before the waiter counts):
- a signal with no waiter makes no wake call: semaphore, queue send and receive (a receive with no blocked sender, a send with
  no blocked receiver), reader/writer lock release, timer start: 0 of them (1 each before), also after a waiter has come and
  gone (woken, or timed out); an event's signal made none already (its own count, mwait);
- a receive from a queue linked into a multi-wait only for items takes no lock of the multi-wait and wakes no WaitAny (the
  receives of a queue's consumers took mw_lock, once each before); the send still takes it once and wakes the WaitAny once, as
  the change of any linked object does, and a change to an address nothing links takes none, as before;
- HOS_OS_SIGNAL_ALWAYS=1 gives the old counts back.
Invariants, on 2 to 8 threads, with delays forced at random before every lock the code takes (and TSan):
- no lost wake-up for a semaphore, a queue's receivers (timed too) and senders, a reader/writer lock and a timer start: a
  signal held at the lock it takes while the waiter counts itself in and sleeps wakes it (a count read before the lock would
  not see it);
- no lost wake-up in WaitAny, for an event, a semaphore, a queue read for items and one read for room: a ping-pong of
  thousands of rounds through each, a signal made while WaitAny is between its scan and its sleep (it must wait for the lock,
  which WaitAny lets go as it sleeps), and a holder linked in the middle of a signal (the lock-free skip must not make
  WaitAny miss the state it set);
- every item sent is received once, every release acquired once, an auto-clear event consumed at most as often as it was
  signalled, a manual event wakes all its waiters, readers and writers exclude each other, and no sleep on a semaphore's,
  queue's, lock's or timer's condition variable is left uncounted.
`--source <file>` cuts another nn_os_sync.c (main's: the cases that need the counts are skipped, and the counts fail).
`--tsan off` skips the thread sanitizer runs, `--tsan on` fails without one; they run the same cases with fewer rounds.

python -I -B tests/test_os_sync_waiters.py [--cc gcc] [--source host/nn_os_sync.c] [--tsan auto|on|off]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "links the Linux Win32 layer"}

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''#define _GNU_SOURCE
#include <windows.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/syscall.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s)\n", __LINE__, #x, case_name); exit(1); } } while (0)
static const char *case_name = "";
static int scale = 100;   /* percent of the rounds (the sanitizer's runs are 10) */
static long rounds(long n) { long r = n * scale / 100; return r < 1 ? 1 : r; }
static void nap_us(unsigned us) { struct timespec t = {(time_t)(us / 1000000), (long)(us % 1000000) * 1000L}; nanosleep(&t, NULL); }
static __thread unsigned rng = 12345;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static int64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec; }
static int jitter;   /* a delay at random before every lock the code takes, and in the gap between a sleeper's count and its sleep */
static void jit(void) {
    if (!jitter) return;
    const unsigned r = rnd();
    if (r % 8 == 0) sched_yield(); else if (r % 8 == 1) { for (volatile int i = (int)(r % 300); i > 0; i--) {} }
}

/* ---- what the cut code calls ---- */
typedef struct HosThread HosThread;
static __thread char self_tag;
static HosThread *hos_self(void) { return (HosThread *)&self_tag; }
static const char *hos_thread_name(HosThread *t) { (void)t; return "t"; }
static int64_t hos_now_ns(void) { return mono_ns(); }
static void hos_sleep_ns(int64_t ns) { if (ns > 0) { struct timespec t = {(time_t)(ns / 1000000000LL), (long)(ns % 1000000000LL)}; nanosleep(&t, NULL); } }
static void hos_log(const char *fmt, ...) { (void)fmt; }
static void hos_fatal(void *c, const char *fmt, ...) { (void)c; (void)fmt; abort(); }
static int env_on(const char *name) { const char *e = getenv(name); return e && atoi(e) != 0; }
static int wake_lat_on(void) { return 0; }
static void wake_lat_note(int how, int64_t lat_ns) { (void)how; (void)lat_ns; }
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL };
static volatile int hos_chain_on;
static void hos_chain_note(int kind, uint64_t key, uint64_t lr) { (void)kind; (void)key; (void)lr; }
#define HOS_CHAIN(kind, key) do { if (hos_chain_on) hos_chain_note((kind), (key), 0); } while (0)
typedef struct { uint64_t x[32]; } Ctx;
#define ARG(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define HLE(name) static void name(Ctx *c)
@KINDS@
@OBJ@
@HOLDERS@
enum { NOBJ = 256 };
static Obj objs[NOBJ];
static Obj *obj(uint64_t key, int kind) {
    Obj *o = &objs[key];
    if (!o->kind) { o->key = key; o->kind = kind; }
    CHECK(o->kind == kind);
    return o;
}
static Obj *obj_nockpt(uint64_t key, int kind) { return obj(key, kind); }
static Obj *fresh(uint64_t key, int kind) {
    Obj *o = &objs[key];
    free(o->q);
    free(o->links);
    memset(&o->owner, 0, sizeof *o - offsetof(Obj, owner));
    o->key = key;
    o->kind = kind;
    return o;
}
static void drop(uint64_t key) { objs[key].kind = 0; }
static void spin_until_set(Obj *o, volatile int *flag) { (void)o; (void)flag; }
static void queue_trace(Obj *q, uint64_t v, const char *what) { (void)q; (void)v; (void)what; }

/* ---- counters in front of the locks, the sleeps and the wakes ---- */
static SRWLOCK mw_lock;   /* (the cut's definitions below are the same objects: tentative ones here, for the macros) */
static CONDITION_VARIABLE mw_cv;
static __thread long t_mw_locks, t_wakes, t_mw_wakes, t_obj_locks[NOBJ];
static int seam_at, seam_go;
static __thread const void *my_stall_at;   /* (this thread stops, before it takes this lock, until the case lets it go) */
static __thread int my_park;               /* (this thread stops in its next sleep on mw_cv, holding mw_lock, until the case lets it go) */
static int parked, park_go;
static unsigned mw_sleep_ms;               /* (nonzero: every sleep on mw_cv lasts this long: a poke is the only thing that ends one) */
static int obj_of_lock(const void *l) {
    const char *p = (const char *)l;
    return p >= (const char *)objs && p < (const char *)(objs + NOBJ) ? (int)((p - (const char *)objs) / (long)sizeof(Obj)) : -1;
}
static void counted_acquire(SRWLOCK *l) {
    const int oi = obj_of_lock(l);
    if (l == &mw_lock || oi >= 0) jit();
    if (my_stall_at == (const void *)l) {
        my_stall_at = NULL;
        __atomic_store_n(&seam_at, 1, __ATOMIC_SEQ_CST);
        while (!__atomic_load_n(&seam_go, __ATOMIC_SEQ_CST)) nap_us(100);
    }
    (AcquireSRWLockExclusive)(l);
    if (l == &mw_lock) t_mw_locks++; else if (oi >= 0) t_obj_locks[oi]++;
}
static void counted_wake(CONDITION_VARIABLE *cv) {
    if (cv == &mw_cv) t_mw_wakes++; else t_wakes++;
    (WakeAllConditionVariable)(cv);
}
#define AcquireSRWLockExclusive(l) counted_acquire(l)
#define WakeAllConditionVariable(cv) counted_wake(cv)
static void counted_wake_one(CONDITION_VARIABLE *cv) { if (cv == &mw_cv) t_mw_wakes++; else t_wakes++; (WakeConditionVariable)(cv); }
#define WakeConditionVariable(cv) counted_wake_one(cv)
static int hos_cv_sleep(void *cv, void *lk, unsigned ms) {
    if (cv == (void *)&mw_cv) {
        if (mw_sleep_ms) ms = mw_sleep_ms;
        if (my_park) {
            my_park = 0;
            __atomic_store_n(&parked, 1, __ATOMIC_SEQ_CST);
            while (!__atomic_load_n(&park_go, __ATOMIC_SEQ_CST)) nap_us(100);
        }
    } else {
        jit();   /* (between "counted as a waiter" and "asleep", the lock held) */
    }
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)cv, (PSRWLOCK)lk, ms, 0);
}

@FUNCTIONS@

/* ---- helpers of the cases ---- */
static void on_alarm(int s) {
    (void)s;
    char m[160];
    const int len = snprintf(m, sizeof m, "FAIL: stalled in %s: a wake-up was lost\n", case_name);
    if (write(2, m, (size_t)len)) {}
    _exit(3);
}
static void arm(const char *name) {   /* (60 s; the mutation runs set OS_SYNC_WATCHDOG_S lower) */
    const char *e = getenv("OS_SYNC_WATCHDOG_S");
    case_name = name;
    signal(SIGALRM, on_alarm);
    alarm(e && atoi(e) > 0 ? (unsigned)atoi(e) : 60);
}
typedef void *(*Fn)(void *);
static pthread_t spawn(Fn fn, void *arg) { pthread_t t; CHECK(!pthread_create(&t, NULL, fn, arg)); return t; }
static int within(int *flag, int64_t ms) {   /* the flag, waited for at most ms */
    const int64_t end = mono_ns() + ms * 1000000LL;
    while (!__atomic_load_n(flag, __ATOMIC_SEQ_CST) && mono_ns() < end) nap_us(200);
    return __atomic_load_n(flag, __ATOMIC_SEQ_CST);
}
static int reaches(int *v, int n, int64_t ms) {   /* *v == n, waited for at most ms */
    const int64_t end = mono_ns() + ms * 1000000LL;
    while (__atomic_load_n(v, __ATOMIC_SEQ_CST) != n && mono_ns() < end) nap_us(100);
    return __atomic_load_n(v, __ATOMIC_SEQ_CST) == n;
}
static int mw_waiting_is(int n, int64_t ms) {   /* (WaitAny holds mw_lock from its count to its sleep: a read under it is after that) */
    const int64_t end = mono_ns() + ms * 1000000LL;
    for (;;) {
        (AcquireSRWLockExclusive)(&mw_lock);
        const int now = (int)mw_waiting;
        (ReleaseSRWLockExclusive)(&mw_lock);
        if (now == n) return 1;
        if (mono_ns() > end) return 0;
        nap_us(200);
    }
}
static int sleepers(int k) {   /* (read under the object's lock: when it can be taken, a sleeper has given it up) */
    (AcquireSRWLockExclusive)(&objs[k].lk);
#ifdef HAVE_COUNTS
    const int n = objs[k].waiters + objs[k].senders + objs[k].mwait;   /* (mwait: an event's sleepers) */
#else
    const int n = 0;
#endif
    (ReleaseSRWLockExclusive)(&objs[k].lk);
    return n;
}
static int asleep_on(int k, int want, int64_t ms) {
#ifdef HAVE_COUNTS
    const int64_t end = mono_ns() + ms * 1000000LL;
    while (sleepers(k) < want) { if (mono_ns() > end) return 0; nap_us(200); }
#else
    (void)k; (void)want; (void)ms;
    nap_us(20000);
#endif
    return 1;
}
#ifdef BUCKET_FN
static unsigned bucket_of(uint64_t k) { return BUCKET_FN(k); }
#else
static unsigned bucket_of(uint64_t k) { return (unsigned)k; }
#endif
static void link_holder(int mwkey, int hkey, int what, int objkey) {
    Ctx c = {{(uint64_t)hkey, (uint64_t)objkey}};
    holder(&c, what);
    Ctx l = {{(uint64_t)mwkey, (uint64_t)hkey}};
    LINK(&l);
}
static void unlink_holder(int hkey) { Ctx c = {{(uint64_t)hkey}}; UNLINK(&c); }
static void unlink_all(int mwkey) { Ctx c = {{(uint64_t)mwkey}}; UNLINKALL(&c); }
static void new_mw(int key) { fresh((uint64_t)key, K_MULTIWAIT); }
static void ev_new(int k, int autoclear) { event_init((uint64_t)k, 0, autoclear ? 1 : 0); }
static void timer_oneshot(int k, int64_t ns) { Ctx c = {{(uint64_t)k, (uint64_t)ns}}; STARTONESHOT(&c); }
static void timer_periodic(int k, int64_t first, int64_t period) { Ctx c = {{(uint64_t)k, (uint64_t)first, (uint64_t)period}}; STARTPERIODIC(&c); }
static void timer_wait(int k) { Ctx c = {{(uint64_t)k}}; WAITTIMER(&c); }
static int sem_try(int k) { Ctx c = {{(uint64_t)k}}; TRYACQUIRE(&c); return (int)c.x[0]; }
static int q_take(int k, uint64_t *v, int64_t timeout_ns) { return queue_get(obj((uint64_t)k, K_QUEUE), v, 1, timeout_ns); }
static int q_put(int k, uint64_t v, int jam, int try_only) { return queue_put(obj((uint64_t)k, K_QUEUE), v, jam, try_only); }
static void ev_signal(int k) { event_signal(obj((uint64_t)k, K_EVENT)); }
static void sem_release(int k) { sema_release(obj((uint64_t)k, K_SEMA), 1); }
static void sem_acquire(int k) { sema_acquire(obj((uint64_t)k, K_SEMA)); }

/* a WaitAny thread: counts what it finds, ends when it finds the stop holder */
typedef struct { int mw, stop, n; } Wa;
static void *wa_thread(void *p) {
    Wa *w = (Wa *)p;
    for (;;) {
        const uint64_t f = wait_any((uint64_t)w->mw, -1);
        if (f == (uint64_t)w->stop) return NULL;
        __atomic_add_fetch(&w->n, 1, __ATOMIC_SEQ_CST);
    }
}

/* ---- a signal with no waiter: no wake call, and no lock of the multi-wait while one waits ---- */
static int always;   /* (HOS_OS_SIGNAL_ALWAYS=1 set by the caller) */
static void c_no_waiter(void) {
    mw_sleep_ms = 60000;
    CHECK(bucket_of(150) != bucket_of(100) && bucket_of(150) != bucket_of(101) && bucket_of(150) != bucket_of(102) &&
          bucket_of(150) != bucket_of(103) && bucket_of(150) != bucket_of(104) && bucket_of(151) != bucket_of(150) &&
          bucket_of(105) != bucket_of(150) && bucket_of(105) != bucket_of(151));
    ev_new(150, 1);
    ev_new(151, 1);
    new_mw(200);
    link_holder(200, 210, H_EVENT, 150);
    link_holder(200, 211, H_EVENT, 151);   /* (the stop holder) */
    Wa idle = {200, 211, 0};
    pthread_t th = spawn(wa_thread, &idle);   /* (an idle service thread: a WaitAny that finds nothing) */
    CHECK(mw_waiting_is(1, 5000));
    ev_new(100, 0);
    sema_init(101, 0, 0);
    queue_init(102, 4);
    fresh(103, K_RWLOCK);
    fresh(104, K_TIMER);
    const long n = rounds(100000);
    const long w0 = t_wakes, m0 = t_mw_locks, mw0 = t_mw_wakes;
    for (long i = 0; i < n; i++) {
        uint64_t v;
        ev_signal(100); event_clear(&objs[100]);
        sem_release(101); sem_acquire(101);
        q_put(102, 7, 0, 0); q_take(102, &v, -1);
        rw_read(&objs[103]); rw_unread(&objs[103]); rw_write(&objs[103], 0); rw_unwrite(&objs[103]);
        timer_oneshot(104, 1000000);
    }
    const long wakes = t_wakes - w0, locks = t_mw_locks - m0, mwwakes = t_mw_wakes - mw0;
    printf("PASS-INFO: %ld rounds of an event signal, a semaphore release, a queue send and receive, a lock's read and write release and a timer start, "
           "none with a waiter, a WaitAny waiting on other objects: %ld wake calls, %ld locks of the multi-wait, %ld wakes of it\n", n, wakes, locks, mwwakes);
    if (always) { CHECK(wakes == 6 * n && locks == 0 && mwwakes == 0); }   /* (an event wakes only through its own count, and the lock-free check of unlinked addresses is not the switch's) */
    else { CHECK(wakes == 0); CHECK(locks == 0 && mwwakes == 0); }
    /* an address a holder linked and let go is watched no more (one by one, and all at once) */
    ev_new(105, 0);
    new_mw(201);
    for (int how = 0; how < 2; how++) {
        link_holder(201, 212, H_EVENT, 105);
        if (how == 0) unlink_holder(212); else unlink_all(201);
        const long l0 = t_mw_locks;
        for (int i = 0; i < 100; i++) { ev_signal(105); event_clear(&objs[105]); }
        printf("PASS-INFO: 100 signals of an event whose holder was %s took %ld locks of the multi-wait\n", how == 0 ? "unlinked" : "unlinked with the others", t_mw_locks - l0);
        if (!always) CHECK(t_mw_locks == l0);
    }
    /* a waiter that has come and gone leaves no count behind: timed out, and woken */
    ev_new(110, 1);
    sema_init(111, 0, 0);
    queue_init(112, 1);
    for (int rep = 0; rep < 3; rep++) {
        uint64_t v;
        const long w1 = t_wakes;
        CHECK(!event_wait(&objs[110], 2000000, 0));
        CHECK(!q_take(112, &v, 2000000));
        ev_signal(110); CHECK(event_wait(&objs[110], 0, 1));
        q_put(112, 1, 0, 0); CHECK(q_take(112, &v, -1) && v == 1);
        sem_release(111); sem_acquire(111);
        if (!always) CHECK(t_wakes == w1);
    }
    ev_signal(151);   /* (the idle WaitAny goes) */
    pthread_join(th, NULL);
}

/* the change of a linked object still takes mw_lock once and wakes WaitAny once */
static void c_watched(void) {
    mw_sleep_ms = 60000;
    ev_new(130, 1);
    ev_new(133, 1);
    new_mw(131);
    link_holder(131, 132, H_EVENT, 130);
    link_holder(131, 134, H_EVENT, 133);   /* (the stop holder) */
    Wa w = {131, 134, 0};
    pthread_t th = spawn(wa_thread, &w);
    CHECK(mw_waiting_is(1, 5000));
    const long n = rounds(300);
    const long m0 = t_mw_locks, mw0 = t_mw_wakes;
    for (long i = 0; i < n; i++) {
        ev_signal(130);
        CHECK(reaches(&w.n, (int)i + 1, 10000));
        CHECK(mw_waiting_is(1, 5000));
    }
    printf("PASS-INFO: %ld signals of an event linked into a multi-wait made %ld locks of the multi-wait and %ld wakes of it\n", n, t_mw_locks - m0, t_mw_wakes - mw0);
    CHECK(t_mw_locks - m0 == n && t_mw_wakes - mw0 == n);
    ev_signal(133);
    pthread_join(th, NULL);
}

/* a receive from a queue linked only for items pokes nobody; a send does */
static void c_queue_take(void) {
    mw_sleep_ms = 60000;
    queue_init(141, 4);
    ev_new(143, 1);
    ev_new(145, 1);
    new_mw(140);
    link_holder(140, 146, H_QUEUE_NOT_EMPTY, 141);   /* (linked, nobody waits on it) */
    new_mw(142);
    link_holder(142, 144, H_EVENT, 143);
    link_holder(142, 147, H_EVENT, 145);             /* (the stop holder) */
    Wa w = {142, 147, 0};
    pthread_t th = spawn(wa_thread, &w);
    CHECK(mw_waiting_is(1, 5000));
    const long n = rounds(100000);
    const long m0 = t_mw_locks, mw0 = t_mw_wakes;
    for (long i = 0; i < n; i++) {
        uint64_t v;
        q_put(141, 3, 0, 0);
        CHECK(q_take(141, &v, -1) && v == 3);
    }
    printf("PASS-INFO: %ld sends and as many receives on a queue linked for items made %ld locks of the multi-wait and %ld wakes of it\n", n, t_mw_locks - m0, t_mw_wakes - mw0);
    if (always) CHECK(t_mw_locks - m0 == 2 * n);
    else CHECK(t_mw_locks - m0 == n && t_mw_wakes - mw0 == n);
    /* a holder that waits for room in the queue makes its receives take the lock, and, unlinked, no more */
    for (int linked = 1; linked >= 0; linked--) {
        if (linked) link_holder(140, 148, H_QUEUE_NOT_FULL, 141); else unlink_holder(148);
        const long m1 = t_mw_locks;
        for (int i = 0; i < 100; i++) { uint64_t v; q_put(141, 3, 0, 0); q_take(141, &v, -1); }
        printf("PASS-INFO: 100 sends and receives with a holder waiting for room %s: %ld locks of the multi-wait\n", linked ? "linked" : "unlinked", t_mw_locks - m1);
        if (!always) CHECK(t_mw_locks - m1 == (linked ? 200 : 100));
    }
    ev_signal(145);
    pthread_join(th, NULL);
}

/* a thread that signals while the waiter counts itself in and goes to sleep: stopped at the lock the signal takes, until the
   waiter sleeps; a count read before that lock would not see it */
typedef struct { int kind, obj; } Bk;
enum { B_SEMA, B_RECV, B_SEND, B_RW, B_TIMER, B_RECV_TIMED };
static int b_done, s_owns;
static void *blocked_waiter(void *p) {
    const Bk *b = (const Bk *)p;
    uint64_t v;
    switch (b->kind) {
    case B_RECV_TIMED: queue_get(&objs[b->obj], &v, 1, 30000000000LL); break;
    case B_SEMA: sema_acquire(&objs[b->obj]); break;
    case B_RECV: queue_get(&objs[b->obj], &v, 1, -1); break;
    case B_SEND: queue_put(&objs[b->obj], 9, 0, 0); break;
    case B_RW: rw_write(&objs[b->obj], 0); break;
    case B_TIMER: timer_wait(b->obj); break;
    }
    __atomic_store_n(&b_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *blocked_signaller(void *p) {
    const Bk *b = (const Bk *)p;
    uint64_t v;
    if (b->kind == B_RW) { rw_write(&objs[b->obj], 0); __atomic_store_n(&s_owns, 1, __ATOMIC_SEQ_CST); }
    my_stall_at = &objs[b->obj].lk;
    switch (b->kind) {
    case B_SEMA: sema_release(&objs[b->obj], 1); break;
    case B_RECV: case B_RECV_TIMED: queue_put(&objs[b->obj], 5, 0, 0); break;
    case B_SEND: queue_get(&objs[b->obj], &v, 1, -1); break;
    case B_RW: rw_unwrite(&objs[b->obj]); break;
    case B_TIMER: timer_oneshot(b->obj, 1000); break;
    }
    return NULL;
}
static void c_blocked(int kind, const char *name) {
    const int k = 220;
    switch (kind) {
    case B_SEMA: sema_init(k, 0, 0); break;
    case B_RECV: case B_RECV_TIMED: queue_init(k, 2); break;
    case B_SEND: queue_init(k, 1); q_put(k, 1, 0, 0); break;
    case B_RW: fresh(k, K_RWLOCK); break;
    case B_TIMER: fresh(k, K_TIMER); break;
    }
    Bk b = {kind, k};
    pthread_t ts = spawn(blocked_signaller, &b);
    CHECK(within(&seam_at, 5000));
    if (kind == B_RW) CHECK(s_owns);
    pthread_t tw = spawn(blocked_waiter, &b);
    CHECK(asleep_on(k, 1, 5000));
    __atomic_store_n(&seam_go, 1, __ATOMIC_SEQ_CST);
    const int woken = within(&b_done, 5000);
    printf("PASS-INFO: %s: a signal held at its lock while the waiter counted itself in and slept %s it\n", name, woken ? "woke" : "did NOT wake");
    CHECK(woken);
    pthread_join(ts, NULL);
    pthread_join(tw, NULL);
}

/* WaitAny is between its scan and its sleep (holding mw_lock): the signal must wait for the lock, and wake it once it sleeps */
enum { S_EVENT, S_SEMA, S_ITEMS, S_ROOM };
static int sig_done, wa_done, wa_found;
static void *parked_waitany(void *p) {
    (void)p;
    my_park = 1;
    wa_found = (int)wait_any(180, -1);
    __atomic_store_n(&wa_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *scan_signaller(void *p) {
    const int kind = (int)(intptr_t)p;
    uint64_t v;
    switch (kind) {
    case S_EVENT: ev_signal(181); break;
    case S_SEMA: sem_release(181); break;
    case S_ITEMS: q_put(181, 4, 0, 0); break;
    case S_ROOM: q_take(181, &v, -1); break;
    }
    __atomic_store_n(&sig_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void c_scan_then_sleep(int kind, const char *name) {
    mw_sleep_ms = 60000;
    new_mw(180);
    switch (kind) {
    case S_EVENT: ev_new(181, 1); link_holder(180, 182, H_EVENT, 181); break;
    case S_SEMA: sema_init(181, 0, 0); link_holder(180, 182, H_SEMA, 181); break;
    case S_ITEMS: queue_init(181, 2); link_holder(180, 182, H_QUEUE_NOT_EMPTY, 181); break;
    case S_ROOM: queue_init(181, 1); q_put(181, 1, 0, 0); link_holder(180, 182, H_QUEUE_NOT_FULL, 181); break;
    }
    pthread_t tw = spawn(parked_waitany, NULL);
    CHECK(within(&parked, 5000));
    pthread_t ts = spawn(scan_signaller, (void *)(intptr_t)kind);
    const int early = within(&sig_done, 150);
    printf("PASS-INFO: %s: a signal made while WaitAny was between its scan and its sleep %s\n", name,
           early ? "went through at once: WaitAny will miss it" : "waited for the lock, which WaitAny let go as it slept");
    CHECK(!early);
    __atomic_store_n(&park_go, 1, __ATOMIC_SEQ_CST);
    CHECK(within(&wa_done, 5000));
    CHECK(wa_found == 182);
    pthread_join(ts, NULL);
    pthread_join(tw, NULL);
}

/* a ping-pong through WaitAny: each round is two signals, each a wake-up of a WaitAny that sleeps a minute */
enum { P_EVENT, P_SEMA, P_ITEMS, P_ROOM };
static int pp_kind;
static long pp_n;
static void pp_signal(int obj_) {   /* what a thread does to hand the turn on */
    uint64_t v;
    switch (pp_kind) {
    case P_EVENT: ev_signal(obj_); break;
    case P_SEMA: sem_release(obj_); break;
    case P_ITEMS: q_put(obj_, 1, 0, 0); break;
    case P_ROOM: q_take(obj_, &v, -1); break;   /* (frees room) */
    }
}
static void pp_take(int obj_) {   /* ...and what it does with the turn it was woken for */
    uint64_t v;
    switch (pp_kind) {
    case P_EVENT: break;   /* (the scan took an auto-clear event) */
    case P_SEMA: CHECK(sem_try(obj_)); break;
    case P_ITEMS: CHECK(q_take(obj_, &v, 0)); break;
    case P_ROOM: q_put(obj_, 1, 0, 0); break;   /* (fills the room again) */
    }
}
static void *pp_a(void *p) {   /* signals X (230), waits for Y (231) */
    (void)p;
    for (long r = 0; r < pp_n; r++) {
        pp_signal(230);
        CHECK(wait_any(232, -1) == 235);
        pp_take(231);
    }
    return NULL;
}
static void *pp_b(void *p) {   /* waits for X, signals Y */
    (void)p;
    for (long r = 0; r < pp_n; r++) {
        CHECK(wait_any(233, -1) == 234);
        pp_take(230);
        pp_signal(231);
    }
    return NULL;
}
static void c_pingpong(int kind, const char *name) {
    mw_sleep_ms = 60000;
    pp_kind = kind;
    pp_n = rounds(3000);
    int what = H_EVENT;
    switch (kind) {
    case P_EVENT: ev_new(230, 1); ev_new(231, 1); what = H_EVENT; break;
    case P_SEMA: sema_init(230, 0, 0); sema_init(231, 0, 0); what = H_SEMA; break;
    case P_ITEMS: queue_init(230, 2); queue_init(231, 2); what = H_QUEUE_NOT_EMPTY; break;
    case P_ROOM: queue_init(230, 1); queue_init(231, 1); q_put(230, 1, 0, 0); q_put(231, 1, 0, 0); what = H_QUEUE_NOT_FULL; break;   /* (A takes from X to give B room and waits for room in Y; B waits for room in X, refills it, takes from Y) */
    }
    new_mw(232);
    new_mw(233);
    link_holder(232, 235, what, 231);   /* (A waits for Y) */
    link_holder(233, 234, what, 230);   /* (B waits for X) */
    pthread_t a = spawn(pp_a, NULL), b = spawn(pp_b, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    printf("PASS-INFO: %s: %ld rounds (%ld wake-ups of a WaitAny that sleeps a minute)\n", name, pp_n, 2 * pp_n);
}

/* a holder linked while its object is being signalled: whichever comes first, WaitAny finds the state */
enum { L_EVENT, L_SEMA, L_ITEMS };
static int lr_kind, lr_go, lr_ack;
static long lr_n;
static void *lr_waiter(void *p) {
    (void)p;
    uint64_t v;
    const int what = lr_kind == L_EVENT ? H_EVENT : lr_kind == L_SEMA ? H_SEMA : H_QUEUE_NOT_EMPTY;
    for (long r = 1; r <= lr_n; r++) {
        __atomic_store_n(&lr_go, (int)r, __ATOMIC_SEQ_CST);
        link_holder(183, 185, what, 186);
        CHECK(wait_any(183, -1) == 185);
        switch (lr_kind) {
        case L_EVENT: event_clear(&objs[186]); break;
        case L_SEMA: CHECK(sem_try(186)); break;
        case L_ITEMS: CHECK(q_take(186, &v, 0)); break;
        }
        unlink_holder(185);
        __atomic_store_n(&lr_ack, (int)r, __ATOMIC_SEQ_CST);
    }
    return NULL;
}
static void *lr_signaller(void *p) {
    (void)p;
    for (long r = 1; r <= lr_n; r++) {
        while (__atomic_load_n(&lr_go, __ATOMIC_SEQ_CST) != (int)r) sched_yield();
        jit();
        switch (lr_kind) {
        case L_EVENT: ev_signal(186); break;
        case L_SEMA: sem_release(186); break;
        case L_ITEMS: q_put(186, 2, 0, 0); break;
        }
        while (__atomic_load_n(&lr_ack, __ATOMIC_SEQ_CST) != (int)r) sched_yield();
    }
    return NULL;
}
static void c_link_race(int kind, const char *name) {
    mw_sleep_ms = 60000;
    lr_kind = kind;
    lr_n = rounds(20000);
    new_mw(183);
    switch (kind) {
    case L_EVENT: ev_new(186, 0); break;
    case L_SEMA: sema_init(186, 0, 0); break;
    case L_ITEMS: queue_init(186, 2); break;
    }
    pthread_t w = spawn(lr_waiter, NULL), s = spawn(lr_signaller, NULL);
    pthread_join(w, NULL);
    pthread_join(s, NULL);
    printf("PASS-INFO: %s: %ld rounds of a holder linked as its object is signalled, none missed\n", name, lr_n);
}

/* WaitAny threads each over an auto-clear event, a semaphore and a queue, with producers that signal at random */
enum { MIX_CONSUMERS = 3 };
static long mix_n;
static struct { long ev_signalled, ev_found, sem_made, sem_got, q_made, q_got, q_sum_made, q_sum_got; } mix[MIX_CONSUMERS];
static void *mix_consumer(void *p) {
    const int i = (int)(intptr_t)p;
    const int base = 40 + 10 * i;
    uint64_t v;
    for (;;) {
        const uint64_t f = wait_any((uint64_t)base, -1);
        if (f == (uint64_t)base + 4) {   /* the stop holder: drain what is left */
            while (sem_try(base + 2)) mix[i].sem_got++;
            while (q_take(base + 3, &v, 0)) mix[i].q_got++, mix[i].q_sum_got += (long)v;
            return NULL;
        }
        if (f == (uint64_t)base + 5) mix[i].ev_found++;
        else if (f == (uint64_t)base + 6) { CHECK(sem_try(base + 2)); mix[i].sem_got++; }
        else if (f == (uint64_t)base + 7) { CHECK(q_take(base + 3, &v, 0)); mix[i].q_got++; mix[i].q_sum_got += (long)v; }
        else CHECK(0);
    }
}
static void *mix_producer(void *p) {
    const int i = (int)(intptr_t)p;
    const int base = 40 + 10 * i;
    rng += (unsigned)i * 7919u;
    for (long k = 0; k < mix_n; k++) {
        const unsigned r = rnd();
        if (r % 3 == 0) { ev_signal(base + 1); mix[i].ev_signalled++; }
        else if (r % 3 == 1) { sem_release(base + 2); mix[i].sem_made++; }
        else { q_put(base + 3, (uint64_t)(k + 1), 0, 0); mix[i].q_made++; mix[i].q_sum_made += k + 1; }
        if (r % 16 == 0) nap_us(20 + r % 80); else if (r % 4 == 0) sched_yield();
    }
    ev_signal(base + 9);   /* the stop */
    return NULL;
}
static void c_mix(void) {
    mw_sleep_ms = 60000;
    mix_n = rounds(20000);
    pthread_t c[MIX_CONSUMERS], p[MIX_CONSUMERS];
    for (int i = 0; i < MIX_CONSUMERS; i++) {
        const int base = 40 + 10 * i;
        ev_new(base + 1, 1);
        sema_init(base + 2, 0, 0);
        queue_init(base + 3, 4);
        ev_new(base + 9, 0);
        new_mw(base);
        link_holder(base, base + 5, H_EVENT, base + 1);
        link_holder(base, base + 6, H_SEMA, base + 2);
        link_holder(base, base + 7, H_QUEUE_NOT_EMPTY, base + 3);
        link_holder(base, base + 4, H_EVENT, base + 9);   /* (the stop, last: what is ready first is taken first) */
    }
    for (int i = 0; i < MIX_CONSUMERS; i++) c[i] = spawn(mix_consumer, (void *)(intptr_t)i);
    for (int i = 0; i < MIX_CONSUMERS; i++) p[i] = spawn(mix_producer, (void *)(intptr_t)i);
    for (int i = 0; i < MIX_CONSUMERS; i++) pthread_join(p[i], NULL);
    for (int i = 0; i < MIX_CONSUMERS; i++) pthread_join(c[i], NULL);
    long ev = 0, evs = 0, sm = 0, sg = 0, qm = 0, qg = 0;
    for (int i = 0; i < MIX_CONSUMERS; i++) {
        CHECK(mix[i].sem_got == mix[i].sem_made);
        CHECK(mix[i].q_got == mix[i].q_made && mix[i].q_sum_got == mix[i].q_sum_made);
        CHECK(mix[i].ev_found <= mix[i].ev_signalled && mix[i].ev_found >= 1);
        ev += mix[i].ev_found, evs += mix[i].ev_signalled, sm += mix[i].sem_made, sg += mix[i].sem_got, qm += mix[i].q_made, qg += mix[i].q_got;
    }
    printf("PASS-INFO: %d WaitAny threads, %ld releases acquired %ld, %ld items received %ld, an auto-clear event found %ld times for %ld signals\n",
           MIX_CONSUMERS, sm, sg, qm, qg, ev, evs);
}

/* every wait on an object's condition variable, without WaitAny: producers and consumers over small queues, a manual event for
   a crowd, an auto-clear ping-pong, readers and writers, a timer */
static long fl_n;
static int arrived, arrived2;
static void *crowd_waiter(void *p) {
    (void)p;
    for (long r = 0; r < fl_n; r++) {
        event_wait(&objs[60], 0, 0);
        __atomic_add_fetch(&arrived, 1, __ATOMIC_SEQ_CST);
        event_wait(&objs[61], 0, 0);
        __atomic_add_fetch(&arrived2, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}
static void c_wake_all(void) {
    enum { K = 6 };
    fl_n = rounds(300);
    ev_new(60, 0);
    ev_new(61, 0);
    pthread_t t[K];
    for (int i = 0; i < K; i++) t[i] = spawn(crowd_waiter, NULL);
    for (long r = 0; r < fl_n; r++) {
        CHECK(asleep_on(60, K, 5000));
        ev_signal(60);
        CHECK(reaches(&arrived, (int)((r + 1) * K), 5000));
        event_clear(&objs[60]);
        CHECK(asleep_on(61, K, 5000));
        ev_signal(61);
        CHECK(reaches(&arrived2, (int)((r + 1) * K), 5000));
        event_clear(&objs[61]);
    }
    for (int i = 0; i < K; i++) pthread_join(t[i], NULL);
    printf("PASS-INFO: %ld rounds, one signal of a manual event woke all %d waiters each time\n", fl_n * 2, K);
}
static void *ev_a(void *p) { (void)p; for (long r = 0; r < fl_n; r++) { ev_signal(62); CHECK(event_wait(&objs[63], 0, 0)); } return NULL; }
static void *ev_b(void *p) { (void)p; for (long r = 0; r < fl_n; r++) { CHECK(event_wait(&objs[62], 0, 0)); ev_signal(63); } return NULL; }
static void c_event_pingpong(void) {
    fl_n = rounds(20000);
    ev_new(62, 1);
    ev_new(63, 1);
    pthread_t a = spawn(ev_a, NULL), b = spawn(ev_b, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    CHECK(!event_wait(&objs[62], 0, 1) && !event_wait(&objs[63], 0, 1));   /* (consumed exactly as often as signalled) */
    printf("PASS-INFO: %ld auto-clear ping-pong rounds\n", fl_n);
}
enum { FL_P = 3, FL_C = 3 };
static long fl_cnt[FL_C];
static void *sem_producer(void *p) { (void)p; for (long r = 0; r < fl_n; r++) { sem_release(70); if (rnd() % 64 == 0) sched_yield(); } return NULL; }
static void *sem_consumer(void *p) {
    const int i = (int)(intptr_t)p;
    for (long r = 0; r < fl_n * FL_P / FL_C; r++) { if (rnd() % 8 == 0) { while (!sem_try(70)) sched_yield(); } else sem_acquire(70); fl_cnt[i]++; }
    return NULL;
}
static void c_sema_flow(void) {
    fl_n = rounds(30000);
    sema_init(70, 0, 0);
    memset(fl_cnt, 0, sizeof fl_cnt);
    pthread_t p[FL_P], c[FL_C];
    for (int i = 0; i < FL_C; i++) c[i] = spawn(sem_consumer, (void *)(intptr_t)i);
    for (int i = 0; i < FL_P; i++) p[i] = spawn(sem_producer, NULL);
    for (int i = 0; i < FL_P; i++) pthread_join(p[i], NULL);
    for (int i = 0; i < FL_C; i++) pthread_join(c[i], NULL);
    long got = 0;
    for (int i = 0; i < FL_C; i++) got += fl_cnt[i];
    CHECK(got == fl_n * FL_P);
    CHECK(!sem_try(70));
    printf("PASS-INFO: %ld releases, %ld acquires, none left\n", fl_n * FL_P, got);
}
static unsigned char *seen;
static void *q_producer(void *p) {
    const long id = (long)(intptr_t)p;
    for (long r = 0; r < fl_n; r++) {
        const uint64_t v = (uint64_t)(id * fl_n + r);
        switch (rnd() % 4) {
        case 0: while (!q_put(80, v, 0, 1)) sched_yield(); break;
        case 1: q_put(80, v, 1, 0); break;
        default: q_put(80, v, 0, 0); break;
        }
    }
    return NULL;
}
static void *q_consumer(void *p) {
    const int i = (int)(intptr_t)p;
    for (long r = 0; r < fl_n * FL_P / FL_C; r++) {
        uint64_t v;
        if (rnd() % 8 == 0) { while (!q_take(80, &v, 0)) sched_yield(); } else CHECK(q_take(80, &v, -1));
        __atomic_add_fetch(&seen[v], 1, __ATOMIC_RELAXED);
        fl_cnt[i]++;
    }
    return NULL;
}
static void c_queue_flow(void) {
    fl_n = rounds(30000);
    queue_init(80, 2);
    seen = (unsigned char *)calloc((size_t)(fl_n * FL_P), 1);
    memset(fl_cnt, 0, sizeof fl_cnt);
    pthread_t p[FL_P], c[FL_C];
    for (int i = 0; i < FL_C; i++) c[i] = spawn(q_consumer, (void *)(intptr_t)i);
    for (int i = 0; i < FL_P; i++) p[i] = spawn(q_producer, (void *)(intptr_t)i);
    for (int i = 0; i < FL_P; i++) pthread_join(p[i], NULL);
    for (int i = 0; i < FL_C; i++) pthread_join(c[i], NULL);
    long got = 0;
    for (long v = 0; v < fl_n * FL_P; v++) { CHECK(seen[v] == 1); got++; }
    printf("PASS-INFO: %ld items sent through a queue of 2 by %d threads and received by %d, each once\n", got, FL_P, FL_C);
    free(seen);
}
static long rw_a, rw_b, rw_bad;
static void *rw_writer(void *p) {
    (void)p;
    for (long r = 0; r < fl_n; r++) {
        rw_write(&objs[90], 0);
        rw_a++;
        if (rnd() % 32 == 0) nap_us(10);
        rw_b++;
        rw_unwrite(&objs[90]);
    }
    return NULL;
}
static void *rw_reader(void *p) {
    (void)p;
    for (long r = 0; r < fl_n; r++) {
        rw_read(&objs[90]);
        if (rw_a != rw_b) __atomic_add_fetch(&rw_bad, 1, __ATOMIC_RELAXED);
        if (rnd() % 32 == 0) nap_us(10);
        rw_unread(&objs[90]);
    }
    return NULL;
}
static void c_rw_flow(void) {
    fl_n = rounds(30000);
    fresh(90, K_RWLOCK);
    pthread_t t[6];
    for (int i = 0; i < 2; i++) t[i] = spawn(rw_writer, NULL);
    for (int i = 2; i < 6; i++) t[i] = spawn(rw_reader, NULL);
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    CHECK(rw_bad == 0 && rw_a == rw_b && rw_a == 2 * fl_n);
    printf("PASS-INFO: 2 writers and 4 readers, %ld rounds each, never a reader inside a write\n", fl_n);
}
static int tm_done;
static void *tm_waiter(void *p) { (void)p; timer_wait(100); __atomic_store_n(&tm_done, 1, __ATOMIC_SEQ_CST); for (int i = 0; i < 5; i++) timer_wait(100); __atomic_store_n(&tm_done, 2, __ATOMIC_SEQ_CST); return NULL; }
static void c_timer_flow(void) {
    fresh(100, K_TIMER);
    pthread_t t = spawn(tm_waiter, NULL);
    CHECK(asleep_on(100, 1, 5000));   /* (a first wait that beat the start sleeps) */
    timer_periodic(100, 1000000, 1000000);
    CHECK(reaches(&tm_done, 2, 10000));
    pthread_join(t, NULL);
    printf("PASS-INFO: a wait that beat the start of a periodic timer woke at the start, and five more periods followed\n");
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (argc > 2) scale = atoi(argv[2]);
    jitter = argc > 3 && atoi(argv[3]);
    always = env_on("HOS_OS_SIGNAL_ALWAYS");
    const char *c = argv[1];
    arm(c);
    if (!strcmp(c, "no_waiter")) c_no_waiter();
    else if (!strcmp(c, "watched")) c_watched();
    else if (!strcmp(c, "queue_take")) c_queue_take();
    else if (!strcmp(c, "blocked_sema")) c_blocked(B_SEMA, "a semaphore");
    else if (!strcmp(c, "blocked_recv")) c_blocked(B_RECV, "a queue's receiver");
    else if (!strcmp(c, "blocked_send")) c_blocked(B_SEND, "a queue's sender");
    else if (!strcmp(c, "blocked_rw")) c_blocked(B_RW, "a reader/writer lock");
    else if (!strcmp(c, "blocked_timer")) c_blocked(B_TIMER, "a timer's first wait");
    else if (!strcmp(c, "blocked_recv_timed")) c_blocked(B_RECV_TIMED, "a queue's timed receive");
    else if (!strcmp(c, "scan_sleep_event")) c_scan_then_sleep(S_EVENT, "an event");
    else if (!strcmp(c, "scan_sleep_sema")) c_scan_then_sleep(S_SEMA, "a semaphore");
    else if (!strcmp(c, "scan_sleep_items")) c_scan_then_sleep(S_ITEMS, "a queue's send");
    else if (!strcmp(c, "scan_sleep_room")) c_scan_then_sleep(S_ROOM, "a queue's receive");
    else if (!strcmp(c, "pingpong_event")) c_pingpong(P_EVENT, "events");
    else if (!strcmp(c, "pingpong_sema")) c_pingpong(P_SEMA, "semaphores");
    else if (!strcmp(c, "pingpong_items")) c_pingpong(P_ITEMS, "queues read for items");
    else if (!strcmp(c, "pingpong_room")) c_pingpong(P_ROOM, "queues read for room");
    else if (!strcmp(c, "link_race_event")) c_link_race(L_EVENT, "an event");
    else if (!strcmp(c, "link_race_sema")) c_link_race(L_SEMA, "a semaphore");
    else if (!strcmp(c, "link_race_items")) c_link_race(L_ITEMS, "a queue read for items");
    else if (!strcmp(c, "mix")) c_mix();
    else if (!strcmp(c, "wake_all")) c_wake_all();
    else if (!strcmp(c, "event_pingpong")) c_event_pingpong();
    else if (!strcmp(c, "sema_flow")) c_sema_flow();
    else if (!strcmp(c, "queue_flow")) c_queue_flow();
    else if (!strcmp(c, "rw_flow")) c_rw_flow();
    else if (!strcmp(c, "timer_flow")) c_timer_flow();
    else { fprintf(stderr, "unknown case %s\n", c); return 2; }
    alarm(0);
    printf("PASS: %s\n", c);
    return 0;
}
'''

# (case, environment, needs of the source that only the counted waiters have, jitter)
CASES = [
    ("no_waiter", {}, None, 0),
    ("no_waiter", {"HOS_OS_SIGNAL_ALWAYS": "1"}, "switch", 0),
    ("watched", {}, None, 0),
    ("queue_take", {}, None, 0),
    ("queue_take", {"HOS_OS_SIGNAL_ALWAYS": "1"}, "switch", 0),
    ("blocked_sema", {}, "counts", 0), ("blocked_recv", {}, "counts", 0), ("blocked_send", {}, "counts", 0),
    ("blocked_rw", {}, "counts", 0), ("blocked_timer", {}, "counts", 0), ("blocked_recv_timed", {}, "counts", 0),
    ("scan_sleep_event", {}, None, 0), ("scan_sleep_sema", {}, None, 0), ("scan_sleep_items", {}, None, 0), ("scan_sleep_room", {}, None, 0),
    ("pingpong_event", {}, None, 0), ("pingpong_event", {}, None, 1),
    ("pingpong_sema", {}, None, 0), ("pingpong_sema", {}, None, 1),
    ("pingpong_items", {}, None, 0), ("pingpong_items", {}, None, 1),
    ("pingpong_room", {}, None, 0), ("pingpong_room", {}, None, 1),
    ("link_race_event", {}, None, 1), ("link_race_sema", {}, None, 1), ("link_race_items", {}, None, 1),
    ("mix", {}, None, 0), ("mix", {}, None, 1),
    ("wake_all", {}, None, 0), ("wake_all", {}, None, 1),
    ("event_pingpong", {}, None, 0), ("event_pingpong", {}, None, 1),
    ("sema_flow", {}, None, 0), ("sema_flow", {}, None, 1),
    ("queue_flow", {}, None, 0), ("queue_flow", {}, None, 1),
    ("rw_flow", {}, None, 0), ("rw_flow", {}, None, 1),
    ("timer_flow", {}, None, 0),
]


def features(src):
    have = set()
    if "static void sleep_counted(" in src:
        have.add("counts")
    if "HOS_OS_SIGNAL_ALWAYS" in src:
        have.add("switch")
    return have


def guard(src):
    """Every wait on an object's condition variable counts itself in (a wait left raw would never be woken: a signal reads 0)"""
    if "static void sleep_counted(" not in src:
        return
    code = re.sub(r"/\*.*?\*/|//[^\n]*", " ", src, flags=re.S)
    body = block(code, "static void sleep_counted(")
    rest = code.replace(body, " ")
    raw = [m.group(0) for m in re.finditer(r"hos_cv_sleep\(\s*&\s*(\w+)\s*->\s*cv\b", rest) if m.group(1) not in ("m", "cv", "e")]   # (a mutex, a condition variable, an event: its own count, mwait)
    if raw:
        raise SystemExit("test_os_sync_waiters: a sleep on an object's condition variable that does not count itself in "
                         "(use sleep_counted: a signal reads the waiter count and wakes nobody at 0): " + "; ".join(raw))


def cut(src):
    kinds = re.search(r"enum \{ K_MUTEX[^}]*\};", src).group(0)
    holders = re.search(r"enum \{ H_EVENT[^}]*\};", src).group(0)
    obj = between(src, "typedef struct Obj {", "} Obj;") + "} Obj;"
    parts = [between(src, "/* A sleep on o->cv with o->lk held" if "static void sleep_counted(" in src else "/* Wait on o->cv until `deadline`",
                     "#if (defined(__x86_64__)"),
             block(src, "static void event_init(uint64_t key, int signaled, int clear_mode) {"),
             block(src, "static int event_peek(Obj *e) {"),
             block(src, "static void event_signal(Obj *e) {"), block(src, "static void event_clear(Obj *e) {"),
             block(src, "static int event_wait(Obj *e, int64_t timeout_ns, int try_only) {"),
             block(src, "static void sema_init(uint64_t key, int initial, int max) {"),
             block(src, "static void sema_acquire(Obj *s) {"), block(src, "static void sema_release(Obj *s, int n) {"),
             block(src, "static void queue_init(uint64_t key, int capacity) {"),
             block(src, "static int queue_put(Obj *q, uint64_t v, int jam, int try_only) {"),
             block(src, "static int queue_get(Obj *q, uint64_t *out, int take, int64_t timeout_ns) {"),
             block(src, "static void rw_read(Obj *l) {"), block(src, "static void rw_unread(Obj *l) {"),
             block(src, "static int rw_write(Obj *l, int try_only) {"), block(src, "static void rw_unwrite(Obj *l) {"),
             between(src, "/* Ready now? Consumes an auto-clear event's signal", "HLE(_ZN2nn2os19InitializeMultiWaitEPNS0_13MultiWaitTypeE)"),
             block(src, "static void holder(Ctx *c, int what) {"),
             block(src, "static uint64_t wait_any(uint64_t multiwait, int64_t timeout_ns) {")]
    defines = []
    for alias, name in (("LINK", "LinkMultiWaitHolder"), ("UNLINK", "UnlinkMultiWaitHolder"), ("STARTONESHOT", "StartOneShotTimerEvent"),
                        ("STARTPERIODIC", "StartPeriodicTimerEvent"), ("WAITTIMER", "WaitTimerEvent"), ("TRYACQUIRE", "TryAcquireSemaphore"),
                        ("UNLINKALL", "UnlinkAllMultiWaitHolder")):
        marker = re.search(r"HLE\((_ZN2nn2os\d+%sE\w*)\)" % name, src)
        parts.append(block(src, marker.group(0)))
        defines.append("#define %s %s" % (alias, marker.group(1)))
    return (HARNESS.replace("@KINDS@", kinds).replace("@OBJ@", obj).replace("@HOLDERS@", holders)
            .replace("@FUNCTIONS@", "\n".join(parts + defines)))


def build(cc, source, out, tsan, tmp):
    src = tmp / "fixture.c"
    original = source.read_text(encoding="utf-8")
    src.write_text(cut(original), encoding="utf-8")
    flags = ["-std=gnu11", "-O1", "-g", "-w", "-I", str(ROOT / "host" / "posix")]
    if "static void sleep_counted(" in original:
        flags += ["-DHAVE_COUNTS"]
    for fn in ("mw_watch_bucket", "mw_bucket_of"):   # (the watch table's hash of a guest address: the fixture picks keys that do not share a bucket)
        if "static unsigned %s(" % fn in original:
            flags += ["-DBUCKET_FN=" + fn]
            break
    if tsan:
        flags += ["-fsanitize=thread"]
    return subprocess.run([cc, *flags, str(src), str(ROOT / "host" / "posix" / "win32_posix.c"), "-o", str(out), "-ldl", "-lpthread"],
                          capture_output=True, text=True)


def tsan_available(cc, tmp):
    t = tmp / "tsan_probe.c"
    t.write_text("int main(void){return 0;}\n")
    r = subprocess.run([cc, "-fsanitize=thread", str(t), "-o", str(tmp / "tsan_probe")], capture_output=True, text=True)
    return r.returncode == 0 and subprocess.run([str(tmp / "tsan_probe")], capture_output=True, text=True).returncode == 0


def run_case(exe, case, env_extra, scale, jitter, timeout):
    env = dict(os.environ, **env_extra)
    env["TSAN_OPTIONS"] = "halt_on_error=1 exitcode=66"
    try:
        r = subprocess.run([str(exe), case, str(scale), str(jitter)], capture_output=True, text=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return 124, "FAIL: %s timed out\n" % case
    return r.returncode, r.stdout + r.stderr


def run_all(exe, label, scale, have):
    failed = []
    for case, env, needs, jitter in CASES:
        tag = "%s %s%s%s" % (label, case, " (HOS_OS_SIGNAL_ALWAYS=1)" if env else "", " (delays forced)" if jitter else "")
        if needs and needs not in have:
            print("skip %s: the source has no %s" % (tag, needs))
            continue
        code, text = run_case(exe, case, env, scale, jitter, 240)
        if code:
            failed.append(tag)
            print("FAIL %s: exit %d\n%s" % (tag, code, text.strip()[:2500]))
            if os.environ.get("OS_SYNC_FAIL_FAST"):   # (the mutation runs: the first failing case kills the mutant)
                return failed
        else:
            print("ok   %s" % tag)
            for line in text.splitlines():
                if line.startswith("PASS-INFO"):
                    print("       " + line[len("PASS-INFO: "):])
    return failed


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source", type=Path, default=ROOT / "host" / "nn_os_sync.c")
    p.add_argument("--tsan", choices=("auto", "on", "off"), default="auto")
    a = p.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the fixture links the Linux Win32 layer")
        return
    source = a.source.read_text(encoding="utf-8")
    have = features(source)
    guard(source)
    failed = []
    with tempfile.TemporaryDirectory(prefix="os-sync-waiters-") as tmp:
        tmp = Path(tmp)
        exe = tmp / "fixture"
        r = build(a.cc, a.source, exe, False, tmp)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            raise SystemExit("test_os_sync_waiters: the fixture did not build")
        failed += run_all(exe, "plain", 100, have)
        if a.tsan == "off":
            print("SKIP: the thread sanitizer runs (--tsan off)")
        elif not tsan_available(a.cc, tmp):
            if a.tsan == "on":
                raise SystemExit("test_os_sync_waiters: no thread sanitizer for %s" % a.cc)
            print("SKIP: the thread sanitizer runs: %s has no usable -fsanitize=thread here" % a.cc)
        else:
            texe = tmp / "fixture_tsan"
            r = build(a.cc, a.source, texe, True, tmp)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                raise SystemExit("test_os_sync_waiters: the sanitizer build failed")
            failed += run_all(texe, "tsan ", 10, have)
    if failed:
        raise SystemExit("test_os_sync_waiters: %d failed: %s" % (len(failed), "; ".join(failed)))
    print("test_os_sync_waiters: all cases passed")


if __name__ == "__main__":
    main()
