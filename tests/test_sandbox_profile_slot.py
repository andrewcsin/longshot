"""Game-free: a confined Windows start reads its profile's start slot (profile.json's start_slot, handed on as
HOS_START_SLOT, host/hos_main.c profile_start_slot) once the confined game can reach the profile. Inside the
AppContainer the player's folders are reached only through the builder's file layer, which hos_sandbox_start puts in
(docs/dev/reference/sandbox.md#windows: profile.json is "served by the builder", no ACL changed on it). Read before it,
the open of profile.json was refused: the log said "profile: ... (no profile.json: no start slot)" and every confined
run started on no slot, whatever the profile chose.

The Windows start of host/hos_main.c, from load_longshot_env() through the sandbox's block, and profile_start_slot are
cut from the source and compiled with stand-ins: profile.json opens only outside the container, or inside it once the
file layer is in. Then, for a profile whose start_slot is 3, HOS_START_SLOT is 3 inside the container and outside it.

    python -I -B tests/test_sandbox_profile_slot.py [--cc gcc]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]


def check(cond, why):
    if not cond:
        sys.exit("FAIL: " + why)


STANDINS = r"""
#ifdef _WIN32
#include <windows.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "longshot_profile.h"
#define HOS_PATH_CAP 4096
#ifdef _WIN32
#define SEP 92
#else
#define SEP '/'
#endif
static int in_container, layer_in;
/* (inside the container the profile's files are the builder's to open, once hos_sandbox_start put its layer in) */
static FILE *slot_fopen(const char *path, const char *mode) {
    if (in_container && !layer_in) return NULL;
    return fopen(path, mode);
}
#define fopen slot_fopen
static void load_longshot_env(void) {}
static void hos_profiling_env(void) {}
static int game_start_args(int argc, char **argv) { (void)argc, (void)argv; return -1; }
static void hos_options_choose(void) {}
static void user_dir_early(int argc, char **argv) { (void)argc, (void)argv; }
static int hos_save_dir_choose(void) { return 1; }
__attribute__((unused)) static int hos_sandbox_in_container(void) { return in_container; }
/* (host/sandbox_windows.c: inside the container the builder is reached and its file layer put in) */
static int hos_sandbox_start(int argc, char **argv) {
    (void)argc, (void)argv;
    if (in_container) layer_in = 1;
    return 0;
}
"""

HARNESS = r"""
static int start(int argc, char **argv) {
/* THE_START */
    return 0;
}
int main(void) {
    char *argv[] = {(char *)"longshot-game", NULL};
    const char *slot;
    in_container = 1, layer_in = 0;
    start(1, argv);
    slot = getenv("HOS_START_SLOT");
    printf("inside %s|%s\n", slot && slot[0] ? slot : "-", profile_note);
    in_container = 0, layer_in = 0;
    start(1, argv);
    slot = getenv("HOS_START_SLOT");
    printf("outside %s|%s\n", slot && slot[0] ? slot : "-", profile_note);
    return 0;
}
"""


def sources():
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    slot = between(main, "static char profile_note[512];", "static void profile_note_log(void) {", where="host/hos_main.c")
    # (the Windows main's start: its first load_longshot_env(), Linux's main has its own, through the sandbox's block)
    part = between(main, "    load_longshot_env();\n", "    {   // (the whole process, not only the window's thread",
                   where="host/hos_main.c", unique=False)
    # (the Windows-only part's #endif and the sandbox's #ifdef _WIN32: this is the Windows start)
    part = re.sub(r"(?m)^#(endif|ifdef _WIN32)[^\n]*\n", "", part)
    return STANDINS + slot + HARNESS.replace("/* THE_START */", part)


def run(cc, profile):
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "slot.c", Path(tmp) / ("slot.exe" if os.name == "nt" else "slot")
        src.write_text(sources(), encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-I", str(ROOT / "host"), str(src), "-o", str(exe)], check=True, timeout=120)
        env = dict(os.environ, LONGSHOT_PROFILE=profile)
        env.pop("HOS_START_SLOT", None)
        out = subprocess.run([str(exe)], capture_output=True, text=True, check=True, timeout=60, env=env).stdout
        return {line.split(" ", 1)[0]: line.split(" ", 1)[1] for line in out.splitlines() if " " in line}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    a = parser.parse_args()
    with tempfile.TemporaryDirectory() as profile:
        Path(profile, "profile.json").write_text(json.dumps({"v": 1, "name": "p", "start_slot": "slot_03"}),
                                                 encoding="utf-8")
        lines = run(a.cc, profile)
    inside, outside = lines["inside"].split("|", 1), lines["outside"].split("|", 1)
    check(inside[0] == "3", "a confined start does not take its profile's start slot: HOS_START_SLOT %s (%s)"
          % (inside[0], inside[1]))
    check(outside[0] == "3", "a start outside the container does not take its profile's start slot: HOS_START_SLOT %s (%s)"
          % (outside[0], outside[1]))
    print("ok: the profile's start slot is read once the confined game reaches the profile, and outside the container")


if __name__ == "__main__":
    main()
