"""The game's own NVN waits go back to a virtual core as a guest wait does (host/nvn_native.c, HOS_VCORE_SERIAL_SPIN).

With HOS_VCORE_SERIAL_SPIN a serial thread back from host-only work (hos_vcore_back: a submission's replay, a present)
asks a holder as good as itself to give its core up at once; back from a wait of the guest's own
(hos_vcore_back_guest) it leaves that holder its time slice, as the console would: the thread blocks there on the console
too. nvnSyncWait on a fence not yet reached (OoT's main thread waits so for the frame before, with threaded rendering),
nvnQueueFinish and nvnWindowAcquireTexture (the frame's pacing: the console blocks there until a window texture is free)
are the game's waits, so they go back the guest's way (#1974's second review). A submission's replay and a present are
host work and keep hos_vcore_back.

The real nvnSyncWait, nvnQueueFinish and nvnWindowAcquireTexture are cut from the source and run over stubs: the
calling thread holds a core and gives it up for each block (hos_vcore_away), and each way back is counted apart. The
cases: an unsignaled fence the wait times out on, one reached during the wait, one already reached (no block, no way
back), a queue finish, and a paced acquire (the stub stands for hos_vi_native_acquire's block). The replay's and the
present's way back is read from their bodies.

python -I -B tests/test_nvn_guest_waits.py [--cc clang]   (default: $CC, else clang, gcc or cc, whichever is found first)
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

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t x[32]; } Ctx;
/* (only the fields the three waits read: host/nvn_native.c's own structs have more) */
typedef struct { int fenced; uint64_t fence; } nvn_sync;
typedef struct { int active, next, ntex; } nvn_win;
enum { NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED,
       NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED, NVN_SYNC_WAIT_RESULT_FAILED };
enum { NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS };
#define P(i) ((void *)(uintptr_t)c->x[i])
#define I(i) ((int)c->x[i])
#define U64(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define NV(name) static void n_##name(Ctx *c, void *u_)
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
static int64_t hos_now_ns(void) { static int64_t now; return now += 1000; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
static int env_on(const char *name) { (void)name; return 0; }   /* (HOS_NVN_SYNC_BLOCK unset) */
static int sync_log(void) { return 0; }
static void held_flush(void) {}
static uint64_t rx_nvn_fence(void) { return 0; }
static uint64_t rx_nvn_replayed(void) { return 0; }
static void wait_note(int kind, int64_t t0) { (void)kind, (void)t0; }
/* the calling thread, a serial one: it holds its core until a block gives it up, and takes one again after it */
static int held = 1, aways, host_backs, guest_backs, blocked;
static int hos_vcore_away(void) { check(held, "a block gives up a core the thread holds"); held = 0, aways++; return 1; }
static void hos_vcore_back(void) { check(!held, "a way back after a block"); held = 1, host_backs++; }
static void hos_vcore_back_guest(void) { check(!held, "a way back after a block"); held = 1, guest_backs++; }
/* the GPU: the fence the waits reach (0: none yet), and the one it reaches during a timed wait */
static uint64_t reached, reached_in_wait;
static int rx_nvn_wait(uint64_t fence, uint64_t timeout_ns) {
    if (timeout_ns) {
        check(!held, "the timed wait runs without the core");
        blocked++;
        reached = reached_in_wait;
    }
    return fence <= reached;
}
static void rx_nvn_finish(void) { check(!held, "the queue finish runs without the core"); blocked++; }
static int paced;   /* (hos_vi_native_acquire: the frame's pacing, which blocks until a window texture is free) */
static void hos_vi_native_acquire(int textures) { check(!held && textures == 3, "the paced acquire runs without the core"); paced++; }
@WAITS@
static void reset(void) { held = 1, aways = host_backs = guest_backs = blocked = paced = 0; reached = reached_in_wait = 0; }
static void back_as_guest(const char *what) {
    if (aways != 1 || guest_backs != 1 || host_backs != 0 || !held) {
        printf("FAIL: %s: %d away, %d back as a guest wait, %d as host-only work (the game's own wait: 1, 1, 0)\n", what,
               aways, guest_backs, host_backs);
        bad = 1;
    }
}
int main(void) {
    Ctx c;
    nvn_sync s;

    reset();   /* a fence the GPU has not reached: the wait times out */
    memset(&c, 0, sizeof c), s.fenced = 1, s.fence = 5;
    c.x[0] = (uint64_t)(uintptr_t)&s, c.x[1] = 16000000;
    n_nvnSyncWait(&c, 0);
    check(c.x[0] == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED && blocked == 1, "(an unsignaled fence: the wait timed out)");
    back_as_guest("nvnSyncWait on an unsignaled fence, timed out");

    reset();   /* the GPU reaches it during the wait */
    memset(&c, 0, sizeof c), s.fenced = 1, s.fence = 5, reached_in_wait = 5;
    c.x[0] = (uint64_t)(uintptr_t)&s, c.x[1] = 16000000;
    n_nvnSyncWait(&c, 0);
    check(c.x[0] == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED && blocked == 1, "(the fence reached during the wait)");
    back_as_guest("nvnSyncWait on a fence reached during the wait");

    reset();   /* already reached: no block, so no way back either */
    memset(&c, 0, sizeof c), s.fenced = 1, s.fence = 5, reached = 5;
    c.x[0] = (uint64_t)(uintptr_t)&s, c.x[1] = 16000000;
    n_nvnSyncWait(&c, 0);
    check(c.x[0] == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED && !aways && !host_backs && !guest_backs && held,
          "nvnSyncWait on a fence already reached keeps the core");

    reset();
    memset(&c, 0, sizeof c);
    n_nvnQueueFinish(&c, 0);
    check(blocked == 1, "(the queue finish waited)");
    back_as_guest("nvnQueueFinish");

    reset();   /* the frame's pacing: the acquire blocks until a window texture is free */
    nvn_win w = {3, 7, 3};
    memset(&c, 0, sizeof c);
    int index = -1;
    c.x[0] = (uint64_t)(uintptr_t)&w, c.x[1] = 0, c.x[2] = (uint64_t)(uintptr_t)&index;
    n_nvnWindowAcquireTexture(&c, 0);
    check(paced == 1 && index == 1 && c.x[0] == NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS, "(the acquire was paced)");
    back_as_guest("nvnWindowAcquireTexture, paced");

    if (!bad) puts("ok");
    return bad;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc"))
    parser.add_argument("--source", type=Path, default=ROOT / "host/nvn_native.c")
    args = parser.parse_args()
    src = args.source.read_text(encoding="utf-8")
    waits = [block(src, marker) for marker in ("NV(nvnSyncWait) {", "NV(nvnQueueFinish) {", "NV(nvnWindowAcquireTexture) {")]
    # (host work keeps the early request: the replay of a submission, and the present)
    failed = []
    for marker, call in (("NV(nvnQueueSubmitCommands) {", "rx_nvn_submit_q(h, n, (uint64_t)(uintptr_t)q);"),
                         ("NV(nvnQueuePresentTexture) {", "rx_nvn_present(win_tex(o, i), o->crop);")):
        body = block(src, marker)
        after = body[body.index(call):] if call in body else ""
        if "if (away) hos_vcore_back();" not in after:
            failed.append("%s: the host work (%s) is not followed by hos_vcore_back" % (marker, call))
    compiler = shutil.which(args.cc or "")
    if not compiler:
        raise SystemExit("C compiler not found: %s" % args.cc)
    with tempfile.TemporaryDirectory(prefix="nvn-guest-waits-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.c").write_text(HARNESS.replace("@WAITS@", "\n".join(waits)), encoding="utf-8")
        exe = folder / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([compiler, "-std=c11", "-O1", "-w", str(folder / "fixture.c"), "-o", str(exe)], check=True, timeout=120)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(result.stdout, end="")
        if result.returncode or "ok" not in result.stdout:
            failed.append("the game's own NVN waits do not go back to a core as a guest wait")
    if failed:
        raise SystemExit("FAIL: " + "; ".join(failed))
    print("the game's NVN waits go back as guest waits; the replay and the present as host work")


if __name__ == "__main__":
    main()
