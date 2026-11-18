"""(longshot) host/nn_os_sync.c compiled whole and driven from many host threads (the wiki's CPU rework plan, milestone C3:
the linked sync check, before anything in the sync core is reworked).

The other sync checks cut one function out of the file by its text. This compiles the whole file, with stand-ins only for
the host functions it calls from outside it (the clock, logging, the thread's identity and name, the chain notes, the
virtual-core checkpoint, the system events), and calls the replaced SDK functions (imp_<mangled name>(Ctx *), as the lifted
code does) from host threads on objects in a small guest window at the build's own guest base. Each case has one right
answer, whatever the order the threads ran in:
  - a mutex: 8 threads x 20,000 lock, increment a plain counter, unlock: the count is exact;
  - a condition variable: 4 producers and 4 consumers pass 40,000 items through a guarded count, each signal under the mutex;
    every item is taken once and nobody is left waiting;
  - events: a manual-clear event set once wakes all 6 waiters; an auto-clear event set 6 times lets exactly 6 waits through;
  - a semaphore of 3: 8 threads x 2,000 acquire and release, never more than 3 inside at once;
  - a message queue of 16: 4 senders x 5,000 messages to 4 receivers, every message received once; then to one receiver,
    each sender's messages in the order sent.
A deadlock or a lost wake is a timeout (20 s), not a hang. --teeth also builds a copy of the file with each break in
BREAKS (a mutex that lets two in, an event that wakes one, ...) and expects every one to fail.

Windows only for now: on Linux the file's <windows.h> is host/posix's shim, which is not built here.

    python -I -B tests/test_sync_linked.py [--cc clang] [--teeth]
"""
import argparse
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
RUN_ALL_ARGS = ["--cc", "{cxx}"]
RUN_ALL_SKIP = {"linux": "host/nn_os_sync.c's <windows.h> is host/posix's shim there, which this check does not build"}

MUTEX_INIT = "_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi"
MUTEX_LOCK = "_ZN2nn2os9LockMutexEPNS0_9MutexTypeE"
MUTEX_UNLOCK = "_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE"
CV_INIT = "_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE"
CV_SIGNAL = "_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE"
CV_WAIT = "_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE"
EV_INIT = "_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE"
EV_SIGNAL = "_ZN2nn2os11SignalEventEPNS0_9EventTypeE"
EV_WAIT = "_ZN2nn2os9WaitEventEPNS0_9EventTypeE"
SEM_INIT = "_ZN2nn2os19InitializeSemaphoreEPNS0_13SemaphoreTypeEii"
SEM_ACQUIRE = "_ZN2nn2os16AcquireSemaphoreEPNS0_13SemaphoreTypeE"
SEM_RELEASE = "_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeE"
MQ_INIT = "_ZN2nn2os22InitializeMessageQueueEPNS0_16MessageQueueTypeEPmm"
MQ_SEND = "_ZN2nn2os16SendMessageQueueEPNS0_16MessageQueueTypeEm"
MQ_RECV = "_ZN2nn2os19ReceiveMessageQueueEPmPNS0_16MessageQueueTypeE"
NAMES = [MUTEX_INIT, MUTEX_LOCK, MUTEX_UNLOCK, CV_INIT, CV_SIGNAL, CV_WAIT, EV_INIT, EV_SIGNAL, EV_WAIT, SEM_INIT,
         SEM_ACQUIRE, SEM_RELEASE, MQ_INIT, MQ_SEND, MQ_RECV]

