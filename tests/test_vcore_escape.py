"""A guest thread that escaped a long wait for a virtual core (host/hos_thread.c vc_acquire: it runs without one) takes a
core again after its next block, like every other thread (issue 1929). The actual HosThread, hos_thread_core and the whole
virtual-core block (from vc_lock to hos_cv_sleep) are compiled with a single-threaded harness: a clock the waits advance,
no-op locks, a log that counts escapes. Before, hos_vcore_away answered 0 for the escaped thread (it held no core to give
up), so its `if (away) hos_vcore_back();` never ran and the thread kept running with no core, and with the core number of
a core another thread held, for the rest of its life. A hos_vcore_back without its away (a thread's start) ends an escape
too: a flag left up while the thread holds a core would make an inner block's away answer 1 and take a core in the
middle of the outer block.

A waiter that only waits because better threads keep the core it is pinned to (they take it in turns at every block, or
one runs on and never blocks) is starved, not deadlocked, and must not escape (issue 262): after HOS_VCORE_STARVE_US (1 s)
it goes before every other waiter at the next release of its core and asks the holder to give the core up, whatever the
holder's priority, so its wait ends in a grant. The same fixture with HOS_VCORE_STARVE_US=0 (the old rule) escapes after
2 s in both cases. Before the starved time nothing changes: the better waiter still gets the core first.

The NVN call sites that give the core up around a wait (host/nvn_native.c nvnSyncWait, nvnWindowAcquireTexture, with
nn_vi.c's pacing and hos_thread.c's sleep_away), cut from the sources and run on the same fixture, once for each value of
HOS_NVN_NO_IDLE_AWAY (unset, 0, off: off; 1, yes: on), each in a process of its own with the variable set or cleared:
- an escaped thread's acquire with nothing to sleep for, and its zero-timeout poll of a fence not reached, take the free
  core after them (the switch must not skip the escape's recovery); inside an outer block neither takes one;
- a fence reached between the poll's two probes is CONDITION_SATISFIED; a missed poll gives the core up around its second
  probe (the renderer's probe can flush and take locks) and takes it again;
- holding a core, an acquire with nothing to sleep for keeps it with the switch (no scheduler lock), gives it up and takes
  it again without; the 5 s "vcores:" line counts it as an unpaced acquire that kept its core with the switch (1), not
  without (0), and counts no escaped thread's acquire and no paced one;
- a paced acquire whose core another thread takes meanwhile counts its pacing sleep alone (hos_acquire_slept_ns: 5 ms),
  not its wait for a core after it, and sleeps to the pacing's deadline;
- main's path (nn_vi.c hos_vi_native_acquire: the switch unset, or a thread with no core) reads the clock once for a
  paced acquire, as before the switch (the kept-core branch alone checks the deadline before its handoff);
- the switch is read once: set the other way after the first call, nothing changes.

python -I -B tests/test_vcore_escape.py [--cxx COMPILER]   (--cxx, else $CXX, else LONGSHOT_MINGW's clang++, else clang++,
g++ or c++ on PATH)
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block as cut, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")


def block(source, marker):   # (a struct's block with its ';')
    text = cut(source, marker)
    rest = source[source.index(text) + len(text):]
    return text + (";" if rest[:1] == ";" else "")


def compiler(given):
    """--cxx, then $CXX, then the configured llvm-mingw's clang++ (LONGSHOT_MINGW), then a C++ compiler on PATH"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or (c if os.path.isfile(c) else None)
    mingw = os.environ.get("LONGSHOT_MINGW")
    if mingw:
        c = os.path.join(mingw, "bin", "clang++.exe" if os.name == "nt" else "clang++")
        if os.path.isfile(c):
            return c
    for n in ("clang++", "g++", "c++"):
        if shutil.which(n):
            return shutil.which(n)
    return None


