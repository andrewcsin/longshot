"""The guest's events, semaphores and message queues on the park (HOS_CV_PARK=1, experiment, off): after their own spin
they block at once with NtWaitForAlertByThreadId instead of spinning again inside Windows' condition variable; an
event's signal wakes one sleeper when one sleeps and all of them otherwise (event_signal's rule, on the park too).

The fixture runs the real code on Windows threads: from host/hos_thread.c the park (park_on, park_sleep, hos_park_wake,
hos_park_sleep), from host/nn_os_sync.c the object, spin_until_set, wait_until, event_peek, event_signal, event_wait, the
semaphore and the message queue. The virtual cores are left out (hos_vcore_away counts the sleeps). Checked, each unset
(Windows' condition variable, the default), with HOS_CV_PARK=1, and both with no spin before the sleeps:
- the switch: unset or 0, the sleeps are Windows' condition variable's; HOS_CV_PARK=1, the park's.
- the park itself: a sleep nobody wakes times out (FALSE, ERROR_TIMEOUT, the time asked) and leaves the list empty;
  a wake of one takes the sleepers oldest first; a sleep that has spun blocks and is woken with one alert.
- an auto-clear event: 20,000 signals, each taken by one of 4 waiters before the next; none is lost (a wait for the take
  that ends in 5 s fails).
- a manual-clear event: 2,000 rounds of 4 sleepers, each round's one signal wakes them all.
- timed waits (20-200 us) racing the signals: every signal taken, the list empty once they are done.
- a semaphore (2 releasers, 3 acquirers) and a message queue of 2 (3 senders that block when it is full, 2 receivers):
  nothing lost or made up.
- HOS_CV_PARK=1: no alert is left for a thread by a wake of one of its park sleeps (asked before and after every sleep:
  a wait for an alert that returns at once). Windows' WaitOnAddress returns at the first alert its thread gets, its
  wait block still on the address's list, and the next wake of that address reads the block where the thread's stack
  has moved on: the game's job barriers wait that way on the same threads (host/oot_barrier.c).
Controls that must fail (HOS_CV_PARK=1): an event's signal that wakes one of several sleepers, and a park wake that
makes no alert.

python -I -B tests/test_event_park.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"linux": "the park is Windows' (NtWaitForAlertByThreadId); host/posix keeps its condition variable"}

ROOT = Path(__file__).resolve().parents[1]
SYNC = {"@OBJ@": "typedef struct Obj {", "@SPINBEGIN@": "static int spin_begin(Obj *o, int *misses) {",
        "@SPINEND@": "static void spin_end(Obj *o, int misses, int ok) {",
        "@SPIN@": "static int spin_until_set(Obj *o, volatile int *flag) {",
        "@UNTIL@": "static int wait_until(Obj *o, int64_t deadline, int park) {",
        "@PEEK@": "static int event_peek(Obj *e) {",
        "@SIGNAL@": "static void event_signal(Obj *e) {",
        "@WAIT@": "static int event_wait(Obj *e, int64_t timeout_ns, int try_only) {",
        "@SACQ@": "static void sema_acquire(Obj *s) {", "@SREL@": "static void sema_release(Obj *s, int n) {",
        "@QPUT@": "static int queue_put(Obj *q, uint64_t v, int jam, int try_only) {",
        "@QGET@": "static int queue_get_impl(Obj *q, uint64_t *out, int take, int64_t timeout_ns, int observe_idle) {",
        "@QGETW@": "static int queue_get(Obj *q, uint64_t *out, int take, int64_t timeout_ns) {"}
PARK_START = "#if defined(_WIN32) && !defined(__EMSCRIPTEN__)\ntypedef struct Parked {"
PARK_END = "\n#else\nvoid hos_park_wake("
ALERT = "park_alert((HANDLE)(uintptr_t)tid);"
ALL = "hos_park_wake(&e->cv, __atomic_load_n(&e->mwait, __ATOMIC_RELAXED) != 1);"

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
typedef struct HosThread HosThread;
static int64_t hos_now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}
static int64_t spin_ns;
static int64_t hos_spin_ns(void) { return spin_ns; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
static volatile LONG sleeps;   /* (each hos_cv_sleep and hos_park_sleep gives its core up once: a sleep) */
static int hos_vcore_away(void) { InterlockedIncrement(&sleeps); return 0; }
static void hos_vcore_back(void) {}
int hos_cv_sleep(void *cv, void *lk, unsigned ms) {
    hos_vcore_away();
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)cv, (PSRWLOCK)lk, ms, 0);
}
static volatile LONG alerts;
@PARK@
/* (an alert still pending for this thread: a wake of one of its earlier park sleeps sent it after the sleep had gone on.
   Windows' next wait for an alert on the thread, a WaitOnAddress, takes it for its own) */
static volatile LONG alerts_left;
static void alert_left(void) {
    LARGE_INTEGER now;
    now.QuadPart = 0;
    while (park_on() && park_wait((void *)&alerts_left, &now) != 0x102 /* STATUS_TIMEOUT */) InterlockedIncrement(&alerts_left);
}
static int probed_park_sleep(void *cv, void *lk, unsigned ms, int spun) {
    alert_left();
    const int r = hos_park_sleep(cv, lk, ms, spun);
    alert_left();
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
@PEEK@
@SIGNAL@
@WAIT@
@SACQ@
@SREL@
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
static ParkAlertFn real_alert;
static LONG NTAPI counted_alert(HANDLE t) { InterlockedIncrement(&alerts); return real_alert(t); }
static void counting_alerts(void) {   /* (after park_on, before any thread parks: the wakes' alerts counted) */
    if (parked() && !real_alert) real_alert = park_alert, park_alert = counted_alert;
}
static void wait_for(volatile LONG *v, LONG want, const char *what) {   /* (a lost wake: 5 s without it) */
    const int64_t end = hos_now_ns() + 5000000000LL;
    while (__atomic_load_n(v, __ATOMIC_SEQ_CST) < want) {
        if (hos_now_ns() > end) { fprintf(stderr, "FAIL: %s (%ld of %ld)\n", what, (long)*v, (long)want); fflush(stderr); ExitProcess(1); }
        _mm_pause();
    }
}
static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }
static void busy_ns(int64_t ns) { const int64_t end = hos_now_ns() + ns; while (hos_now_ns() < end) _mm_pause(); }
static Obj *fresh_obj(void) {
    Obj *o = (Obj *)calloc(1, sizeof *o);
    InitializeSRWLock(&o->lk);
    InitializeConditionVariable(&o->cv);
    return o;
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
        const LONG s0 = sleeps;
        h[i] = CreateThread(NULL, 0, fifo_sleeper, (void *)(intptr_t)i, 0, NULL);
        wait_for(&sleeps, s0 + 1, "a sleeper starts");
        AcquireSRWLockExclusive(&plk);
        ReleaseSRWLockExclusive(&plk);
    }
    if (parked()) CHECK(list_len(&pcv) == 4);
    for (int i = 0; i < 4; i++) {
        hos_park_wake(&pcv, 0);
        wait_for(&norder, i + 1, "a wake of one wakes one");
    }
    WaitForMultipleObjects(4, h, TRUE, INFINITE);
    if (parked()) for (int i = 0; i < 4; i++) CHECK(order[i] == i);
    printf("wake-one order %ld %ld %ld %ld\n", (long)order[0], (long)order[1], (long)order[2], (long)order[3]);
    if (parked()) {   /* (a sleep that spun blocks at once: its wake is one alert) */
        norder = 0;
        const LONG a0 = alerts;
        h[0] = CreateThread(NULL, 0, fifo_sleeper, (void *)(intptr_t)7, 0, NULL);
        for (;;) {
            AcquireSRWLockExclusive(park_stripe(&pcv));
            Parked *p = (Parked *)pcv.Ptr;
            const int blocked = p && __atomic_load_n(&p->state, __ATOMIC_SEQ_CST) == PARK_BLOCK;
            ReleaseSRWLockExclusive(park_stripe(&pcv));
            if (blocked) break;
            Sleep(1);
        }
        hos_park_wake(&pcv, 1);
        wait_for(&norder, 1, "a blocked sleeper wakes");
        WaitForSingleObject(h[0], INFINITE);
        CHECK(alerts - a0 == 1);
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
static void release_all(HANDLE *h, int n) {   /* (stop set: the waiters still asleep are let out) */
    __atomic_store_n(&stop, 1, __ATOMIC_SEQ_CST);
    while (WaitForMultipleObjects(n, h, TRUE, 1) == WAIT_TIMEOUT) {
        AcquireSRWLockExclusive(&ev->lk);
        ev->signaled = 1;
        ReleaseSRWLockExclusive(&ev->lk);
        hos_park_wake(&ev->cv, 1);
    }
}
static void test_auto(int is_timed) {
    ev = fresh_obj();
    ev->autoclear = 1;
    timed = is_timed, taken = 0, stop = 0, out_n = 0;
    HANDLE h[WAITERS];
    for (int i = 0; i < WAITERS; i++) h[i] = CreateThread(NULL, 0, ev_waiter, (void *)(intptr_t)i, 0, NULL);
    const int signals = is_timed ? 5000 : 20000;
    uint32_t s = 12345;
    Sleep(5);
    const LONG s0 = sleeps;
    for (int k = 0; k < signals; k++) {
        event_signal(ev);
        wait_for(&taken, k + 1, "an auto-clear event's signal is taken");
        if (rnd(&s) % 4 == 0) busy_ns(rnd(&s) % 30000);
    }
    const LONG slept = sleeps - s0;
    release_all(h, WAITERS);
    if (parked()) CHECK(ev->cv.Ptr == NULL);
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
    for (int i = 0; i < WAITERS; i++) h[i] = CreateThread(NULL, 0, man_waiter, NULL, 0, NULL);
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
        ev->signaled = 0;
        ReleaseSRWLockExclusive(&ev->lk);
        __atomic_add_fetch(&round_no, 1, __ATOMIC_SEQ_CST);   /* (after the clear: the next take is the next round's) */
    }
    release_all(h, WAITERS);
    printf("manual-clear: 2000 rounds of %d\n", WAITERS);
}

/* ---- a semaphore and a message queue ---- */
static Obj *so;
static volatile LONG got_n;
static volatile LONG64 got_sum;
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
        InterlockedAdd64(&got_sum, (LONG64)v);
        InterlockedIncrement(&got_n);
    }
    return 0;
}
static void test_sema_queue(void) {
    so = fresh_obj();
    got_n = 0;
    HANDLE h[5];
    for (int i = 0; i < 2; i++) h[i] = CreateThread(NULL, 0, sema_giver, NULL, 0, NULL);
    for (int i = 2; i < 5; i++) h[i] = CreateThread(NULL, 0, sema_taker, NULL, 0, NULL);
    CHECK(WaitForMultipleObjects(5, h, TRUE, 30000) == WAIT_OBJECT_0);
    CHECK(got_n == 60000 && so->sem == 0);
    if (parked()) CHECK(so->cv.Ptr == NULL);
    so = fresh_obj();
    so->qcap = 2;
    so->q = (uint64_t *)calloc(2, 8);
    got_n = 0, got_sum = 0;
    for (int i = 0; i < 3; i++) h[i] = CreateThread(NULL, 0, q_sender, (void *)(intptr_t)(i + 1), 0, NULL);
    for (int i = 3; i < 5; i++) h[i] = CreateThread(NULL, 0, q_receiver, NULL, 0, NULL);
    CHECK(WaitForMultipleObjects(5, h, TRUE, 30000) == WAIT_OBJECT_0);
    const LONG64 want = (1 + 2 + 3) * 100000LL * 20000 + 3LL * 20000 * 20001 / 2;
    CHECK(got_n == 60000 && got_sum == want && so->qlen == 0);
    if (parked()) CHECK(so->cv.Ptr == NULL);
    printf("semaphore and queue: 60000 each\n");
}
static DWORD WINAPI run(void *a) {
    (void)a;
    counting_alerts();
    printf("sleeps on %s\n", parked() ? "the park" : "Windows' condition variable");
    test_park();
    test_auto(0);
    test_manual();
    test_auto(1);
    test_sema_queue();
    if (alerts_left) {
        fprintf(stderr, "FAIL: %ld alerts were left for a thread by a wake of an earlier park sleep\n", (long)alerts_left);
        fflush(stderr);
        ExitProcess(1);
    }
    return 0;
}
int main(void) {
    const char *s = getenv("T_SPIN_NS");
    spin_ns = s ? atoll(s) : 5000;
    HANDLE h = CreateThread(NULL, 0, run, NULL, 0, NULL);
    if (WaitForSingleObject(h, 240000) != WAIT_OBJECT_0) { fprintf(stderr, "FAIL: stalled\n"); return 1; }
    puts("ok");
    return 0;
}
'''


def block(source, marker):
    start = source.index(marker)
    return source[start:start + re.search(r"^}.*$", source[start:], re.M).end()]


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def fixture(sync, thread):
    """The fixture's C for these two sources"""
    vars_at = sync.index("#include <emmintrin.h>\n") + len("#include <emmintrin.h>\n")   # (spin_begin's statics)
    text = FIXTURE.replace("@SPINVARS@", sync[vars_at:sync.index("static int spin_begin(", vars_at)])
    for key, marker in SYNC.items():
        check(marker in sync, "host/nn_os_sync.c has no '%s'" % marker)
        text = text.replace(key, block(sync, marker))
    check(PARK_START in thread and PARK_END in thread, "host/hos_thread.c has no park ('%s')" % PARK_START.split("\n")[1])
    start = thread.index(PARK_START)
    return text.replace("@PARK@", thread[start:thread.index(PARK_END, start)] + "\n#endif")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if sys.platform != "win32":
        print("skipped: the park is Windows'")
        return
    sync = (ROOT / "host" / "nn_os_sync.c").read_text(encoding="utf-8")
    thread = (ROOT / "host" / "hos_thread.c").read_text(encoding="utf-8")
    text = fixture(sync, thread)
    check(text.count(ALERT) == 1 and text.count(ALL) == 1, "the wake's alert or event_signal's choice of wake moved")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "T_"))}

    with tempfile.TemporaryDirectory(prefix="event-park-") as tmp:
        def build(name, c_text):
            c, exe = Path(tmp) / (name + ".c"), Path(tmp) / (name + ".exe")
            c.write_text(c_text, encoding="utf-8")
            subprocess.run([a.cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                            "-Wno-cast-function-type", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c), "-o", str(exe)],
                           check=True)
            return exe

        def run(exe, **changed):
            return subprocess.run([str(exe)], env=dict(env, **changed), capture_output=True, text=True, timeout=300)

        exe = build("fixture", text)
        cv, park = "sleeps on Windows' condition variable", "sleeps on the park"
        for name, changed, sleeps in (("unset (Windows' condition variable)", {}, cv),
                                      ("HOS_CV_PARK=1", {"HOS_CV_PARK": "1"}, park),
                                      ("no spin first", {"T_SPIN_NS": "0"}, cv),
                                      ("HOS_CV_PARK=1, no spin first", {"HOS_CV_PARK": "1", "T_SPIN_NS": "0"}, park),
                                      ("HOS_CV_PARK=0", {"HOS_CV_PARK": "0"}, cv)):
            r = run(exe, **changed)
            check(r.returncode == 0 and r.stdout.strip().endswith("ok"), "%s:\n%s%s" % (name, r.stdout, r.stderr))
            check(sleeps in r.stdout, "%s: the sleeps are not as the switch says (want '%s'):\n%s" % (name, sleeps, r.stdout))
            print("%s: %s" % (name, " | ".join(r.stdout.strip().splitlines())))
        r = run(build("wake-one-manual", text.replace(ALL, "hos_park_wake(&e->cv, 0);")), HOS_CV_PARK="1")
        check(r.returncode != 0 and "FAIL" in r.stderr, "an event's signal waking one of several sleepers passes")
        r = run(build("no-alert", text.replace(ALERT, "(void)tid;")), HOS_CV_PARK="1", T_SPIN_NS="0")
        check(r.returncode != 0 and "FAIL" in r.stderr, "a park wake without its alert passes")
    print("PASS: unset, events, semaphores and queues sleep on Windows' condition variable; HOS_CV_PARK=1, on the park, "
          "which times out, wakes oldest first, loses no wake (events, semaphore, queue) and leaves no alert for a thread; "
          "an event's signal wakes one sleeper when one sleeps, all of them otherwise (a manual-clear one all), either way; "
          "the controls fail")


if __name__ == "__main__":
    main()
