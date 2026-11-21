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

HOS_VCORE_SERIAL_SPIN, off (unset) and on (=1): a serial thread spins for a core before it sleeps and, back from
host-only work (hos_vcore_back), asks a holder as good as itself at once, not after the slice; back from one of the
guest's own waits (hos_vcore_back_guest) it waits for the slice as before. Off, nothing of it happens. The other thread's
turn comes while the waiter sleeps or spins (a hook in the sleep and in the clock); vc_lock is never taken twice and a
wait for a core sleeps with it held. The switches are read once, at startup (hos_vcore_env): the switch flipped after it
changes nothing, and a time that is not a whole number of microseconds from 0 to an hour is the default. With a spin of
1 s (HOS_SPIN_US=1000000), a deadline that is 0 or already past at the waiter's first look is decided before the spin,
not at its end: an escape with HOS_VCORE_ESCAPE_EQ_US=0 (with HOS_VCORE_SLICE_US=0 too), and a starved time past at the
first look (the request it makes is answered in the spin); and an escape is decided from the holders there are when it
is decided: a worse holder that gives its core to a better waiter during the spin or the sleep leaves the waiter
HOS_VCORE_ESCAPE_EQ_US against that one, not the shorter HOS_VCORE_ESCAPE_US (#1974's second review). The reverse (#1974's
third review): a better holder that gives its core to a worse waiter already starved, during the spin, leaves the waiter
the shorter HOS_VCORE_ESCAPE_US against that one, and the spin comes back to the scheduler's look under vc_lock when
the holder changes, so the waiter escapes after that budget, not at the spin's end.

python -I -B tests/test_vcore_escape.py [--cxx clang++]   (default: $CXX, else clang++)
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")


