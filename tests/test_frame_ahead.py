"""The frame limiter's GPU wait runs one frame further behind; every other sync wait is as the game asks.

OoT's frame limiter (f_8042cd20) waits once a frame, with no timeout, for the fence set at the end of the frame before: the
nvnSyncWait whose return address is 0x8042cde0. host/nvn_native.c makes that one wait wait for the fence the limiter's wait
before it asked for (two frames ahead at most), unless HOS_FRAME_AHEAD=0. Any other caller's wait (the game's waits before it
reads GPU results back) must still wait for its own fence: an earlier experiment that answered every untimed wait early drew
dark frames.

The fixture is built from the real NV(nvnSyncWait) body, at -O2, with a fake GPU whose finished fence the test sets. It checks:
- the limiter's first wait returns at once, and each later one waits for the previous call's fence, not its own;
- a wait from any other return address waits for its own fence;
- with HOS_FRAME_AHEAD=0 the limiter waits for its own fence again.

python tests/test_frame_ahead.py [--cc clang] [--source host/nvn_native.c]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    """The source text of the function block starting at marker, braces balanced."""
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


FIXTURE = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t x[32]; } Ctx;
typedef struct { uint32_t magic, fenced; uint64_t fence; } nvn_sync;
typedef long long LONG64;
static LONG64 InterlockedIncrement64(volatile LONG64 *p) { return ++*p; }
#define P(i) ((void *)(uintptr_t)c->x[i])
#define U64(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define NV(name) __attribute__((noinline)) static void n_##name(Ctx *c, void *u_)
enum { NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED = 0, NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED = 1,
       NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED = 2 };
static void hos_log(const char *fmt, ...) { (void)fmt; }
static int sync_log(void) { return 0; }
static int env_value_off(const char *v) { return !strcmp(v, "0"); }
static int env_on(const char *name) { const char *v = getenv(name); return v && !env_value_off(v); }
static int hos_vcore_away(void) { return 0; }
static void hos_vcore_back(void) {}
static int64_t hos_now_ns(void) { return 0; }
static void wait_note(int kind, int64_t t0) { (void)kind; (void)t0; }
static void held_flush(void) {}
static uint64_t rx_nvn_fence(void) { return 1000; }
static uint64_t rx_nvn_replayed(void) { return 0; }
/* the fake GPU: fences up to done are finished; a blocking wait records what it waited for and "finishes" it */
static uint64_t done, waited_for;
static int rx_nvn_wait(uint64_t fence, uint64_t timeout) {
    if (fence <= done) return 1;
    if (!timeout) return 0;
    waited_for = fence;
    done = fence;
    return 1;
}
/* the fake replay: fences up to replayed are replayed (the game's memory read); a blocking wait records what it waited for */
static uint64_t replayed, replay_waited_for;
static int rx_nvn_replayed_wait(uint64_t fence, uint64_t timeout) {
    if (fence <= replayed) return 1;
    if (!timeout) return 0;
    replay_waited_for = fence;
    replayed = fence;
    return 1;
}
''' + "%BODY%" + r'''
static uint64_t wait(uint64_t lr, uint64_t fence) {   /* what the call waited for: 0 none */
    static nvn_sync s;
    Ctx c;
    memset(&c, 0, sizeof c);
    s.fenced = 1, s.fence = fence;
    c.x[0] = (uint64_t)(uintptr_t)&s;
    c.x[1] = ~0ull >> 1;   /* (no timeout, as the limiter asks) */
    c.x[30] = lr;
    waited_for = 0, replay_waited_for = 0;
    n_nvnSyncWait(&c, NULL);
    if (c.x[0] == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED) { fprintf(stderr, "FAIL: a wait timed out\n"); exit(1); }
    return waited_for;
}
#define EXPECT(got, want, what) do { uint64_t g_ = (got); if (g_ != (want)) { \
    fprintf(stderr, "FAIL: %s: waited for fence %llu, expected %llu\n", what, (unsigned long long)g_, (unsigned long long)(want)); \
    return 1; } } while (0)
int main(int argc, char **argv) {
    const uint64_t limiter = 0x8042cde0ull, other = 0x80123450ull;
    if (argc > 1 && !strcmp(argv[1], "off")) {
        done = 0;
        EXPECT(wait(limiter, 10), 10, "the limiter with HOS_FRAME_AHEAD=0");
        EXPECT(wait(limiter, 11), 11, "the limiter with HOS_FRAME_AHEAD=0, next frame");
        puts("PASS (HOS_FRAME_AHEAD=0): the limiter waits for its own fence");
        return 0;
    }
    done = 0, replayed = 0;
    EXPECT(wait(limiter, 10), 0, "the limiter's first wait (nothing asked before)");
    EXPECT(replay_waited_for, 10, "the limiter's first wait on the replay (the frame before must be replayed)");
    EXPECT(wait(limiter, 11), 10, "the limiter's second wait");
    EXPECT(replay_waited_for, 11, "the limiter's second wait on the replay");
    replayed = 12;
    done = 10;
    EXPECT(wait(limiter, 12), 11, "the limiter, its frame before replayed already: the GPU two frames back only");
    EXPECT(replay_waited_for, 0, "no replay wait for a fence replayed already");
    EXPECT(wait(other, 20), 20, "another caller's wait");
    EXPECT(replay_waited_for, 0, "another caller's wait never waits on the replay alone");
    EXPECT(wait(limiter, 13), 0, "the limiter, its fence before last already finished");
    EXPECT(replay_waited_for, 0, "no replay wait for a fence the GPU has finished (it was replayed before it ran)");
    EXPECT(wait(limiter, 30), 0, "the limiter, fence 13 finished by the other caller's wait");
    EXPECT(wait(limiter, 31), 30, "the limiter waits for the fence its wait before asked for");
    EXPECT(replay_waited_for, 31, "and for its frame before to be replayed");
    puts("PASS: the limiter waits for the frame before last; other waits for their own fence");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang", help="C compiler (clang or gcc)")
    p.add_argument("--source", default=str(ROOT / "host" / "nvn_native.c"), type=Path, help="nvn_native.c to test")
    a = p.parse_args()

    body = block(a.source.resolve().read_text(encoding="utf-8"), "NV(nvnSyncWait)")
    cc = shutil.which(a.cc)
    if not cc:
        raise SystemExit("test_frame_ahead: no C compiler %r (pass --cc)" % a.cc)
    with tempfile.TemporaryDirectory(prefix="frame-ahead-") as temp:
        d = Path(temp)
        src = d / "fixture.c"
        exe = d / "fixture.exe"
        src.write_text(FIXTURE.replace("%BODY%", body), encoding="utf-8")
        subprocess.run([cc, "-std=c11", "-O2", "-Wno-everything" if "clang" in Path(cc).name else "-w", str(src), "-o", str(exe)],
                       check=True)
        for args, env in (([], {}), (["off"], {"HOS_FRAME_AHEAD": "0"})):
            import os
            result = subprocess.run([str(exe)] + args, capture_output=True, text=True, env={**os.environ, **env})
            print(result.stdout, end="")
            if result.returncode != 0:
                print(result.stderr, end="")
                raise SystemExit("test_frame_ahead: failed")


if __name__ == "__main__":
    main()
