"""A holder of a virtual core stopped in a page fault in lifted code (a read from the disk, 100-600 ms on a hard drive)
answers no request for its core, so a better waiter waited for the fault to end, and the main thread behind that waiter
too (host/hos_thread.c, HOS_VCORE_STEAL). The actual HosThread and the whole virtual-core block are compiled with a
single-threaded harness (as tests/test_vcore_escape.py does): a clock the waits advance, no-op locks, and stand-ins for
host/posix/prof.c's look at the holder (hos_vc_probe), its signal (hos_vc_steal_signal) and its lifted-code table. The
signal's handler (vc_steal_handler) is run by hand as the holder, where the kernel would run it.

Checked, per mode (0 off, 1 a better waiter, 2 also one as good after the time slice, 3 look only):
- a holder in a fault in lifted code loses its core to the better waiter after HOS_VCORE_STEAL_MS (4 ms), not before,
  and its handler takes a core again before it runs on (VC_STOLEN), however long that takes: past the 2 s escape
  time it still waits, and never runs on without a core;
- a running holder is only signalled: its handler yields there when it was stopped in lifted code and is still asked,
  and does nothing elsewhere (VC_ARMED);
- a handler that runs between the look and the swap wins: the core is not taken twice (a race, counted);
- a holder in a fault in host code keeps its core;
- an equal-priority holder is signalled only in mode 2; mode 0 and mode 3 never signal or take a core.
Before HOS_VCORE_STEAL the better waiter waited for the holder however long the fault took.

python -I -B tests/test_vcore_steal.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")


def block(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + (";" if source[end:end + 1] == ";" else "")


HARNESS = r"""
#define HOS_VC_STEAL 1
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void *HANDLE;
typedef int BOOL;
typedef unsigned long DWORD;
#define WINAPI
typedef struct { void *p; } SRWLOCK, *PSRWLOCK;
typedef struct { void *p; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
#define SRWLOCK_INIT {0}
#define HOS_TLS_SLOTS 64
typedef struct { uint64_t x[32]; volatile int poll; } Ctx;
static int64_t now_ns = 1000000000;
static int64_t hos_now_ns(void) { return now_ns; }
static volatile int hos_fps_timing;
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL, HOS_CHAIN_SLEEP, HOS_CHAIN_AWAKE, HOS_CHAIN_PRESENT };
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))
static int escapes_logged;
static void hos_log(const char *fmt, ...) { if (strstr(fmt, "ran without a core")) escapes_logged++; }
static const char *hos_profiling_dir(void) { return 0; }
static void hos_profiling_event(const char *fmt, ...) { (void)fmt; }
static int hos_cores(void) { return 2; }
static int ticks;
static void (*on_sleep)(void);
static PCONDITION_VARIABLE sleeping_cv;
static int cv_woken;
static BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE cv, PSRWLOCK lk, DWORD ms, unsigned long f) {
    (void)lk, (void)f;
    PCONDITION_VARIABLE outer = sleeping_cv;
    sleeping_cv = cv;
    cv_woken = 0;
    const DWORD n = ms ? ms : 1;
    for (DWORD i = 0; i < n; i++) {
        now_ns += 1000000;
        ticks++;
        if (on_sleep) on_sleep();
        if (cv_woken) break;
    }
    const int woken = cv_woken;
    sleeping_cv = outer;
    return woken;
}
static void WakeConditionVariable(PCONDITION_VARIABLE cv) { if (cv && cv == sleeping_cv) cv_woken = 1; }
static void AcquireSRWLockExclusive(PSRWLOCK l) { (void)l; }
static void ReleaseSRWLockExclusive(PSRWLOCK l) { (void)l; }
static HANDLE CreateThread(void *a, size_t s, DWORD (*fn)(void *), void *p, DWORD f, DWORD *id) {
    (void)a, (void)s, (void)f, (void)id;
    fn(p);   /* (vc_steal_setup at once: the table is ready before the first wait) */
    return (HANDLE)1;
}
static BOOL CloseHandle(HANDLE h) { (void)h; return 1; }
static DWORD GetThreadId(HANDLE h) { return (DWORD)(uintptr_t)h; }
@STRUCT@
static HosThread *cur;
@CORE@
static volatile int core_tls_slot = -1;
static SRWLOCK tls_slot_lock = SRWLOCK_INIT;
static int core_tls_alias_now(void) { return 1; }
static int hos_thread_wrapper_mask(HosThread *t, uint32_t *out) { (void)t; (void)out; return 0; }
static void pin_by_core(HosThread *t) { (void)t; }
/* host/posix/prof.c's side */
enum { LIFTED_PC = 0x1000, HOST_PC = 0x9000 };
static int signals, probes, probe_class, probe_race;
static int64_t first_probe_ns;
static void (*handler)(uintptr_t);
int hos_vc_steal_init(void (*fn)(uintptr_t pc)) { handler = fn; return 1; }
int hos_vc_steal_signal(int tid) { (void)tid; signals++; return 1; }
int hos_vc_pc_lifted(uintptr_t pc) { return pc == LIFTED_PC; }
uintptr_t hos_vc_exe_base(void) { return 0; }
static HosThread *holder;
static void as_holder(uintptr_t pc) {   /* the kernel runs the holder's handler */
    HosThread *saved = cur;
    cur = holder;
    handler(pc);
    cur = saved;
}
int hos_vc_probe(int tid, uintptr_t *pc) {
    (void)tid;
    if (!probes++) first_probe_ns = now_ns;
    *pc = probe_class == 3 ? HOST_PC : LIFTED_PC;
    if (probe_race) as_holder(LIFTED_PC);   /* (its fault ended, and its handler ran, between the look and the swap) */
    return probe_class;
}
@VCORES@
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
static void thread(HosThread *t, const char *name, int prio, uint64_t mask, uintptr_t tid) {
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->priority = prio, t->core_mask = mask, t->ideal_core = -2, t->handle = (HANDLE)tid;
}
static HosThread h, w;
static int release_at;
static void tick(void) {
    if (release_at && ticks == release_at && h.vc_held) vc_release(&h);
}
static void release_waiter_late(void) {
    if (ticks == 2500 && w.vc_held) vc_release(&w);
}
/* h (holder_prio, cores 0 and 1) holds core 0; w (16, core 0 only) waits for it. Returns the ms w waited */
static int64_t wait_behind(int holder_prio, int cls, int race, int release) {
    memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0, memset(&vc_st, 0, sizeof vc_st);
    thread(&h, "holder", holder_prio, 3, 101), thread(&w, "waiter", 16, 1, 102);
    holder = &h;
    signals = probes = 0, probe_class = cls, probe_race = race, ticks = 0, release_at = release, first_probe_ns = 0;
    on_sleep = tick;
    vc_take(&h, 0);
    cur = &w;
    const int64_t t0 = now_ns;
    hos_vcore_back();
    on_sleep = NULL;
    return (now_ns - t0) / 1000000;
}
int main(int argc, char **argv) {
    const int mode = atoi(argv[1]);
    hos_vcores_on();
    if (mode == 1 || mode == 2) {
        /* a better waiter, the holder in a fault in lifted code: the core is taken after 4 ms */
        int64_t ms = wait_behind(26, 2, 0, 0);
        check(w.vc_held == 1 && !h.vc_held && h.vc_steal == VC_STOLEN, "a holder in a fault in lifted code loses its core");
        check(vc_st.steals == 1 && signals == 1, "one signal, one steal");
        check(ms >= 4 && ms <= 8 && first_probe_ns, "after HOS_VCORE_STEAL_MS (4 ms), not before");
        as_holder(HOST_PC);   /* its fault ends: wherever the handler lands, it takes a core before it runs on */
        check(h.vc_held == 2 && h.vc_steal == 0, "the stolen holder's handler takes a core again (the free one)");

        /* a stolen holder whose only core stays taken past the 2 s escape waits for it: it never runs on without one */
        {
            memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0, memset(&vc_st, 0, sizeof vc_st);
            thread(&h, "holder", 26, 1, 101), thread(&w, "waiter", 16, 1, 102);
            holder = &h;
            signals = probes = 0, probe_class = 2, probe_race = 0, ticks = 0, release_at = 0, escapes_logged = 0;
            vc_take(&h, 0);
            cur = &w;
            hos_vcore_back();
            check(w.vc_held == 1 && h.vc_steal == VC_STOLEN, "(the pinned holder's core is taken)");
            on_sleep = release_waiter_late;
            ticks = 0;
            as_holder(LIFTED_PC);
            on_sleep = NULL;
            check(escapes_logged == 0 && h.vc_held == 1 && ticks >= 2500,
                  "a stolen holder waits past the escape time for its core and gets it, never running on without one");
        }
        /* a running holder: only signalled, and its handler yields in lifted code */
        ms = wait_behind(26, 0, 0, 0);
        check(signals == 1 && h.vc_steal == VC_ARMED && vc_st.steals == 0, "a running holder is signalled, not robbed");
        (void)ms;
        check(escapes_logged == 1 && !w.vc_held, "(the fixture's holder never runs its handler: the old 2 s escape)");
        escapes_logged = 0;
        wait_behind(26, 0, 0, 0);
        check(escapes_logged == 1, "(again)");
        escapes_logged = 0;
        memset(vc_owner, 0, sizeof vc_owner), vc_nq = 0;
        thread(&h, "holder", 26, 3, 101);
        vc_take(&h, 0);
        __atomic_store_n(&h.vc_kick, 1, __ATOMIC_RELAXED);
        h.vc_steal = VC_ARMED;
        as_holder(HOST_PC);
        check(h.vc_held == 1 && h.vc_steal == 0, "a handler in host code does nothing (the next poll answers)");
        h.vc_steal = VC_ARMED;
        thread(&w, "waiter", 16, 1, 102);
        w.vc_queued = 1, w.vc_since = now_ns, vc_queue[vc_nq++] = &w;
        as_holder(LIFTED_PC);
        check(w.vc_held == 1 && h.vc_held == 2, "a handler in lifted code, still asked, yields there");

        /* the handler runs between the look and the swap: no second owner */
        wait_behind(26, 2, 1, 0);
        check(vc_st.races == 1 && vc_st.steals == 0 && vc_owner[0] == &w && h.vc_held == 2,
              "a handler between the look and the swap wins; the core is not taken twice");

        /* a holder in a fault in host code keeps its core */
        wait_behind(26, 3, 0, 30);
        check(vc_st.steals == 0 && signals == 1 && w.vc_held == 1 && ticks >= 30, "a holder in a fault in host code keeps its core");
    }
    /* an equal-priority holder in a fault in lifted code: mode 2 only */
    wait_behind(16, 2, 0, 40);
    if (mode == 2) check(vc_st.steals == 1 && ticks < 40, "mode 2 takes an equal holder's core after the slice");
    else check(vc_st.steals == 0 && signals == 0 && ticks >= 40, "below mode 2 an equal holder is not signalled");
    if (mode == 0 || mode == 3) {
        wait_behind(26, 2, 0, 50);
        check(signals == 0 && vc_st.steals == 0 && ticks >= 50, "no signal and no steal in this mode");
        check(mode == 3 ? probes > 0 : probes == 0, "mode 3 looks at the holder, mode 0 does not");
    }
    if (!bad) puts("ok");
    return bad;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--source", type=Path, default=ROOT / "host/hos_thread.c")
    args = parser.parse_args()
    if sys.platform != "linux":
        print("skipped: HOS_VCORE_STEAL is Linux's")
        return
    src = args.source.read_text(encoding="utf-8")
    start = src.index("static SRWLOCK vc_lock = SRWLOCK_INIT;")
    end = src.index("\n#else", src.index("int hos_cv_sleep(void *cv, void *lk, unsigned ms) {", start))
    fixture = (HARNESS.replace("@STRUCT@", block(src, "struct HosThread {") + "\ntypedef struct HosThread HosThread;")
               .replace("@CORE@", block(src, "int hos_thread_core(HosThread *t) {"))
               .replace("@VCORES@", src[start:end]))
    compiler = shutil.which(args.cxx)
    if not compiler:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    with tempfile.TemporaryDirectory(prefix="vcore-steal-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.cpp").write_text(fixture, encoding="utf-8")
        exe = folder / "fixture"
        subprocess.run([compiler, "-std=c++17", "-O1", "-w", "-include", ENV_ON_H, str(folder / "fixture.cpp"), "-o", str(exe)],
                       check=True, timeout=120)
        failed = []
        for mode in ("0", "1", "2", "3"):
            env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_")}
            env["HOS_VCORE_STEAL"] = mode
            r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=60, env=env)
            print("HOS_VCORE_STEAL=%s: %s" % (mode, r.stdout.strip() or r.stderr.strip()))
            if r.returncode or "ok" not in r.stdout:
                failed.append(mode)
        if failed:
            raise SystemExit("HOS_VCORE_STEAL: the steal protocol fails in mode " + ", ".join(failed))


if __name__ == "__main__":
    main()
