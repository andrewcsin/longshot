"""The guest's events, semaphores and message queues on the park (HOS_CV_PARK=1, experiment, off): after their own spin
they block at once with NtWaitForAlertByThreadId instead of spinning again inside Windows' condition variable; an
event's signal wakes one sleeper when one sleeps and all of them otherwise (event_signal's rule, on the park too); and
one that hands an auto-clear event to a sleeper (HOS_EVENT_HANDOFF=1, experiment, off).

The fixture runs the real code on Windows threads: from host/hos_thread.c the park (park_init, park_on, park_sleep,
hos_park_wake, hos_park_sleep), from host/nn_os_sync.c the object, spin_begin, spin_until_set, wait_until, event_peek,
event_signal, event_wait, the semaphore (sema_acquire, sema_acquire_for, sema_release) and the message queue. The virtual
cores are left out (hos_vcore_away counts the sleeps). Each part runs in a process of its own (T_MODE). Checked, unset
(Windows' condition variable, the default), with HOS_CV_PARK=1, both with no spin before the sleeps, and
HOS_EVENT_HANDOFF=1 with and without HOS_CV_PARK=1:
- the switch: unset or 0, the sleeps are Windows' condition variable's; HOS_CV_PARK=1, the park's.
- the park itself: a sleep nobody wakes times out (FALSE, ERROR_TIMEOUT, the time asked) and leaves the list empty;
  a wake of one takes the sleepers oldest first; a sleep that has spun blocks and is woken with one alert.
- HOS_EVENT_HANDOFF=1: two signals to two sleepers of an auto-clear event let both go and leave it clear (a TryWait
  between them fails), then a signal with nobody asleep sets it.
- an auto-clear event: 20,000 signals, each taken by one of 4 waiters before the next; none is lost (a wait for the take
  that ends in 5 s fails).
- a manual-clear event: 2,000 rounds of 4 sleepers, each round's one signal wakes them all.
- timed waits (20-200 us) racing the signals: every signal taken, the list empty once they are done.
- a semaphore (2 releasers, 3 acquirers) and a message queue of 2 (3 senders that block when it is full, 2 receivers):
  each message arrives once, nothing lost or made up.
- timed: a timed semaphore acquire and a timed queue peek, unset and on the park, through their deadline (it ends in the
  time asked, nothing taken, the list empty) and against a release or a send racing it (100 rounds each, 0-30 ms late
  against a 5 ms wait, which the system's timer may stretch): got or timed out, the semaphore's count or the message is
  still there when it timed out, the peek leaves the message, the list is empty after each round.
- policy (HOS_CV_PARK=1): the first sleep of an event, a timed event, a semaphore, a queue and a timed queue receive, and
  of an event whose spin is left out (its spins keep missing), is told it spun when the thread has a spin budget and
  then blocks without a pause; with no budget it is told it did not and the park spins first.
- budget: spin_until_set reads the thread's spin budget (hos_spin_ns) once, when it spins and when it leaves the spin out.
- first: 8 threads calling the park at once, first: the switch and ntdll's two calls are looked up once, and every
  caller sees the park as it ends up.
- own (HOS_CV_PARK=1): a sleep whose wake has taken it off the list and not yet sent its alert (the alert held) stays
  asleep through another alert for its thread, and a timed one through its deadline; it ends once the alert is sent.
  Control: the sleep leaving at PARK_WOKEN fails it.
- a failing wait (NtWaitForAlertByThreadId answers STATUS_NOT_IMPLEMENTED once the park is on): a timed sleep ends at its
  deadline, without a hot loop. An untimed sleep woken while its wait fails gets its wake's real alert, and no alert
  may be pending for its thread when it leaves (asked with the real NtWaitForAlertByThreadId on the thread, before it
  exits): it stays while the wait fails (its zero-time take of the alert fails too, tried for up to 100 ms) and ends
  once the wait answers again. A wait that answers so from the start leaves the park off.
- a failing alert (NtAlertThreadByThreadId answers an error and sends none): an untimed and a timed sleep end at the wake.
- a wait that fails for good once the park is on (NtWaitForAlertByThreadId answers STATUS_NOT_IMPLEMENTED from then
  on): a timed event wait its signal has woken with a real alert, and one whose wake holds that alert until its deadline
  has passed, end and see the signal; the alert may stay pending for the thread only where hos_park_settle says one is
  (the job barriers then sleep instead of their WaitOnAddress: tests/test_oot_barrier.py; asked with the real wait on the
  thread). From then on the park's wakes send no alert: a blocked sleep ends at its wake without one, a timed sleep at
  its deadline.
- HOS_CV_PARK=1: no alert is left for a thread by a wake of one of its park sleeps (asked before and after every sleep:
  a wait for an alert that returns at once). Windows' WaitOnAddress returns at the first alert its thread gets, its
  wait block still on the address's list, and the next wake of that address reads the block where the thread's stack
  has moved on: the game's job barriers wait that way on the same threads (host/oot_barrier.c).
Controls that must fail (HOS_CV_PARK=1): an event's signal that wakes one of several sleepers, a sleep that leaves at
PARK_WOKEN, with the wait failing for good a take of the alert that never gives up, hos_park_settle saying no alert is
pending and a park that goes on sending alerts, and (HOS_EVENT_HANDOFF=1, both ways) waiters that do not look for a
grant.

python -I -B tests/test_event_park.py [--cc <C compiler>]   (default: $CC, LONGSHOT_MINGW's clang, clang, gcc or cc)
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_SKIP = {"linux": "the park is Windows' (NtWaitForAlertByThreadId); host/posix keeps its condition variable"}

ROOT = Path(__file__).resolve().parents[1]
SYNC = {"@SPINBEGIN@": "static int spin_begin(Obj *o, int *misses",
        "@SPINEND@": "static void spin_end(Obj *o, int misses, int ok) {",
        "@SPIN@": "static int spin_until_set(Obj *o, volatile int *flag) {",
        "@UNTIL@": "static int wait_until(Obj *o, int64_t deadline, int park) {",
        "@PEEK@": "static int event_peek(Obj *e) {", "@HANDOFF@": "static int event_handoff(void) {",
        "@EVSL@": "struct EventSleeper {", "@EVHO@": "struct EventHandoff {",
        "@SIGNAL@": "static void event_signal(Obj *e) {",
        "@WAIT@": "static int event_wait(Obj *e, int64_t timeout_ns, int try_only) {",
        "@SACQ@": "static void sema_acquire(Obj *s) {", "@SREL@": "static void sema_release(Obj *s, int n) {",
        "@SACQFOR@": "static int sema_acquire_for(Obj *s, int64_t ns) {",
        "@QPUT@": "static int queue_put(Obj *q, uint64_t v, int jam, int try_only) {",
        "@QGET@": "static int queue_get_impl(Obj *q, uint64_t *out, int take, int64_t timeout_ns, int observe_idle) {",
        "@QGETW@": "static int queue_get(Obj *q, uint64_t *out, int take, int64_t timeout_ns) {"}
OBJ_START, OBJ_END = "typedef struct Obj {", "\n} Obj;"
PARK_START = "#if defined(_WIN32) && !defined(__EMSCRIPTEN__)\ntypedef struct Parked {"
PARK_END = "\n#else\nvoid hos_park_wake("
ALL = "hos_park_wake(&e->cv, __atomic_load_n(&e->mwait, __ATOMIC_RELAXED) != 1);"
DONE = "if (state == PARK_DONE) break;"
GIVE_UP = "if (hos_now_ns() >= give_up) {"
SETTLE = "int hos_park_settle(void) { return !park_owed || park_take(); }"
MUTE = "if (!__atomic_load_n(&park_mute, __ATOMIC_ACQUIRE)) {"
GRANT = ("while (h && g < h->grants && ((int)(h->grant[g].seq - me) < 0 || (mine.deadline && h->grant[g].ns >= "
         "mine.deadline))) g++;")

FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <emmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "longshot_env.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); fflush(stderr); ExitProcess(1); } } while (0)
#define FAIL(...) do { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); fflush(stderr); ExitProcess(1); } while (0)
typedef struct HosThread HosThread;
static int64_t hos_now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}
static int64_t spin_ns;
static volatile LONG spin_lookups;
static int64_t hos_spin_ns(void) { InterlockedIncrement(&spin_lookups); return spin_ns; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
static volatile LONG sleeps;   /* (each hos_cv_sleep and hos_park_sleep gives its core up once: a sleep) */
static int hos_vcore_away(void) { InterlockedIncrement(&sleeps); return 0; }
static void hos_vcore_back(void) {}
int hos_cv_sleep(void *cv, void *lk, unsigned ms) {
    hos_vcore_away();
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)cv, (PSRWLOCK)lk, ms, 0);
}
static volatile LONG alerts;
/* (into the park's own code: ntdll's lookups made slow and counted, a wait that answers STATUS_NOT_IMPLEMENTED from the
   start, and its pauses counted) */
static volatile LONG lookups, broken_waits, park_pauses;
static int fault_probe;
static LONG NTAPI broken_wait(void *address, LARGE_INTEGER *timeout) {
    (void)address, (void)timeout;
    InterlockedIncrement(&broken_waits);
    return (LONG)0xC0000002;   /* STATUS_NOT_IMPLEMENTED */
}
static FARPROC slow_lookup(HMODULE m, const char *name) {
    InterlockedIncrement(&lookups);
    Sleep(20);   /* (the first callers meet here) */
    if (fault_probe && !strcmp(name, "NtWaitForAlertByThreadId")) return (FARPROC)(void *)broken_wait;
    return GetProcAddress(m, name);
}
static void park_pause(void) { InterlockedIncrement(&park_pauses); _mm_pause(); }
#define GetProcAddress slow_lookup
#define _mm_pause park_pause
@PARK@
#undef GetProcAddress
#undef _mm_pause
/* (an alert still pending for this thread: a wake of one of its earlier park sleeps sent it after the sleep had gone on.
   Windows' next wait for an alert on the thread, a WaitOnAddress, takes it for its own. Asked with ntdll's own wait,
   also where the fixture breaks the park's; not on a thread hos_park_settle says still has one: its job barriers do not
   wait then) */
static ParkWaitFn real_wait;
static volatile LONG alerts_left;
static void alert_left(void) {
    LARGE_INTEGER now;
    now.QuadPart = 0;
    while (real_wait && real_wait((void *)&alerts_left, &now) != 0x102 /* STATUS_TIMEOUT */) InterlockedIncrement(&alerts_left);
}
static volatile LONG first_spun = -1;   /* (the spun of the first sleep since it was set to -1) */
static int probed_park_sleep(void *cv, void *lk, unsigned ms, int spun) {
    LONG none = -1;
    __atomic_compare_exchange_n(&first_spun, &none, spun, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    if (hos_park_settle()) alert_left();
    const int r = hos_park_sleep(cv, lk, ms, spun);
    if (hos_park_settle()) alert_left();
    return r;
}
#define hos_park_sleep probed_park_sleep
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL };
static volatile int hos_chain_on;
static void hos_chain_note(int kind, uint64_t key, uint64_t lr) { (void)kind, (void)key, (void)lr; }
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))
static int wake_lat_on(void) { return 0; }
static void wake_lat_note(int how, int64_t lat_ns) { (void)how, (void)lat_ns; }
@OBJ@
static void poke_multiwait(Obj *o) { (void)o; }
static void queue_trace(Obj *q, uint64_t v, const char *what) { (void)q, (void)v, (void)what; }
static void nvn_detached_present_wait(const int *length, SRWLOCK *queue_lock, const unsigned *life) { (void)length, (void)queue_lock, (void)life; }
static void nvn_detached_present_received(SRWLOCK *queue_lock, unsigned instance) { (void)queue_lock, (void)instance; }
@SPINVARS@
@SPINBEGIN@
@SPINEND@
@SPIN@
@UNTIL@
@EVSL@;
@EVHO@;
@PEEK@
@HANDOFF@
@SIGNAL@
@WAIT@
@SACQ@
@SREL@
@SACQFOR@
@QPUT@
@QGET@
@QGETW@

static int parked(void) { return park_on(); }
static int list_len(CONDITION_VARIABLE *cv) {
    int n = 0;
    AcquireSRWLockExclusive(park_stripe(cv));
    for (Parked *p = (Parked *)cv->Ptr; p; p = p->next) n++;
    ReleaseSRWLockExclusive(park_stripe(cv));
    return n;
}
static void wait_blocked(CONDITION_VARIABLE *cv, int n) {   /* (n sleepers on the list, blocked) */
    const int64_t end = hos_now_ns() + 5000000000LL;
    for (;;) {
        int k = 0;
        AcquireSRWLockExclusive(park_stripe(cv));
        for (Parked *p = (Parked *)cv->Ptr; p; p = p->next) k += __atomic_load_n(&p->state, __ATOMIC_SEQ_CST) == PARK_BLOCK;
        ReleaseSRWLockExclusive(park_stripe(cv));
        if (k >= n) return;
        if (hos_now_ns() > end) FAIL("%d of %d sleepers blocked on the park in 5 s", k, n);
        Sleep(1);
    }
}
static ParkAlertFn real_alert;
static volatile LONG gate_on, fail_alerts;
static HANDLE gate_held, gate_go;
static LONG NTAPI counted_alert(HANDLE t) {
    InterlockedIncrement(&alerts);
    if (InterlockedExchange(&gate_on, 0)) {   /* (this wake's alert held: it has its sleeper off the list) */
        SetEvent(gate_held);
        WaitForSingleObject(gate_go, INFINITE);
    }
    if (__atomic_load_n(&fail_alerts, __ATOMIC_SEQ_CST)) return (LONG)0xC000000D;   /* (STATUS_INVALID_PARAMETER, none sent) */
    return real_alert(t);
}
static void counting_alerts(void) {   /* (after park_on, before any thread parks: the wakes' alerts counted) */
    if (parked() && !real_alert) real_wait = park_wait, real_alert = park_alert, park_alert = counted_alert;
}
static void wait_for(volatile LONG *v, LONG want, const char *what) {   /* (a lost wake: 5 s without it) */
    const int64_t end = hos_now_ns() + 5000000000LL;
    while (__atomic_load_n(v, __ATOMIC_SEQ_CST) < want) {
        if (hos_now_ns() > end) FAIL("%s (%ld of %ld)", what, (long)__atomic_load_n(v, __ATOMIC_SEQ_CST), (long)want);
        _mm_pause();
    }
}
static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }
static void busy_ns(int64_t ns) { const int64_t end = hos_now_ns() + ns; while (hos_now_ns() < end) _mm_pause(); }
static Obj *fresh_obj(void) {
    Obj *o = (Obj *)calloc(1, sizeof *o);
    CHECK(o);
    InitializeSRWLock(&o->lk);
    InitializeConditionVariable(&o->cv);
    return o;
}
static HANDLE start(LPTHREAD_START_ROUTINE f, void *a) {
    HANDLE h = CreateThread(NULL, 0, f, a, 0, NULL);
    CHECK(h);
    return h;
}
static void join(HANDLE *h, int n, DWORD ms) {   /* (all of them out, or it fails) */
    const DWORD w = WaitForMultipleObjects((DWORD)n, h, TRUE, ms);
    CHECK(w < WAIT_OBJECT_0 + (DWORD)n);
    for (int i = 0; i < n; i++) CloseHandle(h[i]);
}

/* ---- the park itself ---- */
static SRWLOCK plk = SRWLOCK_INIT;
static CONDITION_VARIABLE pcv = CONDITION_VARIABLE_INIT;
static volatile LONG order[8], norder;
static DWORD WINAPI fifo_sleeper(void *a) {
    AcquireSRWLockExclusive(&plk);
    hos_park_sleep(&pcv, &plk, INFINITE, 1);
    order[InterlockedIncrement(&norder) - 1] = (LONG)(intptr_t)a;
    ReleaseSRWLockExclusive(&plk);
    return 0;
}
static void test_park(void) {
    for (int spun = 0; spun < 2; spun++) {
        AcquireSRWLockExclusive(&plk);
        const int64_t t0 = hos_now_ns();
        SetLastError(0);
        const int r = hos_park_sleep(&pcv, &plk, 30, spun);
        const int64_t took = hos_now_ns() - t0;
        CHECK(!r && GetLastError() == ERROR_TIMEOUT);
        CHECK(took >= 29000000 && took < 2000000000);
        ReleaseSRWLockExclusive(&plk);
        if (parked()) CHECK(pcv.Ptr == NULL);
    }
    /* oldest first: each sleeper is on the list once the lock it held is free (it lets it go after) */
    HANDLE h[4];
    for (int i = 0; i < 4; i++) {
        const LONG s0 = __atomic_load_n(&sleeps, __ATOMIC_SEQ_CST);
        h[i] = start(fifo_sleeper, (void *)(intptr_t)i);
        wait_for(&sleeps, s0 + 1, "a sleeper starts");
        AcquireSRWLockExclusive(&plk);
        ReleaseSRWLockExclusive(&plk);
    }
    if (parked()) CHECK(list_len(&pcv) == 4);
    for (int i = 0; i < 4; i++) {
        hos_park_wake(&pcv, 0);
        wait_for(&norder, i + 1, "a wake of one wakes one");
    }
    join(h, 4, 5000);
    if (parked()) for (int i = 0; i < 4; i++) CHECK(order[i] == i);
    printf("wake-one order %ld %ld %ld %ld\n", (long)order[0], (long)order[1], (long)order[2], (long)order[3]);
    if (parked()) {   /* (a sleep that spun blocks at once: its wake is one alert) */
        norder = 0;
        const LONG a0 = __atomic_load_n(&alerts, __ATOMIC_SEQ_CST);
        h[0] = start(fifo_sleeper, (void *)(intptr_t)7);
        wait_blocked(&pcv, 1);
        hos_park_wake(&pcv, 1);
        wait_for(&norder, 1, "a blocked sleeper wakes");
        join(h, 1, 5000);
        CHECK(__atomic_load_n(&alerts, __ATOMIC_SEQ_CST) - a0 == 1);
    }
}

/* ---- events ---- */
enum { WAITERS = 4 };
static Obj *ev;
static volatile LONG taken, stop, out_n;
static int timed;
static DWORD WINAPI ev_waiter(void *a) {
    uint32_t s = (uint32_t)(intptr_t)a * 7919 + 1;
    while (!__atomic_load_n(&stop, __ATOMIC_SEQ_CST)) {
        const int got = timed ? event_wait(ev, 20000 + rnd(&s) % 180000, 0) : event_wait(ev, 0, 0);
        if (got && !__atomic_load_n(&stop, __ATOMIC_SEQ_CST)) InterlockedIncrement(&taken);
    }
    InterlockedIncrement(&out_n);
    return 0;
}
static void release_all(HANDLE *h, int n) {   /* (stop set: the waiters still asleep are let out, then joined) */
    __atomic_store_n(&stop, 1, __ATOMIC_SEQ_CST);
    DWORD w;
    while ((w = WaitForMultipleObjects((DWORD)n, h, TRUE, 1)) == WAIT_TIMEOUT) {
        AcquireSRWLockExclusive(&ev->lk);
        __atomic_store_n(&ev->signaled, 1, __ATOMIC_RELEASE);   /* (as event_signal: event_peek reads it without lk) */
        ReleaseSRWLockExclusive(&ev->lk);
        hos_park_wake(&ev->cv, 1);
    }
    CHECK(w < WAIT_OBJECT_0 + (DWORD)n);
    for (int i = 0; i < n; i++) CloseHandle(h[i]);
}
static void test_auto(int is_timed) {
    ev = fresh_obj();
    ev->autoclear = 1;
    timed = is_timed, taken = 0, stop = 0, out_n = 0;
    HANDLE h[WAITERS];
    for (int i = 0; i < WAITERS; i++) h[i] = start(ev_waiter, (void *)(intptr_t)i);
    const int signals = is_timed ? 5000 : 20000;
    uint32_t s = 12345;
    Sleep(5);
    const LONG s0 = __atomic_load_n(&sleeps, __ATOMIC_SEQ_CST);
    for (int k = 0; k < signals; k++) {
        event_signal(ev);
        wait_for(&taken, k + 1, "an auto-clear event's signal is taken");
        if (rnd(&s) % 4 == 0) busy_ns(rnd(&s) % 30000);
    }
    const LONG slept = __atomic_load_n(&sleeps, __ATOMIC_SEQ_CST) - s0;
    release_all(h, WAITERS);
    if (parked()) CHECK(ev->cv.Ptr == NULL);
    free(ev);
    printf("auto-clear%s: %d signals, %ld sleeps\n", is_timed ? " (timed waits)" : "", signals, (long)slept);
}
static volatile LONG round_no;
static DWORD WINAPI man_waiter(void *a) {
    (void)a;
    for (;;) {
        event_wait(ev, 0, 0);
        if (__atomic_load_n(&stop, __ATOMIC_SEQ_CST)) break;
        const LONG r = __atomic_load_n(&round_no, __ATOMIC_SEQ_CST);
        InterlockedIncrement(&taken);
        while (__atomic_load_n(&round_no, __ATOMIC_SEQ_CST) == r && !__atomic_load_n(&stop, __ATOMIC_SEQ_CST)) _mm_pause();
    }
    return 0;
}
static void test_manual(void) {
    ev = fresh_obj();
    ev->autoclear = 0;
    taken = 0, stop = 0, round_no = 0;
    HANDLE h[WAITERS];
    for (int i = 0; i < WAITERS; i++) h[i] = start(man_waiter, NULL);
    for (int r = 0; r < 2000; r++) {
        if (parked()) {   /* (all asleep on the park: one signal must wake them all) */
            const int64_t end = hos_now_ns() + 5000000000LL;
            while (list_len(&ev->cv) < WAITERS) {
                CHECK(hos_now_ns() < end);
                _mm_pause();
            }
        }
        event_signal(ev);
        wait_for(&taken, (r + 1) * WAITERS, "a manual-clear event's signal wakes every sleeper");
        AcquireSRWLockExclusive(&ev->lk);
        __atomic_store_n(&ev->signaled, 0, __ATOMIC_RELEASE);
        ReleaseSRWLockExclusive(&ev->lk);
        __atomic_add_fetch(&round_no, 1, __ATOMIC_SEQ_CST);   /* (after the clear: the next take is the next round's) */
    }
    release_all(h, WAITERS);
    free(ev);
    printf("manual-clear: 2000 rounds of %d\n", WAITERS);
}

/* ---- a semaphore and a message queue ---- */
static Obj *so;
static volatile LONG got_n, seen[3][20001];
static DWORD WINAPI sema_giver(void *a) { (void)a; for (int i = 0; i < 30000; i++) sema_release(so, 1); return 0; }
static DWORD WINAPI sema_taker(void *a) { (void)a; for (int i = 0; i < 20000; i++) { sema_acquire(so); InterlockedIncrement(&got_n); } return 0; }
static DWORD WINAPI q_sender(void *a) {
    for (int i = 1; i <= 20000; i++) queue_put(so, (uint64_t)(intptr_t)a * 100000 + i, 0, 0);
    return 0;
}
static DWORD WINAPI q_receiver(void *a) {
    (void)a;
    for (int i = 0; i < 30000; i++) {
        uint64_t v;
        CHECK(queue_get(so, &v, 1, -1));
        CHECK(v / 100000 >= 1 && v / 100000 <= 3 && v % 100000 >= 1 && v % 100000 <= 20000);
        InterlockedIncrement(&seen[v / 100000 - 1][v % 100000]);
        InterlockedIncrement(&got_n);
    }
    return 0;
}
static void test_sema_queue(void) {
    so = fresh_obj();
    got_n = 0;
    HANDLE h[5];
    for (int i = 0; i < 2; i++) h[i] = start(sema_giver, NULL);
    for (int i = 2; i < 5; i++) h[i] = start(sema_taker, NULL);
    join(h, 5, 30000);
    CHECK(got_n == 60000 && so->sem == 0);
    if (parked()) CHECK(so->cv.Ptr == NULL);
    free(so);
    so = fresh_obj();
    so->qcap = 2;
    so->q = (uint64_t *)calloc(2, 8);
    CHECK(so->q);
    got_n = 0;
    for (int i = 0; i < 3; i++) h[i] = start(q_sender, (void *)(intptr_t)(i + 1));
    for (int i = 3; i < 5; i++) h[i] = start(q_receiver, NULL);
    join(h, 5, 30000);
    CHECK(got_n == 60000 && so->qlen == 0);
    for (int i = 0; i < 3; i++)
        for (int k = 1; k <= 20000; k++)
            if (seen[i][k] != 1) FAIL("message %d of sender %d arrived %ld times", k, i + 1, (long)seen[i][k]);
    if (parked()) CHECK(so->cv.Ptr == NULL);
    free(so->q);
    free(so);
    printf("semaphore and queue: 60000 each, each message once\n");
}

/* ---- HOS_EVENT_HANDOFF: two signals to two sleepers let both go ---- */
static Obj *ho;
static volatile LONG ho_got;
static DWORD WINAPI ho_sleeper(void *a) {
    (void)a;
    if (event_wait(ho, 0, 0)) InterlockedIncrement(&ho_got);
    return 0;
}
static void test_handoff(void) {
    if (!event_handoff()) return;
    ho = fresh_obj();
    ho->autoclear = 1;
    HANDLE h[2];
    for (int i = 0; i < 2; i++) h[i] = start(ho_sleeper, NULL);
    for (int n = 0; n < 2; Sleep(1)) {   /* (counted under the lock they sleep with: both on the cv's list then) */
        AcquireSRWLockExclusive(&ho->lk);
        n = ho->mwait;
        ReleaseSRWLockExclusive(&ho->lk);
    }
    event_signal(ho), event_signal(ho);
    CHECK(event_wait(ho, 0, 1) == 0);   /* (handed over: clear for a TryWait, as on Horizon) */
    join(h, 2, 5000);
    CHECK(ho_got == 2 && ho->ho && ho->ho->grants == 0 && ho->mwait == 0 && ho->signaled == 0);
    event_signal(ho);   /* (nobody asleep: set, as before) */
    CHECK(ho->signaled == 1 && ho->ho->grants == 0);
    free(ho->ho);
    free(ho);
    printf("handoff: two signals let two sleepers go\n");
}

/* ---- timed: a semaphore's acquire and a queue's peek with a deadline ---- */
static Obj *to;
static int64_t late_ns[100];
static DWORD WINAPI late_release(void *a) { busy_ns(late_ns[(intptr_t)a]); sema_release(to, 1); return 0; }
static DWORD WINAPI late_send(void *a) { busy_ns(late_ns[(intptr_t)a]); CHECK(queue_put(to, 1000 + (uint64_t)(intptr_t)a, 0, 0)); return 0; }
static void test_timed(void) {
    to = fresh_obj();
    int64_t t0 = hos_now_ns();
    CHECK(!sema_acquire_for(to, 20000000));
    int64_t took = hos_now_ns() - t0;
    CHECK(took >= 19000000 && took < 2000000000);
    CHECK(to->sem == 0);
    if (parked()) CHECK(to->cv.Ptr == NULL);
    uint32_t s = 777;
    int got = 0, missed = 0;
    for (int r = 0; r < 100; r++) {
        late_ns[r] = rnd(&s) % 30000000;
        HANDLE h = start(late_release, (void *)(intptr_t)r);
        const int ok = sema_acquire_for(to, 5000000);
        join(&h, 1, 5000);
        if (ok) {
            got++;
            CHECK(to->sem == 0);
        } else {   /* (the release came after: it is still there) */
            missed++;
            CHECK(to->sem == 1);
            CHECK(sema_acquire_for(to, 0) && to->sem == 0);
        }
        if (parked()) CHECK(to->cv.Ptr == NULL);
    }
    CHECK(got && missed);
    printf("timed semaphore: its deadline; %d of 100 racing releases taken, %d after it timed out\n", got, missed);
    free(to);
    to = fresh_obj();
    to->qcap = 2;
    to->q = (uint64_t *)calloc(2, 8);
    CHECK(to->q);
    uint64_t v = 0;
    t0 = hos_now_ns();
    CHECK(!queue_get(to, &v, 0, 20000000));
    took = hos_now_ns() - t0;
    CHECK(took >= 19000000 && took < 2000000000);
    CHECK(to->qlen == 0);
    if (parked()) CHECK(to->cv.Ptr == NULL);
    got = missed = 0;
    for (int r = 0; r < 100; r++) {
        late_ns[r] = rnd(&s) % 30000000;
        HANDLE h = start(late_send, (void *)(intptr_t)r);
        v = 0;
        const int ok = queue_get(to, &v, 0, 5000000);
        join(&h, 1, 5000);
        CHECK(to->qlen == 1);   /* (the peek left it, or it came after the peek timed out) */
        if (ok) {
            got++;
            CHECK(v == 1000 + (uint64_t)r);
        } else {
            missed++;
        }
        CHECK(queue_get(to, &v, 1, 0) && v == 1000 + (uint64_t)r && to->qlen == 0);
        if (parked()) CHECK(to->cv.Ptr == NULL);
    }
    CHECK(got && missed);
    free(to->q);
    free(to);
    printf("timed queue peek: its deadline; %d of 100 racing sends seen, %d after it timed out\n", got, missed);
}

/* ---- policy: what each caller's first sleep is told, and whether the park spins then ---- */
static Obj *po;
static DWORD WINAPI pol_waiter(void *a) {
    uint64_t v;
    switch ((int)(intptr_t)a) {
    case 0: case 5: CHECK(event_wait(po, 0, 0)); break;
    case 1: CHECK(event_wait(po, 5000000000LL, 0)); break;
    case 2: sema_acquire(po); break;
    case 3: CHECK(queue_get(po, &v, 1, -1)); break;
    default: CHECK(queue_get(po, &v, 1, 5000000000LL)); break;
    }
    return 0;
}
static void test_policy(void) {
    static const char *const names[] = {"an event", "a timed event", "a semaphore", "a queue", "a timed queue receive",
                                        "an event whose spin is left out"};
    const int processors = *(volatile USHORT *)0x7FFE036A;
    CHECK(parked());
    for (int kind = 0; kind < 6; kind++) {
        po = fresh_obj();
        po->autoclear = 1;
        po->qcap = 2;
        po->q = (uint64_t *)calloc(2, 8);
        CHECK(po->q);
        if (kind == 5) po->spin_misses = 4;   /* (spin_begin leaves out 31 spins of 32 then) */
        __atomic_store_n(&first_spun, -1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&park_pauses, 0, __ATOMIC_SEQ_CST);
        HANDLE h = start(pol_waiter, (void *)(intptr_t)kind);
        wait_blocked(&po->cv, 1);
        const LONG pauses = __atomic_load_n(&park_pauses, __ATOMIC_SEQ_CST);   /* (the park's, before it blocked) */
        if (kind < 2 || kind == 5) event_signal(po);
        else if (kind == 2) sema_release(po, 1);
        else CHECK(queue_put(po, 7, 0, 0));
        join(&h, 1, 5000);
        const LONG spun = __atomic_load_n(&first_spun, __ATOMIC_SEQ_CST);
        printf("%s: its first sleep spun=%ld, %ld pauses in the park before it blocked\n", names[kind], (long)spun, (long)pauses);
        if (spun != (spin_ns > 0)) FAIL("%s: the first sleep is told spun=%ld with a spin budget of %lld ns", names[kind], (long)spun, (long long)spin_ns);
        if (spin_ns > 0 && pauses) FAIL("%s: the park spun %ld pauses after the caller's own spin", names[kind], (long)pauses);
        if (spin_ns <= 0 && processors > 1 && !pauses) FAIL("%s: with no spin budget the park did not spin", names[kind]);
        free(po->q);
        free(po);
    }
}

/* ---- budget: the spin budget is read once a wait ---- */
static void test_budget(void) {
    Obj *o = fresh_obj();
    volatile int flag = 0;
    o->spin_misses = 4;   /* (its spin left out: spin_begin) */
    __atomic_store_n(&spin_lookups, 0, __ATOMIC_SEQ_CST);
    spin_until_set(o, &flag);
    const LONG skipped = __atomic_load_n(&spin_lookups, __ATOMIC_SEQ_CST);
    o->spin_misses = 0;
    __atomic_store_n(&spin_lookups, 0, __ATOMIC_SEQ_CST);
    spin_until_set(o, &flag);
    const LONG spun = __atomic_load_n(&spin_lookups, __ATOMIC_SEQ_CST);
    free(o);
    printf("spin budget lookups: %ld when the spin is left out, %ld when it spins\n", (long)skipped, (long)spun);
    if (skipped != 1 || spun != 1) FAIL("spin_until_set read the spin budget %ld and %ld times, not once", (long)skipped, (long)spun);
}

/* ---- first: simultaneous first callers ---- */
static HANDLE first_go;
static volatile LONG first_seen[8];
static DWORD WINAPI first_caller(void *a) {
    WaitForSingleObject(first_go, INFINITE);
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    hos_park_wake(&cv, 1);
    first_seen[(intptr_t)a] = parked() ? (park_wait && park_alert ? 1 : 2) : 0;
    return 0;
}
static void test_first(void) {
    first_go = CreateEventA(NULL, TRUE, FALSE, NULL);
    CHECK(first_go);
    HANDLE h[8];
    for (int i = 0; i < 8; i++) h[i] = start(first_caller, (void *)(intptr_t)i);
    Sleep(20);
    SetEvent(first_go);
    join(h, 8, 10000);
    const LONG want = env_on("HOS_CV_PARK") ? 2 : 0;
    printf("first callers: %ld lookups of ntdll's calls, the park %s\n", (long)lookups, parked() ? "on" : "off");
    for (int i = 0; i < 8; i++) CHECK(first_seen[i] == first_seen[0] && first_seen[i] != 2);
    if (lookups != want) FAIL("8 first callers looked ntdll's two calls up %ld times (want %ld): each sets them", (long)lookups, (long)want);
}

/* ---- own: a sleep ends at its own wake's alert ---- */
static SRWLOCK olk = SRWLOCK_INIT;
static CONDITION_VARIABLE ocv = CONDITION_VARIABLE_INIT;
static volatile LONG own_out, own_r;
static volatile DWORD own_tid;
static DWORD WINAPI own_sleeper(void *a) {
    own_tid = GetCurrentThreadId();
    AcquireSRWLockExclusive(&olk);
    const int r = hos_park_sleep(&ocv, &olk, (unsigned)(uintptr_t)a, 1);
    ReleaseSRWLockExclusive(&olk);
    __atomic_store_n(&own_r, r, __ATOMIC_SEQ_CST);
    __atomic_store_n(&own_out, 1, __ATOMIC_SEQ_CST);
    return 0;
}
static DWORD WINAPI own_waker(void *a) { (void)a; hos_park_wake(&ocv, 0); return 0; }
static void test_own(void) {
    CHECK(parked());
    gate_held = CreateEventA(NULL, FALSE, FALSE, NULL);
    gate_go = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK(gate_held && gate_go);
    for (int is_timed = 0; is_timed < 2; is_timed++) {
        own_out = 0, own_r = -1;
        HANDLE h[2];
        h[0] = start(own_sleeper, (void *)(uintptr_t)(is_timed ? 30 : INFINITE));
        wait_blocked(&ocv, 1);
        __atomic_store_n(&gate_on, 1, __ATOMIC_SEQ_CST);
        h[1] = start(own_waker, NULL);
        CHECK(WaitForSingleObject(gate_held, 5000) == WAIT_OBJECT_0);   /* (the wake has it off the list, its alert held) */
        CHECK(real_alert((HANDLE)(uintptr_t)own_tid) >= 0);   /* (another alert for the thread) */
        Sleep(is_timed ? 100 : 50);   /* (timed: its deadline passes too) */
        /* (before the wake goes on: it writes the sleep's state once more, gone with a sleep that left) */
        if (__atomic_load_n(&own_out, __ATOMIC_SEQ_CST))
            FAIL("a %s park sleep left on another alert for its thread%s before its wake's alert was sent: that alert is "
                 "then left for the thread's next wait", is_timed ? "timed" : "untimed", is_timed ? " and its deadline" : "");
        SetEvent(gate_go);
        join(h, 2, 5000);
        CHECK(own_r == 1);
    }
    printf("another alert, and a deadline, leave a sleep its wake holds asleep until the wake's alert\n");
}

/* ---- failing native calls ---- */
static volatile LONG wait_broken;   /* (the park's wait answers STATUS_NOT_IMPLEMENTED while it is set) */
static LONG NTAPI flaky_wait(void *address, LARGE_INTEGER *timeout) {
    if (__atomic_load_n(&wait_broken, __ATOMIC_SEQ_CST)) return broken_wait(address, timeout);
    return real_wait(address, timeout);
}
static void test_fault_wait(void) {
    CHECK(parked() && real_wait);
    park_wait = flaky_wait;
    __atomic_store_n(&wait_broken, 1, __ATOMIC_SEQ_CST);
    AcquireSRWLockExclusive(&plk);
    const int64_t t0 = hos_now_ns();
    SetLastError(0);
    const int r = hos_park_sleep(&pcv, &plk, 30, 1);
    const int64_t took = hos_now_ns() - t0;
    ReleaseSRWLockExclusive(&plk);
    CHECK(!r && GetLastError() == ERROR_TIMEOUT);
    CHECK(took >= 29000000 && took < 2000000000);
    CHECK(pcv.Ptr == NULL);
    const LONG timed_waits = broken_waits;
    CHECK(timed_waits < 200);   /* (no hot loop: about one a ms) */
    /* an untimed sleep, blocked while its wait fails, gets its wake's real alert: none may be left for its thread
       (fifo_sleeper's sleep asks the real wait before it returns, on its thread) */
    norder = 0;
    HANDLE h = start(fifo_sleeper, (void *)(intptr_t)1);
    wait_blocked(&pcv, 1);
    const LONG a0 = alerts;
    hos_park_wake(&pcv, 0);
    CHECK(alerts == a0 + 1);   /* (blocked: the wake sent it an alert, ntdll's own) */
    const LONG w0 = broken_waits;
    const int64_t end = hos_now_ns() + 5000000000LL;
    while (!__atomic_load_n(&norder, __ATOMIC_SEQ_CST) && __atomic_load_n(&broken_waits, __ATOMIC_SEQ_CST) < w0 + 3) {
        if (hos_now_ns() > end) FAIL("a woken sleep whose wait fails neither left nor waited again in 5 s");
        Sleep(1);
    }
    const int left_broken = __atomic_load_n(&norder, __ATOMIC_SEQ_CST) != 0;
    __atomic_store_n(&wait_broken, 0, __ATOMIC_SEQ_CST);   /* (the wait answers again) */
    wait_for(&norder, 1, "a sleep woken while its wait failed ends once the wait answers");
    join(&h, 1, 5000);
    if (alerts_left)
        FAIL("a park sleep woken while its wait failed left%s with its wake's alert still pending for its thread "
             "(the real NtWaitForAlertByThreadId took it on the thread before it exited): the thread's next wait, a "
             "WaitOnAddress, gets it", left_broken ? " while the wait still failed" : "");
    printf("a failing wait: a 30 ms sleep timed out after %ld waits; a woken untimed one %s, and left no alert\n",
           (long)timed_waits, left_broken ? "left while the wait failed" : "stayed while its wait failed, left once it answered");
}
static void test_fault_alert(void) {
    CHECK(parked());
    __atomic_store_n(&fail_alerts, 1, __ATOMIC_SEQ_CST);
    for (int is_timed = 0; is_timed < 2; is_timed++) {
        own_out = 0, own_r = -1;
        HANDLE h = start(own_sleeper, (void *)(uintptr_t)(is_timed ? 5000 : INFINITE));
        wait_blocked(&ocv, 1);
        hos_park_wake(&ocv, 0);
        wait_for(&own_out, 1, is_timed ? "a timed sleep whose wake's alert failed ends before its deadline"
                                       : "an untimed sleep whose wake's alert failed ends");
        CHECK(own_r == 1);
        join(&h, 1, 5000);
    }
    printf("a failing alert: an untimed and a timed sleep ended at their wake\n");
}
/* a wait that fails for good once the park is on: a timed event wait its signal has woken (late: its wake holds the alert
   until its deadline has passed) ends and sees the signal; its wake's alert stays pending for its thread only where
   hos_park_settle says so. Then the park sends no more alerts: a blocked sleep ends at its wake without one, and a timed
   one at its deadline */
static Obj *lo;
static volatile LONG lasting_out, lasting_got = -1, lasting_settled = -1, lasting_pending = -1;
static DWORD WINAPI lasting_waiter(void *a) {
    const int got = event_wait(lo, (int64_t)(intptr_t)a * 1000000, 0);
    /* (the thread's next wait for an alert, its job barrier's WaitOnAddress, waits only when hos_park_settle says no
       park alert is pending for it: one pending then, asked with ntdll's own wait, would be that wait's) */
    const int settled = hos_park_settle();
    LARGE_INTEGER now;
    now.QuadPart = 0;
    const int pending = real_wait((void *)&lasting_pending, &now) == 0x101 /* STATUS_ALERTED */;
    __atomic_store_n(&lasting_got, got, __ATOMIC_SEQ_CST);
    __atomic_store_n(&lasting_settled, settled, __ATOMIC_SEQ_CST);
    __atomic_store_n(&lasting_pending, pending, __ATOMIC_SEQ_CST);
    __atomic_store_n(&lasting_out, 1, __ATOMIC_SEQ_CST);
    return 0;
}
static DWORD WINAPI lasting_signal(void *a) { (void)a; event_signal(lo); return 0; }
static void test_lasting(int late) {
    CHECK(parked() && real_wait);
    park_wait = flaky_wait;
    __atomic_store_n(&wait_broken, 1, __ATOMIC_SEQ_CST);   /* (for good: it does not answer again in this run) */
    lo = fresh_obj();
    lo->autoclear = 1;
    HANDLE h[2];
    h[0] = start(lasting_waiter, (void *)(intptr_t)(late ? 200 : 5000));
    wait_blocked(&lo->cv, 1);
    const LONG a0 = __atomic_load_n(&alerts, __ATOMIC_SEQ_CST);
    if (late) {
        gate_held = CreateEventA(NULL, FALSE, FALSE, NULL);
        gate_go = CreateEventA(NULL, FALSE, FALSE, NULL);
        CHECK(gate_held && gate_go);
        __atomic_store_n(&gate_on, 1, __ATOMIC_SEQ_CST);
    }
    const int64_t t0 = hos_now_ns();
    h[1] = start(lasting_signal, NULL);
    if (late) {   /* (its wake has it off the list, the alert held, until its 200 ms deadline has passed) */
        CHECK(WaitForSingleObject(gate_held, 5000) == WAIT_OBJECT_0);
        Sleep(400);
        SetEvent(gate_go);
    }
    wait_for(&lasting_out, 1, late ? "a timed wait woken past its deadline, its wait failing for good, ended"
                                   : "a woken timed wait whose wait fails for good ended");
    const int64_t took = hos_now_ns() - t0;
    join(h, 2, 5000);
    CHECK(__atomic_load_n(&alerts, __ATOMIC_SEQ_CST) == a0 + 1);   /* (its wake sent it ntdll's own alert) */
    if (lasting_got != 1)
        FAIL("a woken timed wait whose wait fails for good did not see its event's signal (it returned %ld)", (long)lasting_got);
    if (lasting_settled && lasting_pending)
        FAIL("a woken timed wait whose wait fails for good left its wake's alert pending for its thread while "
             "hos_park_settle says none is: the thread's job barrier then waits (WaitOnAddress) and gets it");
    /* (the park sends no more alerts: its sleeps still end at their wake, and at their deadline) */
    norder = 0;
    HANDLE s = start(fifo_sleeper, (void *)(intptr_t)1);
    wait_blocked(&pcv, 1);
    const LONG a1 = __atomic_load_n(&alerts, __ATOMIC_SEQ_CST);
    hos_park_wake(&pcv, 0);
    wait_for(&norder, 1, "a blocked sleep ends at its wake once the park's wait has failed for good");
    join(&s, 1, 5000);
    if (__atomic_load_n(&alerts, __ATOMIC_SEQ_CST) != a1)
        FAIL("the park still sends alerts after a woken sleep could not take its own: each is left for its thread");
    AcquireSRWLockExclusive(&plk);
    const int64_t t1 = hos_now_ns();
    SetLastError(0);
    const int r = hos_park_sleep(&pcv, &plk, 30, 1);
    const int64_t timed_out = hos_now_ns() - t1;
    ReleaseSRWLockExclusive(&plk);
    CHECK(!r && GetLastError() == ERROR_TIMEOUT);
    CHECK(timed_out >= 29000000 && timed_out < 2000000000);
    CHECK(pcv.Ptr == NULL);
    printf("a wait failing for good: a %s timed wait ended %.0f ms after its signal and saw it; hos_park_settle says "
           "%s, an alert %s pending; then a wake sent no alert and its sleep ended, a 30 ms sleep timed out\n",
           late ? "woken past its deadline," : "woken", took / 1e6, lasting_settled ? "none is left" : "one is left",
           lasting_pending ? "was" : "was not");
}

static const char *mode;
static DWORD WINAPI run(void *a) {
    (void)a;
    if (!strcmp(mode, "first")) {
        test_first();
        return 0;
    }
    if (!strcmp(mode, "probe")) {   /* (before the park is first used: the wait answers STATUS_NOT_IMPLEMENTED) */
        fault_probe = 1;
        printf("sleeps on %s\n", parked() ? "the park" : "Windows' condition variable");
        if (parked()) FAIL("a park whose wait answers STATUS_NOT_IMPLEMENTED is used");
        return 0;
    }
    counting_alerts();
    printf("sleeps on %s\n", parked() ? "the park" : "Windows' condition variable");
    if (!strcmp(mode, "races")) {
        test_park();
        test_handoff();
        test_auto(0);
        test_manual();
        test_auto(1);
        test_sema_queue();
    } else if (!strcmp(mode, "timed")) test_timed();
    else if (!strcmp(mode, "policy")) test_policy();
    else if (!strcmp(mode, "budget")) test_budget();
    else if (!strcmp(mode, "own")) test_own();
    else if (!strcmp(mode, "fault_wait")) test_fault_wait();
    else if (!strcmp(mode, "fault_alert")) test_fault_alert();
    else if (!strcmp(mode, "lasting")) test_lasting(0);
    else if (!strcmp(mode, "lasting_late")) test_lasting(1);
    else FAIL("no mode %s", mode);
    if (alerts_left) FAIL("%ld alerts were left for a thread by a wake of an earlier park sleep", (long)alerts_left);
    return 0;
}
int main(void) {
    const char *s = getenv("T_SPIN_NS");
    spin_ns = s ? atoll(s) : 5000;
    mode = getenv("T_MODE") ? getenv("T_MODE") : "races";
    HANDLE h = CreateThread(NULL, 0, run, NULL, 0, NULL);
    CHECK(h);
    if (WaitForSingleObject(h, strcmp(mode, "races") ? 30000 : 240000) != WAIT_OBJECT_0) FAIL("stalled (%s)", mode);
    puts("ok");
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def compiler(given):
    """--cc, else $CC, else LONGSHOT_MINGW's clang, else clang, gcc or cc on PATH"""
    for cc in (given, os.environ.get("CC")):
        if cc:
            return cc
    mingw = os.environ.get("LONGSHOT_MINGW")
    if mingw and (Path(mingw) / "bin" / "clang.exe").is_file():
        return str(Path(mingw) / "bin" / "clang.exe")
    for name in ("clang", "gcc", "cc"):
        if shutil.which(name):
            return shutil.which(name)
    return None


