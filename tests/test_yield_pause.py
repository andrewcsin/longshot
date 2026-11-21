"""nn::os::YieldThread and HOS_YIELD_PAUSE (host/hos_thread.c): the HLE, os_yield and yield_pause as they are, cut out of
the source and compiled with stand-ins that record the calls in order. The virtual-core yield (hos_vcore_yield) answers
as the scheduler does: 1 when the thread held its core throughout, 0 when it gave the core up (to a waiter, or for a
mask change) and took one again, the same core or another, or ran without one. Checked:

- every yield makes its virtual-core decision first, and only then the OS yield or the pause hint;
- HOS_YIELD_PAUSE off (unset, 0, off): no hint, as on main;
- HOS_YIELD_PAUSE on (1, true): one hint after a yield that kept its core all along; none after one that gave the core up
  and took the same core again, or moved to another, or took none, none for a thread with no guest thread or with the
  virtual cores off;
- HOS_OS_YIELD on (1): the OS yield, never the hint; off (unset or 0) with the pause on: the hint;
- every hint is counted (hos_vcore_paused, the total in the 5 s "vcores:" line) right after it, and nothing else is;
- the switch is read once: set the other way after the first yield, nothing changes.

Each case is a process of its own with its environment set explicitly ("0" is set to 0, unset is unset). Whether the real
scheduler answers 1 only when the core was held throughout (the same core taken again included), and how the count gets
into the "vcores:" line, is tests/test_vcore_escape.py's.

python -I -B tests/test_yield_pause.py [--cc clang]   (default: $CC, else clang, gcc or cc, whichever is found first)
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the test's folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "longshot_env.h"
typedef struct { int vc_held; } HosThread;
typedef struct { unsigned long long x[31]; } Ctx;
#define HLE(name) static void name(Ctx *c)
static HosThread *cur;
static int vcores_on = 1;
/* the scheduler's answer to this yield: 0 the core kept throughout (nobody to give it to), 1 given up and the same core
   taken again, 2 given up and another core taken, 3 given up and none taken (it ran without one) */
static int outcome;
static char calls[16];   /* (in order: v the virtual-core yield begins, V it has decided, S the OS yield, P the hint, C the
                            hint counted) */
static void call(char what) {
    const size_t n = strlen(calls);
    if (n + 1 < sizeof calls) calls[n] = what, calls[n + 1] = 0;
}
static int hos_vcores_on(void) { return vcores_on; }
static int hos_vcore_yield(void) {
    call('v');
    int kept = 0;
    if (vcores_on && cur && cur->vc_held) {
        static const int held_after[4] = {1, 1, 2, 0};   /* (the thread starts on core 0: vc_held 1) */
        cur->vc_held = held_after[outcome];
        kept = outcome == 0;
    }
    call('V');
    return kept;
}
static int hos_ab_value(const char *name, int v) { (void)name; return v; }
static void SwitchToThread(void) { call('S'); }
static void YieldProcessor(void) { call('P'); }
static void hos_vcore_paused(void) { call('C'); }
@CUT@
static int bad;
static void yield(HosThread *t, int how, int want_hint, int os, const char *what) {
    Ctx c = {{0}};
    if (t) t->vc_held = 1;
    cur = t, outcome = how, calls[0] = 0;
    _ZN2nn2os11YieldThreadEv(&c);
    char want[8];
    snprintf(want, sizeof want, "vV%s%s", os ? "S" : "", want_hint ? "PC" : "");
    if (strcmp(calls, want)) {
        printf("FAIL: %s: the calls were %s, not %s (v/V: the virtual-core yield begins/decides, S: the OS yield, P: the "
               "hint, C: the hint counted)\n", what, calls, want);
        bad = 1;
    }
}
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const int pause = atoi(argv[1]), os = atoi(argv[2]);   /* (what the environment asks: env_on's rule, from the runner) */
    HosThread t = {1};
    const int hint = pause && !os;
    yield(&t, 0, hint, os, "a yield that kept its core all along");
    putenv(pause ? "HOS_YIELD_PAUSE=0" : "HOS_YIELD_PAUSE=1");   /* (read once: changes nothing now) */
    yield(&t, 0, hint, os, "the same after HOS_YIELD_PAUSE is set the other way (read once)");
    yield(&t, 1, 0, os, "a yield that gave its core up and took the same core again");
    yield(&t, 2, 0, os, "a yield that gave its core up and moved to another core");
    yield(&t, 3, 0, os, "a yield that gave its core up and took none");
    yield(NULL, 0, 0, os, "a thread with no guest thread");
    vcores_on = 0;
    yield(&t, 0, 0, os, "the virtual cores off");
    if (!bad) printf("ok %s\n", argv[3]);
    return bad;
}
'''

# (HOS_YIELD_PAUSE, HOS_OS_YIELD: None is unset) and whether env_on's rule reads each as on
CASES = [(None, None), ("0", None), ("1", None), ("off", None), ("true", None),
         (None, "0"), ("0", "0"), ("1", "0"),
         (None, "1"), ("0", "1"), ("1", "1")]
ON = {None: 0, "0": 0, "off": 0, "1": 1, "true": 1}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc"))
    a = p.parse_args()
    if not a.cc:
        raise SystemExit("no C compiler: give --cc or CC, or put clang, gcc or cc on the PATH")
    src = (ROOT / "host" / "hos_thread.c").read_text(encoding="utf-8")
    cut = "\n".join(block(src, m) for m in ("static int os_yield(void) {", "static int yield_pause(void) {",
                                            "HLE(_ZN2nn2os11YieldThreadEv) {"))
    bad = 0
    with tempfile.TemporaryDirectory(prefix="yield-pause-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture.exe"
        c.write_text(FIXTURE.replace("@CUT@", cut), encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-Wno-unused-parameter",
                        "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c), "-o", str(exe)], check=True)
        for pause, os_ in CASES:
            env = {k: v for k, v in os.environ.items() if k not in ("HOS_YIELD_PAUSE", "HOS_OS_YIELD", "HOS_AB")}
            if pause is not None:
                env["HOS_YIELD_PAUSE"] = pause
            if os_ is not None:
                env["HOS_OS_YIELD"] = os_
            label = "HOS_YIELD_PAUSE=%s HOS_OS_YIELD=%s" % ("unset" if pause is None else repr(pause),
                                                           "unset" if os_ is None else repr(os_))
            r = subprocess.run([str(exe), str(ON[pause]), str(ON[os_]), label], env=env, capture_output=True, text=True)
            print(r.stdout.strip())
            bad |= r.returncode != 0
    print("FAIL" if bad else "PASS: YieldThread with and without HOS_YIELD_PAUSE and HOS_OS_YIELD")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