HARNESS = r"""
#define _CRT_SECURE_NO_WARNINGS   /* (the vcore block reads its switches with getenv: the MSVC CRT warns of it) */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void *HANDLE;
typedef int BOOL;
typedef unsigned long DWORD;
typedef struct { void *p; } SRWLOCK, *PSRWLOCK;
typedef struct { void *p; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
#define SRWLOCK_INIT {0}
#define HOS_TLS_SLOTS 64
typedef struct { uint64_t x[32]; volatile int poll; } Ctx;
static int64_t now_ns = 1000000000;
static int clock_reads;   /* (the clock's reads: main's pacing takes one sample before its sleep) */
static int64_t hos_now_ns(void) { ++clock_reads; return now_ns; }
static volatile int hos_fps_timing;   /* (host/hos_thread.c: the FPS counter's Breakdown off, so no frame-trace times) */
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL, HOS_CHAIN_SLEEP, HOS_CHAIN_AWAKE, HOS_CHAIN_PRESENT };
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))   /* (HOS_CHAIN off: host/hos.h) */
static int escapes_logged;
static char vcores_line[512];   /* (the last 5 s "vcores:" line) */
static void hos_log(const char *fmt, ...) {
    if (strstr(fmt, "ran without a core")) escapes_logged++;
    if (!strncmp(fmt, "vcores: %lld takes", 18)) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(vcores_line, sizeof vcores_line, fmt, a);
        va_end(a);
    }
}
/* (host/profiling.c: the profiling mode off, so a long wait is no event) */
static const char *hos_profiling_dir(void) { return 0; }
static void hos_profiling_event(const char *fmt, ...) { (void)fmt; }
static int hos_cores(void) { return 2; }
static int sleeps;
static void (*on_sleep)(void);   /* (what the other threads do during one look: only the test sets it) */
/* (no other thread runs here, except what on_sleep does: a wait for a core lets the clock go on, 1 ms a look, as the real one
   times out) */
static BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE cv, PSRWLOCK lk, DWORD ms, unsigned long f) {
    (void)cv, (void)lk, (void)f;
    now_ns += (int64_t)(ms ? ms : 1) * 1000000;
    sleeps++;
    if (on_sleep) on_sleep();
    return 1;
}
static void WakeConditionVariable(PCONDITION_VARIABLE cv) { (void)cv; }
static unsigned locks;
static void AcquireSRWLockExclusive(PSRWLOCK l) { (void)l; ++locks; }
static void ReleaseSRWLockExclusive(PSRWLOCK l) { (void)l; }
@STRUCT@
static HosThread *cur;
@CORE@
static volatile int core_tls_slot = -1;
static SRWLOCK tls_slot_lock = SRWLOCK_INIT;
static int core_tls_alias_now(void) { return 1; }
static int hos_thread_wrapper_mask(HosThread *t, uint32_t *out) { (void)t; (void)out; return 0; }
@VCORES@
/* ---- the pacing's sleep (hos_thread.c sleep_away), the pacing (nn_vi.c) and the NVN call sites, cut from the sources */
static void sleep_ns(int64_t ns, int guest) { (void)guest; now_ns += ns; }
static void SwitchToThread(void) {}
@SLEEP@
static int64_t next_frame_at;
static volatile int64_t hos_acquire_slept_ns;
typedef long LONG;
typedef long long LONG64;
static int64_t InterlockedAdd64(volatile int64_t *v, int64_t d) { return *v += d; }
static LONG InterlockedCompareExchange(volatile LONG *v, LONG x, LONG c) { const LONG o = *v; if (o == c) *v = x; return o; }
@VI@
#define P(i) ((void *)(uintptr_t)c->x[i])
#define U64(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
enum { NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED = 0, NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED = 1,
       NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED = 2, NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS = 0 };
typedef struct { int fenced; uint64_t fence; } nvn_sync;
typedef struct { int active, next, ntex; } nvn_win;
static int sync_log(void) { return 0; }
static void held_flush(void) {}
static uint64_t rx_nvn_fence(void) { return ~0ull; }
static uint64_t rx_nvn_replayed(void) { return 0; }
static int probes, probe_hits_from;   /* (rx_nvn_wait: from the n-th probe on the fence is reached; 0: never) */
static int rx_nvn_wait(uint64_t fence, uint64_t timeout) { (void)fence, (void)timeout; ++probes; return probe_hits_from && probes >= probe_hits_from; }
static void wait_note(int kind, int64_t t0) { (void)kind, (void)t0; }
@NVN@
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
static void thread(HosThread *t, const char *name, int prio, uint64_t mask) {
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->priority = prio, t->core_mask = mask, t->ideal_core = -2;
}
/* the holders of both cores never give them up while t waits: t escapes; then one holder blocks */
static void escape(HosThread *t, HosThread *h0, HosThread *h1) {
    cur = h0; hos_vcore_back();
    cur = h1; hos_vcore_back();
    check(h0->vc_held && h1->vc_held, "the two holders hold the two cores");
    const int before = escapes_logged;
    cur = t; hos_vcore_back();
    check(escapes_logged == before + 1 && !t->vc_held, "the waiter escaped (ran without a core)");
    cur = h1; check(hos_vcore_away() == 1, "a holder gives its core up for a block");
    cur = t;
}
/* issue 262: a thread pinned to core 1 waits behind better ones. sa (16) and sb (17) are better than sw (28). */
static HosThread sa, sb, sw;
static int replaced, picked_better;
static void enqueue(HosThread *t) { t->vc_since = now_ns; t->vc_queued = 1; vc_queue[vc_nq++] = t; }
static void reset(uint64_t sa_mask) {
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0, memset(&vc_st, 0, sizeof vc_st);
    on_sleep = NULL, sleeps = replaced = picked_better = 0, escapes_logged = 0;
    thread(&sa, "better0", 16, sa_mask), thread(&sb, "better1", 17, 2), thread(&sw, "starved", 28, 2);
    cur = &sw;
}
/* the holder of core 1 blocks and is back at once: a release, then a new wait behind the others */
static void take_turns(void) {
    HosThread *old = vc_owner[1];
    vc_release(old);
    if (vc_owner[1] != &sw) enqueue(old), replaced++;
}
/* the holder runs on, and gives the core up when asked, at its next checkpoint (hos_vcore_checkpoint) */
static void checkpoint(void) {
    HosThread *saved = cur;
    cur = vc_owner[1];
    hos_vcore_checkpoint();
    cur = saved;
}
/* before the starved time the better waiter still gets the core: one release at look 300, one at 301 */
static void order(void) {
    if (sleeps == 300) vc_release(vc_owner[1]), picked_better = vc_owner[1] == &sb;
    else if (sleeps == 301 && vc_owner[1] == &sb) vc_release(&sb);
}
static void starvation(int off) {
    reset(2);   /* better threads take the core in turns */
    vc_take(&sa, 1), enqueue(&sb);
    on_sleep = take_turns;
    hos_vcore_back();
    check(replaced > 100, "the better threads took the core in turns while sw waited");
    if (off) {
        check(escapes_logged == 1 && !sw.vc_held && sleeps > 2000, "turn taking: without the boost sw escapes after 2 s");
    } else {
        check(escapes_logged == 0 && sw.vc_held == 2, "turn taking: the starved thread gets the core, no escape");
        check(sleeps > 1000 && sleeps < 1100, "and not before it has waited 1 s");
    }

    reset(3);   /* a better thread runs on, and answers a request at its checkpoints */
    vc_take(&sa, 1);
    on_sleep = checkpoint;
    hos_vcore_back();
    if (off) {
        check(escapes_logged == 1 && !sw.vc_held && sa.vc_held == 2, "holder runs on: without the boost sw escapes");
    } else {
        check(escapes_logged == 0 && sw.vc_held == 2, "a holder that runs on gives the core to the starved thread");
        check(sa.vc_held == 1 && sleeps > 1000 && sleeps < 1100, "and takes the other core after it, not before 1 s");
    }

    reset(2);   /* before the starved time nothing changes: the better waiter first */
    vc_take(&sa, 1), enqueue(&sb);
    on_sleep = order;
    hos_vcore_back();
    check(picked_better && escapes_logged == 0 && sw.vc_held == 2,
          "before the starved time the better waiter gets the core first and the waiter after it");
    on_sleep = NULL;
}
/* the NVN call sites: on, what HOS_NVN_NO_IDLE_AWAY is expected to be */
static HosThread nt, nh0, nh1, nw;
static nvn_win win;
static nvn_sync syn;
static Ctx nc;
static int idx, rival_looks;
static void acquire(void) {
    nc.x[0] = (uintptr_t)&win, nc.x[1] = (uintptr_t)&syn, nc.x[2] = (uintptr_t)&idx;
    n_nvnWindowAcquireTexture(&nc, 0);
}
static uint64_t poll(uint64_t timeout) {
    syn.fenced = 1, syn.fence = 7;
    nc.x[0] = (uintptr_t)&syn, nc.x[1] = timeout, nc.x[30] = 0;
    n_nvnSyncWait(&nc, 0);
    return nc.x[0];
}
static void three(void) {
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0, on_sleep = NULL, probes = probe_hits_from = 0;
    thread(&nt, "waiter", 16, 3), thread(&nh0, "holder0", 16, 1), thread(&nh1, "holder1", 16, 2);
}
static void release_rival(void) { if (++rival_looks == 3) vc_release(&nw); }
/* the 5 s "vcores:" line logged now: its count of unpaced acquires that kept their core since the line before (-1: the
   line has no such count) */
static long long kept_logged(void) {
    vcores_line[0] = 0;
    vc_st.since = now_ns - 5000000000LL;
    vc_stats_locked(now_ns);
    const char *p = strstr(vcores_line, " escapes, ");
    long long n = -1;
    if (!p || !strstr(p, " unpaced acquires kept their core") || sscanf(p, " escapes, %lld", &n) != 1) return -1;
    return n;
}
static void nvn_cases(int on) {
    win.active = 1, win.ntex = 3, next_frame_at = 0;
    three(), escape(&nt, &nh0, &nh1);   /* escaped: an acquire with nothing to sleep for */
    kept_logged();
    acquire();
    check(nt.vc_held == 2, "an escaped thread's acquire with nothing to sleep for takes the free core after it");
    check(kept_logged() == 0, "the vcores: line counts no escaped thread's acquire as one that kept its core");
    three(), escape(&nt, &nh0, &nh1);   /* escaped: a zero-timeout poll of a fence not reached */
    check(poll(0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED && probes == 2, "a missed poll probes twice and times out");
    check(nt.vc_held == 2, "an escaped thread's missed zero-timeout poll takes the free core after it");
    three(), escape(&nt, &nh0, &nh1);   /* both inside an outer block: no core inside, the core after the outer one */
    const int outer = hos_vcore_away();
    acquire();
    check(!nt.vc_held, "an acquire inside an outer block takes no core");
    poll(0);
    check(!nt.vc_held, "nor a poll inside it");
    if (outer) hos_vcore_back();
    check(outer == 1 && nt.vc_held == 2, "the escaped thread takes the core after the outer block");

    three();   /* holding a core */
    cur = &nt, hos_vcore_back();
    check(nt.vc_held != 0, "the thread holds a core");
    probe_hits_from = 2;
    check(poll(0) == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED, "a fence reached between the poll's two probes is satisfied");
    probes = probe_hits_from = 0;
    unsigned before = locks;
    check(poll(0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED && locks > before && nt.vc_held,
          "a missed poll gives the core up around its second probe and takes it again");
    before = locks;
    kept_logged();
    acquire();
    check(nt.vc_held != 0 && (on ? locks == before : locks > before),
          on ? "with HOS_NVN_NO_IDLE_AWAY an acquire with nothing to sleep for keeps the core (no scheduler lock)"
             : "without HOS_NVN_NO_IDLE_AWAY an acquire gives the core up and takes it again");
    check(kept_logged() == on, on ? "the vcores: line counts the unpaced acquire that kept its core"
                                   : "without HOS_NVN_NO_IDLE_AWAY the vcores: line counts no kept acquire");

    three();   /* a paced acquire: another thread takes the core during the sleep and keeps it 3 looks after */
    cur = &nh0, hos_vcore_back();
    cur = &nt, hos_vcore_back();
    check(nh0.vc_held == 1 && nt.vc_held == 2, "the paced thread holds core 1, the other core 0");
    thread(&nw, "rival", 16, 2);
    nw.vc_since = now_ns, nw.vc_queued = 1, vc_queue[vc_nq++] = &nw;
    hos_fps_timing = 1, hos_acquire_slept_ns = 0, rival_looks = 0, on_sleep = release_rival;
    const int64_t deadline = next_frame_at = now_ns + 5000000;
    kept_logged();
    acquire();
    check(nw.vc_held == 0 && nt.vc_held == 2, "the paced thread takes its core again after the rival lets it go");
    check(hos_acquire_slept_ns == 5000000, "a paced acquire counts its pacing sleep alone, not its wait for a core after it");
    check(now_ns >= deadline + 3000000, "the wait for a core came after the sleep to the deadline");
    check(kept_logged() == 0, "the vcores: line counts no paced acquire as one that kept its core");
    hos_fps_timing = 0, on_sleep = NULL, next_frame_at = 0;

    three();   /* main's path (a thread with no core, either value): a paced acquire samples the clock once, then sleeps */
    static HosThread nu;
    thread(&nu, "no core", 16, 3), cur = &nu;
    const int64_t t0 = now_ns;
    next_frame_at = t0 + 5000000, clock_reads = 0;
    acquire();
    check(now_ns == t0 + 5000000 && !nu.vc_held, "a paced acquire with no core sleeps to the deadline and takes none");
    check(clock_reads == 1, "a paced acquire on main's path reads the clock once, as main");
    next_frame_at = 0;
}
int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "nvn")) {   /* the NVN call sites: argv[2] 1 when HOS_NVN_NO_IDLE_AWAY is on */
        const int on = atoi(argv[2]);
        nvn_cases(on);
#ifdef _WIN32
        _putenv(on ? "HOS_NVN_NO_IDLE_AWAY=0" : "HOS_NVN_NO_IDLE_AWAY=1");
#else
        setenv("HOS_NVN_NO_IDLE_AWAY", on ? "0" : "1", 1);
#endif
        nvn_cases(on);   /* (read once: the value of the first call holds) */
        if (!bad) puts("ok");
        return bad;
    }
    if (argc > 1) {   /* the old rule: HOS_VCORE_STARVE_US=0 */
        starvation(1);
        if (!bad) puts("ok");
        return bad;
    }
    HosThread h0, h1, t, u;
    thread(&h0, "holder0", 16, 1), thread(&h1, "holder1", 16, 2), thread(&t, "waiter", 16, 3);

    cur = &h0;
    hos_vcore_back();
    const unsigned before_yield = locks;
    hos_vcore_yield();
    check(locks == before_yield && h0.vc_held, "an uncontended guest yield must keep its core without a scheduler lock");
    hos_vcore_away();

    escape(&t, &h0, &h1);   /* a block of the escaped thread (hos_sleep_ns, hos_thread_wait, the NVN waits, ...) */
    const int away = hos_vcore_away();
    check(away == 1, "hos_vcore_away tells an escaped thread to take a core after its block");
    if (away) hos_vcore_back();
    check(t.vc_held == 2, "after its block the escaped thread holds the free core");
    check(hos_thread_core(&t) == 1 && hos_thread_core(&t) != hos_thread_core(&h0),
          "and reports that core's number, not the one the other holder runs on");
    check(hos_vcore_away() == 1 && !t.vc_held, "and gives it up at its next block as every holder does");

    thread(&t, "waiter", 16, 3), thread(&h0, "holder0", 16, 1), thread(&h1, "holder1", 16, 2);
    memset(vc_owner, 0, sizeof vc_owner);
    escape(&t, &h0, &h1);   /* the same through hos_cv_sleep (the nn::os waits) */
    SRWLOCK lk = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = {0};
    hos_cv_sleep(&cv, &lk, 1);
    check(t.vc_held == 2, "after a hos_cv_sleep the escaped thread holds the free core");

    thread(&t, "waiter", 16, 3), thread(&h0, "holder0", 16, 1), thread(&h1, "holder1", 16, 2);
    memset(vc_owner, 0, sizeof vc_owner);
    escape(&t, &h0, &h1);   /* a block inside a block: only the outer one takes the core again */
    const int outer = hos_vcore_away();
    const int inner = hos_vcore_away();
    check(outer == 1 && inner == 0, "only the outermost block of an escaped thread takes a core after it");
    if (inner) hos_vcore_back();
    check(!t.vc_held, "no core is taken inside the outer block");
    if (outer) hos_vcore_back();
    check(t.vc_held == 2, "the core is taken after the outer block");

    thread(&t, "waiter", 16, 3), thread(&h0, "holder0", 16, 1), thread(&h1, "holder1", 16, 2);
    memset(vc_owner, 0, sizeof vc_owner);
    escape(&t, &h0, &h1);   /* a back without its away (as at a thread's start) takes the core: the escape is over */
    hos_vcore_back();
    check(t.vc_held == 2, "a back without an away gives the escaped thread the free core");
    const int outer2 = hos_vcore_away();
    const int inner2 = hos_vcore_away();
    check(outer2 == 1 && inner2 == 0, "after a back without an away, a block inside a block takes no core after it");
    if (inner2) hos_vcore_back();
    check(!t.vc_held, "no core is taken inside the outer block after a back without an away");
    if (outer2) hos_vcore_back();
    check(t.vc_held == 2, "the core is taken after the outer block");

    thread(&t, "waiter", 16, 3), thread(&h0, "holder0", 16, 1), thread(&h1, "holder1", 16, 2);
    memset(vc_owner, 0, sizeof vc_owner);
    escape(&t, &h0, &h1);   /* a back without its away that escapes again: that escape ends at the next block */
    cur = &h1; hos_vcore_back();
    cur = &t;
    const int before = escapes_logged;
    hos_vcore_back();
    check(escapes_logged == before + 1 && !t.vc_held, "a back without an away escapes again while both cores are held");
    check(hos_vcore_away() == 1, "and the thread still takes a core after its next block");

    thread(&u, "never-held", 16, 3);   /* a thread that holds no core and never escaped: nothing to take after a block */
    cur = &u;
    check(hos_vcore_away() == 0, "a thread that never escaped and holds no core takes none after a block");
    starvation(0);
    if (!bad) puts("ok");
    return bad;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx")
    parser.add_argument("--source", type=Path, default=ROOT / "host/hos_thread.c")
    args = parser.parse_args()
    src = args.source.read_text(encoding="utf-8")
    start = src.index("static SRWLOCK vc_lock = SRWLOCK_INIT;")
    end = src.index("\n#else", src.index("int hos_cv_sleep(void *cv, void *lk, unsigned ms) {", start))
    vi = (ROOT / "host/nn_vi.c").read_text(encoding="utf-8")
    nvn = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")
    sleep = cut(src, "static void sleep_away(int64_t ns, int guest) {") + "\nvoid hos_sleep_ns(int64_t ns) { sleep_away(ns, 0); }\n"
    nvn_sites = "\n".join([cut(nvn, "static int no_idle_away(void) {"),
                           "#define NV(name) static void n_##name(Ctx *c, void *u_)",
                           cut(nvn, "NV(nvnSyncWait) {"), cut(nvn, "NV(nvnWindowAcquireTexture) {")])
    fixture = (HARNESS.replace("@STRUCT@", block(src, "struct HosThread {") + "\ntypedef struct HosThread HosThread;")
               .replace("@CORE@", block(src, "int hos_thread_core(HosThread *t) {"))
               .replace("@VCORES@", src[start:end])
               .replace("@SLEEP@", sleep)
               .replace("@VI@", between(vi, "static int64_t shown_at[16];", "/* (mkw-recomp) MKW's frame pacer"))
               .replace("@NVN@", nvn_sites))
    cxx = compiler(args.cxx)
    if not cxx:
        raise SystemExit("no C++ compiler (--cxx, CXX, LONGSHOT_MINGW, or clang++, g++ or c++ on PATH)")
    with tempfile.TemporaryDirectory(prefix="vcore-escape-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.cpp").write_text(fixture, encoding="utf-8")
        exe = folder / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([cxx, "-std=c++17", "-O1", "-w", "-include", ENV_ON_H, str(folder / "fixture.cpp"), "-o", str(exe)], check=True,
                       timeout=120)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        print(result.stdout, end="")
        old = subprocess.run([str(exe), "old"], capture_output=True, text=True, timeout=30,
                             env={**os.environ, "HOS_VCORE_STARVE_US": "0"})
        print(old.stdout, end="")
        if result.returncode or "ok" not in result.stdout:
            raise SystemExit("a starved thread escapes, or an escaped thread does not take a core again (issues 262, 1929)")
        if old.returncode or "ok" not in old.stdout:
            raise SystemExit("with HOS_VCORE_STARVE_US=0 the fixture no longer shows the old escape (issue 262)")
        for value, on in ((None, 0), ("0", 0), ("off", 0), ("1", 1), ("yes", 1)):
            env = dict(os.environ)
            env.pop("HOS_NVN_NO_IDLE_AWAY", None)
            env.pop("HOS_NVN_SYNC_BLOCK", None)   # (the poll's blocking experiment: off here)
            env.pop("HOS_NO_PACING", None)
            env.pop("HOS_VI_DOUBLE", None)
            if value is not None:
                env["HOS_NVN_NO_IDLE_AWAY"] = value
            r = subprocess.run([str(exe), "nvn", str(on)], capture_output=True, text=True, timeout=30, env=env)
            print("HOS_NVN_NO_IDLE_AWAY %s: %s" % ("unset" if value is None else "=" + value, r.stdout.strip()))
            if r.returncode or "ok" not in r.stdout:
                raise SystemExit("the NVN call sites lose an escaped thread's core, a fence result or the pacing's count "
                                 "(HOS_NVN_NO_IDLE_AWAY %s)" % ("unset" if value is None else "=" + value))


if __name__ == "__main__":
    main()
