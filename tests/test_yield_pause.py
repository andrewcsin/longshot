"""nn::os::YieldThread and HOS_YIELD_PAUSE (host/hos_thread.c): the HLE, os_yield and yield_pause as they are, cut out of
the source and compiled with stand-ins that count the calls. Checked:

- unset: a yield hands the virtual core on (hos_vcore_yield) and returns, no OS yield and no pause hint, as on main;
- HOS_YIELD_PAUSE=1: a yield that keeps its core runs one pause hint; one that no longer holds a core (the yield gave it
  away), a thread with no guest thread, or virtual cores off runs none;
- HOS_OS_YIELD=1: the OS yield, never the hint, with or without HOS_YIELD_PAUSE.

python -I -B tests/test_yield_pause.py [--cc clang]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the test's folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "longshot_env.h"
typedef struct { int vc_held; } HosThread;
typedef struct { unsigned long long x[31]; } Ctx;
#define HLE(name) static void name(Ctx *c)
static HosThread *cur;
static int vcores_on = 1, yields, os_yields, hints, give_away;
static int hos_vcores_on(void) { return vcores_on; }
static void hos_vcore_yield(void) { yields++; if (give_away && cur) cur->vc_held = 0; }
static int hos_ab_value(const char *name, int v) { (void)name; return v; }
static void SwitchToThread(void) { os_yields++; }
static void YieldProcessor(void) { hints++; }
@CUT@
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
int main(int argc, char **argv) {
    const int pause = atoi(argv[1]), os = atoi(argv[2]);
    HosThread t = {1};
    Ctx c = {{0}};
    cur = &t;
    _ZN2nn2os11YieldThreadEv(&c);
    check(yields == 1, "a yield hands the virtual core on");
    check(os_yields == (os ? 1 : 0), "the OS yield only with HOS_OS_YIELD=1");
    check(hints == (pause && !os ? 1 : 0), "one pause hint with HOS_YIELD_PAUSE=1 while the core is kept, never beside the OS yield");
    give_away = 1, t.vc_held = 1;
    _ZN2nn2os11YieldThreadEv(&c);
    check(hints == (pause && !os ? 1 : 0), "no hint when the yield gave the core away");
    give_away = 0, t.vc_held = 1, cur = NULL;
    _ZN2nn2os11YieldThreadEv(&c);
    check(hints == (pause && !os ? 1 : 0), "no hint for a thread with no guest thread");
    cur = &t, vcores_on = 0;
    _ZN2nn2os11YieldThreadEv(&c);
    check(hints == (pause && !os ? 1 : 0), "no hint with the virtual cores off");
    if (!bad) printf("ok HOS_YIELD_PAUSE=%d HOS_OS_YIELD=%d\n", pause, os);
    return bad;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang")
    a = p.parse_args()
    src = (ROOT / "host" / "hos_thread.c").read_text(encoding="utf-8")
    cut = "\n".join(block(src, m) for m in ("static int os_yield(void) {", "static int yield_pause(void) {",
                                            "HLE(_ZN2nn2os11YieldThreadEv) {"))
    bad = 0
    with tempfile.TemporaryDirectory(prefix="yield-pause-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture.exe"
        c.write_text(FIXTURE.replace("@CUT@", cut), encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-Wno-unused-parameter",
                        "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c), "-o", str(exe)], check=True)
        for pause, os_ in ((0, 0), (1, 0), (0, 1), (1, 1)):
            env = {k: v for k, v in os.environ.items() if k not in ("HOS_YIELD_PAUSE", "HOS_OS_YIELD")}
            if pause:
                env["HOS_YIELD_PAUSE"] = "1"
            if os_:
                env["HOS_OS_YIELD"] = "1"
            r = subprocess.run([str(exe), str(pause), str(os_)], env=env, capture_output=True, text=True)
            print(r.stdout.strip())
            bad |= r.returncode != 0
    print("FAIL" if bad else "PASS: YieldThread with and without HOS_YIELD_PAUSE and HOS_OS_YIELD")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
