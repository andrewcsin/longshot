"""`clock` (host/oot_clock.h: the reading rules, host/oot_state_tap.c: the game side, host/control_clock.inc: the command), run without a
game, and its wiring.

tests/oot_clock_test.c compiles the real header: hh:mm:ss, the flag word as text, events for a flag change, a jump and a day, and
the rate over the last second (a stopped clock is a valid zero, a jump in the window gives none). The source checks that Link's
update feeds the clock, the command is dispatched and bridged to the game, and that `time` stores a request through the game's setter.

python -I -B tests/test_oot_clock.py [--cc clang]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]


def need(path, *texts):
    src = (ROOT / path).read_text(encoding="utf-8")
    for t in texts:
        if t not in src:
            raise SystemExit("FAIL: %s lacks: %s" % (path, t))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    need("host/oot_state_tap.c", "    clock_tick();\n", "int hos_oot_clock(int log, long long since, char *out, size_t cap) {", "#define CLOCK_WORLD_SLOT 0x84c9e898ULL",
         "state_peek(rec + 8, &secs, 4)", '"HyruleField_ChangeENV"', '"HrlField_HasEnteredFirstTime_Adult"')
    need("host/control.c", '#include "control_clock.inc"', 'cmd_clock(ci, &d, req, id)', ".oot_clock = hos_oot_clock", '"timesecs"')
    need("host/control.h", "int (*oot_clock)(int log, long long since, char *out, size_t cap);")
    need("host/hos_main.c", "static int oot_set_time_secs(Ctx *c, unsigned secs, char *msg, size_t cap) {", 'else if (!strcmp(v, "timesecs"))',
         "A64Fn set_time = a64_lookup(0x834722d0ULL);")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp, "oot_clock_test.exe")
        built = subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "host"), str(ROOT / "tests" / "oot_clock_test.c"), "-o", str(exe)],
                               capture_output=True, text=True)
        if built.returncode or built.stderr:
            print(built.stdout + built.stderr)
            raise SystemExit("FAIL: tests/oot_clock_test.c does not compile")
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        print(run.stdout, end="")
        if run.returncode:
            raise SystemExit("FAIL: oot_clock_test")


if __name__ == "__main__":
    main()