def fixture(sync, thread):
    """The fixture's C for these two sources"""
    text = FIXTURE.replace("@OBJ@", between(sync, OBJ_START, OBJ_END) + OBJ_END)
    text = text.replace("@SPINVARS@", between(sync, "#include <emmintrin.h>\n", "static int spin_begin("))   # (its statics)
    for key, marker in SYNC.items():   # (spin_until_set: the x86-64 one, before the other targets' stub)
        text = text.replace(key, block(sync, marker, unique=key != "@SPIN@"))
    check(PARK_START in thread and PARK_END in thread, "host/hos_thread.c has no park ('%s')" % PARK_START.split("\n")[1])
    start = thread.index(PARK_START)
    return text.replace("@PARK@", thread[start:thread.index(PARK_END, start)] + "\n#endif")


# (name, the switches and mode, what the output must hold)
CV, PARK = "sleeps on Windows' condition variable", "sleeps on the park"
CASES = (("unset (Windows' condition variable)", {}, CV),
         ("HOS_CV_PARK=1", {"HOS_CV_PARK": "1"}, PARK),
         ("no spin first", {"T_SPIN_NS": "0"}, CV),
         ("HOS_CV_PARK=1, no spin first", {"HOS_CV_PARK": "1", "T_SPIN_NS": "0"}, PARK),
         ("HOS_CV_PARK=0", {"HOS_CV_PARK": "0"}, CV),
         ("HOS_EVENT_HANDOFF=1", {"HOS_EVENT_HANDOFF": "1"}, "handoff: two signals let two sleepers go"),
         ("HOS_EVENT_HANDOFF=1, HOS_CV_PARK=1", {"HOS_EVENT_HANDOFF": "1", "HOS_CV_PARK": "1"},
          "handoff: two signals let two sleepers go"),
         ("timed, unset", {"T_MODE": "timed"}, CV),
         ("timed, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "timed"}, PARK),
         ("policy, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "policy"}, PARK),
         ("policy, HOS_CV_PARK=1, no spin budget", {"HOS_CV_PARK": "1", "T_MODE": "policy", "T_SPIN_NS": "0"}, PARK),
         ("budget", {"T_MODE": "budget"}, "lookups"),
         ("budget, no spin budget", {"T_MODE": "budget", "T_SPIN_NS": "0"}, "lookups"),
         ("first callers, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "first"}, "the park on"),
         ("first callers, unset", {"T_MODE": "first"}, "the park off"),
         ("own alert, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "own"}, PARK),
         ("failing wait, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "fault_wait"}, PARK),
         ("failing alert, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "fault_alert"}, PARK),
         ("a wait failing for good, a woken timed wait, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "lasting"}, PARK),
         ("a wait failing for good, a timed wait woken past its deadline, HOS_CV_PARK=1",
          {"HOS_CV_PARK": "1", "T_MODE": "lasting_late"}, PARK),
         ("a wait that does not answer, HOS_CV_PARK=1", {"HOS_CV_PARK": "1", "T_MODE": "probe"}, CV))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", help="the C compiler (default: $CC, LONGSHOT_MINGW's clang, clang, gcc or cc)")
    a = p.parse_args()
    if sys.platform != "win32":
        print("skipped: the park is Windows'")
        return
    cc = compiler(a.cc)
    check(cc, "no C compiler: give --cc, set CC or LONGSHOT_MINGW")
    sync = (ROOT / "host" / "nn_os_sync.c").read_text(encoding="utf-8")
    thread = (ROOT / "host" / "hos_thread.c").read_text(encoding="utf-8")
    text = fixture(sync, thread)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "T_"))}
    failed = []

    with tempfile.TemporaryDirectory(prefix="event-park-") as tmp:
        def build(name, c_text):
            c, exe = Path(tmp) / (name + ".c"), Path(tmp) / (name + ".exe")
            c.write_text(c_text, encoding="utf-8")
            subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                            "-Wno-cast-function-type", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c), "-o", str(exe)],
                           check=True)
            return exe

        def run(exe, **changed):
            try:
                return subprocess.run([str(exe)], env=dict(env, **changed), capture_output=True, text=True, timeout=300)
            except subprocess.TimeoutExpired as e:
                return subprocess.CompletedProcess(e.cmd, 1, e.stdout or "", "FAIL: no exit in 300 s")

        exe = build("fixture", text)
        for name, changed, want in CASES:
            r = run(exe, **changed)
            out = " | ".join(r.stdout.strip().splitlines())
            if r.returncode != 0 or not r.stdout.strip().endswith("ok"):
                failed.append("%s: %s%s" % (name, out, (" | " + r.stderr.strip()) if r.stderr.strip() else ""))
            elif want not in r.stdout:
                failed.append("%s: the output does not say '%s': %s" % (name, want, out))
            if "T_MODE" not in changed and ("handoff: two signals" in r.stdout) != ("HOS_EVENT_HANDOFF" in changed):
                failed.append("%s: the hand-off's case ran without HOS_EVENT_HANDOFF=1, or not with it: %s" % (name, out))
            print("%s: %s%s" % (name, out, (" | " + r.stderr.strip()) if r.returncode else ""))
        controls = ((ALL, "hos_park_wake(&e->cv, 0);", "an event's signal waking one of several sleepers passes",
                     dict(HOS_CV_PARK="1")),
                    (DONE, "if (state != PARK_BLOCK) break;", "a sleep leaving at PARK_WOKEN passes the own-alert check",
                     dict(HOS_CV_PARK="1", T_MODE="own")),
                    (GIVE_UP, "if (give_up < 0) {", "a take of the alert that never gives up passes the wait failing "
                     "for good", dict(HOS_CV_PARK="1", T_MODE="lasting")),
                    (SETTLE, "int hos_park_settle(void) { return 1; }", "hos_park_settle saying no alert is pending passes "
                     "the wait failing for good", dict(HOS_CV_PARK="1", T_MODE="lasting")),
                    (MUTE, "if (1) {", "a park that goes on sending alerts passes the wait failing for good",
                     dict(HOS_CV_PARK="1", T_MODE="lasting")),
                    (GRANT, "g = h ? h->grants : 0; (void)me;",
                     "HOS_EVENT_HANDOFF=1 with waiters that never take a grant passes (park unset)",
                     dict(HOS_EVENT_HANDOFF="1")),
                    (GRANT, "g = h ? h->grants : 0; (void)me;",
                     "HOS_EVENT_HANDOFF=1 with waiters that never take a grant passes (HOS_CV_PARK=1)",
                     dict(HOS_EVENT_HANDOFF="1", HOS_CV_PARK="1")))
        for i, (old, new, what, changed) in enumerate(controls):
            if text.count(old) != 1:
                failed.append("control: '%s' is not in the fixture once" % old)
                continue
            r = run(build("control%d" % i, text.replace(old, new)), **changed)
            if r.returncode == 0 or "FAIL" not in r.stderr:
                failed.append("control: " + what)
            else:
                print("control fails as it should (%s): %s" % (what.split(" passes")[0], r.stderr.strip().splitlines()[-1]))
    check(not failed, "\n".join(failed))
    print("PASS: unset, events, semaphores and queues sleep on Windows' condition variable; HOS_CV_PARK=1, on the park, "
          "which times out, wakes oldest first, loses no wake (events, semaphore, queue) and leaves no alert for a thread; "
          "an event's signal wakes one sleeper when one sleeps, all of them otherwise (a manual-clear one all), either way; "
          "a timed semaphore acquire and a timed queue peek end at their deadline or take what races them, either way; "
          "a first sleep after the caller's spin blocks without a pause; the spin budget is read once; the park is set "
          "up once by simultaneous first callers; a sleep ends only at its own wake's alert, and with a failing wait or "
          "alert, also one failing for good (its alert then left only where hos_park_settle says so); HOS_EVENT_HANDOFF=1 "
          "lets one sleeper go a signal, either way; the controls fail")


if __name__ == "__main__":
    main()
