"""nvnSyncWait answers FAILED for a sync that was initialised and never fenced, as the console's driver does (no game or GPU
required, #1515): the host answered TIMEOUT_EXPIRED, which tells a caller to try again, where the console tells it the wait
cannot succeed. The first few such waits are logged with the caller's address, so a run shows whether the game ever does this.

The fixture compiles nvnSyncInitialize and nvnSyncWait as they are in host/nvn_native.c (cut with tests/srccut.py), the
nvn_sync type from gpu/render/rx_nvn.h and the result codes from gpu/render/nvn_api.h, with stubs for the renderer's fence
calls (a fake GPU whose finished fence and whose "reaches the fence during a wait" the check sets), the clock and the log.
It checks the five answers the console and the host agree on or differ in: a sync never fenced (any timeout, the infinite one
included: it must not wait on the GPU at all, and must not flush held work), a fenced sync the GPU already passed (0), a
fenced sync not done on a poll (2), a fenced sync done during the wait (1), a sync marked signalled (a window-acquire
sync or one made from a native handle: 0), and that a sync fenced after a first failed wait answers as a fenced one.

python -I -B tests/test_nvn_sync_wait.py [--cc clang] [--source host/nvn_native.c]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]


FIXTURE = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
typedef volatile long LONG;
__attribute__((unused)) static LONG InterlockedIncrement(volatile LONG *p) { return __sync_add_and_fetch(p, 1); }
#endif

typedef struct { uint64_t x[32]; } Ctx;
/* TYPES */
#define GP(a) ((void *)(uintptr_t)(a))
#define P(i) ((void *)(c->x[i] ? GP(c->x[i]) : NULL))
#define U64(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define NV(name) __attribute__((noinline, unused)) static void n_##name(Ctx *c, void *u_)
#define NVN_MAGIC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

/* the log: every line kept, so the check can read them */
static char log_lines[64][240];
static int nlogs;
static void hos_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    if (nlogs < 64) vsnprintf(log_lines[nlogs], sizeof log_lines[0], fmt, a);
    nlogs++;
    va_end(a);
}
/* the clock: every read is 1 ms later */
static int64_t clock_ns;
int64_t hos_now_ns(void) { return clock_ns += 1000000; }
static int env_on(const char *name) { (void)name; return 0; }
static int sync_log(void) { return 0; }   /* (HOS_NVN_SYNC_LOG's own line is not under test) */

/* the fake GPU: fences up to gpu_done are finished, up to gpu_latest are submitted, and a wait with a timeout sees the GPU
   reach reach_in_wait (when it is set) */
static uint64_t gpu_latest, gpu_done, reach_in_wait;
static int gpu_waits, flushes, vcore_away_calls, vcore_back_calls, noted[3];
static uint64_t last_wait_timeout;
uint64_t rx_nvn_fence(void) { return gpu_latest; }
uint64_t rx_nvn_replayed(void) { return gpu_done; }
int rx_nvn_wait(uint64_t fence, uint64_t timeout_ns) {
    gpu_waits++;
    last_wait_timeout = timeout_ns;
    if (fence <= gpu_done) return 1;
    if (timeout_ns && reach_in_wait && fence <= reach_in_wait) { gpu_done = reach_in_wait; return 1; }
    return 0;
}
static void held_flush(void) { flushes++; }
int hos_vcore_away(void) { vcore_away_calls++; return 1; }
void hos_vcore_back(void) { vcore_back_calls++; }
static void wait_note(int kind, int64_t t0) { (void)t0; noted[kind]++; }

/* SYNC */

static int fails;
static void check(int ok, const char *what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}
static void reset_gpu(void) {
    gpu_latest = 12, gpu_done = 10, reach_in_wait = 0;
    gpu_waits = flushes = vcore_away_calls = vcore_back_calls = 0;
    noted[0] = noted[1] = noted[2] = 0;
    last_wait_timeout = 0;
}
/* nvnSyncWait(sync, timeout): the result, as the guest reads it from x0 */
static uint64_t sync_wait(nvn_sync *s, uint64_t timeout, uint64_t lr) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)s, c.x[1] = timeout, c.x[30] = lr;
    n_nvnSyncWait(&c, NULL);
    return c.x[0];
}
static int count_logs(const char *needle) {
    int n = 0;
    for (int i = 0; i < nlogs && i < 64; i++) n += strstr(log_lines[i], needle) != NULL;
    return n;
}
int main(void) {
    nvn_sync s;
    Ctx c;

    /* a sync that nvnSyncInitialize made and nothing fenced: FAILED, whatever the timeout */
    reset_gpu();
    memset(&s, 0xAB, sizeof s);
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&s;
    n_nvnSyncInitialize(&c, NULL);
    check(c.x[0] == 1 && s.fenced == 0 && s.fence == 0, "nvnSyncInitialize leaves a sync never fenced (fenced 0, fence 0), answering 1");
    check(sync_wait(&s, 0, 0x1111) == NVN_SYNC_WAIT_RESULT_FAILED, "never fenced, timeout 0 (a poll): FAILED");
    check(sync_wait(&s, 1000000, 0x1112) == NVN_SYNC_WAIT_RESULT_FAILED, "never fenced, timeout 1 ms: FAILED");
    check(sync_wait(&s, ~0ull, 0x1113) == NVN_SYNC_WAIT_RESULT_FAILED, "never fenced, the all-ones infinite timeout: FAILED");
    check(gpu_waits == 0, "a sync never fenced asks the GPU for nothing (an infinite wait on it would never end)");
    check(flushes == 0 && vcore_away_calls == 0 && noted[0] + noted[1] == 0, "and flushes no held work, gives no core up and counts no GPU wait");

    /* the log: the first 8 of these waits each say so, with the sync and the caller; later ones are silent */
    check(count_logs("never fenced") == 3, "each of the three waits so far logged one line saying the sync was never fenced");
    check(strstr(log_lines[0], "1111") != NULL, "the first line names the caller's address");
    for (int i = 0; i < 20; i++) sync_wait(&s, 0, 0x2000 + (uint64_t)i);
    check(count_logs("never fenced") == 8, "23 waits in all: the first 8 are logged and no more");
    check(sync_wait(&s, 0, 0x3000) == NVN_SYNC_WAIT_RESULT_FAILED, "a later wait still answers FAILED");

    /* a sync fenced after that answers as a fenced sync, with no line */
    reset_gpu();
    nlogs = 0;
    s.fenced = 1, s.fence = 5;
    check(sync_wait(&s, 0, 0x4000) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, "fenced after a failed wait, fence 5 and the GPU at 10: already signalled (0)");
    check(count_logs("never fenced") == 0 && nlogs == 0, "a fenced sync writes no line");
    check(flushes == 0 && noted[0] + noted[1] == 0, "an already signalled sync flushes nothing and counts no wait");

    /* a fenced sync the GPU has not reached: a poll times out */
    reset_gpu();
    s.fenced = 1, s.fence = 20;
    check(sync_wait(&s, 0, 0x4001) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED, "fenced, not done, timeout 0: TIMEOUT_EXPIRED (2)");
    check(flushes == 1, "a wait on a fence past the submitted ones flushes what is held, once");
    check(noted[1] == 1 && noted[0] == 0, "and is counted as a poll that timed out");
    check(vcore_away_calls == 1 && vcore_back_calls == 1, "the guest's core is given up for the wait and taken again");
    check(last_wait_timeout == 0, "the poll waits 0 ns for the GPU (HOS_NVN_SYNC_BLOCK unset)");

    /* a fenced sync the GPU reaches during the wait */
    reset_gpu();
    s.fenced = 1, s.fence = 12, reach_in_wait = 12;
    check(sync_wait(&s, 1000000, 0x4002) == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED, "fenced, done during the wait: CONDITION_SATISFIED (1)");
    check(noted[0] == 1 && noted[1] == 0 && flushes == 0, "counted as a wait that blocked; nothing held was flushed (the fence was submitted)");

    /* a sync marked signalled (a window-acquire sync, or one made from a native handle) */
    reset_gpu();
    nlogs = 0;
    s.fenced = 3, s.fence = 0;
    check(sync_wait(&s, 0, 0x4003) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, "a sync marked signalled (3): already signalled (0)");
    check(sync_wait(&s, ~0ull, 0x4004) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, "and with the infinite timeout too");
    check(nlogs == 0 && flushes == 0, "with no line and no flush");

    /* nvnSyncInitialize again on a fenced sync: never fenced once more */
    reset_gpu();
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&s;
    n_nvnSyncInitialize(&c, NULL);
    check(sync_wait(&s, 0, 0x4006) == NVN_SYNC_WAIT_RESULT_FAILED, "initialised again: never fenced once more, FAILED");
    return fails ? 1 : 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang", help="C compiler (clang or gcc)")
    p.add_argument("--source", default=str(ROOT / "host" / "nvn_native.c"), type=Path,
                   help="nvn_native.c to test (main's file shows the failing case)")
    a = p.parse_args()

    source = a.source.resolve().read_text(encoding="utf-8")
    rx_nvn = (ROOT / "gpu" / "render" / "rx_nvn.h").read_text(encoding="utf-8")
    nvn_api = (ROOT / "gpu" / "render" / "nvn_api.h").read_text(encoding="utf-8")
    sync_type = "typedef struct { uint32_t magic, fenced; uint64_t fence; } nvn_sync;"
    if rx_nvn.count(sync_type) != 1:
        raise SystemExit("FAIL: gpu/render/rx_nvn.h no longer has the nvn_sync type the fixture takes: " + sync_type)
    results = block(nvn_api, "typedef enum {\n    NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED") + " NVNsyncWaitResult;"
    code = (FIXTURE.replace("/* TYPES */", sync_type + "\n" + results)
            .replace("/* SYNC */", block(source, "NV(nvnSyncInitialize)") + "\n" + block(source, "NV(nvnSyncWait)")))

    cc = shutil.which(a.cc)
    if not cc:
        raise SystemExit("test_nvn_sync_wait: no C compiler %r (pass --cc)" % a.cc)
    with tempfile.TemporaryDirectory(prefix="nvn-sync-wait-") as temp:
        d = Path(temp)
        src, exe = d / "fixture.c", d / "fixture.exe"
        src.write_text(code, encoding="utf-8")
        subprocess.run([cc, "-std=c11", "-O2", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror",
                        str(src), "-o", str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        print(result.stdout, end="")
        print(result.stderr, end="", file=sys.stderr)
        if result.returncode != 0:
            raise SystemExit("test_nvn_sync_wait: nvnSyncWait answers a sync never fenced, or one of the other cases, "
                             "differently from the console (exit %d)" % result.returncode)
        print("PASS: a sync never fenced answers FAILED and logs its first 8 waits; the other answers are unchanged")


if __name__ == "__main__":
    main()
