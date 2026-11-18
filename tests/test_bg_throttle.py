"""HOS_BG_THROTTLE (host/hos_thread.c bg_throttle, from hos_vcore_checkpoint): OoT's OptimizeChange background thread runs
<run> us, then gives its virtual core up and sleeps <sleep> (300:3000 unset or =1); every other thread, and every thread
with HOS_BG_THROTTLE=0, runs on as before. The actual HosThread and the whole virtual-core block (from vc_lock to hos_cv_sleep) are compiled with a
single-threaded harness: a clock that the checkpoints and the sleeps advance, no-op locks. The thread checkpoints every
50 us for one second of its clock; the fixture counts its sleeps, whether it held a core while it slept, and its share of
the second spent running.

python -I -B tests/test_bg_throttle.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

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
static int64_t hos_now_ns(void) { return now_ns; }
enum { HOS_CHAIN_WAIT = 1, HOS_CHAIN_WOKE, HOS_CHAIN_SIGNAL, HOS_CHAIN_SLEEP, HOS_CHAIN_AWAKE, HOS_CHAIN_PRESENT };
#define HOS_CHAIN(kind, key) ((void)(kind), (void)(key))
static int hos_fps_timing;
static void hos_log(const char *fmt, ...) { (void)fmt; }
static const char *hos_profiling_dir(void) { return 0; }
static void hos_profiling_event(const char *fmt, ...) { (void)fmt; }
static int hos_cores(void) { return 2; }
static BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE cv, PSRWLOCK lk, DWORD ms, unsigned long f) {
    (void)cv, (void)lk, (void)f;
    now_ns += (int64_t)(ms ? ms : 1) * 1000000;
    return 1;
}
static void WakeConditionVariable(PCONDITION_VARIABLE cv) { (void)cv; }
static void AcquireSRWLockExclusive(PSRWLOCK l) { (void)l; }
static void ReleaseSRWLockExclusive(PSRWLOCK l) { (void)l; }
@STRUCT@
static HosThread *cur;
/* the throttle's sleep: the clock goes on, and the fixture notes whether the sleeper still held a core */
static int sleeps, slept_holding;
static int64_t slept_ns;
static void Sleep(DWORD ms) {
    sleeps++;
    if (cur && cur->vc_held) slept_holding++;
    now_ns += (int64_t)ms * 1000000, slept_ns += (int64_t)ms * 1000000;
}
@CORE@
@VCORES@
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
/* one second of the thread's clock, a checkpoint every 50 us of running */
static void run(const char *name) {
    static HosThread t;
    memset(&t, 0, sizeof t);
    snprintf(t.name, sizeof t.name, "%s", name);
    t.priority = 27, t.core_mask = 3, t.ideal_core = -2;
    sleeps = slept_holding = 0, slept_ns = 0;
    cur = &t;
    hos_vcore_back();
    const int64_t end = now_ns + 1000000000;
    while (now_ns < end) now_ns += 50000, hos_vcore_checkpoint();
    check(t.vc_held != 0, "the thread holds a core again after its sleeps");
    hos_vcore_away();
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "off")) {   /* HOS_BG_THROTTLE=0 */
        run("OptimizeChangeBanc");
        check(sleeps == 0, "with HOS_BG_THROTTLE off the OptimizeChange thread never sleeps at a checkpoint");
    } else if (!strcmp(mode, "on")) {   /* unset, 300:3000, or =1 */
        run("OptimizeChangeBanc");
        const double running = 1.0 - slept_ns / 1e9;
        printf("OptimizeChangeBanc: %d sleeps, running %.1f%% of the second\n", sleeps, running * 100);
        check(sleeps > 200, "the OptimizeChange thread sleeps at its checkpoints once it has run 300 us");
        check(running > 0.05 && running < 0.15, "and runs about 300 of every 3300 us (~9%), not more and not none");
        check(slept_holding == 0, "and gives its virtual core up for each sleep");
        run("GameMain");
        check(sleeps == 0, "another thread is never throttled");
    } else {
        puts("usage: fixture off|on");
        return 2;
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
    src = args.source.read_text(encoding="utf-8")
    vcores = between(src, "static SRWLOCK vc_lock = SRWLOCK_INIT;", "\n#else\nint hos_vcores_on(void) { return 0; }")
    fixture = (HARNESS.replace("@STRUCT@", block(src, "struct HosThread {") + ";\ntypedef struct HosThread HosThread;")
               .replace("@CORE@", block(src, "int hos_thread_core(HosThread *t) {"))
               .replace("@VCORES@", vcores))
    compiler = shutil.which(args.cxx)
    if not compiler:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    failed = []
    with tempfile.TemporaryDirectory(prefix="bg-throttle-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.cpp").write_text(fixture, encoding="utf-8")
        exe = folder / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([compiler, "-std=c++17", "-O1", "-w", "-include", str(ROOT / "gpu/vk/compat/longshot_env.h"),
                        str(folder / "fixture.cpp"), "-o", str(exe)], check=True, timeout=120)
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_")}
        for value, mode in ((None, "on"), ("0", "off"), ("300:3000", "on"), ("1", "on")):
            run_env = dict(env, **({"HOS_BG_THROTTLE": value} if value is not None else {}))
            result = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=30, env=run_env)
            label = "HOS_BG_THROTTLE=" + (value if value is not None else "(unset)")
            print(label + ":", result.stdout.strip().replace("\n", "; "))
            if result.returncode or "ok" not in result.stdout:
                failed.append(label)
    if failed:
        raise SystemExit("the OptimizeChange throttle does not follow HOS_BG_THROTTLE: " + ", ".join(failed))


if __name__ == "__main__":
    main()
