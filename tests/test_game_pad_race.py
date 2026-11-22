"""The controller's records for mods (host/game/pad.c), shared between the game's job workers and the main thread, without a
game. As tests/test_game_camera_race.py does for the camera:

- Every schedule (tests/interleave.h): a read of the controller on a worker, during which a held button's time runs out
  (the last press: the hook turns itself off, `active` 0), against the main thread pressing another (game_pad_press, which
  turns it on). Whatever the order, the new press must still be applied: `active` 1 after both, and the next read holds
  the button. A worker that stored its 0 after the main thread's 1 turned the hook off with a press pending.
- The same calls on two real threads at once, many times, under ThreadSanitizer where the compiler links it: no data race
  on the records (the player's read and the mods' replacement are copied as they are written: their bytes are atomics,
  under each record's sequence count). Without ThreadSanitizer this half is skipped, and says so.

    python -I -B tests/test_game_pad_race.py [--cc gcc]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the harness takes its threads from pthreads"}

ROOT = Path(__file__).resolve().parents[1]

SCHEDULES = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int64_t fake_now;
int64_t hos_now_ns(void) { return fake_now; }

#define INTERLEAVE_ATOMICS
#include "interleave.h"
#include "game/pad.c"

/* B held until 150, the clock at 200: the next read finds it gone and turns the hook off */
static void reset(void) {
    for (int i = 0; i < GAME_PAD_BUTTONS; i++) game_pad_press_set(i, 0);
    game_pad_watch(0);
    game_pad_set(0, NULL, 0);
    fake_now = 100;
    game_pad_press(1, 150);
    fake_now = 200;
}
static void worker_read(void) {
    uint64_t buttons = 0;
    int32_t stick[4] = {0, 0, 0, 0};
    game_pad_hook(1, &buttons, stick);
}
static void press_a(void) { game_pad_press(0, 1000); }

static int check(int k, int j) {
    uint64_t buttons = 0;
    int32_t stick[4] = {0, 0, 0, 0};
    const int on = game_pad_active();
    game_pad_hook(1, &buttons, stick);
    const int ok = on && (buttons & 1u);
    if (!ok) fprintf(stderr, "  (%d, %d): active %d, the next read's buttons %#llx (A is bit 0)\n", k, j, on,
                     (unsigned long long)buttons);
    return ok;
}

int main(void) {
    return il_each("a press made while a worker's read ends another", reset, worker_read, press_a, check) ? 1 : 0;
}
"""

STRESS = r"""
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static int64_t clock_ns;
int64_t hos_now_ns(void) { return __atomic_add_fetch(&clock_ns, 1, __ATOMIC_RELAXED); }

#include "game/pad.c"

enum { ROUNDS = 20000 };
static int stop;

static void *worker(void *p) {
    (void)p;
    for (int i = 0; !__atomic_load_n(&stop, __ATOMIC_ACQUIRE); i++) {
        uint64_t buttons = (uint64_t)i & 0xffffu;
        int32_t stick[4] = {i, -i, 0, 0};
        game_pad_hook(1, &buttons, stick);
    }
    return NULL;
}

int main(void) {
    pthread_t t;
    game_pad_watch(1);
    if (pthread_create(&t, NULL, worker, NULL)) return 2;
    int seen = 0;
    for (int i = 0; i < ROUNDS; i++) {
        GamePad last, pad = {1, (uint32_t)i & 0xffffu, {i, i, -i, -i}};
        seen += game_pad_last(&last) == 1;
        game_pad_set(i & 1, &pad, (uint32_t)i & 3u);
        game_pad_press(i & 15, hos_now_ns() + 50);
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    pthread_join(t, NULL);
    printf("pad on two threads: %d of %d reads live\n", seen, ROUNDS);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    if os.name == "nt":
        print("SKIP: the harness takes its threads from pthreads")
        return
    failed = []
    with tempfile.TemporaryDirectory(prefix="pad-race-") as tmp:
        tmp = Path(tmp)
        inc = ["-I", str(ROOT / "tests"), "-I", str(ROOT / "host")]
        src, exe = tmp / "schedules.c", tmp / "schedules"
        src.write_text(SCHEDULES, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror"] + inc + [str(src), "-o", str(exe),
                       "-lpthread"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
        print(r.stdout + r.stderr, end="")
        if r.returncode:
            failed.append("a press made while another expires")
        src, exe = tmp / "stress.c", tmp / "stress"
        src.write_text(STRESS, encoding="utf-8")
        tsan = subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer"] + inc +
                              [str(src), "-o", str(exe), "-lpthread"], capture_output=True, text=True)
        if tsan.returncode:
            print("SKIP: the two threads under ThreadSanitizer: %s does not link it" % a.cc)
        else:
            env = dict(os.environ, TSAN_OPTIONS="halt_on_error=1:exitcode=66")
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300, env=env)
            print(r.stdout, end="")
            if r.returncode:
                print(r.stderr[-3000:], end="")
                failed.append("a data race on the records (ThreadSanitizer)" if r.returncode == 66 else
                              "the two threads exited %d" % r.returncode)
    if failed:
        raise SystemExit("FAIL: " + "; ".join(failed))
    print("PASS: the controller's records: a press made while another expires stays, and no data race on them")


if __name__ == "__main__":
    main()
