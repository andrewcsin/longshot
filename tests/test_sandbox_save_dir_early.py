"""Game-free: a sandboxed Windows start with a profile (LONGSHOT_PROFILE) chooses its save folder once the confined game can
reach it. On Windows every start runs twice: the outer process chooses and makes the profile's saves/ before it starts
the game again in the AppContainer (host/hos_main.c main, then host/sandbox_windows.c, which grants what
hos_save_dir_chosen() names), and the confined game reaches the player's folders only through the broker, whose file
hooks hos_sandbox_start installs inside the container (0e9c78c1c: no ACL changed on them). host/nn_fs.c keeps the first
choice for the run. When the confined game made the early choice too, before hos_sandbox_start, the folder could not be
reached yet: that refusal was kept, and the real check after the sandbox quit the start with "the save folder can't be
used: the profile's saves folder ...: the folder could not be made".

The sandbox block of the Windows main (host/hos_main.c) and the save folder's choice (host/nn_fs.c) are cut from their
sources and compiled with stand-ins: the folder's check succeeds only where the folder can be reached (outside the
container, or inside it once the hooks are in). Then:

- inside the container: the early block leaves the choice to the real check, which finds the folder;
- the outer process: the choice is made (and the folder with it) before hos_sandbox_start, as its grant needs.

    python -I -B tests/test_sandbox_save_dir_early.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def check(cond, why):
    if not cond:
        sys.exit("FAIL: " + why)


STANDINS = r"""
#include <stdio.h>
#include <string.h>
#define SAVE_DIR_MAX 512
#define SAVE_DIR_SEP "\\"
#define LONGSHOT_PROFILE "LONGSHOT_PROFILE"
static int in_container, hooks_in, chosen_before_start = -1, checks;
static char *getenv_profile(const char *k) { (void)k; return (char *)"C:\\p"; }
#define getenv getenv_profile
static int longshot_profile_saves(const char *p, char sep, char *out, size_t cap) {
    snprintf(out, cap, "%s%csaves", p, sep);
    return 1;
}
/* (host/save_dir.h's: the folder made and written to; inside the container only through the broker's hooks) */
static int hos_save_dir_check_from(const char *value, const char *label, char *out, size_t cap, char *why, size_t why_cap) {
    checks++;
    snprintf(out, cap, "%s", value);
    if (in_container && !hooks_in) {
        snprintf(why, why_cap, "%s%s: the folder could not be made", label, value);
        return 0;
    }
    return 1;
}
static void user_dir_early(int argc, char **argv) { (void)argc, (void)argv; }
/* (the test mode's start, which the confined game runs after hos_sandbox_start: not this check's, nothing to do here) */
int game_start_args(int argc, char **argv) { (void)argc, (void)argv; return -1; }
__attribute__((unused)) static int hos_sandbox_in_container(void) { return in_container; }
"""

HARNESS = r"""
/* (host/sandbox_windows.c: inside the container the builder is reached and the file hooks installed (0); outside it,
   with the sandbox off (HOS_SANDBOX=0), the game goes on unconfined (0), its save folder chosen already) */
static int hos_sandbox_start(int argc, char **argv) {
    (void)argc, (void)argv;
    if (in_container) {
        hooks_in = 1;
        return 0;
    }
    chosen_before_start = save_dir_state > 0;
    return 0;
}
static int early(int argc, char **argv) {
EARLY
    return 0;
}
int main(void) {
    char *argv[] = {(char *)"longshot", NULL};
    /* (the confined game: the early block, then main's check of the save folder) */
    in_container = 1, hooks_in = 0, save_dir_state = 0, checks = 0;
    early(1, argv);
    const int ok = hos_save_dir_choose();
    printf("inside %d %d %s\n", ok, checks, ok ? "" : hos_save_dir_refused());
    /* (an unconfined start: the folder chosen and made at once, as before) */
    in_container = 0, hooks_in = 0, save_dir_state = 0, checks = 0;
    early(1, argv);
    printf("outside %d\n", chosen_before_start);
    return 0;
}
"""


def sources():
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    nn = (ROOT / "host/nn_fs.c").read_text(encoding="utf-8")
    early = block(main, "the process sandbox (host/sandbox_windows.c): before the log is moved", where="host/hos_main.c")
    early = early[early.index("{"):]
    choice = between(nn, "static char save_dir_chosen[SAVE_DIR_MAX];", "const char *hos_save_dir_chosen(void) {",
                     where="host/nn_fs.c")
    return STANDINS + choice + HARNESS.replace("EARLY", early)


def run(cc):
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "early.c", Path(tmp) / "early.exe"
        src.write_text(sources(), encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True,
                       timeout=120)
        return subprocess.run([str(exe)], capture_output=True, text=True, check=True, timeout=60).stdout.splitlines()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    a = parser.parse_args()
    lines = {l.split(" ", 1)[0]: l for l in run(a.cc)}
    inside = lines["inside"].split(" ", 3)
    check(inside[1] == "1", "a confined start with a profile refuses its save folder: %s" % lines["inside"])
    check(inside[2] == "1", "the confined game checked its save folder %s times, not once" % inside[2])
    check(lines["outside"] == "outside 1", "an unconfined start no longer chooses its save folder at once")
    print("ok: the confined game chooses its save folder once the builder is reached; an unconfined start at once")


if __name__ == "__main__":
    main()
