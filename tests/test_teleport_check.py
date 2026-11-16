"""The debug teleport sends a dropped request once more (host/oot_teleport_check.h, host/hos_main.c oot_teleport_followup).

A request sent in the first frames after a save has loaded was answered 0 and then dropped by the game: nothing reserved, no
event, Link where he was; the control bridge's `teleport --arrive` timed out, in about one scripted start in four. The
follow-up 1.5 s later read exactly that and only logged it. Game-free: the decision compiled with its cases, and the follow-up
read from the source (it sends the request again, once, by the same destination).

    python -I -B tests/test_teleport_check.py [--cc gcc]
"""
RUN_ALL_ARGS = ["--cc", "{cc}"]
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import srccut   # noqa: E402

FIXTURE = r"""
#include <stdio.h>
#include "oot_teleport_check.h"
static int fails;
static void check(int got, int want, const char *what) {
    if (got != want) { printf("FAIL: %s: %d, wanted %d\n", what, got, want); fails++; }
}
int main(void) {
    check(oot_teleport_dropped("", "HyruleField_Adult", "Market_Adult", 0, 0, 0), 1, "nothing reserved, no event, elsewhere: dropped");
    check(oot_teleport_dropped("Market_Adult", "HyruleField_Adult", "Market_Adult", 0, 0, 0), 0, "reserved: under way");
    check(oot_teleport_dropped("", "HyruleField_Adult", "Market_Adult", 1, 0, 0), 0, "an event playing: under way");
    check(oot_teleport_dropped("", "HyruleField_Adult", "Market_Adult", 0, 1, 0), 0, "the map loading: under way");
    check(oot_teleport_dropped("", "Market_Adult", "Market_Adult", 0, 0, 0), 0, "arrived");
    check(oot_teleport_dropped("", "HyruleField_Adult", "Market_Adult", 0, 0, 1), 0, "sent again already: not a third time");
    check(oot_teleport_dropped("", "HyruleField_Adult", NULL, 0, 0, 0), 0, "nothing was sent");
    check(oot_teleport_dropped("", "", "Market_Adult", 0, 0, 0), 1, "no map read: still not there");
    if (!fails) printf("OK: a dropped teleport is sent once more; one under way or arrived is left alone\n");
    return fails != 0;
}
"""


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    follow = srccut.block(src, "static void oot_teleport_followup(", where="host/hos_main.c")
    ok = True
    for needle, why in (("oot_teleport_dropped(", "the follow-up asks whether the request was dropped"),
                        ("oot_teleport(c, actor, teleport.destination)", "and sends it again, to the same destination"),
                        ("teleport.resent = 1", "once: a resent request is marked")):
        if needle not in follow:
            print("FAIL: %s (%r not in oot_teleport_followup)" % (why, needle))
            ok = False
    if "oot_teleport_followup(c, actor);" not in src:
        print("FAIL: the player's update gives the follow-up Link's actor, to send the request with")
        ok = False
    if not (ROOT / "host" / "oot_teleport_check.h").is_file():
        print("FAIL: no host/oot_teleport_check.h")
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / "t.c", Path(tmp) / "t.exe"
        c.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout, end="")
        ok = ok and r.returncode == 0
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
