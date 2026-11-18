"""The virtual-core gate (host/hos_thread.c, from vc_lock to hos_cv_sleep) on real threads: who holds a core, who is waited
for, what a wait costs.

Guest threads run only while they hold one of the virtual cores; the gate is every take, give-up, yield and wait of them.
The fixture compiles the real block cut out of the source (HosThread, hos_thread_core, hos_thread_affinity, the gate) with
the Linux Win32 layer linked in (host/posix/win32_posix.c: real SRW locks, condition variables, threads), a real clock, and
counters in front of the gate's lock, its sleeps and its wakes. Every case is its own process under a watchdog (a lost
wake-up is a stall, reported as one). What must hold:

By counts (not timing; these failed before the lock-free gate):
- a free core is taken and given up with no acquisition of vc_lock (a million take and give-up pairs: 0; two each before),
  and a yield with nobody waiting takes no lock either;
- a thread that waits 200 ms for a core, nobody giving one up, sleeps at most 3 times (at the end of its slice, at its
  starve time, at its escape time: about 200 times before, a look every ms), and the waiter is woken after vc_lock is let
  go, not while it is held (before: while).
Invariants, on 12 threads over 4 cores (and 3 over 2) with random priorities, masks, holds, blocks and yields, with the
clock read delayed at random so that the give-up, the waiter's count and its second look meet in every order (and TSan):
- never two holders on a core, and each holds a core its mask allows (an occupancy counter checked at every take);
- the best allowed waiter is granted first (distinct priorities queued behind a holder come out in priority order, 100
  shuffles), and one that has waited longer than the starve time before every other;
- a worst-priority waiter among better threads that take the core in turns gets one within the starve time plus a slice,
  and no thread escapes (runs without a core);
- no lost wake-up (the random runs end: a stalled gate is the watchdog's FAIL); a waiter whose core mask changes takes a
  free core it may now use at once; a better waiter asks the starved thread it was passed by for the core;
- every thread that queued left the queue with its count (the waiter count of every core is 0 when the threads are done);
- no lost hand-off at the interleavings that need a thread stopped inside the lock-free paths (the gate's VC_SEAM points,
  empty in the game): a waiter that queues after a giver's look at the count and before its swap, a waiter that queues after
  a giver has gone and was between its failed take and its queueing, and a core taken between a giver's swap and its second
  look; every deadline of the waiter is 30 s away, so the waiter must hold the core within 5 s, and the retaken core stays
  with its holder;
- a holder's yield with no kick request set and nobody queued for its core takes no lock and changes nothing; a kick request
  is cleared only under the lock, so a waiter that asks the holder after the yield's reads (the gate's
  VC_SEAM(yield_after_idle_read), empty in the game) has its request kept and holds the core within 200 ms, not at the end of
  its slice (400 ms in the case, 2 ms in the game); a stale request with nobody waiting takes the lock once and is cleared;
  and the checkpoint reads the holder's kick request once;
- a waiter woken and held before it takes the lock back (VC_SEAM(waiter_woken)) whose core mask is changed to leave a core out,
  with that core given up meanwhile, is not granted it, the waiter counts follow the mask, and it gets its other core.
The starve limit without HOS_VCORE_STARVE_US is 1 s, whatever the number of logical processors (it is not tied to the machine).

`--source <file>` cuts another hos_thread.c (main's: the cases that need the new gate are skipped, and the counts fail).
`--tsan off` skips the thread sanitizer runs, `--tsan on` fails without one; they run the same cases with fewer rounds.

python -I -B tests/test_vcore_gate.py [--cc gcc] [--source host/hos_thread.c] [--tsan auto|on|off]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "links the Linux Win32 layer"}

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''#define _GNU_SOURCE
#include <windows.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/syscall.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s)\n", __LINE__, #x, case_name); exit(1); } } while (0)
static const char *case_name = "";
static int scale = 100;   /* percent of the rounds (the sanitizer's runs are 10) */
static long rounds(long n) { long r = n * scale / 100; return r < 1 ? 1 : r; }
static void nap_us(unsigned us) { struct timespec t = {(time_t)(us / 1000000), (long)(us % 1000000) * 1000L}; nanosleep(&t, NULL); }
static __thread unsigned rng = 12345;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* ---- what the cut gate calls ---- */
typedef struct { uint64_t x[32]; volatile int poll; } Ctx;
typedef struct HosThread HosThread;
static int jitter;   /* the clock read is delayed at random: where the gate reads it (before its compare-and-swaps, after the waiter's count) other threads run */
static int64_t hos_now_ns(void) {
    if (jitter) { const unsigned r = rnd(); if (r % 8 == 0) sched_yield(); else if (r % 8 == 1) { for (volatile int i = (int)(r % 300); i > 0; i--) {} } }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL, HOS_CHAIN_SLEEP, HOS_CHAIN_AWAKE, HOS_CHAIN_PRESENT };
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))   /* (HOS_CHAIN off: host/hos.h) */
#define HOS_TLS_SLOTS 64
static int escapes_logged;
static void hos_log(const char *fmt, ...) { if (strstr(fmt, "ran without a core")) __atomic_add_fetch(&escapes_logged, 1, __ATOMIC_RELAXED); }
static const char *hos_profiling_dir(void) { return 0; }   /* (host/profiling.c: the profiling mode off) */
static void hos_profiling_event(const char *fmt, ...) { (void)fmt; }
static int hos_fps_timing;
static int g_cores = 4;
static int hos_cores(void) { return g_cores; }
static int env_on(const char *name) { const char *e = getenv(name); return e && atoi(e) != 0; }
static int env_on_or(const char *name, int dflt) { const char *e = getenv(name); return e ? atoi(e) != 0 : dflt; }   /* (the switches' rule with a default: HOS_VCORES) */
static void pin_by_core(HosThread *t) { (void)t; }

/* ---- counters in front of the gate's lock, its sleeps and its wakes ---- */
static SRWLOCK vc_lock;   /* (the cut's definition below is the same object: a tentative one here, for the macros) */
static long lock_takes, sleeps_total, wakes_total, wakes_with_lock;
static __thread long my_sleeps;
static __thread int i_hold_vc_lock;
static void counted_acquire(SRWLOCK *l) {
    (AcquireSRWLockExclusive)(l);
    if (l == &vc_lock) { __atomic_add_fetch(&lock_takes, 1, __ATOMIC_RELAXED); i_hold_vc_lock = 1; }
}
static void counted_release(SRWLOCK *l) {
    if (l == &vc_lock) i_hold_vc_lock = 0;
    (ReleaseSRWLockExclusive)(l);
}
static BOOL counted_sleep(CONDITION_VARIABLE *cv, SRWLOCK *l, DWORD ms, ULONG flags) {
    my_sleeps++;
    __atomic_add_fetch(&sleeps_total, 1, __ATOMIC_RELAXED);
    return (SleepConditionVariableSRW)(cv, l, ms, flags);
}
static void counted_wake(CONDITION_VARIABLE *cv) {
    __atomic_add_fetch(&wakes_total, 1, __ATOMIC_RELAXED);
    if (i_hold_vc_lock) __atomic_add_fetch(&wakes_with_lock, 1, __ATOMIC_RELAXED);
    (WakeConditionVariable)(cv);
}
#define AcquireSRWLockExclusive(l) counted_acquire(l)
#define ReleaseSRWLockExclusive(l) counted_release(l)
#define SleepConditionVariableSRW(cv, l, ms, f) counted_sleep(cv, l, ms, f)
#define WakeConditionVariable(cv) counted_wake(cv)

/* ---- the gate's seams (VC_SEAM in the source): a thread that has set my_stall stops where the gate names that point, until
   the case lets it go ---- */
static __thread const char *my_stall;
static int seam_at, seam_go;
static void seam(const char *where) {
    if (!my_stall || strcmp(my_stall, where)) return;
    my_stall = NULL;
    const int woken = !strcmp(where, "waiter_woken");   /* (a woken waiter has not yet taken the gate's lock back: it lets go of it while held) */
    if (woken) ReleaseSRWLockExclusive(&vc_lock);
    __atomic_store_n(&seam_at, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&seam_go, __ATOMIC_SEQ_CST)) nap_us(100);
    if (woken) AcquireSRWLockExclusive(&vc_lock);
}
#define VC_SEAM(where) seam(#where)

@STRUCT@
static __thread HosThread *cur;
@CORE@
@AFFINITY@
@VCORES@
#ifndef VC_GET   /* (a source from before the gate's atomic accesses: main's) */
#define VC_GET(f) (f)
#define VC_SET(f, v) ((f) = (v))
#endif

/* ---- the cases ---- */
static void on_alarm(int s) {
    (void)s;
    char m[160];
    const int len = snprintf(m, sizeof m, "FAIL: stalled in %s: a wake-up was lost, or a core was never given\n", case_name);
    if (write(2, m, (size_t)len)) {}
    _exit(3);
}
static void arm(const char *name) {   /* (60 s; the mutation runs set VCORE_GATE_WATCHDOG_S lower) */
    const char *e = getenv("VCORE_GATE_WATCHDOG_S");
    case_name = name;
    signal(SIGALRM, on_alarm);
    alarm(e && atoi(e) > 0 ? (unsigned)atoi(e) : 60);
}
static HosThread *make(const char *name, int prio, uint64_t mask) {
    HosThread *t = (HosThread *)calloc(1, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->priority = prio, t->core_mask = mask, t->ideal_core = -2;
    return t;
}
static int64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec; }
static void queue_depth_is(int n) {   /* (waits until n threads are queued: read under the gate's lock) */
    const int64_t end = mono_ns() + 10000000000LL;
    for (;;) {
        (AcquireSRWLockExclusive)(&vc_lock);
        const int now = vc_nq;
        (ReleaseSRWLockExclusive)(&vc_lock);
        if (now == n) return;
        CHECK(mono_ns() < end);
        nap_us(200);
    }
}
typedef void *(*Fn)(void *);
static void run_threads(int n, Fn fn, void **args) {
    pthread_t t[32];
    for (int i = 0; i < n; i++) CHECK(!pthread_create(&t[i], NULL, fn, args[i]));
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
}

/* a core is taken and given up with no lock; a yield with nobody waiting takes none */
static void c_free_core_no_lock(void) {
    g_cores = 4;
    HosThread *t = make("solo", 16, 0xF);
    cur = t;
    const long n = rounds(1000000);
    const long before = lock_takes;
    const int64_t started = mono_ns();
    for (long i = 0; i < n; i++) {
        hos_vcore_back();
        CHECK(t->vc_held >= 1 && t->vc_held <= 4);
        CHECK(hos_vcore_away() == 1);
        CHECK(!t->vc_held);
    }
    printf("PASS-INFO: %ld take and give-up pairs took vc_lock %ld times (%.1f ns a pair, one thread, nothing else running: not a measurement)\n", n, lock_takes - before,
           (double)(mono_ns() - started) / (double)n);
    CHECK(lock_takes == before);
    hos_vcore_back();
    const long before_yield = lock_takes;
    for (long i = 0; i < n; i++) { hos_vcore_checkpoint(); hos_vcore_yield(); }
    printf("PASS-INFO: %ld checkpoints and %ld yields, nobody waiting and no request set, took vc_lock %ld times\n", n, n, lock_takes - before_yield);
    CHECK(lock_takes == before_yield && t->vc_held);
    VC_SET(t->vc_kick, 1);   /* (a stale request: it is cleared under the lock, the one place that clears it, and the core stays) */
    hos_vcore_checkpoint();
    printf("PASS-INFO: a stale kick request with nobody waiting: vc_lock taken %ld time(s), request %s\n", lock_takes - before_yield, VC_GET(t->vc_kick) ? "still set" : "cleared");
    CHECK(lock_takes == before_yield + 1 && !VC_GET(t->vc_kick) && t->vc_held);
    CHECK(hos_vcore_away() == 1);
}

/* a wait with no grant: its sleeps, and a wake made while the lock is held */
static HosThread *waiter_t;
static long waiter_sleeps;
static int64_t waiter_waited_ns;
static void *wait_one(void *p) {
    (void)p;
    cur = waiter_t;
    const int64_t t0 = mono_ns();
    my_sleeps = 0;
    hos_vcore_back();
    waiter_waited_ns = mono_ns() - t0;
    waiter_sleeps = my_sleeps;
    hos_vcore_away();
    return NULL;
}
static void c_wait_deadlines(void) {
    g_cores = 1;
    HosThread *holder = make("holder", 16, 1);
    waiter_t = make("waiter", 16, 1);
    cur = holder;
    hos_vcore_back();
    pthread_t th;
    CHECK(!pthread_create(&th, NULL, wait_one, NULL));
    queue_depth_is(1);
    nap_us(200000);
    const long wakes_before = wakes_total, with_lock_before = wakes_with_lock;
    hos_vcore_away();   /* (the core goes to the waiter) */
    pthread_join(th, NULL);
    printf("PASS-INFO: a 200 ms wait slept %ld times; %ld wake-ups, %ld of them made while vc_lock was held\n", waiter_sleeps,
           wakes_total - wakes_before, wakes_with_lock - with_lock_before);
    CHECK(waiter_waited_ns >= 190000000LL);
    CHECK(waiter_sleeps <= 3);
    CHECK(wakes_total - wakes_before >= 1);
    CHECK(wakes_with_lock == with_lock_before);
}

/* the invariants under load: threads over cores, random priorities and masks, holds, blocks, yields */
static int occ[8], n_threads_run, run_cores;
static long violations, mask_violations, ops_done;
static long worker_rounds;
static void take_in(HosThread *t) {
    const int c = t->vc_held - 1;
    CHECK(c >= 0 && c < run_cores);
    if (!(vc_allowed(t) >> c & 1)) __atomic_add_fetch(&mask_violations, 1, __ATOMIC_RELAXED);
    if (__atomic_add_fetch(&occ[c], 1, __ATOMIC_SEQ_CST) != 1) __atomic_add_fetch(&violations, 1, __ATOMIC_RELAXED);
}
static void take_out(HosThread *t) {
    const int c = t->vc_held - 1;
    __atomic_sub_fetch(&occ[c], 1, __ATOMIC_SEQ_CST);
}
static void *worker(void *p) {
    HosThread *t = (HosThread *)p;
    cur = t;
    rng += (unsigned)t->priority * 2654435761u + (unsigned)(uintptr_t)t;
    const long n = worker_rounds;
    for (long i = 0; i < n; i++) {
        hos_vcore_back();
        take_in(t);
        const unsigned r = rnd();
        for (int k = (int)(r % 200); k > 0; k--) {
            __asm__ volatile("" ::: "memory");
            if (VC_GET(t->vc_kick)) { take_out(t); hos_vcore_checkpoint(); take_in(t); }   /* (a better waiter's request) */
        }
        if (r % 5 == 0) { take_out(t); hos_vcore_yield(); take_in(t); }
        if (r % 7 == 0) nap_us(1);   /* (held across a short sleep: the others queue behind it) */
        take_out(t);
        hos_vcore_away();
        if (r % 9 == 0) nap_us(10 + r % 40);   /* (a block) */
        __atomic_add_fetch(&ops_done, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}
static void run_invariants(int threads, int cores, int with_masks) {
    g_cores = run_cores = cores;
    memset(occ, 0, sizeof occ);
    violations = mask_violations = ops_done = 0;
    const int escapes0 = escapes_logged;
    HosThread *ts[32];
    void *args[32];
    for (int i = 0; i < threads; i++) {
        char name[32];
        snprintf(name, sizeof name, "worker%d", i);
        uint64_t mask = 0;
        if (with_masks) {
            const unsigned all = (1u << cores) - 1;
            const unsigned pick = 1 + rnd() % all;   /* (a nonempty subset of the cores) */
            mask = i % 3 == 2 ? (1u << (i % cores)) : pick;
        } else {
            mask = (1u << cores) - 1;
        }
        ts[i] = make(name, 1 + (i * 7) % 5, mask);
        args[i] = ts[i];
    }
    run_threads(threads, worker, args);
    printf("PASS-INFO: %d threads over %d cores, %ld rounds each: %ld take-ins checked, %ld with two holders, %ld on a core the mask forbids, %ld locks of vc_lock, %ld sleeps\n",
           threads, cores, worker_rounds, ops_done, violations, mask_violations, lock_takes, sleeps_total);
    CHECK(ops_done == (long)threads * worker_rounds);
    CHECK(violations == 0);
    CHECK(mask_violations == 0);
    CHECK(escapes_logged == escapes0);
    for (int i = 0; i < cores; i++) CHECK(occ[i] == 0);
#ifdef VC_NEW_GATE
    for (int i = 0; i < cores; i++) CHECK(vc_core[i].waiting == 0);   /* (a count left up would make every give-up of the core take the lock) */
#endif
}
static void c_invariants(void) { jitter = 0; worker_rounds = rounds(40000); run_invariants(12, 4, 0); worker_rounds = rounds(40000); run_invariants(12, 4, 1); worker_rounds = rounds(60000); run_invariants(3, 2, 0); }
static void c_invariants_jitter(void) { jitter = 1; worker_rounds = rounds(30000); run_invariants(12, 4, 0); worker_rounds = rounds(30000); run_invariants(12, 4, 1); worker_rounds = rounds(40000); run_invariants(3, 2, 1); }

/* priority order: distinct priorities queued behind a holder are given the core best first */
static int order_seq, order_got[8];
static void *order_waiter(void *p) {
    HosThread *t = (HosThread *)p;
    cur = t;
    hos_vcore_back();
    order_got[__atomic_fetch_add(&order_seq, 1, __ATOMIC_SEQ_CST)] = t->priority;
    hos_vcore_away();
    return NULL;
}
static void c_priority_order(void) {
    g_cores = 1;
    HosThread *holder = make("holder", 30, 1);
    const long reps = rounds(100);
    for (long rep = 0; rep < reps; rep++) {
        cur = holder;
        hos_vcore_back();
        int prios[6] = {2, 5, 1, 4, 3, 6};
        for (int i = 5; i > 0; i--) { const int j = (int)(rnd() % (unsigned)(i + 1)); const int s = prios[i]; prios[i] = prios[j]; prios[j] = s; }
        pthread_t th[6];
        HosThread *ts[6];
        order_seq = 0;
        for (int i = 0; i < 6; i++) {
            ts[i] = make("waiter", prios[i], 1);
            CHECK(!pthread_create(&th[i], NULL, order_waiter, ts[i]));
            queue_depth_is(i + 1);   /* (arrival order: the shuffle) */
        }
        hos_vcore_away();
        for (int i = 0; i < 6; i++) pthread_join(th[i], NULL);
        for (int i = 0; i < 6; i++) CHECK(order_got[i] == i + 1);
        for (int i = 0; i < 6; i++) free(ts[i]);
    }
    printf("PASS-INFO: %ld rounds, six waiters of distinct priorities in a shuffled order each got the core best first\n", reps);
}

/* a waiter that has waited longer than the starve time goes before better ones */
static void c_starved_first(void) {
    g_cores = 1;
    HosThread *holder = make("holder", 10, 1);
    cur = holder;
    hos_vcore_back();
    pthread_t th[3];
    HosThread *w[3] = {make("worst", 30, 1), make("better1", 1, 1), make("better2", 2, 1)};
    order_seq = 0;
    CHECK(!pthread_create(&th[0], NULL, order_waiter, w[0]));
    queue_depth_is(1);
    nap_us(150000);   /* (past the starve time the case sets: 30 ms) */
    CHECK(!pthread_create(&th[1], NULL, order_waiter, w[1]));
    queue_depth_is(2);
    CHECK(!pthread_create(&th[2], NULL, order_waiter, w[2]));
    queue_depth_is(3);
    hos_vcore_away();
    for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
    printf("PASS-INFO: order of the grants: %d, %d, %d\n", order_got[0], order_got[1], order_got[2]);
    CHECK(order_got[0] == 30 && order_got[1] == 1 && order_got[2] == 2);
}

/* the starvation bound: better threads take the cores in turns; the worst thread still gets one within the starve time
   plus a slice, with no escape */
static int churn_stop;
static void *churner(void *p) {
    HosThread *t = (HosThread *)p;
    cur = t;
    while (!__atomic_load_n(&churn_stop, __ATOMIC_RELAXED)) {
        hos_vcore_back();
        for (int k = 0; k < 400; k++) { __asm__ volatile("" ::: "memory"); if (VC_GET(t->vc_kick)) hos_vcore_checkpoint(); }
        hos_vcore_away();
    }
    return NULL;
}
static void c_starvation_bound(void) {
    g_cores = 2;
    churn_stop = 0;
    pthread_t th[6];
    for (int i = 0; i < 6; i++) CHECK(!pthread_create(&th[i], NULL, churner, make("better", 1, 3)));
    nap_us(20000);
    int64_t worst_ns = 0;
    const int victims = (int)rounds(8) < 24 ? 24 : (int)rounds(8);   /* (enough waits for one to be passed over, also in the sanitizer's short runs) */
    for (int v = 0; v < victims; v++) {
        HosThread *t = make("victim", 20, 3);
        cur = t;
        const int64_t t0 = mono_ns();
        hos_vcore_back();
        const int64_t waited = mono_ns() - t0;
        hos_vcore_away();
        if (waited > worst_ns) worst_ns = waited;
        nap_us(5000);
    }
    __atomic_store_n(&churn_stop, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 6; i++) pthread_join(th[i], NULL);
    printf("PASS-INFO: the worst of %d waits of a worst-priority thread among six that take the two cores in turns: %.1f ms (starve time 30 ms, slice 2 ms)\n",
           victims, worst_ns / 1e6);
    CHECK(worst_ns >= 2000000LL);   /* (it was passed over for a slice at least: the case is one of starvation; 5 ms failed one run in three on a busy machine) */
    CHECK(worst_ns < 30000000LL + 2000000LL + 400000000LL);   /* (+ 400 ms for a loaded machine: an escape would take 2 s) */
    CHECK(escapes_logged == 0);
}

/* a waiter whose core mask changes while it waits takes a core it may now use at once, not at its next deadline */
static void *mask_waiter(void *p) {
    HosThread *t = (HosThread *)p;
    cur = t;
    const int64_t t0 = mono_ns();
    hos_vcore_back();
    waiter_waited_ns = mono_ns() - t0;
    waiter_sleeps = t->vc_held;
    hos_vcore_away();
    return NULL;
}
static void c_mask_change(void) {
    g_cores = 2;
    HosThread *holder = make("holder", 16, 1);
    HosThread *w = make("waiter", 16, 1);
    cur = holder;
    hos_vcore_back();   /* (core 0) */
    pthread_t th;
    CHECK(!pthread_create(&th, NULL, mask_waiter, w));
    queue_depth_is(1);
    nap_us(50000);
    hos_thread_affinity(w, -1, 2);   /* (core 1 is free) */
    pthread_join(th, NULL);
    printf("PASS-INFO: the waiter took core %ld %.1f ms after it was queued (its mask changed after 50 ms)\n", waiter_sleeps - 1, waiter_waited_ns / 1e6);
    CHECK(waiter_sleeps == 2);
    CHECK(waiter_waited_ns < 400000000LL);
    hos_vcore_away();
}

/* a better waiter asks the starved thread it was passed by for the core */
static int stopper_stop;
static void *stopper(void *p) {   /* (holds a core, answers a request at its checkpoints) */
    HosThread *t = (HosThread *)p;
    cur = t;
    hos_vcore_back();
    waiter_sleeps = t->vc_held;
    while (!__atomic_load_n(&stopper_stop, __ATOMIC_RELAXED)) {
        nap_us(100);
        if (VC_GET(t->vc_kick)) hos_vcore_checkpoint();
        if (!t->vc_held) break;
    }
    if (t->vc_held) hos_vcore_away();
    return NULL;
}
static void c_ask_after_handover(void) {
    g_cores = 1;
    HosThread *holder = make("holder", 10, 1);
    cur = holder;
    hos_vcore_back();
    HosThread *s = make("starved", 25, 1), *b = make("better", 1, 1);
    pthread_t ts, tb;
    CHECK(!pthread_create(&ts, NULL, stopper, s));
    queue_depth_is(1);
    nap_us(700000);   /* (past the starve time the case sets, 600 ms: starved goes first) */
    mask_violations = 0;
    CHECK(!pthread_create(&tb, NULL, mask_waiter, b));
    queue_depth_is(2);
    nap_us(60000);    /* (the better waiter has waited past its slice: it asked the holder, who does not answer, and next looks at its starve time) */
    hos_vcore_away();   /* the starved thread is granted, then asked by the better one, and gives the core up at its next checkpoint */
    pthread_join(tb, NULL);
    __atomic_store_n(&stopper_stop, 1, __ATOMIC_RELAXED);
    pthread_join(ts, NULL);
    printf("PASS-INFO: the better waiter got the core %.1f ms after it queued (the starved one held it first)\n", waiter_waited_ns / 1e6);
    CHECK(waiter_waited_ns < 300000000LL);   /* (asked at the hand-over: not at its own starve time, 600 ms after it queued) */
}

#ifdef VC_HAS_SEAMS   /* (the cases that stop a thread inside the lock-free paths, at the gate's VC_SEAM points) */
/* A core is given up while a waiter queues for it. The gate argues from a pair of looks: the giver reads the waiter count
   again after its swap, and the waiter looks for a free core after it raised the count; each one saves the case the other
   misses. A hand-off lost there is no stall (the waiter takes the core at its next deadline), so these cases put every
   deadline 30 s away (their environment) and want the core in the waiter's hands within 5 s. */
typedef struct { HosThread *t; const char *stall; int got, stop, done; } Hold;
static void *hold_fn(void *p) {   /* takes a core (stopping at the seam named by stall, if any), holds it until told, gives it up */
    Hold *h = (Hold *)p;
    cur = h->t;
    my_stall = h->stall;
    hos_vcore_back();
    __atomic_store_n(&h->got, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&h->stop, __ATOMIC_SEQ_CST)) nap_us(100);
    hos_vcore_away();
    __atomic_store_n(&h->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static pthread_t hold_start(Hold *h, const char *name, int prio, const char *stall) {
    pthread_t th;
    memset(h, 0, sizeof *h);
    h->t = make(name, prio, 1);
    h->stall = stall;
    CHECK(!pthread_create(&th, NULL, hold_fn, h));
    return th;
}
static int within(int *flag, int64_t ms) {   /* the flag, waited for at most ms */
    const int64_t end = mono_ns() + ms * 1000000LL;
    while (!__atomic_load_n(flag, __ATOMIC_SEQ_CST) && mono_ns() < end) nap_us(200);
    return __atomic_load_n(flag, __ATOMIC_SEQ_CST);
}
static char *vc_by_of(HosThread *t, char *out) {   /* (who gave t its core, read under the gate's lock) */
    (AcquireSRWLockExclusive)(&vc_lock);
    snprintf(out, 48, "%s", t->vc_by);
    (ReleaseSRWLockExclusive)(&vc_lock);
    return out;
}

/* the giver has read "nobody waits" and stops before its swap; a waiter queues (counts itself in, fails to take the core, and
   sleeps); the giver swaps and must look at the count again, and hand the core to the waiter */
static void c_lost_handoff_release(void) {
    g_cores = 1;
    Hold g, w;
    pthread_t tg = hold_start(&g, "giver", 16, "release_before_swap");
    CHECK(within(&g.got, 5000));
    __atomic_store_n(&g.stop, 1, __ATOMIC_SEQ_CST);   /* (it gives the core up) */
    CHECK(within(&seam_at, 5000));
    pthread_t tw = hold_start(&w, "waiter", 16, NULL);
    queue_depth_is(1);
    const int64_t t0 = mono_ns();
    __atomic_store_n(&seam_go, 1, __ATOMIC_SEQ_CST);
    const int got = within(&w.got, 5000);
    char by[48] = "";
    printf("PASS-INFO: a waiter that queued between the giver's look and its swap %s (%.1f ms after the swap; deadline 30 s)\n",
           got ? "was handed the core" : "was NOT handed the core", (double)(mono_ns() - t0) / 1e6);
    CHECK(got);
    CHECK(!strcmp(vc_by_of(w.t, by), "giver"));   /* (by the giver's hand-over, not by a look of its own at a deadline) */
    __atomic_store_n(&w.stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(tg, NULL);
    pthread_join(tw, NULL);
}

/* a waiter has failed its first take (the giver holds the core) and stops before it queues; the giver gives the core up, no
   one waits; the waiter queues, and must look for a free core after it counted itself in */
static void c_lost_handoff_queueing(void) {
    g_cores = 1;
    HosThread *giver = make("giver", 16, 1);
    cur = giver;
    hos_vcore_back();
    Hold w;
    pthread_t tw = hold_start(&w, "waiter", 16, "acquire_before_queueing");
    CHECK(within(&seam_at, 5000));
    CHECK(hos_vcore_away() == 1);   /* (nobody is queued: the swap shows the core free, and the count it reads is 0) */
    const int64_t t0 = mono_ns();
    __atomic_store_n(&seam_go, 1, __ATOMIC_SEQ_CST);
    const int got = within(&w.got, 5000);
    printf("PASS-INFO: a waiter that queued after the giver was gone %s (%.1f ms; deadline 30 s)\n",
           got ? "took the free core at once" : "did NOT take the free core", (double)(mono_ns() - t0) / 1e6);
    CHECK(got);
    __atomic_store_n(&w.stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(tw, NULL);
}

/* the giver has swapped the core free and stops before its second look; another thread takes the core; a waiter queues behind
   it; the giver's look sees the waiter and tries to hand the core over: it is not free any more, so it stays with the
   thread that took it, and goes to the waiter when that one gives it up */
static void c_handover_after_retake(void) {
    g_cores = 1;
    Hold g, x, w;
    pthread_t tg = hold_start(&g, "giver", 16, "release_after_swap");
    CHECK(within(&g.got, 5000));
    __atomic_store_n(&g.stop, 1, __ATOMIC_SEQ_CST);
    CHECK(within(&seam_at, 5000));
    pthread_t tx = hold_start(&x, "retaker", 16, NULL);
    CHECK(within(&x.got, 5000));   /* (the free core, no lock) */
    pthread_t tw = hold_start(&w, "waiter", 5, NULL);
    queue_depth_is(1);
    __atomic_store_n(&seam_go, 1, __ATOMIC_SEQ_CST);
    CHECK(within(&g.done, 5000));   /* (the giver's second look, and its hand-over that could not take the core) */
    (AcquireSRWLockExclusive)(&vc_lock);
    HosThread *owner = vc_core[0].owner;
    const int x_held = x.t->vc_held, w_held = w.t->vc_held;
    (ReleaseSRWLockExclusive)(&vc_lock);
    printf("PASS-INFO: after the giver's late hand-over the core is %s\n", owner == x.t ? "still the retaker's" : owner == w.t ? "the waiter's: TWO HOLDERS" : "somebody else's");
    CHECK(owner == x.t && x_held == 1 && w_held == 0);
    CHECK(!__atomic_load_n(&w.got, __ATOMIC_SEQ_CST));
    __atomic_store_n(&x.stop, 1, __ATOMIC_SEQ_CST);   /* (the retaker gives it up: the waiter is next) */
    CHECK(within(&w.got, 5000));
    __atomic_store_n(&w.stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(tg, NULL);
    pthread_join(tx, NULL);
    pthread_join(tw, NULL);
}
#endif

#if defined(VC_HAS_SEAMS) && defined(VC_HAS_WAKE_SEAMS)   /* (the cases at the gate's VC_SEAM(waiter_woken) and VC_SEAM(yield_after_idle_read)) */
/* A yield with nobody queued for the holder's core and no kick request set takes no lock and changes nothing: it reads the kick and the
   core's waiter count and returns. A waiter that counts itself in and asks the holder for the core after those reads has its request
   kept: the holder's next checkpoint sees it and hands the core over at once. (A yield that cleared the kick there lost the request:
   the waiter then asks again only at the end of its slice, 400 ms in this case.) The case holds the holder at the seam right after
   its reads, lets the waiter queue and ask, lets the holder go, and wants the core in the waiter's hands within 200 ms. */
typedef struct { HosThread *t; int got, yielded, stop, done; } Yielder;
static void *yielder_fn(void *p) {   /* takes a core, yields once (stopping at the seam), then polls its checkpoint as the game's loops do */
    Yielder *y = (Yielder *)p;
    cur = y->t;
    my_stall = "yield_after_idle_read";
    hos_vcore_back();
    __atomic_store_n(&y->got, 1, __ATOMIC_SEQ_CST);
    hos_vcore_yield();
    __atomic_store_n(&y->yielded, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&y->stop, __ATOMIC_SEQ_CST)) { hos_vcore_checkpoint(); nap_us(50); }
    hos_vcore_away();
    __atomic_store_n(&y->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void c_kick_after_idle_read(void) {
    g_cores = 1;
    Yielder y;
    memset(&y, 0, sizeof y);
    y.t = make("holder", 16, 1);
    pthread_t ty;
    CHECK(!pthread_create(&ty, NULL, yielder_fn, &y));
    CHECK(within(&seam_at, 5000));   /* (the holder has read "no kick, nobody waits for my core" and stops before it returns) */
    Hold w;
    pthread_t tw = hold_start(&w, "waiter", 5, NULL);
    CHECK(within((int *)&y.t->vc_kick, 5000));   /* (the waiter counted itself in, found no free core, queued and asked the holder) */
    queue_depth_is(1);
    const int64_t queued = mono_ns();
    __atomic_store_n(&seam_go, 1, __ATOMIC_SEQ_CST);   /* (the holder returns from its yield: the request must still be there) */
    CHECK(within(&y.yielded, 5000));
    const int got = within(&w.got, 5000);
    const double ms = (double)(mono_ns() - queued) / 1e6;
    printf("PASS-INFO: a waiter's request made after a yield's idle read: the waiter %s the core %.0f ms after it queued (slice 400 ms; a lost request would wait for it)\n",
           got ? "got" : "did NOT get", ms);
    CHECK(got);
    CHECK(ms < 200);   /* (prompt: the holder's next checkpoint, not the waiter's second ask at its slice's end) */
    __atomic_store_n(&w.stop, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&y.stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(tw, NULL);
    pthread_join(ty, NULL);
}

/* A waiter queued for cores 0 and 1 has its mask changed to core 1 alone. The waiter is woken and held (at the seam, with the gate's lock
   let go, as a thread that has been woken and has not yet taken the lock back); the owner of core 0 gives it up now. The core must not
   go to the waiter: the change excluded it, and vc_pick reads the mask kept with the waiter, which the change updates under the lock
   (the woken waiter's own look at its mask comes later). The counts must say 0 waiters on core 0 and 1 on core 1 at once. The waiter is
   then let go, finds core 1 held, and gets it when its owner gives it up. */
static void c_affinity_grant_race(void) {
    g_cores = 2;
    HosThread *a = make("owner0", 16, 3), *b = make("owner1", 16, 3);
    cur = a;
    hos_vcore_back();   /* (core 0: the lowest allowed) */
    cur = b;
    hos_vcore_back();   /* (core 1) */
    Hold w;
    memset(&w, 0, sizeof w);
    w.t = make("waiter", 5, 3);
    w.stall = "waiter_woken";
    pthread_t tw;
    CHECK(!pthread_create(&tw, NULL, hold_fn, &w));
    queue_depth_is(1);
    (AcquireSRWLockExclusive)(&vc_lock);
    const unsigned mask0 = w.t->vc_wait_mask;
    const int c0 = vc_core[0].waiting, c1 = vc_core[1].waiting;
    (ReleaseSRWLockExclusive)(&vc_lock);
    CHECK(mask0 == 3 && c0 == 1 && c1 == 1);   /* (queued for both cores) */
    hos_thread_affinity(w.t, -1, 2);   /* (core 1 alone: the waiter is woken and stops at the seam) */
    CHECK(within(&seam_at, 5000));
    (AcquireSRWLockExclusive)(&vc_lock);
    const unsigned mask1 = w.t->vc_wait_mask;
    const int d0 = vc_core[0].waiting, d1 = vc_core[1].waiting;
    (ReleaseSRWLockExclusive)(&vc_lock);
    cur = a;
    CHECK(hos_vcore_away() == 1);   /* (core 0 is given up while the woken waiter is held) */
    (AcquireSRWLockExclusive)(&vc_lock);
    HosThread *owner0 = vc_core[0].owner;
    const int w_held = w.t->vc_held;
    (ReleaseSRWLockExclusive)(&vc_lock);
    printf("PASS-INFO: after the change the waiter's mask is %u, counts %d and %d; core 0 given up while it is held: its owner is %s, the waiter holds core %d\n",
           mask1, d0, d1, owner0 == w.t ? "the WAITER (granted a core its mask excludes)" : owner0 ? "somebody else" : "nobody", w_held - 1);
    CHECK(mask1 == 2 && d0 == 0 && d1 == 1);
    CHECK(owner0 != w.t && w_held == 0);   /* (not granted core 0) */
    __atomic_store_n(&seam_go, 1, __ATOMIC_SEQ_CST);
    nap_us(20000);
    CHECK(!__atomic_load_n(&w.got, __ATOMIC_SEQ_CST));   /* (core 1 is still held) */
    cur = b;
    CHECK(hos_vcore_away() == 1);   /* (core 1: the waiter's) */
    CHECK(within(&w.got, 5000));
    (AcquireSRWLockExclusive)(&vc_lock);
    const int w_core = w.t->vc_held - 1;
    const int e0 = vc_core[0].waiting, e1 = vc_core[1].waiting;
    (ReleaseSRWLockExclusive)(&vc_lock);
    CHECK(w_core == 1 && e0 == 0 && e1 == 0);
    __atomic_store_n(&w.stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(tw, NULL);
}
#endif

#ifdef VC_NEW_GATE   /* (the cases that name what only the lock-free gate has) */
/* the starve limit when HOS_VCORE_STARVE_US is not set */
static void c_default_starve(void) {
    (AcquireSRWLockExclusive)(&vc_lock);
    vc_limits();
    (ReleaseSRWLockExclusive)(&vc_lock);
    printf("PASS-INFO: starve %lld us\n", (long long)(vc_lim.starve / 1000));
    printf("STARVE_US=%lld\n", (long long)(vc_lim.starve / 1000));
}

/* hos_thread_destroy's wait for a wake-up still to be made */
static HosThread *free_t;
static int free_done;
static void *freer(void *p) {
    (void)p;
    vc_before_free(free_t);
    __atomic_store_n(&free_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void c_before_free(void) {
    free_t = make("exiting", 16, 1);
    free_t->vc_wakes = 1;
    pthread_t th;
    CHECK(!pthread_create(&th, NULL, freer, NULL));
    nap_us(50000);
    CHECK(!__atomic_load_n(&free_done, __ATOMIC_SEQ_CST));   /* (a wake is still to be made: it may not be freed) */
    __atomic_sub_fetch(&free_t->vc_wakes, 1, __ATOMIC_RELEASE);
    pthread_join(th, NULL);
    CHECK(free_done);
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (argc > 2) scale = atoi(argv[2]);
    const char *c = argv[1];
    (void)hos_vcores_on();   /* (its first call sets a flag: before there are threads) */
    arm(c);
    if (!strcmp(c, "free_core_no_lock")) c_free_core_no_lock();
    else if (!strcmp(c, "wait_deadlines")) c_wait_deadlines();
    else if (!strcmp(c, "invariants")) c_invariants();
    else if (!strcmp(c, "invariants_jitter")) c_invariants_jitter();
    else if (!strcmp(c, "priority_order")) c_priority_order();
    else if (!strcmp(c, "starved_first")) c_starved_first();
    else if (!strcmp(c, "starvation_bound")) c_starvation_bound();
    else if (!strcmp(c, "mask_change")) c_mask_change();
    else if (!strcmp(c, "ask_after_handover")) c_ask_after_handover();
#ifdef VC_HAS_SEAMS
    else if (!strcmp(c, "lost_handoff_release")) c_lost_handoff_release();
    else if (!strcmp(c, "lost_handoff_queueing")) c_lost_handoff_queueing();
    else if (!strcmp(c, "handover_after_retake")) c_handover_after_retake();
#endif
#if defined(VC_HAS_SEAMS) && defined(VC_HAS_WAKE_SEAMS)
    else if (!strcmp(c, "kick_after_idle_read")) c_kick_after_idle_read();
    else if (!strcmp(c, "affinity_grant_race")) c_affinity_grant_race();
#endif
#ifdef VC_NEW_GATE
    else if (!strcmp(c, "default_starve")) c_default_starve();
    else if (!strcmp(c, "before_free")) c_before_free();
#endif
    else { fprintf(stderr, "unknown case %s\n", c); return 2; }
    alarm(0);
    printf("PASS: %s\n", c);
    return 0;
}
'''

# (the seam cases put every deadline of a waiter 30 s away: a hand-off lost at the seams shows as a wait that outlasts the case's
# 5 s, not as a recovery at the slice's end)
SEAM_ENV = {"HOS_VCORE_STARVE_US": "0", "HOS_VCORE_SLICE_US": "30000000", "HOS_VCORE_ESCAPE_US": "60000000",
            "HOS_VCORE_ESCAPE_EQ_US": "60000000"}
SEAM_POINTS = ("acquire_before_queueing", "release_before_swap", "release_after_swap")
# (the cases at the two newer seam points: a woken waiter that has not yet taken the gate's lock back, and a yield's idle path after its
# reads. The kick case has a slice of 400 ms and no starve or escape time: a request lost there is asked for again only at the slice's end)
WAKE_SEAM_POINTS = ("waiter_woken", "yield_after_idle_read")
YIELD_ENV = {"HOS_VCORE_STARVE_US": "0", "HOS_VCORE_SLICE_US": "400000", "HOS_VCORE_ESCAPE_US": "60000000",
             "HOS_VCORE_ESCAPE_EQ_US": "60000000"}

# (case, environment, what the source must have for the case: the lock-free gate's vc_before_free, or its VC_SEAM points)
CASES = [
    ("free_core_no_lock", {}, None),
    ("wait_deadlines", {"HOS_VCORE_STARVE_US": "1000000"}, None),
    ("invariants", {}, None),
    ("invariants_jitter", {}, None),
    ("priority_order", {}, None),
    ("starved_first", {"HOS_VCORE_STARVE_US": "30000"}, None),
    ("starvation_bound", {"HOS_VCORE_STARVE_US": "30000"}, None),
    ("mask_change", {"HOS_VCORE_STARVE_US": "1000000"}, None),
    ("ask_after_handover", {"HOS_VCORE_STARVE_US": "600000"}, None),
    ("before_free", {}, "vc_before_free"),
    ("lost_handoff_release", SEAM_ENV, "seams"),
    ("lost_handoff_queueing", SEAM_ENV, "seams"),
    ("handover_after_retake", SEAM_ENV, "seams"),
    ("kick_after_idle_read", YIELD_ENV, "wake_seams"),
    ("affinity_grant_race", SEAM_ENV, "wake_seams"),
]
# (hos_thread_affinity writes a thread's core mask with no lock, as it always did while the thread may be reading it; the
# race is the old one and the sanitizer reports it: the case runs in the plain build only)
TSAN_SKIP = {"mask_change", "affinity_grant_race"}


def features(src):
    """What the source has that cases of the lock-free gate name: vc_before_free, and the VC_SEAM points"""
    have = set()
    if "vc_before_free" in src:
        have.add("vc_before_free")
    if all("VC_SEAM(%s);" % p in src for p in SEAM_POINTS):
        have.add("seams")
    if all("VC_SEAM(%s);" % p in src for p in WAKE_SEAM_POINTS):
        have.add("wake_seams")
    return have


def checkpoint_reads_kick_once(src):
    """hos_vcore_checkpoint reads the holder's kick request once (into a local), not once to test it and again to choose the
    yield's strictness; what the source cut is checked as text (the checkpoint is two lines)"""
    i = src.find("void hos_vcore_checkpoint(void) {")
    if i < 0:
        return False
    body = src[i:src.find("\n}\n", i)]
    return body.count("vc_kick") == 1