HARNESS = r"""
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include "a64.h"
typedef struct HosThread HosThread;
%(decls)s
/* ---- the stand-ins: what nn_os_sync.c calls from outside it ---- */
static __thread int me;
HosThread *hos_self(void) { return (HosThread *)&me; }
const char *hos_thread_name(HosThread *t) { (void)t; return "check"; }
int64_t hos_now_ns(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
                           return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart); }
void hos_log(const char *fmt, ...) { (void)fmt; }
void hos_fatal(Ctx *c, const char *fmt, ...) { (void)c; va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); fputc('\n', stderr); exit(3); }
int hos_chain_on;
void hos_chain_note(int kind, uint64_t key, uint64_t lr) { (void)kind; (void)key; (void)lr; }
void hos_vcore_checkpoint(void) {}
int64_t hos_spin_ns(void) { return 0; }
void hos_sleep_ns(int64_t ns) { Sleep((DWORD)(ns / 1000000)); }
int hos_cv_sleep(void *cv, void *lk, unsigned ms) { return SleepConditionVariableSRW((CONDITION_VARIABLE *)cv, (SRWLOCK *)lk, ms, 0); }
int hos_hle_stats;
void hos_hle_counted(void *h, void (*fn)(Ctx *), Ctx *c) { (void)h; fn(c); }

/* ---- the guest window: a few pages at the build's guest base, the objects at small guest addresses ---- */
#define G(a) ((uint64_t)(a))
static void call(void (*fn)(Ctx *), uint64_t a0, uint64_t a1, uint64_t a2) { Ctx c = {0}; c.x[0] = a0; c.x[1] = a1; c.x[2] = a2; fn(&c); }
#define MUTEX G(0x10000)
#define CV    G(0x10100)
#define EVM   G(0x10200)
#define EVA   G(0x10300)
#define SEM   G(0x10400)
#define SEMM  G(0x10500)
#define MQ    G(0x10600)
#define MQBUF G(0x11000)
#define RECV  G(0x12000)   /* (a receiver's slot: RECV + 8 * its index) */

static volatile long counter, items, taken, inside, most, done_recv, passed;
static long sent_seen[4];
static unsigned char seen[4][5000];
static int order_bad, one_receiver;

static DWORD WINAPI mutex_worker(void *p) { (void)p;
    for (int i = 0; i < 20000; i++) { call(%(MUTEX_LOCK)s, MUTEX, 0, 0); counter++; call(%(MUTEX_UNLOCK)s, MUTEX, 0, 0); } return 0; }
static DWORD WINAPI producer(void *p) { (void)p;
    for (int i = 0; i < 10000; i++) { call(%(MUTEX_LOCK)s, MUTEX, 0, 0); items++; call(%(CV_SIGNAL)s, CV, 0, 0); call(%(MUTEX_UNLOCK)s, MUTEX, 0, 0); } return 0; }
static DWORD WINAPI consumer(void *p) { (void)p;
    for (int i = 0; i < 10000; i++) { call(%(MUTEX_LOCK)s, MUTEX, 0, 0); while (!items) call(%(CV_WAIT)s, CV, MUTEX, 0);
        items--; taken++; call(%(MUTEX_UNLOCK)s, MUTEX, 0, 0); } return 0; }
static DWORD WINAPI ev_waiter(void *p) { call(%(EV_WAIT)s, (uint64_t)(uintptr_t)p, 0, 0); InterlockedIncrement(&passed); return 0; }
static DWORD WINAPI sem_worker(void *p) { (void)p;
    for (int i = 0; i < 2000; i++) { call(%(SEM_ACQUIRE)s, SEM, 0, 0); long n = InterlockedIncrement(&inside);
        call(%(MUTEX_LOCK)s, SEMM, 0, 0); if (n > most) most = n; call(%(MUTEX_UNLOCK)s, SEMM, 0, 0);
        InterlockedDecrement(&inside); call(%(SEM_RELEASE)s, SEM, 0, 0); } return 0; }
static DWORD WINAPI sender(void *p) { uint64_t s = (uint64_t)(uintptr_t)p;
    for (uint64_t i = 0; i < 5000; i++) call(%(MQ_SEND)s, MQ, (s << 32) | i, 0); return 0; }
static DWORD WINAPI receiver(void *p) { uint64_t slot = RECV + 8 * (uint64_t)(uintptr_t)p;
    for (int i = 0; i < 5000; i++) { call(%(MQ_RECV)s, slot, MQ, 0); uint64_t m = *(uint64_t *)A64_PTR(slot);
        int s = (int)(m >> 32); long seq = (long)(m & 0xffffffff);
        call(%(MUTEX_LOCK)s, SEMM, 0, 0);
        if (s < 0 || s > 3 || seq >= 5000 || seen[s][seq]) order_bad = 1; else seen[s][seq] = 1;
        if (one_receiver) { if (seq != sent_seen[s & 3]) order_bad = 1; sent_seen[s & 3]++; }
        call(%(MUTEX_UNLOCK)s, SEMM, 0, 0);
        InterlockedIncrement(&done_recv); } return 0; }
static DWORD WINAPI receiver_all(void *p) { (void)p; for (int i = 0; i < 4; i++) receiver((void *)(uintptr_t)i); return 0; }

static int run(const char *name, LPTHREAD_START_ROUTINE fn, int n, void *(*arg)(int)) {
    HANDLE h[16];
    for (int i = 0; i < n; i++) h[i] = CreateThread(NULL, 0, fn, arg ? arg(i) : NULL, 0, NULL);
    DWORD r = WaitForMultipleObjects((DWORD)n, h, TRUE, 20000);
    for (int i = 0; i < n; i++) CloseHandle(h[i]);
    if (r == WAIT_TIMEOUT) { printf("FAIL %%s: timed out (a deadlock or a lost wake)\n", name); return 1; }
    return 0;
}
static void *as_index(int i) { return (void *)(uintptr_t)i; }
static void *ev_manual(int i) { (void)i; return (void *)(uintptr_t)EVM; }
static void *ev_auto(int i) { (void)i; return (void *)(uintptr_t)EVA; }

int main(void) {
    if (!VirtualAlloc((void *)A64_PTR(0x10000), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
        printf("FAIL the guest window at %%p could not be mapped\n", (void *)A64_PTR(0x10000)); return 2; }
    int bad = 0;
    call(%(MUTEX_INIT)s, MUTEX, 0, 0);
    call(%(MUTEX_INIT)s, SEMM, 0, 0);
    bad |= run("mutex", mutex_worker, 8, NULL);
    if (counter != 8 * 20000) { printf("FAIL mutex: %%ld increments, not %%d\n", counter, 8 * 20000); bad = 1; }
    call(%(CV_INIT)s, CV, 0, 0);
    HANDLE pc[8];
    for (int i = 0; i < 4; i++) pc[i] = CreateThread(NULL, 0, consumer, NULL, 0, NULL);
    for (int i = 4; i < 8; i++) pc[i] = CreateThread(NULL, 0, producer, NULL, 0, NULL);
    if (WaitForMultipleObjects(8, pc, TRUE, 20000) == WAIT_TIMEOUT) { printf("FAIL condition variable: timed out (a lost wake)\n"); bad = 1; }
    if (taken != 40000 || items != 0) { printf("FAIL condition variable: %%ld taken, %%ld left\n", taken, items); bad = 1; }
    call(%(EV_INIT)s, EVM, 0, 0);   /* (not signaled; EventClearMode 0: manual clear) */
    HANDLE w[6];
    for (int i = 0; i < 6; i++) w[i] = CreateThread(NULL, 0, ev_waiter, ev_manual(i), 0, NULL);
    Sleep(100);
    call(%(EV_SIGNAL)s, EVM, 0, 0);
    if (WaitForMultipleObjects(6, w, TRUE, 20000) == WAIT_TIMEOUT || passed != 6) { printf("FAIL manual event: %%ld of 6 waiters woke\n", passed); bad = 1; }
    passed = 0;
    call(%(EV_INIT)s, EVA, 0, 1);   /* (EventClearMode 1: auto clear) */
    for (int i = 0; i < 6; i++) w[i] = CreateThread(NULL, 0, ev_waiter, ev_auto(i), 0, NULL);
    Sleep(100);
    for (int i = 0; i < 6; i++) {   /* (one signal, one waiter through, and no second: then the next signal) */
        call(%(EV_SIGNAL)s, EVA, 0, 0);
        for (int t = 0; t < 4000 && passed < i + 1; t++) Sleep(5);
        Sleep(30);
        if (passed != i + 1) { printf("FAIL auto event: signal %%d let %%ld waits through in all, not %%d\n", i + 1, passed, i + 1); bad = 1; break; }
    }
    if (WaitForMultipleObjects(6, w, TRUE, 20000) == WAIT_TIMEOUT || passed != 6) { printf("FAIL auto event: %%ld of 6 waits passed\n", passed); bad = 1; }
    call(%(SEM_INIT)s, SEM, 3, 3);
    bad |= run("semaphore", sem_worker, 8, NULL);
    if (most > 3) { printf("FAIL semaphore: %%ld inside at once, more than 3\n", most); bad = 1; }
    for (int pass = 0; pass < 2; pass++) {   /* (four receivers: each message once; then one: each sender's order too) */
        const char *how = pass ? "one receiver" : "four receivers";
        call(%(MQ_INIT)s, MQ, MQBUF, 16);
        memset(seen, 0, sizeof seen); memset(sent_seen, 0, sizeof sent_seen); done_recv = 0; order_bad = 0; one_receiver = pass;
        HANDLE q[8]; int nq = 0;
        if (pass) q[nq++] = CreateThread(NULL, 0, receiver_all, NULL, 0, NULL);
        else for (int i = 0; i < 4; i++) q[nq++] = CreateThread(NULL, 0, receiver, as_index(i), 0, NULL);
        for (int i = 0; i < 4; i++) q[nq++] = CreateThread(NULL, 0, sender, as_index(i), 0, NULL);
        if (WaitForMultipleObjects((DWORD)nq, q, TRUE, 20000) == WAIT_TIMEOUT) { printf("FAIL message queue (%%s): timed out\n", how); bad = 1; }
        if (done_recv != 20000 || order_bad) { printf("FAIL message queue (%%s): %%ld of 20000 received, %%s\n", how, done_recv,
            order_bad ? "one twice, lost or out of its sender's order" : "each once"); bad = 1; }
        for (int i = 0; i < nq; i++) CloseHandle(q[i]);
    }
    printf(bad ? "FAIL\n" : "ok\n");
    return bad;
}
"""


