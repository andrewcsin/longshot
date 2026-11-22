"""The gameplay camera's records for mods (host/game/camera.c), shared between the game's job workers and the main thread,
without a game.

The game's hooks (the view, its matrix, its field of view) record on whichever worker builds the view; mods read the
record (game_camera_last) and set an override (game_camera_set) on the main thread, and watching begins and ends there
(game_camera_watch). Two halves:

- Every schedule (tests/interleave.h, cutting one thread into the other at each atomic operation of the source): a
  matrix hook that began while watching, against the main thread ending watching and beginning it again. Beginning again
  forgets the matrix recorded before (matrix_ns 0 until a view built since records one): a hook in flight across it must
  not record over the reset afterwards, wherever it was when the reset came.
- The same calls on two real threads at once, many times, built with ThreadSanitizer where the compiler links it: no data
  race on the records (the record and the override are copied as they are written: their bytes are atomics, under each
  record's sequence count). Without ThreadSanitizer this half is skipped, and says so.

    python -I -B tests/test_game_camera_race.py [--cc gcc]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the harness takes its threads from pthreads"}

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "host" / "game" / "camera.c"

SCHEDULES = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int64_t fake_now;
int64_t hos_now_ns(void) { return fake_now; }

#define INTERLEAVE_ATOMICS
#include "interleave.h"
#include "game/camera.c"

static const double eye0[3] = {1, 2, 3}, target0[3] = {4, 5, 6};
static const float m0[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, m1[12] = {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};

/* watching, a view and its matrix recorded at 100; the clock at 200 for the schedule */
static void reset(void) {
    game_camera_watch(0), game_camera_watch(1);
    fake_now = 100;
    double oe[3], ot[3];
    game_camera_view_hook(eye0, target0, oe, ot);
    game_camera_matrix_hook(m0);
    fake_now = 200;
}
static void hook(void) { game_camera_matrix_hook(m1); }
static void rewatch(void) { game_camera_watch(0), game_camera_watch(1); }

/* (k 1: the hook had done nothing yet when the main thread cut in, so it may have begun after the new watch and record
   then; from k 2 on it had looked at the watch before it ended, so only the reset may stand) */
static int check(int k, int j) {
    GameCamera c;
    memset(&c, 0, sizeof c);
    const int r = game_camera_last(&c);
    const int after = k == 1 && c.matrix_ns == 200 && !memcmp(c.matrix, m1, sizeof m1);
    const int ok = r == 1 && (c.matrix_ns == 0 || after) && c.at_ns == 100 && !memcmp(c.eye, eye0, sizeof eye0);
    if (!ok)
        fprintf(stderr, "  (%d, %d): game_camera_last %d, matrix_ns %lld (0: forgotten at the new watch), at_ns %lld\n", k, j,
                r, (long long)c.matrix_ns, (long long)c.at_ns);
    return ok;
}

int main(void) {
    reset();
    GameCamera c;
    if (game_camera_last(&c) != 1 || c.matrix_ns != 100 || memcmp(c.matrix, m0, sizeof m0)) {
        fprintf(stderr, "FAIL: the set-up: the matrix was not recorded\n");
        return 1;
    }
    return il_each("a matrix hook in flight across watching begun again", reset, hook, rewatch, check) ? 1 : 0;
}
"""

STRESS = r"""
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static int64_t clock_ns;
int64_t hos_now_ns(void) { return __atomic_add_fetch(&clock_ns, 1, __ATOMIC_RELAXED); }

#include "game/camera.c"

enum { ROUNDS = 20000 };
static int stop;

static void *worker(void *p) {
    (void)p;
    double eye[3] = {1, 2, 3}, target[3] = {4, 5, 6}, oe[3], ot[3];
    float m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0; !__atomic_load_n(&stop, __ATOMIC_ACQUIRE); i++) {
        eye[0] = i, m[3] = (float)i;
        float angle = 0.8f;
        game_camera_view_hook(eye, target, oe, ot);
        game_camera_matrix_hook(m);
        game_camera_fov_hook(&angle);
    }
    return NULL;
}

int main(void) {
    pthread_t t;
    game_camera_watch(1);
    if (pthread_create(&t, NULL, worker, NULL)) return 2;
    const double eye[3] = {7, 8, 9}, target[3] = {1, 1, 1};
    int seen = 0;
    for (int i = 0; i < ROUNDS; i++) {
        GameCamera c;
        seen += game_camera_last(&c) == 1;
        game_camera_set(i & 1, eye, target, i & 2 ? 0.9 : 0);
        if (i % 1000 == 999) game_camera_watch(0), game_camera_watch(1);
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    pthread_join(t, NULL);
    printf("camera on two threads: %d of %d reads live\n", seen, ROUNDS);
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
    with tempfile.TemporaryDirectory(prefix="camera-race-") as tmp:
        tmp = Path(tmp)
        inc = ["-I", str(ROOT / "tests"), "-I", str(ROOT / "host")]
        src, exe = tmp / "schedules.c", tmp / "schedules"
        src.write_text(SCHEDULES, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror"] + inc + [str(src), "-o", str(exe),
                       "-lpthread"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
        print(r.stdout + r.stderr, end="")
        if r.returncode:
            failed.append("the reset at a new watch, with a hook in flight")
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
    print("PASS: the camera's records: a new watch's reset stands against a hook in flight, and no data race on them")


if __name__ == "__main__":
    main()