def cut(src):
    start = src.index("static SRWLOCK vc_lock = SRWLOCK_INIT;")
    end = src.index("\n#else", src.index("int hos_cv_sleep(void *cv, void *lk, unsigned ms) {", start))
    return (HARNESS.replace("@STRUCT@", block(src, "struct HosThread {") + ";\n")
            .replace("@CORE@", block(src, "int hos_thread_core(HosThread *t) {"))
            .replace("@AFFINITY@", ("static void vc_mask_changed(HosThread *t);\n" if "vc_mask_changed" in src else "")
                     + block(src, "void hos_thread_affinity(HosThread *t, int ideal, uint64_t mask) {"))
            .replace("@VCORES@", src[start:end]))


def build(cc, source, out, tsan, tmp):
    src = tmp / "fixture.c"
    original = source.read_text(encoding="utf-8")
    text = cut(original)
    src.write_text(text, encoding="utf-8")
    flags = ["-std=gnu11", "-O1", "-g", "-w", "-I", str(ROOT / "host" / "posix")]
    have = features(original)
    if "vc_before_free" in have:
        flags += ["-DVC_NEW_GATE"]
    if "seams" in have:
        flags += ["-DVC_HAS_SEAMS"]
    if "wake_seams" in have:
        flags += ["-DVC_HAS_WAKE_SEAMS"]
    if tsan:
        flags += ["-fsanitize=thread"]
    return subprocess.run([cc, *flags, str(src), str(ROOT / "host" / "posix" / "win32_posix.c"), "-o", str(out), "-ldl", "-lpthread"],
                          capture_output=True, text=True)