# --teeth: each of these breaks in a copy of nn_os_sync.c must make the check fail (a line of the source, what replaces it)
BREAKS = {
    "a mutex lets a second thread in": ("    spin_until_free(m);\n    if (mutex_take(m, self))", "    spin_until_free(m);\n    if (1)"),
    "an event wakes one waiter": ("    WakeAllConditionVariable(&e->cv);\n    poke_multiwait(e);",
                                  "    WakeConditionVariable(&e->cv);\n    poke_multiwait(e);"),
    "a semaphore lets a fourth in": ("    while (s->sem <= 0) hos_cv_sleep(&s->cv, &s->lk, INFINITE);",
                                     "    while (s->sem < 0) hos_cv_sleep(&s->cv, &s->lk, INFINITE);"),
    "a queue puts a message one slot on": ("        q->q[(q->qhead + q->qlen) % q->qcap] = v;",
                                           "        q->q[(q->qhead + q->qlen + 1) % q->qcap] = v;"),
}


def build_and_run(cc, src, d):
    import rtgen
    rt64 = os.path.join(d, "rt64")
    if not os.path.isdir(rt64):
        rtgen.write(rt64)
    gen = os.path.join(d, "gen")
    os.makedirs(gen, exist_ok=True)
    for name in ("a64_suyu.h", "a64_fpx.h"):
        open(os.path.join(gen, name), "w").close()
    decls = "\n".join("void imp_%s(Ctx *c);" % n for n in NAMES)
    subs = dict(decls=decls, **{k: "imp_" + v for k, v in globals().items() if k.isupper() and isinstance(v, str) and v in NAMES})
    harness = os.path.join(d, "harness.c")
    with open(harness, "w", encoding="utf-8") as f:
        f.write(HARNESS % subs)
    exe = os.path.join(d, "sync.exe")
    cmd = [cc, "-std=gnu11", "-O1", "-w", "-DA64_WRITE_TRACK", "-I", rt64, "-I", gen,
           "-I", os.path.join(ROOT, "third_party", "a64-kit", "rt"), "-I", os.path.join(ROOT, "host"),
           "-I", os.path.join(ROOT, "nx2", "rt"), src, harness, "-o", exe]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("sync linked: the build failed:\n" + (r.stderr or r.stdout)[-4000:])
    try:
        r = subprocess.run([exe], capture_output=True, text=True, timeout=180)
    except subprocess.TimeoutExpired:
        return 1, "timed out"
    return r.returncode, (r.stdout.strip() + ("\n" + r.stderr.strip() if r.stderr.strip() else "")).strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--teeth", action="store_true", help="also check that each break in BREAKS fails")
    a = ap.parse_args()
    cc = a.cc.replace("clang++", "clang")
    src = os.path.join(ROOT, "host", "nn_os_sync.c")
    with tempfile.TemporaryDirectory(prefix="sync-linked-") as d:
        rc, out = build_and_run(cc, src, d)
        print(out)
        if rc:
            raise SystemExit("sync linked: FAIL")
        if a.teeth:
            text = open(src, encoding="utf-8").read()
            for what, (line, broken) in BREAKS.items():
                if text.count(line) != 1:
                    raise SystemExit("sync linked: the break %r no longer matches host/nn_os_sync.c once" % what)
                bsrc = os.path.join(d, "nn_os_sync.c")
                with open(bsrc, "w", encoding="utf-8") as f:
                    f.write(text.replace(line, broken))
                rc, out = build_and_run(cc, bsrc, d)
                if not rc:
                    raise SystemExit("sync linked: no teeth: with %s the check passes" % what)
                print("teeth: %s -> %s" % (what, out.splitlines()[0] if out else "failed"))
    print("sync linked: ok")


if __name__ == "__main__":
    main()
