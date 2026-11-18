"""Condition variable hand-offs and the timed semaphore acquires on real threads, through the HLE entries themselves.

host/nn_os_sync.c reserves a guest mutex for the waiters a Signal or a Broadcast wakes (#156: Horizon moves them onto
the mutex), and a reservation belongs to the waiters that were in when it was made. The fixture compiles the real code
cut from the source: the Obj struct, the mutex (mutex_take, mutex_take_owed, mutex_give, mutex_lock, mutex_lock_owed,
mutex_unlock, mutex_release_all), the condition variable (cv_count_in, cv_enter, cv_leave, cv_reserve, wait_until) and
the semaphore (sema_release, sema_acquire_for), and calls the HLE entries by name: LockMutex, UnlockMutex,
SignalConditionVariable, BroadcastConditionVariable, WaitConditionVariable, TimedWaitConditionVariable,
ReleaseSemaphore, TimedAcquireSemaphore, TimedAcquireLightSemaphore, TryAcquireLightSemaphore. The Win32 locks and
condition variables are pthreads.

Each ordering case holds the woken waiters at the end of their sleep (the gate: they let cv->lk go and wait, as a waiter
the scheduler has not run yet), until the thread under test has either come back or is asleep on the mutex; so the
order is decided by the code, not by the scheduler:
- review 1752: A waits; B locks the mutex, Broadcasts, then waits with a zero timeout. B times out at once and must
  relock behind A (A gets the mutex first).
- sol round 3: C and D wait; B Broadcasts and waits twice with a zero timeout: both get the mutex before B's first wait
  returns.
- #156: A waits; B Signals, unlocks and locks again: A gets the mutex first.
With HOS_NO_HANDOFF=1 there are no reservations, and B gets the mutex first in all three (the switch works).
- Many rounds, no gate: four waiters (untimed and 1 ms timed waits), a thread that Broadcasts or Signals each one, then
  waits with a zero timeout: no stall, and at the end nothing is owed (reserved, cv_owed, cv_in, cv_waiting all 0).
- Semaphore: a release 20 ms into a 3 s TimedAcquireSemaphore wakes it at once; a TimedAcquireLightSemaphore of 30 ms
  with no release times out after 30 ms; TryAcquireLightSemaphore takes a count only when there is one; four threads
  timed-acquire 2,000 counts released one at a time, all taken, none left.
Broken variants must fail: reservations any waiter takes (anonymous, as before the per-waiter rule), and a release that
does not wake the timed acquire.

python -I -B tests/test_cv_handoff_threads.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HLE = {"@LOCK@": "HLE(_ZN2nn2os9LockMutexEPNS0_9MutexTypeE) {",
       "@UNLOCK@": "HLE(_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE) {",
       "@SIGNAL@": "HLE(_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE) {",
       "@BROADCAST@": "HLE(_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE) {",
       "@WAIT@": "HLE(_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE) {",
       "@TIMED@": "HLE(_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE) {",
       "@RELEASE@": "HLE(_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi) {",
       "@TACQUIRE@": "HLE(_ZN2nn2os21TimedAcquireSemaphoreEPNS0_13SemaphoreTypeENS_8TimeSpanE) {",
       "@TLACQUIRE@": "HLE(_ZN2nn2os26TimedAcquireLightSemaphoreEPNS0_18LightSemaphoreTypeENS_8TimeSpanE) {",
       "@TRYLACQUIRE@": "HLE(_ZN2nn2os24TryAcquireLightSemaphoreEPNS0_18LightSemaphoreTypeE) {"}
FUNCS = ["static int handoff_on(void) {", "static int cv_signal_always(void) {", "static void cv_count_in(Obj *cv) {",
         "static void cv_enter(Obj *cv, Obj *m) {", "static int cv_leave(Obj *cv, Obj *m, uint64_t gen) {",
         "static void cv_reserve(Obj *cv) {", "static int wait_until(Obj *o, int64_t deadline) {",
         "static int mutex_take(Obj *m, HosThread *self) {", "static int mutex_take_owed(Obj *m, HosThread *self) {",
         "static void mutex_give(Obj *m) {", "static void mutex_lock(Obj *m, uint64_t guest, Ctx *c) {",
         "static void mutex_lock_owed(Obj *m, uint64_t guest, int owed) {", "static int mutex_unlock(Obj *m) {",
         "static int mutex_release_all(Obj *m) {", "static void sema_release(Obj *s, int n) {",
         "static int sema_acquire_for(Obj *s, int64_t ns) {"]


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


FIXTURE = r'''#define _POSIX_C_SOURCE 200809L
#define _CRT_SECURE_NO_WARNINGS
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "longshot_env.h"   /* (env_on: the switches' one rule) */
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
/* (the Win32 calls the HLE uses, on pthreads) */
typedef pthread_mutex_t SRWLOCK;
typedef pthread_cond_t CONDITION_VARIABLE;
typedef unsigned DWORD;
typedef long LONG;
#define INFINITE 0xFFFFFFFFu
static void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_mutex_lock(l); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_mutex_unlock(l); }
static void WakeConditionVariable(CONDITION_VARIABLE *cv) { pthread_cond_signal(cv); }
static void WakeAllConditionVariable(CONDITION_VARIABLE *cv) { pthread_cond_broadcast(cv); }
static LONG InterlockedIncrement(volatile LONG *v) { return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST); }
static void sleep_ms(int ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&t, NULL); }
static int64_t hos_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
struct HosThread { int id; };
typedef struct HosThread HosThread;
static _Thread_local HosThread me;
static HosThread *hos_self(void) { return &me; }
static const char *hos_thread_name(HosThread *t) { (void)t; return "thread"; }
static void hos_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); fputc('\n', stderr); }
static int hos_chain_on;
static void hos_chain_note(int kind, uint64_t key, uint64_t lr) { (void)kind, (void)key, (void)lr; }
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL };
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))   /* (HOS_CHAIN off: host/hos.h) */
typedef struct { uint64_t x[31]; } Ctx;
#define ARG(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define HLE(name) static void name(Ctx *c)
enum { K_MUTEX = 1, K_COND, K_EVENT, K_SEMA };

@STRUCT@

static Obj cvo, mo, so;
static Obj *obj(uint64_t key, int kind) {
    Obj *o = key == 0x1000 ? &cvo : key == 0x2000 ? &mo : &so;
    CHECK(o->kind == kind);
    return o;
}
static void spin_until_free(Obj *o) { (void)o; }
static void poke_multiwait(Obj *o) { (void)o; }
static volatile uint64_t watch_cvs[8];
static int watched(uint64_t m) { (void)m; return 0; }
static int watched_cv(uint64_t cv) { (void)cv; return 0; }
static uint64_t watch_mutex(void) { return 0; }
static void watch_log(const char *w, uint64_t m, uint64_t cv, Ctx *c, Obj *o) { (void)w, (void)m, (void)cv, (void)c, (void)o; }

/* the gate: a gated thread's sleep on the condition variable, once over, lets cv->lk go and waits for the gate to open
   (a waiter woken and not yet run), then takes cv->lk again and returns */
static _Thread_local int gated;
static int gate_open;
static int hos_cv_sleep(void *cv, void *lk, unsigned ms) {
    int r;
    if (ms == INFINITE) {
        r = pthread_cond_wait((pthread_cond_t *)cv, (pthread_mutex_t *)lk) == 0;
    } else {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += ms / 1000;
        t.tv_nsec += (long)(ms % 1000) * 1000000;
        if (t.tv_nsec >= 1000000000) t.tv_sec++, t.tv_nsec -= 1000000000;
        r = pthread_cond_timedwait((pthread_cond_t *)cv, (pthread_mutex_t *)lk, &t) == 0;
    }
    if (gated && cv == (void *)&cvo.cv && !__atomic_load_n(&gate_open, __ATOMIC_SEQ_CST)) {
        pthread_mutex_unlock((pthread_mutex_t *)lk);
        while (!__atomic_load_n(&gate_open, __ATOMIC_SEQ_CST)) sleep_ms(1);
        pthread_mutex_lock((pthread_mutex_t *)lk);
    }
    return r;
}

@FUNCS@
@LOCK@
@UNLOCK@
@SIGNAL@
@BROADCAST@
@WAIT@
@TIMED@
@RELEASE@
@TACQUIRE@
@TLACQUIRE@
@TRYLACQUIRE@

static void lock_m(void) { Ctx c = {{0x2000}}; _ZN2nn2os9LockMutexEPNS0_9MutexTypeE(&c); }
static void unlock_m(void) { Ctx c = {{0x2000}}; _ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE(&c); }
static void signal_cv(void) { Ctx c = {{0x1000}}; _ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE(&c); }
static void broadcast_cv(void) { Ctx c = {{0x1000}}; _ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE(&c); }
static void wait_cv(void) { Ctx c = {{0x1000, 0x2000}}; _ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE(&c); }
static int timed_cv(int64_t ns) {
    Ctx c = {{0x1000, 0x2000, (uint64_t)ns}};
    _ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE(&c);
    return (int)c.x[0];
}
static int owns_m(void) { return __atomic_load_n(&mo.owner, __ATOMIC_SEQ_CST) == hos_self() && mo.count == 1; }

static int inited;
static void make(Obj *o, uint64_t key, int kind) {
    if (inited) pthread_mutex_destroy(&o->lk), pthread_cond_destroy(&o->cv);
    memset(o, 0, sizeof *o);
    o->key = key, o->kind = kind;
    pthread_mutex_init(&o->lk, NULL), pthread_cond_init(&o->cv, NULL);
}
static void reset(void) {   /* (between rounds every thread is joined) */
    make(&cvo, 0x1000, K_COND), make(&mo, 0x2000, K_MUTEX), make(&so, 0x3000, K_SEMA);
    inited = 1;
    __atomic_store_n(&gate_open, 0, __ATOMIC_SEQ_CST);
}
static int seq;
static int next_seq(void) { return __atomic_add_fetch(&seq, 1, __ATOMIC_SEQ_CST); }
static int wait_for(int *flag, int64_t ms) {   /* 1 once *flag is set, 0 after ms */
    const int64_t until = hos_now_ns() + ms * 1000000;
    while (!__atomic_load_n(flag, __ATOMIC_SEQ_CST)) {
        if (hos_now_ns() > until) return 0;
        sleep_ms(1);
    }
    return 1;
}

/* ---- the ordering cases ---- */
enum { LATE_ONE, LATE_TWO, SIGNAL_RELOCK };
typedef struct { int locked, got, done; } Waiter;
static void *waiter(void *p) {
    Waiter *w = (Waiter *)p;
    gated = 1;
    lock_m();
    __atomic_store_n(&w->locked, 1, __ATOMIC_SEQ_CST);
    wait_cv();
    CHECK(owns_m());
    __atomic_store_n(&w->got, next_seq(), __ATOMIC_SEQ_CST);
    unlock_m();
    __atomic_store_n(&w->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static int kind, b_phase, b_done, b_back[2], b_ret[2];
static void *owner(void *p) {
    (void)p;
    lock_m();   /* (the last waiter gave the mutex back in its wait: all are in) */
    if (kind == SIGNAL_RELOCK) {
        signal_cv();
        __atomic_store_n(&b_phase, 1, __ATOMIC_SEQ_CST);
        unlock_m();
        lock_m();
        b_back[0] = next_seq();
    } else {
        broadcast_cv();
        __atomic_store_n(&b_phase, 1, __ATOMIC_SEQ_CST);
        for (int i = 0; i < (kind == LATE_TWO ? 2 : 1); i++) {
            b_ret[i] = timed_cv(0);
            CHECK(owns_m());
            __atomic_store_n(&b_back[i], next_seq(), __ATOMIC_SEQ_CST);
        }
    }
    __atomic_store_n(&b_done, 1, __ATOMIC_SEQ_CST);
    unlock_m();
    return NULL;
}
static void ordering(int k, int handoff) {
    reset();
    kind = k, seq = 0, b_phase = b_done = 0;
    memset(b_back, 0, sizeof b_back), memset(b_ret, -1, sizeof b_ret);
    const int n = k == LATE_TWO ? 2 : 1;
    Waiter w[2] = {{0}};
    pthread_t tw[2], tb;
    for (int i = 0; i < n; i++) {
        pthread_create(&tw[i], NULL, waiter, &w[i]);
        CHECK(wait_for(&w[i].locked, 5000));
    }
    pthread_create(&tb, NULL, owner, NULL);
    /* the gate opens once B is back, or asleep on the mutex (mwait: B is the only thread that can be) */
    CHECK(wait_for(&b_phase, 5000));
    const int64_t until = hos_now_ns() + 5000000000ll;
    while (!__atomic_load_n(&b_done, __ATOMIC_SEQ_CST) && !__atomic_load_n(&mo.mwait, __ATOMIC_SEQ_CST)) {
        CHECK(hos_now_ns() < until);
        sleep_ms(1);
    }
    __atomic_store_n(&gate_open, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < n; i++) CHECK(wait_for(&w[i].done, 5000));   /* (a stall: the process exits with the threads) */
    CHECK(wait_for(&b_done, 5000));
    for (int i = 0; i < n; i++) pthread_join(tw[i], NULL);
    pthread_join(tb, NULL);
    if (k != SIGNAL_RELOCK) for (int i = 0; i < n; i++) CHECK(b_ret[i] == 0);   /* (timed out: nothing signalled after it came in) */
    const int b_first = b_back[0], b_last = b_back[k == LATE_TWO ? 1 : 0];
    for (int i = 0; i < n; i++) {
        if (handoff) CHECK(w[i].got < b_first);   /* (the woken waiters get the mutex before B gets it back) */
        else CHECK(b_last < w[i].got);           /* (HOS_NO_HANDOFF=1: nothing reserved, B relocks first) */
    }
    CHECK(mo.reserved == 0 && cvo.cv_owed == 0 && cvo.cv_in == 0 && cvo.cv_waiting == 0 && !mo.owner);
}

/* ---- many rounds, no gate ---- */
enum { NW = 4, ROUNDS = 2000 };
static int want[NW], stop, served[NW];   /* (want, stop: under the guest mutex) */
static void *loop_waiter(void *p) {
    const int j = (int)(intptr_t)p;
    for (int i = 0;; i++) {
        lock_m();
        while (!want[j] && !stop) {
            if (i & 1) timed_cv(1000000);
            else wait_cv();
        }
        if (!want[j]) { unlock_m(); break; }
        want[j] = 0;
        __atomic_add_fetch(&served[j], 1, __ATOMIC_SEQ_CST);
        unlock_m();
    }
    return NULL;
}
static void many_rounds(void) {
    reset();
    stop = 0;
    memset(want, 0, sizeof want), memset(served, 0, sizeof served);
    pthread_t t[NW];
    for (int j = 0; j < NW; j++) pthread_create(&t[j], NULL, loop_waiter, (void *)(intptr_t)j);
    for (int r = 0; r < ROUNDS; r++) {
        lock_m();
        for (int j = 0; j < NW; j++) want[j] = 1;
        if (r % 3) broadcast_cv();
        else for (int j = 0; j < NW; j++) signal_cv();
        (void)timed_cv(0);   /* (its own zero-timeout wait, still holding the mutex: it must not take a waiter's hand-off) */
        unlock_m();
        const int64_t until = hos_now_ns() + 10000000000ll;
        for (;;) {
            lock_m();
            int left = 0;
            for (int j = 0; j < NW; j++) left += want[j];
            unlock_m();
            if (!left) break;
            CHECK(hos_now_ns() < until);   /* (stalled: a hand-off owed to nobody, or a lost wake) */
            sleep_ms(0);
        }
    }
    lock_m();
    stop = 1;
    broadcast_cv();
    unlock_m();
    for (int j = 0; j < NW; j++) pthread_join(t[j], NULL);
    for (int j = 0; j < NW; j++) CHECK(served[j] == ROUNDS);
    CHECK(mo.reserved == 0 && cvo.cv_owed == 0 && cvo.cv_in == 0 && cvo.cv_waiting == 0 && !mo.owner);
}

/* ---- semaphores through the timed and try entries ---- */
static void release_s(int n) { Ctx c = {{0x3000, (uint64_t)n}}; _ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi(&c); }
static int tacquire(int64_t ns) {
    Ctx c = {{0x3000, (uint64_t)ns}};
    _ZN2nn2os21TimedAcquireSemaphoreEPNS0_13SemaphoreTypeENS_8TimeSpanE(&c);
    return (int)c.x[0];
}
static int tlacquire(int64_t ns) {
    Ctx c = {{0x3000, (uint64_t)ns}};
    _ZN2nn2os26TimedAcquireLightSemaphoreEPNS0_18LightSemaphoreTypeENS_8TimeSpanE(&c);
    return (int)c.x[0];
}
static int trylacquire(void) { Ctx c = {{0x3000}}; _ZN2nn2os24TryAcquireLightSemaphoreEPNS0_18LightSemaphoreTypeE(&c); return (int)c.x[0]; }
static void *late_release(void *p) { (void)p; sleep_ms(20); release_s(1); return NULL; }
static int taken[4];
static void *acquirer(void *p) {
    const int j = (int)(intptr_t)p;
    for (int i = 0; i < 500; i++) if (tacquire(10000000000ll)) __atomic_add_fetch(&taken[j], 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void semaphores(void) {
    reset();
    /* a release 20 ms into a 3 s timed acquire: taken when it comes, not at the deadline */
    pthread_t t;
    pthread_create(&t, NULL, late_release, NULL);
    int64_t t0 = hos_now_ns();
    CHECK(tacquire(3000000000ll) == 1);
    const int64_t took = hos_now_ns() - t0;
    pthread_join(t, NULL);
    CHECK(took < 1000000000ll && so.sem == 0);
    /* no release: a 30 ms light timed acquire times out after 30 ms */
    t0 = hos_now_ns();
    CHECK(tlacquire(30000000) == 0);
    CHECK(hos_now_ns() - t0 >= 30000000 && so.sem == 0);
    /* try: only when a count is there */
    CHECK(trylacquire() == 0);
    release_s(1);
    CHECK(trylacquire() == 1 && trylacquire() == 0 && so.sem == 0);
    /* four threads take 2,000 counts released one at a time */
    pthread_t a[4];
    memset(taken, 0, sizeof taken);
    for (int j = 0; j < 4; j++) pthread_create(&a[j], NULL, acquirer, (void *)(intptr_t)j);
    for (int i = 0; i < 2000; i++) release_s(1);
    for (int j = 0; j < 4; j++) pthread_join(a[j], NULL);
    for (int j = 0; j < 4; j++) CHECK(taken[j] == 500);
    CHECK(so.sem == 0);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    const int handoff = atoi(argv[1]);   /* (HOS_NO_HANDOFF set by the caller) */
    for (int i = 0; i < 10; i++) ordering(LATE_ONE, handoff);
    for (int i = 0; i < 10; i++) ordering(LATE_TWO, handoff);
    for (int i = 0; i < 10; i++) ordering(SIGNAL_RELOCK, handoff);
    many_rounds();
    semaphores();
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()

    path = ROOT / "host" / "nn_os_sync.c"
    src = path.read_text(encoding="utf-8")
    struct = between(src, "typedef struct Obj {", "static int wake_lat_on(void);")
    funcs = "\n".join(block(src, marker) for marker in FUNCS)
    parts = {"@STRUCT@": struct, "@FUNCS@": funcs}
    parts.update({key: block(src, marker) for key, marker in HLE.items()})
    env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_")}

    def build(tmp, name, **changed):
        text = FIXTURE
        for key, part in parts.items():
            text = text.replace(key, changed.get(key, part))
        c, exe = Path(tmp) / (name + ".c"), Path(tmp) / (name + ".exe")
        c.write_text(text, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-value", "-pthread", "-I",
                        str(ROOT / "gpu" / "vk" / "compat"), str(c), "-o", str(exe)], check=True)
        return exe

    def run(exe, no_handoff, handoff):
        e = dict(env) if no_handoff is None else dict(env, HOS_NO_HANDOFF=no_handoff)
        return subprocess.run([str(exe), str(handoff)], env=e, capture_output=True, text=True, timeout=300)

    with tempfile.TemporaryDirectory(prefix="cv-handoff-") as tmp:
        exe = build(tmp, "fixture")
        for no_handoff, handoff in ((None, 1), ("1", 0), ("0", 1)):
            r = run(exe, no_handoff, handoff)
            check(r.returncode == 0, "HOS_NO_HANDOFF %r: not as expected\n%s" % (no_handoff, r.stderr))
            r = run(exe, no_handoff, 1 - handoff)
            check(r.returncode != 0 and "FAIL:" in r.stderr, "HOS_NO_HANDOFF %r passes both ways" % no_handoff)

        def broken(name, key, old, new, what):
            check(old in parts[key], "%s no longer has the line the broken variant '%s' changes" % (key, name))
            r = run(build(tmp, name, **{key: parts[key].replace(old, new)}), None, 1)
            check(r.returncode != 0 and "FAIL:" in r.stderr, what)

        broken("anonymous", "@FUNCS@",
               "if (cv->cv_owed_gen[i] >= gen && (k < 0 || cv->cv_owed_gen[i] < cv->cv_owed_gen[k])) k = i;",
               "if ((void)gen, k < 0) k = i;",
               "a zero-timeout waiter taking a hand-off made before it came in (anonymous reservations) passes")
        broken("release-no-wake", "@FUNCS@", "    WakeAllConditionVariable(&s->cv);\n    poke_multiwait(s);",
               "    poke_multiwait(s);", "a semaphore release that does not wake a timed acquire passes")


if __name__ == "__main__":
    main()