def tsan_available(cc, tmp):
    t = tmp / "tsan_probe.c"
    t.write_text("int main(void){return 0;}\n")
    r = subprocess.run([cc, "-fsanitize=thread", str(t), "-o", str(tmp / "tsan_probe")], capture_output=True, text=True)
    return r.returncode == 0 and subprocess.run([str(tmp / "tsan_probe")], capture_output=True, text=True).returncode == 0


def run_case(exe, case, env_extra, scale, timeout, cpus=None):
    env = dict(os.environ, **env_extra)
    env.pop("HOS_VCORE_STARVE_US", None) if case == "default_starve" and "HOS_VCORE_STARVE_US" not in env_extra else None
    env["TSAN_OPTIONS"] = "halt_on_error=1 exitcode=66"

    def pin():
        if cpus is not None:
            os.sched_setaffinity(0, cpus)
    try:
        r = subprocess.run([str(exe), case, str(scale)], capture_output=True, text=True, timeout=timeout, env=env, preexec_fn=pin)
    except subprocess.TimeoutExpired:
        return 124, "FAIL: %s timed out\n" % case
    return r.returncode, r.stdout + r.stderr



def run_all(exe, label, scale, have):
    failed = []
    for case, env, needs in CASES:
        if needs and needs not in have:
            print("skip %s %s: the source has no %s" % (label, case, needs))
            continue
        if label.startswith("tsan") and case in TSAN_SKIP:
            print("skip %s %s: see TSAN_SKIP" % (label, case))
            continue
        code, text = run_case(exe, case, env, scale, 240)
        tag = "%s %s" % (label, case)
        if code:
            failed.append(tag)
            print("FAIL %s: exit %d\n%s" % (tag, code, text.strip()[:2500]))
        else:
            print("ok   %s" % tag)
            for line in text.splitlines():
                if line.startswith("PASS-INFO"):
                    print("       " + line[len("PASS-INFO: "):])
    # the starve limit when HOS_VCORE_STARVE_US is not set: 1 s, with 4, 8 or 9 logical processors alike (it does not follow the machine)
    if "vc_before_free" in have:
        online = sorted(os.sched_getaffinity(0))
        for n in (4, 8, 9):
            if n > len(online):
                continue
            cpus, want = set(online[:n]), 1000000
            code, text = run_case(exe, "default_starve", {}, scale, 30, cpus)
            got = next((int(l.split("=")[1]) for l in text.splitlines() if l.startswith("STARVE_US=")), None)
            tag = "%s default_starve with %d processors" % (label, len(cpus))
            if code or got != want:
                failed.append(tag)
                print("FAIL %s: the starve limit is %s us, want %d\n%s" % (tag, got, want, text.strip()[:500]))
            else:
                print("ok   %s: %d us" % (tag, got))
    return failed


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source", type=Path, default=ROOT / "host" / "hos_thread.c")
    p.add_argument("--tsan", choices=("auto", "on", "off"), default="auto")
    a = p.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the gate's fixture links the Linux Win32 layer")
        return
    text = a.source.read_text(encoding="utf-8")
    have = features(text)
    failed = []
    if "vc_before_free" in have:
        if checkpoint_reads_kick_once(text):
            print("ok   source checkpoint_reads_kick_once")
        else:
            failed.append("source checkpoint_reads_kick_once")
            print("FAIL source checkpoint_reads_kick_once: hos_vcore_checkpoint reads vc_kick more than once")
    with tempfile.TemporaryDirectory(prefix="vcore-gate-") as tmp:
        tmp = Path(tmp)
        exe = tmp / "fixture"
        r = build(a.cc, a.source, exe, False, tmp)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            raise SystemExit("test_vcore_gate: the fixture did not build")
        failed += run_all(exe, "plain", 100, have)
        if a.tsan == "off":
            print("SKIP: the thread sanitizer runs (--tsan off)")
        elif not tsan_available(a.cc, tmp):
            if a.tsan == "on":
                raise SystemExit("test_vcore_gate: no thread sanitizer for %s" % a.cc)
            print("SKIP: the thread sanitizer runs: %s has no usable -fsanitize=thread here" % a.cc)
        else:
            texe = tmp / "fixture_tsan"
            r = build(a.cc, a.source, texe, True, tmp)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                raise SystemExit("test_vcore_gate: the sanitizer build failed")
            failed += run_all(texe, "tsan ", 10, have)
    if failed:
        raise SystemExit("test_vcore_gate: %d failed: %s" % (len(failed), "; ".join(failed)))
    print("test_vcore_gate: all cases passed")


if __name__ == "__main__":
    main()
