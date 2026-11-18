"""Linux's SRW locks and condition variables (host/posix): exclusion, wake-ups and system calls, on real threads.

host/posix/windows.h and win32_posix.c give the host the Win32 slim reader/writer lock and condition variable. About 210
exclusive and 50 shared acquire sites in host/ and gpu/ go through them, and the condition variable carries every wake of
the OS layer's events, queues and semaphores and of the virtual cores. This builds win32_posix.c as it is with a fixture
that uses only the Win32 calls, and counts the futex system calls the shim makes by wrapping `syscall` at link time.

What must hold, on 2 to 8 threads (each case under a 60 s watchdog: a lost wake-up is a stall, reported as one). All of it also
holds on main's pthread locks and its waiter-counted condition variable (#1553), so this file passes on main: it guards the
rewrite, it is not red there:
- a wake (WakeConditionVariable / WakeAllConditionVariable) with no thread waiting makes no system call: a million of
  them make none (main's wake already read the waiter count; the check is inline in the header now);
- a free lock is taken and given back with no system call, exclusive and shared, zero-initialised or not;
- writers exclude everything (a plain counter under the lock, and a pair the readers see equal), readers share (two
  readers hold it at once), TryAcquire answers as the Win32 calls do, a reader may take the lock again while a writer
  waits (glibc's default: the lock prefers readers, and nothing here changes that);
- every wake is seen: a hand-off between two threads and between a producer and four consumers, a million rounds in all,
  with a pause forced between "counted as a waiter" and "asleep" (the fixture delays each futex wait); a wake-all
  wakes all eight; a timed wait times out (ERROR_TIMEOUT, not early, not never) and a wake that comes returns TRUE; a wait
  in shared mode takes the lock back shared; a wake after waiters left (a timeout) still makes no call;
- a lock that sleeps wakes: eight threads on one lock, holds that sleep, readers and writers mixed.
- a thread that finds the lock held sleeps, exclusive or shared: at most 4 futex waits over a 100 ms hold, not a call each pass of a loop;

The same cases run again under the thread sanitizer when the compiler has one (a data race in the code the lock guards
is reported there, and the lock's own atomics are checked): `--tsan off` skips it, `--tsan on` fails without it.
`--posix <folder>` tests another copy of host/posix (a main checkout's, or one with a line broken on purpose).

python -I -B tests/test_posix_srwlock.py [--cc gcc] [--posix host/posix] [--tsan auto|on|off] [--bench]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the posix layer is Linux's"}

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#define _GNU_SOURCE
#include <windows.h>
#include <linux/futex.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s)\n", __LINE__, #x, case_name); exit(1); } } while (0)
static const char *case_name = "";
static int scale = 100;   /* percent of the rounds (the sanitizer's runs are 10) */
static long rounds(long n) { long r = n * scale / 100; return r < 1 ? 1 : r; }

/* ---- the futex calls the shim makes: `syscall` wrapped at link time (-Wl,--wrap=syscall) ---- */
static unsigned long n_fwait, n_fwake;
static int jitter;   /* delay most futex waits: the gap between "counted as a waiter" and "asleep" */
extern long __real_syscall(long n, ...);
static __thread unsigned rng = 12345;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static void nap_us(unsigned us) { struct timespec t = {0, (long)us * 1000L}; nanosleep(&t, NULL); }
long __wrap_syscall(long n, long a, long b, long c, long d, long e, long f) {
    if (n == SYS_futex) {
        const int op = (int)b & FUTEX_CMD_MASK;
        if (op == FUTEX_WAIT) {
            __atomic_add_fetch(&n_fwait, 1, __ATOMIC_RELAXED);
            if (jitter) { const unsigned r = rnd(); if (r % 4 == 0) sched_yield(); else if (r % 4 == 1) nap_us(r % 100); }
        } else if (op == FUTEX_WAKE) {
            __atomic_add_fetch(&n_fwake, 1, __ATOMIC_RELAXED);
        }
    }
    return __real_syscall(n, a, b, c, d, e, f);
}
static void calls(unsigned long *w, unsigned long *k) { *w = __atomic_load_n(&n_fwait, __ATOMIC_RELAXED); *k = __atomic_load_n(&n_fwake, __ATOMIC_RELAXED); }

/* ---- watchdog and threads ---- */
static void on_alarm(int s) {
    (void)s;
    char m[128];
    const int len = snprintf(m, sizeof m, "FAIL: stalled in %s: a wake-up was lost\n", case_name);
    if (write(2, m, (size_t)len)) {}
    _exit(3);
}
static void arm(const char *name) {   /* (60 s; the mutation runs set POSIX_SRW_WATCHDOG_S lower) */
    const char *e = getenv("POSIX_SRW_WATCHDOG_S");
    case_name = name;
    signal(SIGALRM, on_alarm);
    alarm(e && atoi(e) > 0 ? (unsigned)atoi(e) : 60);
}
static void disarm(void) { alarm(0); }
typedef void *(*Fn)(void *);
static void run_threads(int n, Fn fn, void *arg) {
    pthread_t t[16];
    for (int i = 0; i < n; i++) CHECK(!pthread_create(&t[i], NULL, fn, (void *)((uintptr_t)i | ((uintptr_t)arg << 8))));
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
}
#define ARGI(p) ((int)((uintptr_t)(p) & 255))
#define ARGP(p) ((uintptr_t)(p) >> 8)
static int64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec; }

/* ---- a wake with no waiter and a free lock: no system call ---- */
static void t_wake_no_waiter(void) {
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    unsigned long w0, k0, w1, k1;
    calls(&w0, &k0);
    const long n = rounds(1000000);
    for (long i = 0; i < n; i++) { WakeConditionVariable(&cv); WakeAllConditionVariable(&cv); }
    calls(&w1, &k1);
    printf("PASS-INFO: %ld wakes and %ld wake-alls with no waiter made %lu futex calls\n", n, n, (w1 - w0) + (k1 - k0));
    CHECK(w1 == w0 && k1 == k0);
}
static void t_lock_free(void) {
    static SRWLOCK z;   /* (zero-initialised: no InitializeSRWLock) */
    SRWLOCK *heap = (SRWLOCK *)calloc(1, sizeof *heap);
    SRWLOCK init;
    InitializeSRWLock(&init);
    unsigned long w0, k0, w1, k1;
    calls(&w0, &k0);
    const long n = rounds(1000000);
    for (long i = 0; i < n; i++) {
        AcquireSRWLockExclusive(&z); ReleaseSRWLockExclusive(&z);
        AcquireSRWLockShared(heap); AcquireSRWLockShared(heap); ReleaseSRWLockShared(heap); ReleaseSRWLockShared(heap);
        CHECK(TryAcquireSRWLockExclusive(&init)); ReleaseSRWLockExclusive(&init);
        CHECK(TryAcquireSRWLockShared(&init)); ReleaseSRWLockShared(&init);
        AcquireSRWLockExclusive(heap); ReleaseSRWLockExclusive(heap);
    }
    calls(&w1, &k1);
    printf("PASS-INFO: %ld rounds of free locks made %lu futex calls\n", n, (w1 - w0) + (k1 - k0));
    CHECK(w1 == w0 && k1 == k0);
    free(heap);
}
static void t_try(void) {
    SRWLOCK l = SRWLOCK_INIT;
    CHECK(TryAcquireSRWLockExclusive(&l));
    CHECK(!TryAcquireSRWLockExclusive(&l));
    CHECK(!TryAcquireSRWLockShared(&l));
    ReleaseSRWLockExclusive(&l);
    CHECK(TryAcquireSRWLockShared(&l));
    CHECK(TryAcquireSRWLockShared(&l));
    CHECK(!TryAcquireSRWLockExclusive(&l));
    ReleaseSRWLockShared(&l);
    CHECK(!TryAcquireSRWLockExclusive(&l));
    ReleaseSRWLockShared(&l);
    CHECK(TryAcquireSRWLockExclusive(&l));
    ReleaseSRWLockExclusive(&l);
}

/* ---- exclusion: a plain counter under the lock; a pair the readers see equal; readers share ---- */
static SRWLOCK xl;
static long counter;
static void hold_a_while(void) {   /* (now and then long enough for the others to sleep on the lock) */
    const unsigned r = rnd();
    if (r % 64 == 0) nap_us(20 + r % 80); else if (r % 16 == 0) sched_yield();
}
static void *excl_worker(void *p) {
    (void)p;
    const long n = rounds(200000);
    for (long i = 0; i < n; i++) {
        AcquireSRWLockExclusive(&xl);
        const long c = counter;
        hold_a_while();
        counter = c + 1;
        ReleaseSRWLockExclusive(&xl);
    }
    return NULL;
}
static void t_exclusion(void) {
    for (int threads = 2; threads <= 8; threads *= 2) {
        counter = 0;
        run_threads(threads, excl_worker, NULL);
        CHECK(counter == (long)threads * rounds(200000));
    }
}
static SRWLOCK rl;
static long ra, rb, bad, finished_writers;
static void *rw_writer(void *p) {
    (void)p;
    const long n = rounds(100000);
    for (long i = 0; i < n; i++) {
        AcquireSRWLockExclusive(&rl);
        ra++;
        hold_a_while();
        rb++;
        ReleaseSRWLockExclusive(&rl);
    }
    __atomic_add_fetch(&finished_writers, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *rw_reader(void *p) {
    (void)p;
    while (__atomic_load_n(&finished_writers, __ATOMIC_SEQ_CST) < 2) {
        AcquireSRWLockShared(&rl);
        if (ra != rb) __atomic_add_fetch(&bad, 1, __ATOMIC_RELAXED);
        hold_a_while();
        if (ra != rb) __atomic_add_fetch(&bad, 1, __ATOMIC_RELAXED);
        ReleaseSRWLockShared(&rl);
        nap_us(1);   /* (readers that never let go would starve the writers: the lock prefers readers, as glibc's did) */
    }
    return NULL;
}
static void *rw_all(void *p) { return ARGI(p) < 2 ? rw_writer(p) : rw_reader(p); }
static void t_readers_writers(void) {
    run_threads(6, rw_all, NULL);
    CHECK(bad == 0);
    CHECK(ra == 2 * rounds(100000) && rb == ra);
}
static SRWLOCK sl;
static int sharing;
static void *share_reader(void *p) {
    (void)p;
    AcquireSRWLockShared(&sl);
    __atomic_add_fetch(&sharing, 1, __ATOMIC_SEQ_CST);
    const int64_t end = now_ns() + 5000000000LL;
    while (__atomic_load_n(&sharing, __ATOMIC_SEQ_CST) < 3 && now_ns() < end) sched_yield();
    CHECK(__atomic_load_n(&sharing, __ATOMIC_SEQ_CST) == 3);   /* (all three hold it at once) */
    ReleaseSRWLockShared(&sl);
    return NULL;
}
static void t_readers_share(void) { run_threads(3, share_reader, NULL); }

/* a reader takes the lock again while a writer waits for it: no deadlock (the host's readers nest) */
static SRWLOCK nl;
static int writer_in;
static void *nest_writer(void *p) {
    (void)p;
    AcquireSRWLockExclusive(&nl);
    __atomic_store_n(&writer_in, 1, __ATOMIC_SEQ_CST);
    ReleaseSRWLockExclusive(&nl);
    return NULL;
}
static void t_reader_nests(void) {
    AcquireSRWLockShared(&nl);
    pthread_t t;
    CHECK(!pthread_create(&t, NULL, nest_writer, NULL));
    nap_us(20000);   /* (the writer is waiting by now) */
    AcquireSRWLockShared(&nl);
    CHECK(!__atomic_load_n(&writer_in, __ATOMIC_SEQ_CST));
    ReleaseSRWLockShared(&nl);
    ReleaseSRWLockShared(&nl);
    pthread_join(t, NULL);
    CHECK(__atomic_load_n(&writer_in, __ATOMIC_SEQ_CST));
}

/* ---- every wake is seen ---- */
static SRWLOCK hl = SRWLOCK_INIT;
static CONDITION_VARIABLE hcv = CONDITION_VARIABLE_INIT;
static int turn;
static void *pong(void *p) {
    const int me = ARGI(p);
    const long n = rounds(100000);
    for (long i = 0; i < n; i++) {
        AcquireSRWLockExclusive(&hl);
        while (turn != me) CHECK(SleepConditionVariableSRW(&hcv, &hl, INFINITE, 0));
        turn = 1 - me;
        ReleaseSRWLockExclusive(&hl);
        WakeAllConditionVariable(&hcv);
    }
    return NULL;
}
static void t_handoff(void) {
    turn = 0;
    run_threads(2, pong, NULL);
    CHECK(turn == 0);
}

/* a producer hands one item at a time to four consumers and waits for it to be taken: one lost wake is a stall */
static SRWLOCK pl = SRWLOCK_INIT;
static CONDITION_VARIABLE item_cv = CONDITION_VARIABLE_INIT, ack_cv = CONDITION_VARIABLE_INIT;
static long produced, consumed, taken_by[4];
static int all_mode, producing;
static void *consumer(void *p) {
    const int me = ARGI(p);
    for (;;) {
        AcquireSRWLockExclusive(&pl);
        while (consumed == produced && producing) CHECK(SleepConditionVariableSRW(&item_cv, &pl, INFINITE, 0));
        if (consumed == produced) { ReleaseSRWLockExclusive(&pl); return NULL; }
        consumed++;
        taken_by[me]++;
        ReleaseSRWLockExclusive(&pl);
        WakeConditionVariable(&ack_cv);
    }
}
static void *producer(void *p) {
    (void)p;
    const long n = rounds(100000);
    for (long i = 0; i < n; i++) {
        AcquireSRWLockExclusive(&pl);
        produced++;
        ReleaseSRWLockExclusive(&pl);
        if (all_mode) WakeAllConditionVariable(&item_cv); else WakeConditionVariable(&item_cv);
        AcquireSRWLockExclusive(&pl);
        while (consumed != produced) CHECK(SleepConditionVariableSRW(&ack_cv, &pl, INFINITE, 0));
        ReleaseSRWLockExclusive(&pl);
    }
    AcquireSRWLockExclusive(&pl);
    producing = 0;
    ReleaseSRWLockExclusive(&pl);
    WakeAllConditionVariable(&item_cv);
    return NULL;
}
static void *producer_and_consumers(void *p) { return ARGI(p) == 4 ? producer(p) : consumer(p); }
static void t_producer_consumers(int all) {
    produced = consumed = 0;
    producing = 1;
    all_mode = all;
    memset(taken_by, 0, sizeof taken_by);
    run_threads(5, producer_and_consumers, NULL);
    CHECK(produced == rounds(100000) && consumed == produced);
}

static SRWLOCK al = SRWLOCK_INIT;
static CONDITION_VARIABLE acv = CONDITION_VARIABLE_INIT;
static int go, woke;
static void *all_waiter(void *p) {
    (void)p;
    AcquireSRWLockExclusive(&al);
    while (!go) CHECK(SleepConditionVariableSRW(&acv, &al, INFINITE, 0));
    woke++;
    ReleaseSRWLockExclusive(&al);
    return NULL;
}
static void t_wake_all(void) {
    pthread_t t[8];
    go = woke = 0;
    for (int i = 0; i < 8; i++) CHECK(!pthread_create(&t[i], NULL, all_waiter, NULL));
    nap_us(30000);
    AcquireSRWLockExclusive(&al);
    go = 1;
    ReleaseSRWLockExclusive(&al);
    WakeAllConditionVariable(&acv);
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    CHECK(woke == 8);
}

static void t_timed(void) {
    SRWLOCK l = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    AcquireSRWLockExclusive(&l);
    for (int i = 0; i < 5; i++) {
        const int64_t t0 = now_ns();
        SetLastError(0);
        const BOOL r = SleepConditionVariableSRW(&cv, &l, 50, 0);
        const int64_t took = now_ns() - t0;
        CHECK(!r && GetLastError() == ERROR_TIMEOUT);
        CHECK(took >= 45000000LL && took < 2000000000LL);
        CHECK(TryAcquireSRWLockExclusive(&l) == 0);   /* (the lock is held again on return) */
    }
    SetLastError(0);
    CHECK(!SleepConditionVariableSRW(&cv, &l, 0, 0) && GetLastError() == ERROR_TIMEOUT);
    ReleaseSRWLockExclusive(&l);
    /* waiters that left by a timeout leave nothing behind: a wake is again no system call */
    unsigned long w0, k0, w1, k1;
    calls(&w0, &k0);
    for (int i = 0; i < 1000; i++) { WakeConditionVariable(&cv); WakeAllConditionVariable(&cv); }
    calls(&w1, &k1);
    CHECK(k1 == k0);
}
static SRWLOCK tl = SRWLOCK_INIT;
static CONDITION_VARIABLE tcv = CONDITION_VARIABLE_INIT;
static int tgo, tresult = -1;
static void *timed_waiter(void *p) {
    (void)p;
    AcquireSRWLockExclusive(&tl);
    while (!tgo) {
        if (!SleepConditionVariableSRW(&tcv, &tl, 20000, 0)) { tresult = 0; ReleaseSRWLockExclusive(&tl); return NULL; }
    }
    tresult = 1;
    ReleaseSRWLockExclusive(&tl);
    return NULL;
}
static void t_timed_woken(void) {
    pthread_t t;
    CHECK(!pthread_create(&t, NULL, timed_waiter, NULL));
    nap_us(30000);
    const int64_t t0 = now_ns();
    AcquireSRWLockExclusive(&tl);
    tgo = 1;
    ReleaseSRWLockExclusive(&tl);
    WakeConditionVariable(&tcv);
    pthread_join(t, NULL);
    CHECK(tresult == 1 && now_ns() - t0 < 10000000000LL);   /* (woken by the signal, not by its 20 s timeout) */
}

/* a wait in shared mode: the lock is taken back shared (another reader may hold it, a writer may not) */
static SRWLOCK ml = SRWLOCK_INIT;
static CONDITION_VARIABLE mcv = CONDITION_VARIABLE_INIT;
static int mflag, mshared_ok;
static void *mode_waiter(void *p) {
    (void)p;
    AcquireSRWLockShared(&ml);
    while (!mflag) CHECK(SleepConditionVariableSRW(&mcv, &ml, INFINITE, CONDITION_VARIABLE_LOCKMODE_SHARED));
    mshared_ok = TryAcquireSRWLockShared(&ml);   /* (held shared again: a second shared hold works, an exclusive one does not) */
    if (mshared_ok) ReleaseSRWLockShared(&ml);
    mshared_ok = mshared_ok && !TryAcquireSRWLockExclusive(&ml);
    ReleaseSRWLockShared(&ml);
    return NULL;
}
static void t_shared_mode(void) {
    pthread_t t;
    CHECK(!pthread_create(&t, NULL, mode_waiter, NULL));
    nap_us(30000);
    AcquireSRWLockShared(&ml);   /* (the waiter gave its shared hold up while it sleeps: this is the only one, and a writer could come) */
    mflag = 1;
    ReleaseSRWLockShared(&ml);
    WakeAllConditionVariable(&mcv);
    pthread_join(t, NULL);
    CHECK(mshared_ok);
}

/* ---- a lock that sleeps wakes: holds long enough for the others to sleep, readers and writers mixed ---- */
static SRWLOCK sleepl;
static long sleep_counter, sleep_pair_a, sleep_pair_b, sleep_bad;
static void *sleepy(void *p) {
    const int me = ARGI(p);
    rng += (unsigned)me * 7919u;
    const long n = rounds(20000);
    for (long i = 0; i < n; i++) {
        const unsigned r = rnd();
        if (me % 3 == 0 && r % 4) {
            AcquireSRWLockShared(&sleepl);
            if (sleep_pair_a != sleep_pair_b) __atomic_add_fetch(&sleep_bad, 1, __ATOMIC_RELAXED);
            if (r % 32 == 0) nap_us(10 + r % 50);
            ReleaseSRWLockShared(&sleepl);
        } else {
            AcquireSRWLockExclusive(&sleepl);
            sleep_pair_a++;
            if (r % 32 == 0) nap_us(10 + r % 100); else if (r % 8 == 0) sched_yield();
            sleep_pair_b++;
            sleep_counter++;
            ReleaseSRWLockExclusive(&sleepl);
        }
    }
    return NULL;
}
static void t_sleepers(void) {
    sleep_counter = sleep_pair_a = sleep_pair_b = sleep_bad = 0;
    run_threads(8, sleepy, NULL);
    CHECK(sleep_bad == 0 && sleep_pair_a == sleep_pair_b && sleep_pair_a == sleep_counter);
}

/* ---- a thread that finds the lock held sleeps, in exclusive and in shared mode: few futex waits over a 100 ms hold, not a
   call each pass of a loop (a sleep that never raised its flag came back at once from the futex and went round again; the
   upper bound only, so the same case runs on main's pthread lock, whose own futex calls the wrapper does not see) ---- */
static SRWLOCK bl;
static void *blocked_acq(void *p) {
    if (ARGI(p) == 0) { AcquireSRWLockExclusive(&bl); ReleaseSRWLockExclusive(&bl); }
    else { AcquireSRWLockShared(&bl); ReleaseSRWLockShared(&bl); }
    return NULL;
}
static void t_blocked_sleeps(void) {
    for (int shared = 0; shared < 2; shared++) {
        InitializeSRWLock(&bl);
        AcquireSRWLockExclusive(&bl);
        unsigned long w0, k0, w1, k1;
        calls(&w0, &k0);
        pthread_t t;
        CHECK(!pthread_create(&t, NULL, blocked_acq, (void *)(uintptr_t)shared));
        nap_us(100000);
        calls(&w1, &k1);
        ReleaseSRWLockExclusive(&bl);
        pthread_join(t, NULL);
        printf("PASS-INFO: a %s acquirer blocked behind a writer for 100 ms made %lu futex waits\n", shared ? "shared" : "exclusive", w1 - w0);
        CHECK(w1 - w0 <= 4);
    }
}

/* ---- the micro-benchmark (not a pass or fail): ns an operation ---- */
static void *bench_worker(void *p) {
    const long n = (long)(ARGP(p) & 0xffffff);
    const int hold = (int)(ARGP(p) >> 24);
    for (long i = 0; i < n; i++) {
        AcquireSRWLockExclusive(&xl);
        counter++;
        for (int k = 0; k < hold; k++) __asm__ volatile("" ::: "memory");
        ReleaseSRWLockExclusive(&xl);
    }
    return NULL;
}
static void bench(void) {
    struct rusage u0, u1;
    printf("%-44s %12s %10s %10s\n", "case", "ns/op", "fwait", "nvcsw");
    {
        SRWLOCK l = SRWLOCK_INIT;
        const long n = 20000000;
        int64_t t0 = now_ns();
        for (long i = 0; i < n; i++) { AcquireSRWLockExclusive(&l); ReleaseSRWLockExclusive(&l); }
        printf("%-44s %12.2f\n", "uncontended exclusive acquire+release", (double)(now_ns() - t0) / n);
        t0 = now_ns();
        for (long i = 0; i < n; i++) { AcquireSRWLockShared(&l); ReleaseSRWLockShared(&l); }
        printf("%-44s %12.2f\n", "uncontended shared acquire+release", (double)(now_ns() - t0) / n);
    }
    {
        CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
        const long n = 20000000;
        int64_t t0 = now_ns();
        for (long i = 0; i < n; i++) WakeConditionVariable(&cv);
        printf("%-44s %12.2f\n", "wake, no waiter", (double)(now_ns() - t0) / n);
        t0 = now_ns();
        for (long i = 0; i < n; i++) WakeAllConditionVariable(&cv);
        printf("%-44s %12.2f\n", "wake all, no waiter", (double)(now_ns() - t0) / n);
    }
    static const int holds[] = {0, 100, 1000};   /* (spins of the critical section) */
    for (int h = 0; h < 3; h++)
        for (int threads = 2; threads <= 8; threads *= 2) {
            counter = 0;
            unsigned long w0, k0, w1, k1;
            calls(&w0, &k0);
            getrusage(RUSAGE_SELF, &u0);
            const int64_t t0 = now_ns();
            const long per = 2000000 / threads;
            run_threads(threads, bench_worker, (void *)(((uintptr_t)holds[h] << 24) | (uintptr_t)per));
            const double ns = (double)(now_ns() - t0);
            calls(&w1, &k1);
            getrusage(RUSAGE_SELF, &u1);
            char name[80];
            snprintf(name, sizeof name, "%d threads, hold %d spins: lock+unlock", threads, holds[h]);
            printf("%-44s %12.2f %10lu %10ld\n", name, ns / (double)(per * threads), w1 - w0, u1.ru_nvcsw - u0.ru_nvcsw);
        }
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (argc > 2) scale = atoi(argv[2]);
    if (!strcmp(argv[1], "bench")) { bench(); return 0; }
    jitter = argc > 3 && atoi(argv[3]);
    const char *c = argv[1];
    arm(c);
    if (!strcmp(c, "wake_no_waiter")) t_wake_no_waiter();
    else if (!strcmp(c, "lock_free")) t_lock_free();
    else if (!strcmp(c, "try")) t_try();
    else if (!strcmp(c, "exclusion")) t_exclusion();
    else if (!strcmp(c, "readers_writers")) t_readers_writers();
    else if (!strcmp(c, "readers_share")) t_readers_share();
    else if (!strcmp(c, "reader_nests")) t_reader_nests();
    else if (!strcmp(c, "handoff")) t_handoff();
    else if (!strcmp(c, "producer_consumers")) t_producer_consumers(0);
    else if (!strcmp(c, "producer_consumers_all")) t_producer_consumers(1);
    else if (!strcmp(c, "wake_all")) t_wake_all();
    else if (!strcmp(c, "timed")) t_timed();
    else if (!strcmp(c, "timed_woken")) t_timed_woken();
    else if (!strcmp(c, "shared_mode")) t_shared_mode();
    else if (!strcmp(c, "sleepers")) t_sleepers();
    else if (!strcmp(c, "blocked_sleeps")) t_blocked_sleeps();
    else { fprintf(stderr, "unknown case %s\n", c); return 2; }
    disarm();
    unsigned long w, k;
    calls(&w, &k);
    printf("PASS: %s (futex wait %lu, wake %lu)\n", c, w, k);
    return 0;
}
'''

# (case, jitter before each futex wait)
CASES = [("wake_no_waiter", 0), ("lock_free", 0), ("try", 0), ("exclusion", 0), ("exclusion", 1), ("readers_writers", 0),
         ("readers_writers", 1), ("readers_share", 0), ("reader_nests", 0), ("handoff", 0), ("handoff", 1),
         ("producer_consumers", 1), ("producer_consumers_all", 1), ("wake_all", 1), ("timed", 0), ("timed_woken", 1),
         ("shared_mode", 1), ("sleepers", 0), ("sleepers", 1), ("blocked_sleeps", 0)]


def build(cc, posix, out, tsan, tmp):
    src = tmp / "fixture.c"
    src.write_text(FIXTURE, encoding="utf-8")
    flags = ["-std=gnu11", "-O1", "-g", "-w", "-I", str(posix)] + os.environ.get("POSIX_SRW_CFLAGS", "").split()
    if tsan:
        flags += ["-fsanitize=thread"]
    return subprocess.run([cc, *flags, str(src), str(posix / "win32_posix.c"), "-Wl,--wrap=syscall", "-o", str(out),
                           "-ldl", "-lpthread"], capture_output=True, text=True)


def tsan_available(cc, tmp):
    t = tmp / "tsan_probe.c"
    t.write_text("int main(void){return 0;}\n")
    r = subprocess.run([cc, "-fsanitize=thread", str(t), "-o", str(tmp / "tsan_probe")], capture_output=True, text=True)
    if r.returncode:
        return False
    return subprocess.run([str(tmp / "tsan_probe")], capture_output=True, text=True).returncode == 0


def run_case(exe, case, scale, jitter, timeout):
    env = dict(os.environ, TSAN_OPTIONS="halt_on_error=1 exitcode=66")
    try:
        r = subprocess.run([str(exe), case, str(scale), str(jitter)], capture_output=True, text=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return 124, "FAIL: %s timed out\n" % case
    return r.returncode, r.stdout + r.stderr


def run_all(exe, label, scale):
    failed = []
    for case, jitter in CASES:
        code, text = run_case(exe, case, scale, jitter, 180)
        tag = "%s %s%s" % (label, case, " (futex waits delayed)" if jitter else "")
        if code:
            failed.append(tag)
            print("FAIL %s: exit %d\n%s" % (tag, code, text.strip()[:1500]))
        else:
            print("ok   %s: %s" % (tag, " ".join(l for l in text.splitlines() if l.startswith("PASS:")).replace("PASS: ", "")))
            for line in text.splitlines():
                if line.startswith("PASS-INFO"):
                    print("       " + line[len("PASS-INFO: "):])
    return failed


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--posix", default=str(ROOT / "host" / "posix"), help="the folder with windows.h and win32_posix.c")
    p.add_argument("--tsan", choices=("auto", "on", "off"), default="auto")
    p.add_argument("--bench", action="store_true", help="the micro-benchmark only (ns an operation), no pass or fail")
    a = p.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the posix layer's checks run on Linux")
        return
    posix = Path(a.posix).resolve()
    failed = []
    with tempfile.TemporaryDirectory(prefix="posix-srw-") as tmp:
        tmp = Path(tmp)
        exe = tmp / "fixture"
        r = build(a.cc, posix, exe, False, tmp)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            raise SystemExit("test_posix_srwlock: the fixture did not build")
        if a.bench:
            print(subprocess.run([str(exe), "bench"], capture_output=True, text=True, timeout=900).stdout, end="")
            return
        failed += run_all(exe, "plain", 100)
        if a.tsan == "off":
            print("SKIP: the thread sanitizer runs (--tsan off)")
        elif not tsan_available(a.cc, tmp):
            if a.tsan == "on":
                raise SystemExit("test_posix_srwlock: no thread sanitizer for %s" % a.cc)
            print("SKIP: the thread sanitizer runs: %s has no usable -fsanitize=thread here" % a.cc)
        else:
            texe = tmp / "fixture_tsan"
            r = build(a.cc, posix, texe, True, tmp)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                raise SystemExit("test_posix_srwlock: the sanitizer build failed")
            failed += run_all(texe, "tsan ", 10)
    if failed:
        raise SystemExit("test_posix_srwlock: %d failed: %s" % (len(failed), "; ".join(failed)))
    print("test_posix_srwlock: all cases passed")


if __name__ == "__main__":
    main()