HARNESS = r"""
#define _CRT_SECURE_NO_WARNINGS   /* (the vcore block reads its switches with getenv: the MSVC CRT warns of it) */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <emmintrin.h>
#else
#define _mm_pause() ((void)0)
#endif
typedef void *HANDLE;
typedef int BOOL;
typedef unsigned long DWORD;
typedef struct { void *p; } SRWLOCK, *PSRWLOCK;
typedef struct { void *p; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
#define SRWLOCK_INIT {0}
#define HOS_TLS_SLOTS 64
typedef struct { uint64_t x[32]; volatile int poll; } Ctx;
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
static void *vc_lock_at;   /* (vc_lock, set in main: the lock the serial checks are about) */
static int vc_locked;
static int64_t now_ns = 1000000000;
/* (a serial thread's spin for a core ends by the clock: clock_step moves it on at each read. clock_hook: another thread's
   turn, once, at the first read made without vc_lock, which is in that spin) */
static int64_t clock_step;
static void (*clock_hook)(void);
static int64_t hos_now_ns(void) {
    now_ns += clock_step;
    if (clock_hook && !vc_locked) {
        void (*f)(void) = clock_hook;
        clock_hook = 0;
        f();
    }
    return now_ns;
}
static int64_t spin_stub;   /* (hos_spin_ns: the calling thread's spin, 0 for none) */
static int64_t hos_spin_ns(void) { return spin_stub; }
static volatile int hos_fps_timing;   /* (host/hos_thread.c: the FPS counter's Breakdown off, so no frame-trace times) */
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL, HOS_CHAIN_SLEEP, HOS_CHAIN_AWAKE, HOS_CHAIN_PRESENT };
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))   /* (HOS_CHAIN off: host/hos.h) */
static int escapes_logged;
static void hos_log(const char *fmt, ...) { if (strstr(fmt, "ran without a core")) escapes_logged++; }
/* (host/profiling.c: the profiling mode off, so a long wait is no event) */
static const char *hos_profiling_dir(void) { return 0; }
static void hos_profiling_event(const char *fmt, ...) { (void)fmt; }
static int hos_cores(void) { return 2; }
static int sleeps;
/* (on_sleep: what the other threads do during each look of a wait for a core: only the test sets it. sleep_hook: another
   thread's turn, once, while a thread sleeps waiting for a core; cv_hook: the same in any other sleep. watch_kick: a
   holder's kick as it stands when the waiter first sleeps) */
static void (*on_sleep)(void), (*sleep_hook)(void), (*cv_hook)(void);
static volatile int *watch_kick;
static int kick_at_sleep = -1;
/* (no other thread runs here but in the hooks: a wait for a core lets the clock go on, 1 ms a look, as the real one
   times out) */
static BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE cv, PSRWLOCK lk, DWORD ms, unsigned long f) {
    (void)cv, (void)f;
    now_ns += (int64_t)(ms ? ms : 1) * 1000000;
    sleeps++;
    if (lk == vc_lock_at) {
        check(vc_locked, "a wait for a core sleeps with vc_lock held (the sleep lets it go)");
        if (watch_kick && kick_at_sleep < 0) kick_at_sleep = *watch_kick;
        vc_locked = 0;   /* (the other threads' turns, the lock let go as the sleep does) */
        if (sleep_hook) {
            void (*h)(void) = sleep_hook;
            sleep_hook = 0;
            h();
        }
        if (on_sleep) on_sleep();
        vc_locked = 1;
    } else if (cv_hook) {
        void (*h)(void) = cv_hook;
        cv_hook = 0;
        h();
    }
    return 1;
}
static void WakeConditionVariable(PCONDITION_VARIABLE cv) { (void)cv; }
static unsigned locks;   /* (every lock taken) */
static void AcquireSRWLockExclusive(PSRWLOCK l) {
    ++locks;
    if (l != vc_lock_at) return;
    check(!vc_locked, "vc_lock is not taken twice");
    vc_locked = 1;
}
static void ReleaseSRWLockExclusive(PSRWLOCK l) {
    if (l != vc_lock_at) return;
    check(vc_locked, "vc_lock is let go by a thread that holds it");
    vc_locked = 0;
}
@STRUCT@
static HosThread *cur;
@CORE@
static volatile int core_tls_slot = -1;
static SRWLOCK tls_slot_lock = SRWLOCK_INIT;
static int tls_aliased = 1, wrapper_on;   /* (the guest's TLS core cell: written only where a case turns it on) */
static int core_tls_alias_now(void) { return tls_aliased; }
static int hos_thread_wrapper_mask(HosThread *t, uint32_t *out) { (void)t; *out = 0; return wrapper_on; }
@VCORES@
static int vc_serial_on(void) {   /* (the switch as this run's environment has it: env_on) */
    return env_on("HOS_VCORE_SERIAL_SPIN");
}
static int serial_asked;   /* (vc_serial_on before hos_vcore_env, which main then flips) */
/* a time in us that is not a whole number from 0 to an hour is the default: HOS_VCORE_TEST_US, a name no code reads */
static void env_times(void) {
    static const struct { const char *value; int64_t ns; } cases[] = {
        {"5", 5000}, {"0", 0}, {"3600000000", 3600000000000LL}, {"-1", 7000}, {"-2000000", 7000}, {"abc", 7000},
        {"12x", 7000}, {"3600000001", 7000}, {"99999999999999999999", 7000}};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        static char line[16][64];
        snprintf(line[i], sizeof line[i], "HOS_VCORE_TEST_US=%s", cases[i].value);
        putenv(line[i]);
        if (vc_env_ns("HOS_VCORE_TEST_US", 7) != cases[i].ns) {
            printf("FAIL: HOS_VCORE_TEST_US=%s read as %lld ns, not %lld\n", cases[i].value,
                   (long long)vc_env_ns("HOS_VCORE_TEST_US", 7), (long long)cases[i].ns);
            bad = 1;
        }
    }
}
static HosThread *hook_thread;   /* (the thread whose turn a hook is) */
static void gives_up(void) {
    HosThread *me = cur;
    cur = hook_thread;
    if (hook_thread->vc_held) hos_vcore_away();
    cur = me;
}
static void takes(void) {
    HosThread *me = cur;
    cur = hook_thread;
    hos_vcore_back();
    cur = me;
}
static void owners_ok(const char *where) {
    for (int c = 0; c < 2; c++)
        if (vc_owner[c] && vc_owner[c]->vc_held != c + 1) {
            printf("FAIL: after %s, core %d's slot names a thread that does not hold it\n", where, c);
            bad = 1;
        }
}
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
    owners_ok("the starvation cases");
}
/* the holder runs on, and takes its checkpoint (hos_vcore_checkpoint) only once a request's interrupt has reached its poll
   flag (vc_wake_holder): a look at each of the waiter's sleeps */
static HosThread *asked_holder;
static int64_t handoff_early;   /* (the 5 s line's early requests in the last handoff) */
static void checkpoint_when_asked(void) {
    if (!__atomic_load_n(&asked_holder->ctx.poll, __ATOMIC_RELAXED)) return;
    asked_holder->ctx.poll = 0;
    HosThread *me = cur;
    cur = asked_holder;
    hos_vcore_checkpoint();
    cur = me;
}
/* a serial thread pinned to core 0, which a holder as good holds (it may move to core 1, free): back from host-only work
   (guest 0) or a wait of the guest's own (1). Its sleeps until the holder answered */
static int handoff(int guest) {
    static HosThread h0, t;
    thread(&h0, "holder0", 16, 3), thread(&t, "serial", 16, 1);
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
    t.serial = 1;
    vc_take(&h0, 0);
    asked_holder = &h0, on_sleep = checkpoint_when_asked;
    const int s0 = sleeps, e0 = escapes_logged;
    memset(&vc_st, 0, sizeof vc_st), vc_st.since = now_ns;   /* (the 5 s line not due within this wait) */
    cur = &t;
    if (guest) hos_vcore_back_guest(); else hos_vcore_back();
    on_sleep = NULL;
    check(t.vc_held == 1 && h0.vc_held == 2 && vc_owner[0] == &t && vc_owner[1] == &h0 && escapes_logged == e0,
          "the holder as good answers the request at its checkpoint: the serial thread has its core, the holder the other");
    owners_ok("a holder's checkpoint");
    handoff_early = vc_st.early;
    return sleeps - s0;
}
/* a spin longer than the slice (HOS_SPIN_US takes up to 1 s) ends at the slice, where a holder as good is asked */
static void spin_deadline(void) {
    static HosThread h0, t;
    thread(&h0, "holder0", 16, 3), thread(&t, "serial", 16, 1);
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
    t.serial = 1;
    vc_take(&h0, 0);
    asked_holder = &h0, on_sleep = checkpoint_when_asked;
    spin_stub = 1000000000, clock_step = 10000;
    const int64_t n0 = now_ns;
    cur = &t; hos_vcore_back_guest();
    spin_stub = 0, clock_step = 0, on_sleep = NULL;
    check(t.vc_held == 1 && h0.vc_held == 2, "a serial thread whose spin is longer than the slice gets the core");
    check(now_ns - n0 < vc_slice + 3000000,
          "its spin ends at the slice, where the holder as good is asked and answers (not after the whole spin)");
    owners_ok("a spin past the slice");
}
/* a serial thread with mask 0 (any core, the guest's cached core preferred) and both cores held: the core freed within
   its spin is its own, and the guest's TLS core cell says so */
static void serial_mask0(int spin_on) {
    static HosThread h0, h1, t;
    thread(&h0, "holder0", 16, 1), thread(&h1, "holder1", 16, 2), thread(&t, "serial", 16, 0);
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
    t.serial = 1;
    core_tls_slot = 0, wrapper_on = 1, tls_aliased = 0;
    t.tls_slots[0] = 1;   /* (the guest cached core 0) */
    vc_take(&h0, 0), vc_take(&h1, 1);
    spin_stub = 20000, clock_step = 1000;
    hook_thread = &h1, clock_hook = gives_up, sleep_hook = gives_up;
    const int s0 = sleeps;
    cur = &t; hos_vcore_back();
    check(t.vc_held == 2 && vc_owner[1] == &t && t.tls_slots[0] == 2 && sleeps == s0 + (spin_on ? 0 : 1),
          "a contended serial thread with mask 0 takes the core freed (in its spin: no sleep), and its TLS cell is core 1 + 1");
    clock_hook = 0, sleep_hook = 0, spin_stub = 0, clock_step = 0;
    core_tls_slot = -1, wrapper_on = 0, tls_aliased = 1;
    owners_ok("a serial thread with mask 0");
}
/* the escape budget follows the waiter's priority against the holders' (HOS_VCORE_ESCAPE_US: better than a holder it may
   use; HOS_VCORE_ESCAPE_EQ_US: as good as the best of them or worse), whoever it asked to give a core up and when: the
   holder here runs on and never answers */
static void budget_case(const char *what, int prio, int holder_prio, int is_serial, int guest, int64_t budget) {
    static HosThread h0, t;
    thread(&h0, "holder0", holder_prio, 1), thread(&t, "waiter", prio, 1);
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
    t.serial = is_serial;
    vc_take(&h0, 0);
    on_sleep = NULL;
    const int e0 = escapes_logged;
    const int64_t n0 = now_ns;
    cur = &t;
    if (guest) hos_vcore_back_guest(); else hos_vcore_back();
    const int64_t waited = now_ns - n0;
    if (escapes_logged != e0 + 1 || t.vc_held || h0.vc_held != 1 || waited <= budget || waited > budget + 2000000) {
        printf("FAIL: %s: ran without a core after %.1f ms with the holder still on it, its budget %.1f ms\n", what,
               waited / 1e6, budget / 1e6);
        bad = 1;
    }
    t.vc_escaped = 0, t.vc_starved = 0;
}
static void budgets(void) {
    budget_case("an equal serial thread back from host-only work (it asks at once with HOS_VCORE_SERIAL_SPIN)", 16, 16, 1, 0,
                vc_esc_eq);
    budget_case("an equal thread back from a guest wait (it asks after the slice)", 16, 16, 0, 1, vc_esc_eq);
    budget_case("a worse thread (starved after HOS_VCORE_STARVE_US, it asks the better holder)", 20, 16, 0, 1, vc_esc_eq);
    budget_case("a better thread", 10, 16, 0, 1, vc_esc_better);
    budget_case("a better serial thread back from host-only work", 10, 16, 1, 0, vc_esc_better);
    owners_ok("the escape budgets");
}
/* (#1974's second review) the scheduler's deadlines and a serial thread's spin of HOS_SPIN_US=1000000 (1 s: hos_spin_ns),
   each case run where this run's times make it one: a deadline that is 0, or already past at the waiter's first look, is
   decided before the spin (not after the whole spin), and the escape is decided from the holders there are when it is
   decided (not those of before the spin or the sleep) */
static HosThread due_w, due_b, due_s;
static int64_t due_n0;
static void due_b_blocks(void) {   /* (the better thread that was given the core blocks, 3 ms into the wait) */
    if (due_b.vc_held && now_ns - due_n0 > 3000000) hook_thread = &due_b, gives_up();
}
static void due_cases(void) {
    static HosThread h0, t;
    if (vc_esc_eq == 0) {
        /* HOS_VCORE_ESCAPE_EQ_US=0 (and HOS_VCORE_SLICE_US=0 in one run): a holder as good runs on and never answers; the
           serial thread's escape is due at its first look, so it runs without a core then */
        thread(&h0, "holder0", 16, 1), thread(&t, "serial", 16, 1);
        memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
        t.serial = 1;
        vc_take(&h0, 0);
        on_sleep = NULL, spin_stub = 1000000000, clock_step = 10000;
        const int e0 = escapes_logged;
        const int64_t n0 = now_ns;
        cur = &t; hos_vcore_back_guest();
        const int64_t waited = now_ns - n0;
        spin_stub = 0, clock_step = 0;
        if (escapes_logged != e0 + 1 || t.vc_held || h0.vc_held != 1 || waited > 1500000) {
            printf("FAIL: an escape due at once (HOS_VCORE_ESCAPE_EQ_US=0, slice %.1f ms) came after %.1f ms (a spin of 1 s; "
                   "at most a look and a sleep of 1 ms)\n", vc_slice / 1e6, waited / 1e6);
            bad = 1;
        }
        t.vc_escaped = 0;
        owners_ok("an escape due at once");
    }
    if (vc_starve > 0 && vc_starve < 10000 && vc_esc_eq > 1000000000) {
        /* HOS_VCORE_STARVE_US=5: past at the first look (the clock goes 10 us a read). A worse serial thread is starved
           there and asks the better holder, which answers at its next checkpoint (in the spin, or in a sleep) */
        thread(&h0, "holder0", 16, 3), thread(&t, "serial", 20, 1);
        memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
        t.serial = 1;
        vc_take(&h0, 0);
        asked_holder = &h0, on_sleep = checkpoint_when_asked, clock_hook = checkpoint_when_asked;
        spin_stub = 1000000000, clock_step = 10000;
        const int e0 = escapes_logged;
        const int64_t n0 = now_ns;
        cur = &t; hos_vcore_back_guest();
        const int64_t waited = now_ns - n0;
        spin_stub = 0, clock_step = 0, on_sleep = NULL, clock_hook = 0;
        check(t.vc_held == 1 && h0.vc_held == 2 && escapes_logged == e0, "(the starved thread was given the core)");
        if (waited > 3000000) {
            printf("FAIL: a starved time past at the first look: the request after %.1f ms (a spin of 1 s; at most two "
                   "sleeps of 1 ms)\n", waited / 1e6);
            bad = 1;
        }
        t.vc_starved = 0;
        owners_ok("a starved time past at the first look");
    }
    if (vc_esc_better < vc_esc_eq) {
        /* HOS_VCORE_ESCAPE_US=1000 (1 ms), shorter than HOS_VCORE_ESCAPE_EQ_US: t (16) starts its wait against a worse
           holder (20), and a better waiter (10) is queued too. The worse holder blocks during t's spin (or its first
           sleep), and the core goes to the better waiter, which then runs on for 3 ms. Against it t's budget is
           HOS_VCORE_ESCAPE_EQ_US: t does not escape after 1 ms, and is given the core when that thread blocks */
        thread(&due_w, "worse", 20, 1), thread(&due_b, "better", 10, 1), thread(&t, "serial", 16, 1);
        memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
        t.serial = 1;
        vc_take(&due_w, 0), enqueue(&due_b);
        hook_thread = &due_w, clock_hook = gives_up, sleep_hook = gives_up, on_sleep = due_b_blocks;
        spin_stub = 1000000000, clock_step = 1000;
        const int e0 = escapes_logged;
        due_n0 = now_ns;
        cur = &t; hos_vcore_back_guest();
        const int64_t waited = now_ns - due_n0;
        spin_stub = 0, clock_step = 0, on_sleep = NULL, clock_hook = 0, sleep_hook = 0;
        if (escapes_logged != e0 || t.vc_held != 1 || due_b.vc_held || waited < 3000000) {
            printf("FAIL: the core given on to a better thread during the wait: the serial thread %s after %.1f ms "
                   "(HOS_VCORE_ESCAPE_EQ_US applies against the better holder: it is given the core after 3 ms)\n",
                   escapes_logged != e0 ? "ran without a core" : t.vc_held ? "held the wrong core" : "had no core",
                   waited / 1e6);
            bad = 1;
        }
        cur = &t; hos_vcore_away();
        owners_ok("a core given on during the wait");
    }
    if (vc_esc_better < vc_esc_eq && vc_slice == 0 && vc_starve >= 1000000000) {
        /* (#1974's third review) HOS_VCORE_SLICE_US=0, HOS_VCORE_STARVE_US=1000000, HOS_VCORE_ESCAPE_US=1000,
           HOS_VCORE_ESCAPE_EQ_US=2000000: the reverse of the case above. t (16) starts its wait against a better holder
           (10), so its budget is HOS_VCORE_ESCAPE_EQ_US; a worse waiter (20), already starved, is queued too. The better
           holder blocks during t's spin (or its first sleep), and the core goes to the starved waiter, which runs on and
           never answers. Against it t's budget is HOS_VCORE_ESCAPE_US: t runs without a core after 1 ms (a look and a
           sleep), not at the end of its spin of 1 s */
        thread(&due_b, "better", 10, 1), thread(&due_s, "starved", 20, 1), thread(&t, "serial", 16, 1);
        memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
        t.serial = 1;
        vc_take(&due_b, 0), enqueue(&due_s), due_s.vc_starved = 1;
        hook_thread = &due_b, clock_hook = gives_up, sleep_hook = gives_up, on_sleep = NULL;
        spin_stub = 1000000000, clock_step = 10000;
        const int e0 = escapes_logged;
        const int64_t n0 = now_ns;
        cur = &t; hos_vcore_back_guest();
        const int64_t waited = now_ns - n0;
        spin_stub = 0, clock_step = 0, clock_hook = 0, sleep_hook = 0;
        if (escapes_logged != e0 + 1 || t.vc_held || due_s.vc_held != 1 || due_b.vc_held || waited <= vc_esc_better ||
            waited > 3000000) {
            printf("FAIL: the core given on to a starved worse thread during the spin: the serial thread %s after %.1f ms "
                   "(HOS_VCORE_ESCAPE_US applies against the worse holder: it runs without a core after 1 ms, a look and "
                   "a sleep, not at the end of its spin of 1 s)\n",
                   escapes_logged != e0 + 1 ? "had not run without a core" : "ran without a core", waited / 1e6);
            bad = 1;
        }
        t.vc_escaped = 0, t.vc_starved = 0;
        cur = &due_s; hos_vcore_away();
        owners_ok("a core given on to a starved worse thread during the spin");
    }
}
/* HOS_VCORE_SERIAL_SPIN: a serial thread's way back to a core, as this run's environment has the switch */
static void serial(void) {
    const int spin_on = serial_asked;
    check(vc_serial_spin == spin_on && vc_serial_on() != spin_on,
          "HOS_VCORE_SERIAL_SPIN is read once at startup, as the environment had it (flipped after it: no change)");
    static HosThread h0, t;

    /* back from host-only work (hos_vcore_back) a serial thread asks a holder as good as itself at once, and the holder's
       interrupt reaches it before the waiter's first sleep; back from one of the guest's own waits (hos_vcore_back_guest)
       it asks after the slice (2 ms: the third look), as every thread does, and the holder answers then */
    const int host = handoff(0);
    check(handoff_early == (spin_on ? 1 : 0), "the 5 s line counts the early request (HOS_VCORE_SERIAL_SPIN on)");
    const int guest = handoff(1);
    check(handoff_early == 0, "a request after the slice is not an early one");
    if (spin_on ? host != 1 : host < 3) {
        printf("FAIL: back from host-only work the holder answered after %d sleeps (HOS_VCORE_SERIAL_SPIN %s: %s)\n", host,
               spin_on ? "on" : "off", spin_on ? "1, asked before the first" : "3 or more, after the slice");
        bad = 1;
    }
    if (guest < 3) {
        printf("FAIL: back from a guest wait the holder answered after %d sleeps, before the slice\n", guest);
        bad = 1;
    }
    spin_deadline();
    serial_mask0(spin_on);
    /* the serial thread's spin: a holder that blocks within it hands the core over, and the thread never sleeps */
    thread(&h0, "holder0", 16, 1), thread(&t, "serial", 16, 1);
    memset(vc_owner, 0, sizeof vc_owner);
    t.serial = 1;
    cur = &h0; hos_vcore_back();
    spin_stub = 20000, clock_step = 1000;
    hook_thread = &h0, clock_hook = gives_up, sleep_hook = gives_up;
    int s0 = sleeps;
    memset(&vc_st, 0, sizeof vc_st), vc_st.since = now_ns;   /* (the 5 s line not due within this wait) */
    int64_t n0 = now_ns;
    cur = &t; hos_vcore_back();
    check(t.vc_held == 1 && vc_owner[0] == &t && vc_nq == 0, "the serial thread has the core the holder gave up");
    check(sleeps == s0 + (spin_on ? 0 : 1),
          "HOS_VCORE_SERIAL_SPIN: a core freed within a serial thread's spin is taken without a sleep (off: it sleeps at once)");
    if (spin_on)   /* (the grant at the spin's second look at the clock, 2 us of its 20) */
        check(now_ns - n0 < 10000, "the grant seen in the spin ends it at once, not at its end (the poll of vc_held)");
    check(vc_st.spun == (spin_on ? 1 : 0) && vc_st.serial_waits == (spin_on ? 1 : 0) && vc_st.early == (spin_on ? 1 : 0),
          "the wait counts as a serial thread's, one a grant seen in its spin ended, and its request to the holder as early");
    clock_hook = 0, sleep_hook = 0;

    /* a spin that runs out ends in the sleep, and the grant comes there */
    thread(&h0, "holder0", 16, 1), thread(&t, "serial", 16, 1);
    memset(vc_owner, 0, sizeof vc_owner);
    t.serial = 1;
    cur = &h0; hos_vcore_back();
    hook_thread = &h0, sleep_hook = gives_up;
    s0 = sleeps;
    n0 = now_ns;
    cur = &t; hos_vcore_back();
    check(t.vc_held == 1 && sleeps == s0 + 1, "a serial thread whose spin runs out sleeps, and is given the core there");
    check(now_ns - n0 >= 1000000 + (spin_on ? 20000 : 0), "after the whole of its spin");
    spin_stub = 0, clock_step = 0;
    owners_ok("a serial thread's spin");

    /* a thread that is not serial neither spins nor asks before the slice, either way */
    thread(&h0, "holder0", 16, 1), thread(&t, "other", 16, 1);
    memset(vc_owner, 0, sizeof vc_owner);
    cur = &h0; hos_vcore_back();
    spin_stub = 20000, clock_step = 1000;
    hook_thread = &h0, sleep_hook = gives_up, watch_kick = &h0.vc_kick, kick_at_sleep = -1;
    s0 = sleeps;
    cur = &t; hos_vcore_back();
    check(t.vc_held == 1 && sleeps == s0 + 1 && kick_at_sleep == 0,
          "a thread that is not serial sleeps at once and asks a holder as good only after the slice");
    spin_stub = 0, clock_step = 0, watch_kick = 0;
    owners_ok("a thread that is not serial");
}
int main(int argc, char **argv) {
    (void)argv;
    vc_lock_at = &vc_lock;
    serial_asked = vc_serial_on();
    hos_vcore_env();   /* (as game_main does, before any thread) */
    putenv((char *)(serial_asked ? "HOS_VCORE_SERIAL_SPIN=0" : "HOS_VCORE_SERIAL_SPIN=1"));   /* (read once: no effect) */
    env_times();
    if (argc > 1 && !strcmp(argv[1], "due")) {   /* zero, past and unequal deadlines with a spin of 1 s */
        due_cases();
        if (!bad) puts("ok");
        return bad;
    }
    if (argc > 1 && !strcmp(argv[1], "budget")) {   /* HOS_VCORE_ESCAPE_US or HOS_VCORE_ESCAPE_EQ_US set */
        budgets();
        if (!bad) puts("ok");
        return bad;
    }
    if (argc > 1) {   /* the old rule: HOS_VCORE_STARVE_US=0 */
        starvation(1);
        serial();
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
    budgets();
    serial();
    if (!bad) puts("ok");
    return bad;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "clang++")
    parser.add_argument("--source", type=Path, default=ROOT / "host/hos_thread.c")
    args = parser.parse_args()
    src = args.source.read_text(encoding="utf-8")
    start = src.index("static SRWLOCK vc_lock = SRWLOCK_INIT;")
    end = src.index("\n#else", src.index("int hos_cv_sleep(void *cv, void *lk, unsigned ms) {", start))
    fixture = (HARNESS.replace("@STRUCT@", block(src, "struct HosThread {") + ";\ntypedef struct HosThread HosThread;")
               .replace("@CORE@", block(src, "int hos_thread_core(HosThread *t) {"))
               .replace("@VCORES@", src[start:end]))
    compiler = shutil.which(args.cxx)
    if not compiler:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    with tempfile.TemporaryDirectory(prefix="vcore-escape-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.cpp").write_text(fixture, encoding="utf-8")
        exe = folder / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([compiler, "-std=c++17", "-O1", "-w", "-include", ENV_ON_H, str(folder / "fixture.cpp"), "-o", str(exe)], check=True,
                       timeout=120)
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_")}
        failed = []
        for config in ({}, {"HOS_VCORE_SERIAL_SPIN": "0"}, {"HOS_VCORE_SERIAL_SPIN": "1"}):   # (unset, its default; 0; on)
            mode = ", ".join(name + "=" + value for name, value in config.items()) or "the defaults"
            result = subprocess.run([str(exe)], env=dict(env, **config), capture_output=True, text=True, timeout=60)
            print(mode + ":", result.stdout, end="")
            if result.returncode or "ok" not in result.stdout:
                failed.append("%s: a starved thread escapes, an escaped thread does not take a core again (issues 262, 1929), "
                              "or a serial thread's way back to a core is not as HOS_VCORE_SERIAL_SPIN has it" % mode)
            # (the old rule: the starvation cases escape after 2 s; the serial cases are the same as above)
            old = subprocess.run([str(exe), "old"], capture_output=True, text=True, timeout=60,
                                 env=dict(env, HOS_VCORE_STARVE_US="0", **config))
            print(mode + ", HOS_VCORE_STARVE_US=0:", old.stdout, end="")
            if old.returncode or "ok" not in old.stdout:
                failed.append("%s, HOS_VCORE_STARVE_US=0: the old escape (issue 262) or a serial thread's way back" % mode)
        # (unequal escape budgets, a holder that runs on: each waiter escapes after its own priority's budget)
        for times in ({"HOS_VCORE_ESCAPE_US": "0"}, {"HOS_VCORE_ESCAPE_EQ_US": "0"}):
            for spin in ({}, {"HOS_VCORE_SERIAL_SPIN": "1"}):
                config = dict(times, **spin)
                mode = ", ".join(name + "=" + value for name, value in config.items())
                result = subprocess.run([str(exe), "budget"], env=dict(env, **config), capture_output=True, text=True,
                                        timeout=60)
                print(mode + ":", result.stdout, end="")
                if result.returncode or "ok" not in result.stdout:
                    failed.append("%s: a waiter's escape budget is not its priority's" % mode)
        # (#1974's second review: a spin of 1 s, as HOS_SPIN_US=1000000, with an escape that is 0 (and a slice that is 0),
        # a starved time past at the first look, and unequal budgets with the core given on during the spin or the sleep;
        # #1974's third review: the reverse, the core given on to a starved worse waiter during the spin, with its times)
        for times in ({"HOS_VCORE_ESCAPE_EQ_US": "0", "HOS_VCORE_SLICE_US": "0"}, {"HOS_VCORE_ESCAPE_EQ_US": "0"},
                      {"HOS_VCORE_STARVE_US": "5", "HOS_VCORE_SLICE_US": "0"}, {"HOS_VCORE_ESCAPE_US": "1000"},
                      {"HOS_SPIN_US": "1000000", "HOS_VCORE_SLICE_US": "0", "HOS_VCORE_STARVE_US": "1000000",
                       "HOS_VCORE_ESCAPE_US": "1000", "HOS_VCORE_ESCAPE_EQ_US": "2000000"}):
            for spin in ({}, {"HOS_VCORE_SERIAL_SPIN": "1"}):
                config = dict(times, **spin)
                mode = ", ".join(name + "=" + value for name, value in config.items())
                result = subprocess.run([str(exe), "due"], env=dict(env, **config), capture_output=True, text=True,
                                        timeout=60)
                print(mode + ":", result.stdout, end="")
                if result.returncode or "ok" not in result.stdout:
                    failed.append("%s: a deadline due at once or past is left to the spin's end, or the escape is "
                                  "decided from holders gone since" % mode)
        if failed:
            raise SystemExit("FAIL with " + "; ".join(failed))


if __name__ == "__main__":
    main()
