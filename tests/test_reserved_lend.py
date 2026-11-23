"""HOS_RESERVE_LEND=1: the reserved core lent to the game's threads while the render thread idles, and taken back when it does
not (gpu/vk/rt_lend.h, the decision; host/hos_thread.c lend_rule_cpus, hos_lend_affinity, hos_reserved_lend, the masks).

1. The decision: the real rt_lend.h, compiled, over sequences of windows as the render thread fills them (each window
   window_presents() presents long): steady 57 % idle -> lent after the two windows; steady 16 % -> never; 57 % then 16 % ->
   taken back within one short window (120 presents); a share between the marks keeps the state it was in (35 % lent stays
   lent; 38-42 % swinging after a lend: no second change; 28-42 % swinging from kept: no change); a paced window (the game's
   pacing sleeps over a tenth of it) never lends and takes a lent core back; a window with a 300 ms present or under 20
   presents a second decides nothing. Broken variants: one mark for both directions, pacing counted as idle, the take-back as
   slow as the lend.
2. The masks: the real host code cut from host/hos_thread.c (the rule, its state, hos_lend_affinity, hos_reserved_lend and
   hos_thread_pin whole) compiled as C over a stub thread table, stub topology and a stub SetThreadAffinityMask. 4 cores of 2
   and 6 cores of 2: kept masks leave the core out, lent masks are the process's, a thread made while lent gets the lent mask,
   a thread HOS_PIN placed is never touched (7 cores of 2 with the job workers on HOS_PIN=BaseProcExecutor=555: the same masks
   before a lend, after it and after the take-back); a process mask that cuts a core in half never yields a processor outside
   it; 8 whole cores, a hybrid table, no core reserved (under 8 logical processors), HOS_RESERVE_CORE_MASK and HOS_PIN_BY_CORE
   -> declined, and the walk makes no call; unset and 0 -> main's calls exactly. Broken variants: a processor outside the
   process's mask; the HOS_PIN'd workers moved on a lend; the walk outside threads_lock.

The ordering argument for a thread's lifetime (checked here by the stub and by the source checks below): the walk sets
affinity only through handles it reads from the thread table while it holds threads_lock (shared); hos_thread_destroy takes a
thread out of the table under threads_lock (exclusive) and closes its handle only after that, so no handle the walk uses is
closed under it. A thread that has ended but is not destroyed keeps its handle open: Windows refuses SetThreadAffinityMask on
it, and win32_posix.c's refuses it too (it checks the thread's end, set under the thread's own lock, under that lock, before
pthread_setaffinity_np: a detached pthread_t that ended may name another thread). A thread placed while the walk runs
(hos_thread_start, a rename) is placed under lend_lock, which the walk holds: it ends with the walk's state either way.

python -I -B tests/test_reserved_lend.py [--cc gcc] [--cxx g++] [--root <checkout>]
(--root: the sources of another checkout, e.g. the base, where it must fail)
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

DECIDE = r'''
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "rt_lend.h"
#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)
using namespace mkwvk::rt_lend;
struct W { double idle, paced = 0, longest_ms = 15, fps = 75; };
struct Run { std::vector<Verdict> v; std::vector<int> at; int presents = 0; State st; };
// (one window as the render thread fills it: window_presents(st) presents at fps, its jobs the rest of the span less idle and pacing)
static Verdict feed(Run& r, const W& x) {
    Window w;
    w.presents = window_presents(r.st);
    w.span_ns = (int64_t)(w.presents * 1e9 / x.fps);
    w.paced_ns = (int64_t)(x.paced * w.span_ns);
    w.job_ns = (int64_t)((1 - x.idle - x.paced) * w.span_ns);
    w.longest_ns = (int64_t)(x.longest_ms * 1e6);
    r.presents += w.presents;
    const Verdict v = decide(r.st, w);
    if (v != kNone) r.v.push_back(v), r.at.push_back(r.presents);
    return v;
}
static Run run(std::initializer_list<W> seq) {
    Run r;
    for (const W& x : seq) feed(r, x);
    return r;
}
int main() {
    {   // steady 57 %: lent after the two windows, and stays (its idle falls to about 50 % once lent)
        Run r = run({{0.57}, {0.57}, {0.50}, {0.50}, {0.50}, {0.50}});
        CHECK(r.v.size() == 1 && r.v[0] == kLend && r.at[0] == 2 * kLendPresents);
    }
    {   // steady 16 % (Hyrule on 4 cores): never
        Run r = run({{0.16}, {0.16}, {0.16}, {0.16}, {0.16}});
        CHECK(r.v.empty() && !r.st.lent);
    }
    {   // 57 % then 16 %: taken back within one short window
        Run r = run({{0.57}, {0.57}, {0.16}});
        CHECK(r.v.size() == 2 && r.v[1] == kTakeBack && r.at[1] - r.at[0] <= 120);
    }
    {   // between the marks: the state it was in
        Run kept = run({{0.35}, {0.35}, {0.35}, {0.35}});
        CHECK(kept.v.empty());
        Run lent = run({{0.57}, {0.57}, {0.35}, {0.35}, {0.35}, {0.35}});
        CHECK(lent.v.size() == 1 && lent.st.lent);
        Run swing = run({{0.57}, {0.57}, {0.38}, {0.42}, {0.38}, {0.42}, {0.38}, {0.42}, {0.38}});
        CHECK(swing.v.size() == 1 && swing.st.lent);   // (at most one change: the lend)
        Run swing2 = run({{0.28}, {0.42}, {0.28}, {0.42}, {0.28}, {0.42}});
        CHECK(swing2.v.size() <= 1);
    }
    {   // paced: a frame cap's waits are not idle. Never lent; a lent core taken back
        Run r = run({{0.20, 0.60}, {0.20, 0.60}, {0.20, 0.60}, {0.20, 0.60}});
        CHECK(r.v.empty());
        Run r2 = run({{0.57}, {0.57}, {0.10, 0.60}});
        CHECK(r2.v.size() == 2 && r2.v[1] == kTakeBack);
        Window w;   // (the share itself: pacing is not idle)
        w.presents = 300, w.span_ns = 4000000000, w.job_ns = 1000000000, w.paced_ns = 2400000000;
        CHECK(idle_share(w) < 0.16);
    }
    {   // a window with a 300 ms present, or too few presents, decides nothing and starts the count again
        Run r = run({{0.57}, {0.57, 0, 300}, {0.57}});
        CHECK(r.v.empty());
        Run r2 = run({{0.57}, {0.57, 0, 15, 12}, {0.57}});
        CHECK(r2.v.empty());
        Run r3 = run({{0.57}, {0.57}, {0.50, 0, 300}});   // (lent: a load takes it back, idle or not)
        CHECK(r3.v.size() == 2 && r3.v[1] == kTakeBack && !r3.st.lent);
    }
    {   // the title screen (unpaced, idle about 50 % at 5.4 ms frames) lends; the save's load takes it back before play;
        // Hyrule then decides from its own windows: render-bound uncapped (16 %), paced at the 60 cap: kept
        Run r = run({{0.50, 0, 6, 185}, {0.50, 0, 6, 185}, {0.40, 0.03, 500, 25}, {0.16, 0, 15, 77}, {0.16, 0, 15, 77}});
        CHECK(r.v.size() == 2 && r.v[0] == kLend && r.v[1] == kTakeBack && !r.st.lent);
        Run c = run({{0.50, 0, 6, 185}, {0.50, 0, 6, 185}, {0.40, 0.03, 500, 25}, {0.33, 0.05, 20, 60}, {0.33, 0.05, 20, 60}});
        CHECK(c.v.size() == 2 && !c.st.lent);
    }
    {   // just under a cap (round 2's flap, sol r2): kept the game paces 0.4 %, lent it reaches the cap and paces 11 %.
        // At most one change: lent, it stays lent (its idle is 47 %); pacing never takes it back
        Run r;
        for (int i = 0; i < 40; i++) feed(r, {r.st.lent ? 0.47 : 0.606, r.st.lent ? 0.11 : 0.004, 20, 60});
        CHECK(r.v.size() <= 1);
    }
    {   // the 60 cap (Lost Woods on 4 cores, round 1's flapping): kept the game paces 5-6 %, lent 11-12 %. Never lent
        Run r;
        for (int i = 0; i < 12; i++) feed(r, {0.55, r.st.lent ? 0.115 : 0.055});
        CHECK(r.v.empty() && !r.st.lent);
        Run r2 = run({{0.57, 0.002}, {0.57, 0.002}});   // (a stray sleep under 0.5 %: still lent)
        CHECK(r2.v.size() == 1 && r2.st.lent);
        Run r3 = run({{0.57}, {0.57}, {0.40, 0.12}, {0.40, 0.12}});   // (lent, paced 12 %: kept lent; only idle takes it back)
        CHECK(r3.v.size() == 1 && r3.st.lent);
    }
    {   // the bound: no lend within kQuietNs of a take-back. Three steady cycles (sol r3, check3/steady.cpp, hitch.cpp), 120 s
        // each: at most two changes in any 20 s
        struct Cyc { double kept_ms, kept_jobs, kept_paced, lent_ms, lent_jobs, lent_paced, hitch_s; };
        const Cyc cycles[] = {
            {16.67, 9.5, 0.004, 16.67, 10.0, 0.11, 0},   // (the 60 cap: lent, the pacing takes idle under 30 %)
            {16.0, 9.0, 0, 12.0, 9.0, 0, 0},             // (uncapped, a big gain: lent, 9 ms of jobs in 12 ms frames)
            {1000.0 / 70, 0.45 * 1000 / 70, 0, 1000.0 / 70, 0.50 * 1000 / 70, 0, 10},   // (a 300 ms hitch every 10 s)
        };
        for (const Cyc& c : cycles) {
            State st;
            std::vector<double> at;
            double t = 0, next = c.hitch_s;
            while (t < 120) {
                Window w;
                w.presents = window_presents(st);
                const double ms = st.lent ? c.lent_ms : c.kept_ms;
                w.span_ns = (int64_t)(w.presents * ms * 1e6);
                w.job_ns = (int64_t)(w.presents * (st.lent ? c.lent_jobs : c.kept_jobs) * 1e6);
                w.paced_ns = (int64_t)((st.lent ? c.lent_paced : c.kept_paced) * w.span_ns);
                w.longest_ns = 25000000;
                t += w.span_ns / 1e9;
                if (c.hitch_s > 0 && t >= next) w.longest_ns = 300000000, next += c.hitch_s;
                if (decide(st, w) != kNone) at.push_back(t);
            }
            CHECK(at.size() >= 2);   // (it does change: the bound is what holds it, not a scene that never lends)
            for (size_t i = 2; i < at.size(); i++) CHECK(at[i] - at[i - 2] >= 20.0);
        }
        // (the measured case: taken back at the save's load, then a scene that lends at once: lent at the first window
        // closing 20 s or more after the take-back, not later (the shortest measured gap was about 21.7 s))
        Run r = run({{0.57}, {0.57}, {0.10}});
        CHECK(r.v.size() == 2 && r.v[1] == kTakeBack);
        double since = 0;
        for (int i = 0; i < 10 && r.v.size() == 2; i++) {
            feed(r, {0.57});
            since += kLendPresents / 75.0;
        }
        CHECK(r.v.size() == 3 && r.v[2] == kLend && since >= 20.0 && since < 20.0 + 2 * kLendPresents / 75.0);
    }
    {   // the pacing veto's level: 0.45 % paced still lends, 0.55 % does not
        Run a = run({{0.57, 0.0045}, {0.57, 0.0045}});
        CHECK(a.v.size() == 1 && a.st.lent);
        Run b = run({{0.57, 0.0055}, {0.57, 0.0055}, {0.57, 0.0055}});
        CHECK(b.v.empty());
    }
    {   // (the checker, round 4; sol r4) the quiet is the whole 20 s: lent, taken back by a 0.5 s window, then two
        // qualifying kept windows of 9.375 and 9.625 s (19.0 s): no lend yet; a 19 s quiet would make three changes in 19.5 s
        State st;
        std::vector<double> at;
        double t = 0;
        auto one = [&](double span_s, double idle) {
            Window w;
            w.presents = window_presents(st);
            w.span_ns = (int64_t)(span_s * 1e9);
            w.job_ns = (int64_t)((1 - idle) * w.span_ns);
            w.longest_ns = (int64_t)(span_s * 1e9 / w.presents * 1.5);
            t += span_s;
            if (decide(st, w) != kNone) at.push_back(t);
        };
        one(4.0, 0.57), one(4.0, 0.57);   // (lent)
        one(0.5, 0.10);                   // (taken back: 120 presents in 0.5 s, idle 10 %)
        one(9.375, 0.57), one(9.625, 0.57);
        CHECK(at.size() == 2 && st.lent == false);
        one(9.0, 0.57);                   // (now 28 s after: lent)
        CHECK(at.size() == 3 && st.lent);
        for (size_t i = 2; i < at.size(); i++) CHECK(at[i] - at[i - 2] >= 20.0);
    }
    // (the checker, round 4) removing the high count's reset on a lend changes no outcome only while a qualifying kept window
    // (kLendPresents at kMinPresentsPerSecond or more) is shorter than the quiet and a lend takes two windows (impl.md round 4,
    // section 4; a lockstep fuzz of 10 M windows found no difference, and 237 runs in 50,000 differ with kLendWindows = 3):
    // pinned here, so a change of either constant fails this check rather than leaving that broken variant undetectable
    static_assert(kLendWindows == 2 && (double)kLendPresents / kMinPresentsPerSecond * 1e9 < (double)kQuietNs,
                  "the reset-on-lend equivalence (impl.md round 4) no longer holds: add a case that fails without the reset");
    std::puts("PASS decide");
}
'''

HOST_PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdbool.h>
#include "longshot_env.h"
#define CHECK(ok) do { if (!(ok)) { fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
typedef uintptr_t DWORD_PTR;
typedef int BOOL;
typedef void *HANDLE;
typedef struct { int shared, exclusive; } SRWLOCK;
#define SRWLOCK_INIT {0, 0}
static void AcquireSRWLockExclusive(SRWLOCK *l) { CHECK(!l->exclusive && !l->shared); l->exclusive = 1; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { CHECK(l->exclusive); l->exclusive = 0; }
static void AcquireSRWLockShared(SRWLOCK *l) { CHECK(!l->exclusive); l->shared++; }
static void ReleaseSRWLockShared(SRWLOCK *l) { CHECK(l->shared > 0); l->shared--; }
#define THREAD_PRIORITY_LOWEST (-2)
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
static BOOL SetThreadPriority(void *h, int p) { (void)h, (void)p; return 1; }
static void *GetCurrentProcess(void) { return NULL; }
/* (the machine the stubs describe) */
static uint64_t g_proc = 0xFF, g_reserved = 0xC0, g_cache = 0;
static uint64_t t_masks[64];
static unsigned char t_classes[64];
static int t_n;
/* (the thread table, as host/hos_thread.c has it) */
typedef struct { HANDLE handle; char name[32]; int closed; uint64_t mask; } HosThread;
static SRWLOCK threads_lock = SRWLOCK_INIT;
static HosThread *threads[64];
static int nthreads;
static HosThread pool[64];
static int npool;
static int in_walk, calls, spread_logs;
static DWORD_PTR SetThreadAffinityMask(void *h, DWORD_PTR m) {
    HosThread *t = (HosThread *)h;
    CHECK(!t->closed);
    if (in_walk) CHECK(threads_lock.shared > 0);   /* (the walk's calls under threads_lock: see the test's head) */
    if (in_walk) CHECK(!(m & ~g_proc));            /* (the walk never offers a processor outside the process's mask) */
    calls++;
    if (!m || (m & ~g_proc)) return 0;              /* (Windows refuses it: the thread stays where it was) */
    t->mask = m;
    return 1;
}
static BOOL GetProcessAffinityMask(void *p, DWORD_PTR *proc, DWORD_PTR *sys) { (void)p; *proc = g_proc; *sys = g_proc; return 1; }
static uint64_t process_cpus(void) { return g_proc; }
uint64_t hos_reserved_cpus(void) { return g_reserved; }
uint64_t hos_cache_cpus(void) { return g_cache; }
static void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (strstr(line, "HOS_RESERVE_LEND")) spread_logs++;
    fprintf(stderr, "log: %s\n", line);
}
static int lend_cores(uint64_t *masks, unsigned char *classes, int max, const char **why) {
    *why = "the cores could not be read";
    for (int i = 0; i < t_n && i < max; i++) masks[i] = t_masks[i], classes[i] = t_classes[i];
    return t_n;
}
void hos_lend_affinity(void *h, uint64_t may, uint64_t reserved);
'''

HOST_FIXTURE = r'''
static void add(int n, int per, int first, unsigned char cls) {
    for (int i = 0; i < n; i++, t_n++) t_masks[t_n] = ((1ull << per) - 1) << (first + i * per), t_classes[t_n] = cls;
}
/* (a game thread made and placed as hos_thread_start does: into the table, then hos_thread_pin by its name) */
static HosThread *make(const char *name) {
    HosThread *t = &pool[npool++];
    snprintf(t->name, sizeof t->name, "%s", name);
    t->handle = t;
    AcquireSRWLockExclusive(&threads_lock);
    threads[nthreads++] = t;
    ReleaseSRWLockExclusive(&threads_lock);
    hos_thread_pin(t->handle, t->name);
    return t;
}
static void destroy(HosThread *t) {   /* (hos_thread_destroy: out of the table under the lock, then the handle closed) */
    AcquireSRWLockExclusive(&threads_lock);
    for (int i = 0; i < nthreads; i++)
        if (threads[i] == t) { threads[i] = threads[--nthreads]; break; }
    ReleaseSRWLockExclusive(&threads_lock);
    t->closed = 1;
}
static int lend(int op) {
    in_walk = 1;
    const int r = hos_reserved_lend(op, NULL);
    in_walk = 0;
    return r;
}
static HosThread *g[8];
static void game_threads(void) {
    static const char *const names[] = {"MainThread", "ModuleSystemWorker0", "ModuleSystemWorker1", "Presentation Thread",
                                        "BaseProcExecutor0"};
    for (int i = 0; i < 5; i++) g[i] = make(names[i]);
}
static void all(int n, uint64_t m) { for (int i = 0; i < n; i++) CHECK(g[i]->mask == m); }
/* (the rule applies: kept, lent, a thread made while lent, a finished thread, taken back) */
static void cycle(uint64_t kept, uint64_t lent_mask) {
    game_threads();
    all(5, kept);
    CHECK(hos_reserved_lend(-1, NULL) == 1);
    destroy(g[4]);   /* (a thread gone before the walk: its handle is not used) */
    CHECK(lend(1) == 1);
    all(4, lent_mask);
    HosThread *late = make("ModuleSystemWorker2");
    CHECK(late->mask == lent_mask);
    const int before = calls;
    CHECK(lend(1) == 1 && calls == before);   /* (lent already: no walk) */
    CHECK(lend(0) == 1);
    all(4, kept);
    CHECK(late->mask == kept);
    HosThread *later = make("ModuleSystemWorker3");
    CHECK(later->mask == kept);
    CHECK(spread_logs == 1);
}
static void declined(uint64_t kept) {   /* (main's calls: every thread may & ~reserved once; the walk makes none) */
    game_threads();
    all(5, kept);
    const int before = calls;
    CHECK(lend(-1) == 0 && lend(1) == 0 && lend(0) == 0 && calls == before);
    all(5, kept);
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "four")) {
        add(4, 2, 0, 0);
        cycle(0x3F, 0xFF);
    } else if (!strcmp(mode, "six")) {
        g_proc = 0xFFF, g_reserved = 0xC00;
        add(6, 2, 0, 0);
        cycle(0x3FF, 0xFFF);
    } else if (!strcmp(mode, "half")) {   /* (core 3 cut in half by the process's mask: the reserved core is core 2) */
        g_proc = 0x7F, g_reserved = 0x30;
        add(4, 2, 0, 0);
        cycle(0x4F, 0x7F);
    } else if (!strcmp(mode, "pinned")) {   /* (7 cores of 2, the job workers on HOS_PIN: never moved) */
        g_proc = 0x3FFF, g_reserved = 0x3000;
        add(7, 2, 0, 0);
        HosThread *w[6];
        static const char *const names[] = {"BaseProcExecutor0", "BaseProcExecutor1", "BaseProcExecutor2", "BaseProcExecutor3",
                                            "BaseProcExecutor4", "BaseProcExecutor5"};
        for (int i = 0; i < 6; i++) w[i] = make(names[i]);
        HosThread *m = make("MainThread");
        for (int i = 0; i < 6; i++) CHECK(w[i]->mask == 0x555);
        CHECK(m->mask == 0xFFF);
        CHECK(lend(1) == 1);
        for (int i = 0; i < 6; i++) CHECK(w[i]->mask == 0x555);
        CHECK(m->mask == 0x3FFF);
        CHECK(lend(0) == 1);
        for (int i = 0; i < 6; i++) CHECK(w[i]->mask == 0x555);
        CHECK(m->mask == 0xFFF);
    } else if (!strcmp(mode, "eight")) {
        g_proc = 0xFFFF, g_reserved = 0xC000;
        add(8, 2, 0, 0);
        declined(0x3FFF);
    } else if (!strcmp(mode, "hybrid")) {   /* (i7-12700K: 8 P-cores of 2, 4 E-cores; a core reserved, 6 left in the mask) */
        g_proc = 0xFFF, g_reserved = 0xC00;
        add(8, 2, 0, 1); add(4, 1, 16, 0);
        declined(0x3FF);
    } else if (!strcmp(mode, "unreserved")) {   /* (under 8 logical processors: no core reserved, so no affinity call at all) */
        g_proc = 0x3F, g_reserved = 0;
        add(3, 2, 0, 0);
        game_threads();
        CHECK(calls == 0 && lend(-1) == 0 && lend(1) == 0 && calls == 0);
    } else if (!strcmp(mode, "narrow")) {   /* (the process's mask narrowed in play, between a lend and the take-back: 0xfc) */
        add(4, 2, 0, 0);
        game_threads();
        CHECK(lend(1) == 1);
        all(5, 0xFF);
        g_proc = 0xFC;
        CHECK(lend(0) == 1);
        all(5, 0x3C);   /* (the kept mask of the process's mask now, not of the start's) */
    } else if (!strcmp(mode, "pinrefused")) {   /* (HOS_PIN=Worker=100: outside the process's mask, refused; moved as any other) */
        add(4, 2, 0, 0);
        game_threads();
        CHECK(lend(1) == 1);
        HosThread *w = make("Worker");
        CHECK(w->mask == 0xFF);   /* (the lent mask; HOS_PIN's 0x100 refused) */
        CHECK(lend(0) == 1);
        CHECK(w->mask == 0x3F);
        all(5, 0x3F);
    } else if (!strcmp(mode, "rule")) {   /* (the rule itself: a reserved core outside the cache cores is no core to lend) */
        add(12, 2, 0, 0);
        int cores;
        const char *why;
        CHECK(lend_rule_cpus(t_masks, t_classes, t_n, 0xFFFFFF, 0xFFF, 0xC00000, &cores, &why) == 0 && why &&
              strstr(why, "outside"));
        CHECK(lend_rule_cpus(t_masks, t_classes, t_n, 0xFFFFFF, 0xFFF, 0xC00, &cores, &why) == 0xFFF && cores == 6);
        CHECK(lend_rule_cpus(t_masks, t_classes, t_n, 0xFFFFFF, 0, 0xC00000, &cores, &why) == 0 && cores == 12);
    } else if (!strcmp(mode, "declined")) {   /* (the environment says no: HOS_RESERVE_CORE_MASK, HOS_PIN_BY_CORE, unset, 0) */
        add(4, 2, 0, 0);
        declined(0x3F);
    } else {
        fprintf(stderr, "unknown mode %s\n", mode);
        return 2;
    }
    printf("PASS %s\n", mode);
    return 0;
}
'''

HOST_RUNS = [   # (mode, environment, the log lines HOS_RESERVE_LEND makes)
    ('four', {'HOS_RESERVE_LEND': '1'}),
    ('six', {'HOS_RESERVE_LEND': '1'}),
    ('half', {'HOS_RESERVE_LEND': '1'}),
    ('pinned', {'HOS_RESERVE_LEND': '1', 'HOS_PIN': 'BaseProcExecutor=555'}),
    ('eight', {'HOS_RESERVE_LEND': '1'}),
    ('hybrid', {'HOS_RESERVE_LEND': '1'}),
    ('unreserved', {'HOS_RESERVE_LEND': '1'}),
    ('declined', {}),
    ('narrow', {'HOS_RESERVE_LEND': '1'}),
    ('pinrefused', {'HOS_RESERVE_LEND': '1', 'HOS_PIN': 'Worker=100'}),
    ('rule', {}),
    ('declined', {'HOS_RESERVE_LEND': '0'}),
    ('declined', {'HOS_RESERVE_LEND': '1', 'HOS_RESERVE_CORE_MASK': 'c0'}),
    ('declined', {'HOS_RESERVE_LEND': '1', 'HOS_PIN_BY_CORE': '1'}),
]

DECIDE_BROKEN = [
    ('no quiet after a take-back (sol r3: the steady cycles)',
     '    if (s.since_back_ns >= 0 && s.since_back_ns < kQuietNs) return kNone;   // (too soon after a take-back; the count goes on)\n',
     ''),
    ('the quiet counted from the start, not from the take-back', '        s.since_back_ns = 0;\n        return kTakeBack;\n    }\n    if',
     '        return kTakeBack;\n    }\n    if'),
    ('a 0.3 % pacing veto', 'constexpr double kLendPacedShare = 0.005;', 'constexpr double kLendPacedShare = 0.003;'),
    ('a 19 s quiet (sol r4: three changes in 19.5 s)', 'constexpr int64_t kQuietNs = 20000000000;',
     'constexpr int64_t kQuietNs = 19000000000;'),
    ('no pacing veto on the lend (round 1: flaps at the 60 cap)',
     ' || (double)w.paced_ns > kLendPacedShare * (double)w.span_ns', ''),
    ('pacing over 10 % takes a lent core back (round 2: flaps just under a cap)',
     '        if (idle >= kBackIdle) return kNone;',
     '        if (idle >= kBackIdle && (double)w.paced_ns <= 0.10 * (double)w.span_ns) return kNone;'),
    ('a load does not take a lent core back (the title\'s lend kept into play)',
     '        if (!s.lent) return kNone;\n        s.lent = false;\n        s.since_back_ns = 0;\n        return kTakeBack;\n    }\n    const double idle',
     '        return kNone;\n    }\n    const double idle'),
    ('one mark for both directions', 'constexpr double kBackIdle = 0.30;', 'constexpr double kBackIdle = 0.40;'),
    ('pacing counted as idle', 'const int64_t idle = w.span_ns - w.job_ns - w.paced_ns;',
     'const int64_t idle = w.span_ns - w.job_ns;'),
    ('the take-back as slow as the lend', 'constexpr int kBackPresents = 120;', 'constexpr int kBackPresents = 300;'),
]
HOST_BROKEN = [
    ('a processor outside the process\'s mask (the walk\'s masks)', 'lend',
     '    uint64_t may = (uint64_t)proc;\n    if (cache && (may & cache)) may &= cache;\n    *proc_out',
     '    uint64_t may = (uint64_t)proc | 0xFF00;\n    if (cache && (may & cache)) may &= cache;\n    *proc_out'),
    ('the HOS_PIN\'d workers moved on a lend', 'lend', 'if (!h || lend_pinned(threads[i]->name, proc)) continue;',
     'if (!h) continue;'),
    ('the walk outside threads_lock', 'lend', [
        ('        AcquireSRWLockShared(&threads_lock);\n        for (int i = 0; i < nthreads; i++) {',
         '        for (int i = 0; i < nthreads; i++) {'),
        ('            else refused++;\n        }\n        ReleaseSRWLockShared(&threads_lock);\n',
         '            else refused++;\n        }\n')]),
    ('the rule with 8 whole cores', 'lend', 'else if (*cores >= 8)', 'else if (*cores >= 9)'),
    ('the switch not read', 'lend', 'if (env_on("HOS_RESERVE_LEND")) {', 'if (1) {'),
    ('a reserved core outside the cache cores taken as lendable', 'lend',
     '    else if (!(may & reserved)) *why = "the reserved core is outside the cores the game may use";', ''),
    ('the masks of the start kept for every walk', 'lend', '        const uint64_t may = lend_may_now(&proc);',
     '        static uint64_t first_may;\n        const uint64_t now_may = lend_may_now(&proc);\n'
     '        if (!first_may) first_may = now_may;\n        const uint64_t may = first_may;'),
    ('a refused HOS_PIN taken as placed', 'lend', 'return p && p->value && !((uint64_t)p->value & ~proc);',
     'return p && p->value && proc;'),
]


def cut_host(hos):
    spec = re.search(r'typedef struct \{ char pat\[40\]; long long value; \} NameSpec;', hos)
    if not spec:
        raise SystemExit('FAIL: the NameSpec typedef is not found in host/hos_thread.c')
    lend_start = '/* (longshot) HOS_RESERVE_LEND=1 (an experiment, off unless set)'
    lend_end = '/* ---- time ---'
    if lend_start not in hos:
        raise SystemExit('FAIL: HOS_RESERVE_LEND\'s code is not found in host/hos_thread.c')
    lend = hos[hos.index(lend_start):hos.index(lend_end)]
    # (the stubs stand for the topology reader: it is read by the source checks)
    reader = block(hos, 'static int lend_cores(uint64_t *masks, unsigned char *classes, int max, const char **why)')
    lend = lend.replace(reader, '')
    lend = re.sub(r'/\* \(the cores\' masks and classes, as hos_reserved_cpus reads them.*?\*/\n', '', lend, flags=re.S)
    return {
        'specs': spec.group(0) + '\n' + block(hos, 'static int parse_name_specs(') + '\n' +
                 block(hos, 'static const NameSpec *match_name_spec('),
        'pin': block(hos, 'void hos_thread_pin(void *h, const char *name)'),
        'lend': lend,
    }


def build_host(cc, tmp, pieces, tag):
    src, exe = Path(tmp) / ('host-%s.c' % tag), Path(tmp) / ('host-%s.exe' % tag)
    # (hos_reserved_lend is defined after hos_thread_pin in the source; the fixture declares it, as hos.h does)
    src.write_text(HOST_PRELUDE + pieces['specs'] + '\nint hos_reserved_lend(int op, int64_t *paced);\n' + pieces['pin'] +
                   '\n' + pieces['lend'] + '\n' + HOST_FIXTURE, encoding='utf-8')
    subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                    '-I', str(ROOT / 'gpu/vk/compat'), str(src), '-o', str(exe)], check=True)
    return exe


def run_host(exe, quiet):
    failed = []
    for mode, env in HOST_RUNS:
        e = {k: v for k, v in os.environ.items() if not k.startswith(('HOS_', 'RX_'))}
        e.update(env)
        r = subprocess.run([str(exe), mode], env=e, capture_output=True, text=True, timeout=60)
        if r.returncode:
            failed.append('%s %s: %s' % (mode, env, (r.stderr.strip().splitlines() or ['exit %d' % r.returncode])[-1]))
        elif not quiet:
            print(r.stdout.strip(), env)
    return failed


def build_decide(cxx, tmp, header, tag):
    d = Path(tmp) / ('decide-%s' % tag)
    d.mkdir()
    (d / 'rt_lend.h').write_text(header, encoding='utf-8')
    (d / 'decide.cpp').write_text(DECIDE, encoding='utf-8')
    exe = d / 'decide.exe'
    subprocess.run([cxx, '-std=c++20', '-Wall', '-Wextra', '-Werror', '-I', str(d), str(d / 'decide.cpp'), '-o', str(exe)],
                   check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return r.returncode, (r.stderr.strip().splitlines() or [r.stdout.strip()])[-1]


RENDER = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "rt_lend.h"
#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)
namespace mkwvk {
struct FakeHost { uint32_t version; int (*reserved_lend)(int op, int64_t* paced); int64_t (*now_ns)(); };
static int asks, ops[16], nops;
static bool says_yes = true;
static int64_t clock_ns, paced_ns;
static int fake_lend(int op, int64_t* paced) {
    if (paced) *paced = paced_ns;
    if (op < 0) asks++;
    else ops[nops++] = op;
    return says_yes;
}
static int64_t fake_now() { return clock_ns; }
static FakeHost fake{49, fake_lend, fake_now};
static FakeHost* host = &fake;
static int64_t bh_now() { return clock_ns; }
static void logf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}
@LEND@
// (the render thread's call sites, cut from replay_thread_main: a job of the loop, and the held present's run)
struct { std::atomic<int64_t> job_ns[3]; } bh_st;
enum { JOB_SUBMIT, JOB_PRESENT, JOB_EVENT_SIGNAL };
struct Job { int kind; };
static Job held_present;
static bool present_held;
static int64_t present_held_at;
// (a job of the loop; hold: a present held for the CPU's signal, by the source's own hold statement, which sets deferred)
static void loop_job(int kind, bool hold, double job_ms) {
    Job j{kind};
    bool deferred = false;
    if (hold) {
        @HOLD@
    }
    const auto t_start = std::chrono::steady_clock::now() - std::chrono::nanoseconds((int64_t)(job_ms * 1e6));
    (void)deferred, (void)present_held, (void)present_held_at;   // (a broken variant may drop a use)
    @LOOP@
}
static void held_job(double job_ms) {
    const int64_t t0 = bh_now() - (int64_t)(job_ms * 1e6);
    @HELD@
}
// (a frame through the call sites: a submit, then its present (through the loop or held); frame_ms apart)
static void site_frames(int n, double frame_ms, double job_ms, bool held) {
    for (int i = 0; i < n; i++) {
        clock_ns += (int64_t)(frame_ms * 1e6);
        loop_job(JOB_SUBMIT, false, job_ms * (held ? 0.2 : 0.8));
        if (held) {
            loop_job(JOB_PRESENT, true, 0);   // (held: deferred, no present counted here)
            held_job(job_ms * 0.8);           // (then run: the present counted there, with most of the frame's work)
        } else {
            loop_job(JOB_PRESENT, false, job_ms * 0.2);
        }
    }
}
// (a present as the render thread makes one: its jobs, then the present; frame_ms apart, paced_ms of the game's pacing)
static void frames(int n, double frame_ms, double job_ms, double paced_ms = 0) {
    for (int i = 0; i < n; i++) {
        clock_ns += (int64_t)(frame_ms * 1e6);
        paced_ns += (int64_t)(paced_ms * 1e6);
        lend_job((int64_t)(job_ms * 1e6));
        lend_present();
    }
}
}   // namespace mkwvk
using namespace mkwvk;
int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    if (!std::strcmp(mode, "lend")) {   // (57 % idle: the first present only asks; lent at the 600th present after it)
        frames(1, 15, 6.5);
        CHECK(asks == 1 && nops == 0 && lend_w.on == 1);
        frames(599, 15, 6.5);
        CHECK(nops == 0);
        frames(1, 15, 6.5);
        CHECK(nops == 1 && ops[0] == 1 && reserved_lent.load());
        frames(119, 15, 13.5);   // (then busy: taken back at the end of one window of 120)
        CHECK(nops == 1);
        frames(1, 15, 13.5);
        CHECK(nops == 2 && ops[1] == 0 && !reserved_lent.load());
    } else if (!std::strcmp(mode, "hitch")) {   // (a 300 ms present in a window: no decision, the count starts again)
        frames(1, 15, 6.5);
        frames(300, 15, 6.5);
        frames(1, 300, 0);
        frames(299, 15, 6.5);
        CHECK(nops == 0);
        frames(300, 15, 6.5);
        CHECK(nops == 0);
        frames(300, 15, 6.5);
        CHECK(nops == 1 && ops[0] == 1);
    } else if (!std::strcmp(mode, "paced")) {   // (the 60 cap: the host's pacing between windows; never lent)
        frames(1, 16.7, 6.5);
        frames(3000, 16.7, 6.5, 0.95);
        CHECK(nops == 0 && !reserved_lent.load());
    } else if (!std::strcmp(mode, "no")) {   // (the host says the rule does not apply: asked once, never again)
        says_yes = false;
        frames(2000, 15, 1);
        CHECK(asks == 1 && nops == 0 && lend_w.on == 0);
    } else if (!std::strcmp(mode, "sites-busy")) {   // (busy jobs through both call sites: idle 10 %, never lent)
        site_frames(1, 15, 13.5, false);
        site_frames(700, 15, 13.5, false);
        site_frames(700, 15, 13.5, true);
        CHECK(nops == 0);
    } else if (!std::strcmp(mode, "sites-held")) {   // (idle frames presented by the held run only: lent at the 600th)
        site_frames(1, 15, 6.5, true);
        site_frames(599, 15, 6.5, true);
        CHECK(nops == 0);
        site_frames(1, 15, 6.5, true);
        CHECK(nops == 1 && ops[0] == 1);
    } else if (!std::strcmp(mode, "sites-deferred")) {   // (held and loop presents mixed: still 600 presents, not more)
        site_frames(1, 15, 6.5, true);
        for (int i = 0; i < 299; i++) site_frames(1, 15, 6.5, i % 2), site_frames(1, 15, 6.5, !(i % 2));
        site_frames(1, 15, 6.5, false);
        CHECK(nops == 0);
        site_frames(1, 15, 6.5, true);
        CHECK(nops == 1);
    } else if (!std::strcmp(mode, "old")) {   // (a host of version 48: never called)
        fake.version = 48;
        frames(2000, 15, 1);
        CHECK(asks == 0 && nops == 0 && lend_w.on == 0);
    } else {
        return 2;
    }
    std::printf("PASS render %s\n", mode);
    return 0;
}
'''
RENDER_MODES = ('lend', 'hitch', 'paced', 'no', 'old', 'sites-busy', 'sites-held', 'sites-deferred')
LOOP_SITE = ('            const int64_t job = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t_start).count();',
             '            if (j.kind == JOB_PRESENT && !deferred) lend_present();')
HELD_SITE = ('        const int64_t held_ns = bh_now() - t0;', '        lend_present();')
HOLD_SITE = 'held_present = std::move(j), present_held = deferred = true, present_held_at = bh_now();'
RENDER_BROKEN = [   # (what is broken, the exact text in vk_replay.cpp's cut (or a call site's: SITE), what replaces it)
    ("the loop's job not counted (sol r2: if (false) lend_job(job);)", 'SITE', 'lend_job(job);', 'if (false) lend_job(job);'),
    ('a deferred present counted', 'SITE', 'if (j.kind == JOB_PRESENT && !deferred) lend_present();',
     'if (j.kind == JOB_PRESENT) lend_present();'),
    ("the held present's job not counted", 'SITE', 'lend_job(held_ns);', '(void)held_ns;'),
    ("the hold without deferred = (sol r3: counted when held and again when run)", 'SITE',
     'present_held = deferred = true', 'present_held = true'),
    ('the held present not counted', 'SITE', '        lend_present();', '        (void)0;'),
    ('the version not checked', 'LEND', 'host->version >= 49 && ', ''),
    ('the longest present not kept', 'LEND', 'L.w.longest_ns = std::max(L.w.longest_ns, now - L.last);', ''),
    ('the pacing not taken as a delta', 'LEND', 'L.w.paced_ns = paced - L.paced0;', 'L.w.paced_ns = 0;'),
]


def cut_render(replay):
    start = '// (longshot) HOS_RESERVE_LEND=1: the render thread lends'
    if start not in replay:
        raise SystemExit('FAIL: HOS_RESERVE_LEND\'s counting is not found in gpu/vk/vk_replay.cpp')
    return replay[replay.index(start):replay.index('void bh_log() {')]


def cut_between(text, first, last, what):
    if text.count(first) != 1:
        raise SystemExit('FAIL: %s: %r is not once in gpu/vk/vk_replay.cpp' % (what, first))
    i = text.index(first)
    j = text.index(last, i) + len(last)
    return text[i:j]


def cut_sites(replay):
    """The two call sites, cut as the render thread runs them: the loop's job block and the held present's lines"""
    loop = cut_between(replay, LOOP_SITE[0], LOOP_SITE[1], "the loop's call site")
    held_fn = block(replay, 'auto held_present_run = [&](bool forced) {')
    held = cut_between(held_fn, HELD_SITE[0], HELD_SITE[1], "the held present's call site")
    if replay.count(HOLD_SITE) != 1:
        raise SystemExit("FAIL: the hold's statement is not once in gpu/vk/vk_replay.cpp: %s" % HOLD_SITE)
    return loop, held, HOLD_SITE


def run_render(cxx, tmp, root, lend, sites, tag):
    d = Path(tmp) / ('render-%s' % tag)
    d.mkdir()
    (d / 'render.cpp').write_text(RENDER.replace('@LEND@', lend).replace('@LOOP@', sites[0]).replace('@HELD@', sites[1])
                                  .replace('@HOLD@', sites[2]), encoding='utf-8')
    exe = d / 'render.exe'
    subprocess.run([cxx, '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-include', 'cstring',
                    '-I', str(root / 'gpu/vk'), str(d / 'render.cpp'), '-o', str(exe)], check=True)
    failed = []
    for mode in RENDER_MODES:
        r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=60)
        if r.returncode:
            failed.append('%s: %s' % (mode, (r.stderr.strip().splitlines() or ['exit %d' % r.returncode])[-1]))
    return failed


def call_sites(replay):
    """The render thread's calls of the counting: at every job and every present that is not deferred, the held one's too"""
    held = block(replay, 'auto held_present_run = [&](bool forced) {')
    assert 'lend_job(held_ns);' in held and 'lend_present();' in held, \
        'vk_replay.cpp: the held present no longer counts its job and its present for HOS_RESERVE_LEND'
    loop = block(replay, 'void replay_thread_main() {')
    assert 'lend_job(job);' in loop and 'if (j.kind == JOB_PRESENT && !deferred) lend_present();' in loop, \
        'vk_replay.cpp: the render thread no longer counts its jobs and presents for HOS_RESERVE_LEND'


def source_checks(root):
    hos = (root / 'host/hos_thread.c').read_text(encoding='utf-8')
    destroy = block(hos, 'void hos_thread_destroy(HosThread *t)')
    assert destroy.index('ReleaseSRWLockExclusive(&threads_lock)') < destroy.index('CloseHandle(t->handle)'), \
        'hos_thread_destroy must take a thread out of the table under threads_lock before it closes the handle'
    reader = block(hos, 'static int lend_cores(')
    assert 'group_cores(masks, classes, max, &others)' in reader and 'sys_cores(masks, classes, max, cpu_core_list())' in reader and \
        'GetLogicalProcessorInformation' not in reader, "lend_cores no longer reads the cores with hos_reserved_cpus's reader"
    assert 'group_cores(masks, classes, 256, &others)' in hos and 'sys_cores(masks, classes, 64, fast)' in hos, \
        'last_fastest_core no longer reads the cores with the shared reader'
    linux = block(hos, 'static uint64_t last_fastest_core(int *cores) {\n    *cores = 0;')
    assert linux.index('if (!fast) return 0;') < linux.index('sys_cores('), \
        "Linux's last_fastest_core reads the cores before it knows the cpu_core file is there (main read nothing more)"
    pin =block(hos, 'void hos_thread_pin(void *h, const char *name)')
    assert 'hos_lend_affinity(h, may, reserved)' in pin, 'hos_thread_pin no longer places a game thread through hos_lend_affinity'
    posix = (root / 'host/posix/win32_posix.c').read_text(encoding='utf-8')
    aff = block(posix, 'DWORD_PTR SetThreadAffinityMask(HANDLE h, DWORD_PTR mask)')
    assert aff.index('pthread_mutex_lock(&t->mu)') < aff.index('if (t->done)') < aff.index('pthread_setaffinity_np'), \
        "win32_posix.c's SetThreadAffinityMask must refuse an ended thread, checked under its lock"
    vi = (root / 'host/nn_vi.c').read_text(encoding='utf-8')
    assert 'if (hos_lend_pacing) InterlockedAdd64(&hos_lend_paced_ns, until - now);' in vi, \
        "nn_vi.c's acquire no longer counts the frame pacing for HOS_RESERVE_LEND"
    call_sites((root / 'gpu/vk/vk_replay.cpp').read_text(encoding='utf-8'))
    main = (root / 'gpu/vk/vk_main.cpp').read_text(encoding='utf-8')
    assert 'if (h->version != MKWVK_API_VERSION) {' in main, \
        'vk_main.cpp: a host of another version is no longer refused (an older host has no reserved_lend)'
    api = (root / 'gpu/vk/vk_api.h').read_text(encoding='utf-8')
    assert 'int (*reserved_lend)(int op, int64_t *paced);' in api and '#define MKWVK_API_VERSION 49' in api, \
        'vk_api.h: MkwVkHost reserved_lend at version 49'
    rx = (root / 'host/rx_backend.c').read_text(encoding='utf-8')
    assert 'hos_reserved_lend,' in rx, 'rx_backend.c does not give the renderer hos_reserved_lend'


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', default='gcc')
    ap.add_argument('--cxx', default='g++')
    ap.add_argument('--root', type=Path, default=ROOT)
    args = ap.parse_args()
    header_path = args.root / 'gpu/vk/rt_lend.h'
    if not header_path.exists():
        print('FAIL: gpu/vk/rt_lend.h is not there (%s)' % args.root)
        return 1
    header = header_path.read_text(encoding='utf-8')
    hos = (args.root / 'host/hos_thread.c').read_text(encoding='utf-8')
    source_checks(args.root)
    pieces = cut_host(hos)
    with tempfile.TemporaryDirectory(prefix='reserved-lend-') as tmp:
        rc, line = build_decide(args.cxx, tmp, header, 'real')
        if rc:
            print('FAIL: the decision: %s' % line)
            return 1
        print(line)
        for i, (what, old, new) in enumerate(DECIDE_BROKEN):
            if header.count(old) != 1:
                print('FAIL: broken variant "%s": its text is not once in rt_lend.h: %s' % (what, old))
                return 1
            rc, line = build_decide(args.cxx, tmp, header.replace(old, new), 'broken%d' % i)
            if not rc:
                print('FAIL: broken variant "%s" passes' % what)
                return 1
            print('broken variant fails as it should: %s (%s)' % (what, line))
        failed = run_host(build_host(args.cc, tmp, pieces, 'real'), quiet=False)
        if failed:
            print('FAIL:\n  ' + '\n  '.join(failed))
            return 1
        for i, (what, piece, *edits) in enumerate(HOST_BROKEN):
            edits = edits[0] if len(edits) == 1 else [tuple(edits)]
            broken = dict(pieces)
            for old, new in edits:
                if broken[piece].count(old) != 1:
                    print('FAIL: broken variant "%s": its text is not once in the cut code: %s' % (what, old))
                    return 1
                broken[piece] = broken[piece].replace(old, new)
            failed = run_host(build_host(args.cc, tmp, broken, 'broken%d' % i), quiet=True)
            if not failed:
                print('FAIL: broken variant "%s" passes' % what)
                return 1
            print('broken variant fails as it should: %s (%s)' % (what, failed[0]))
        replay = (args.root / 'gpu/vk/vk_replay.cpp').read_text(encoding='utf-8')
        lend = cut_render(replay)
        sites = cut_sites(replay)
        failed = run_render(args.cxx, tmp, args.root, lend, sites, 'real')
        if failed:
            print('FAIL: the render thread\'s counting:\n  ' + '\n  '.join(failed))
            return 1
        print('PASS render: %s' % ', '.join(RENDER_MODES))
        for i, (what, where, old, new) in enumerate(RENDER_BROKEN):
            b_lend, b_sites = lend, list(sites)
            if where == 'LEND':
                if lend.count(old) != 1:
                    print('FAIL: broken variant "%s": its text is not once in the cut: %s' % (what, old))
                    return 1
                b_lend = lend.replace(old, new)
            else:
                k = [n for n in (0, 1, 2) if sites[n].count(old) == 1]
                if len(k) != 1:
                    print('FAIL: broken variant "%s": its text is not once in one call site: %s' % (what, old))
                    return 1
                b_sites[k[0]] = sites[k[0]].replace(old, new)
            failed = run_render(args.cxx, tmp, args.root, b_lend, b_sites, 'broken%d' % i)
            if not failed:
                print('FAIL: broken variant "%s" passes' % what)
                return 1
            print('broken variant fails as it should: %s (%s)' % (what, failed[0]))
    print('PASS: the reserved core lent while the render thread idles and taken back when not, in the masks the rule allows; '
          '%d broken variants fail' % (len(DECIDE_BROKEN) + len(HOST_BROKEN) + len(RENDER_BROKEN)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
