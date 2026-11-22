"""Skip title screen's hand-over of the game's button waits (host/oot_autoload.c), with a wait told during the input
thread's read of the one before, without a game.

The game's thread tells each wait (hos_oot_autoload_wait: its screen and when it began) and the input thread reads the
latest (hos_oot_autoload_input), one wait at a time. tests/interleave.h runs the two on threads, cutting one into the
other at each atomic operation of the source, in every place: a wait (the check's, SystemSaveLoad_00) told while the
input thread reads the one before it (SystemLoadList_00, told and not yet read). After both, and the input thread's next
reads, each wait must have been taken at most once, with its own screen and time, and the last one taken: no screen
paired with another wait's time, no wait taken twice (a screen's 4th wait ends the presses, so one wait counted twice is
a wrong stop). (The list's wait may be passed over, when the check's is told before the input thread read the list's:
the presses are for the latest wait, by design.)

host/oot_autoload.c is compiled whole with the stand-ins of tests/test_skip_title.py's harness (the clock, the option,
the player, the sites, the tap) over a temporary save tree.

    python -I -B tests/test_skip_title_race.py [--cc gcc]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the harness takes its threads from pthreads"}

ROOT = Path(__file__).resolve().parents[1]
AUTOLOAD = ROOT / "host" / "oot_autoload.c"

HARNESS = r"""
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t fake_now_ns;
static int taps;
const char *hos_user_dir = "";
int64_t hos_now_ns(void) { return fake_now_ns; }
int rx_option(int id, int otherwise);   /* (Skip title on, the menu closed: below, with the option ids) */
int hos_oot_player_seen(void) { return 0; }
int hos_oot_button_wait_sites(void) { return 1; }
volatile int64_t hos_present_count;
void hos_hid_tap(const char *presses) { (void)presses, taps++; }
void hos_log(const char *fmt, ...) { (void)fmt; }

#define INTERLEAVE_ATOMICS
#include "interleave.h"
#include "oot_autoload.c"   /* (its "../gpu/vk/vk_api.h": the option ids) */

int rx_option(int id, int otherwise) {
    return id == HOS_OPT_SKIP_TITLE ? 1 : id == 1 || id == HOS_OPT_INSERT_MENU ? 0 : otherwise;
}

static void at(int64_t ms) { fake_now_ns = ms * 1000000; }

/* the title's wait told and taken; the list's told at 5000 and not read yet; the clock at 6000 for both threads */
static void reset(void) {
    hos_oot_autoload_reset(), taps = 0;
    at(0), hos_oot_autoload_input();
    at(1000), hos_oot_autoload_wait("Title_00");
    at(1300), hos_oot_autoload_input();
    at(5000), hos_oot_autoload_wait("SystemLoadList_00");
    at(6000);
}
static void input(void) { hos_oot_autoload_input(); }
static void check_wait(void) { hos_oot_autoload_wait("SystemSaveLoad_00"); }

static int check(int k, int j) {
    for (int i = 0; i < 4; i++) at(6000 + 100 * i), hos_oot_autoload_input();   /* (the input thread's next reads) */
    const int ok = wait_begins[0] == 1 && wait_begins[1] <= 1 && wait_begins[2] == 1 && wait_screen == 2 &&
                   wait_begun_ms == 6000 && hos_oot_autoload_watching();
    if (!ok)
        fprintf(stderr, "  (%d, %d): the waits taken per screen %d %d %d, the latest screen %d from %lld ms%s\n", k, j,
                wait_begins[0], wait_begins[1], wait_begins[2], wait_screen, (long long)wait_begun_ms,
                hos_oot_autoload_watching() ? "" : ", the presses ended");
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    hos_user_dir = argv[1];
    reset();
    if (!hos_oot_autoload_watching() || wait_begins[0] != 1) {
        fprintf(stderr, "FAIL: the set-up: the title's wait was not taken\n");
        return 1;
    }
    return il_each("a wait told while the one before is read", reset, input, check_wait, check) ? 1 : 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    if os.name == "nt":
        print("SKIP: the harness takes its threads from pthreads")
        return
    with tempfile.TemporaryDirectory(prefix="skip-title-race-") as tmp:
        root = Path(tmp).resolve()
        slot = root / "user" / "save" / ("0" * 32) / "slot_00"
        slot.mkdir(parents=True)
        (slot / "progress.sav").write_bytes(b"save")
        src, exe = root / "skip_title_race.c", root / "skip_title_race"
        src.write_text(HARNESS, encoding="utf-8")
        build = subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "tests"),
                                "-I", str(ROOT / "host"), "-I", str(ROOT / "gpu" / "vk"), str(src), "-o", str(exe),
                                "-lpthread"])
        if build.returncode:
            raise SystemExit("FAIL: the host did not compile: see the compiler's output above")
        run = subprocess.run([str(exe), str(root / "user")], capture_output=True, text=True, timeout=300)
        print(run.stdout, end="")
        print(run.stderr, end="")
        if run.returncode:
            raise SystemExit("FAIL: a wait told while the input thread read the one before was taken wrong (above)")
    print("PASS: each button wait is taken once, with its own screen and time, wherever the next one is told")


if __name__ == "__main__":
    main()
