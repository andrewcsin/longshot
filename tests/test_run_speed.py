"""Gameplay's Run speed: Link runs, walks and swims faster while the player steers him, 100% to 200% of his own speed.

The row (HOS_OPT_RUN_SPEED, 96) sends its percent through the renderer's option callback; host/hos_main.c's oot_player_speed
picks the Debug tab's Movement speed when it is above 1x (100 while the debug tools are off), else Run speed, and anything
outside the row's range is 100. hos_oot_cct_speed then scales Link's forward speed as it does for Movement speed: only his
controller, only while the left stick is pushed, only up to 15 m/s (tests/test_movement_speed.py). Here: oot_speed_choice cut
from the source and run, and the row, its default, its slider, its saved key and its README line read from the source.

python -I -B tests/test_run_speed.py [--cc gcc]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    check("enum { HOS_OPT_RUN_SPEED = 96 };" in api, "vk_api.h has no HOS_OPT_RUN_SPEED = 96")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    check("if (id == HOS_OPT_RUN_SPEED) return opts.run_speed;" in block(replay, "t.option = [](int id) -> int {"),
          "the host cannot see the Run speed row")
    users = []
    for folder in ("host", "gpu"):
        for path in (ROOT / folder).rglob("*.c*"):
            text = path.read_text(encoding="utf-8", errors="replace")
            if re.search(r"\brx_option(_set)?\(\s*(HOS_OPT_RUN_SPEED|96)\s*,", text):
                users.append(path.relative_to(ROOT).as_posix())
    check(users == ["host/hos_main.c"], "Run speed is read or set outside host/hos_main.c: %s" % users)

    header = (ROOT / "gpu" / "vk" / "vk_menu.h").read_text(encoding="utf-8")
    check("int run_speed = 100;" in header, "out of the box Link does not move at his own speed")
    module = (ROOT / "gpu" / "vk" / "menu" / "gameplay.cpp").read_text(encoding="utf-8")
    check(module.count('.key = "run_speed"') == 1, "the Gameplay module has no row saved as run_speed")
    start = module.index('.key = "run_speed"')
    row = module[start:module.index(".row(", start)]
    check('.label = "Run speed"' in row and ".value = &opts.run_speed" in row and ".lo = 100, .hi = 200" in row
          and ".step = 5" in row and "tx_fov(v)" in row,
          "the Gameplay tab has no Run speed row (100 to 200%, steps of 5, 100% the original)")
    check("menu::Kind::Slider" in row and ".wraps" not in row, "the Run speed row is not a slider that stops at its ends")
    check(".preset_exempt = true" in row and ".restart" not in row,
          "the Run speed row takes a restart, or changes the Quality preset")
    others = [p.name for p in (ROOT / "gpu" / "vk" / "menu").glob("*.cpp") if p.name != "gameplay.cpp"
              and '"run_speed"' in p.read_text(encoding="utf-8")]
    check(not others, "another module saves run_speed: %s" % others)
    table = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")
    check("| | Run speed | 100% to 200%, in steps of 5; applies immediately while you steer Link | 100% (original) |" in table,
          "the settings table (docs/user/graphics-and-controls.md) has no Run speed line")

    host = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    speed = block(host, "static void oot_player_speed(")
    check("rx_option(HOS_OPT_CHEAT_SPEED, 100)" in speed and "rx_option(HOS_OPT_RUN_SPEED, 100)" in speed,
          "oot_player_speed does not read both Movement speed and Run speed")
    check('"gameplay: run speed %d%%"' in speed and '"cheats: movement speed %d%%"' in speed,
          "the log does not say which row chose Link's speed")


def fixture_checks(cc):
    host = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    fixture = r'''#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
''' + block(host, "static int oot_speed_choice(") + r'''
static int pick(int cheat, int run, int want_debug) {
    int from_debug = -1;
    const int percent = oot_speed_choice(cheat, run, &from_debug);
    CHECK(from_debug == want_debug);
    return percent;
}
int main(void) {
    /* Run speed alone: the row's value, 100 to 200 */
    CHECK(pick(100, 100, 0) == 100 && pick(100, 150, 0) == 150 && pick(100, 200, 0) == 200 && pick(100, 105, 0) == 105);
    /* outside the row's range (no menu to ask, a hand-edited file): Link's own speed */
    CHECK(pick(100, 99, 0) == 100 && pick(100, 0, 0) == 100 && pick(100, 205, 0) == 100 && pick(100, -1, 0) == 100);
    /* Movement speed above 1x goes first, whatever Run speed is */
    CHECK(pick(200, 150, 1) == 200 && pick(300, 100, 1) == 300 && pick(125, 200, 1) == 125);
    /* Movement speed at 1x (or the debug tools off) or out of range leaves Run speed to choose */
    CHECK(pick(100, 175, 0) == 175 && pick(50, 175, 0) == 175 && pick(500, 175, 0) == 175);
    printf("PASS: Run speed picks Link's speed, Movement speed above 1x first\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="run-speed-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    fixture_checks(a.cc)
    print("PASS: Run speed row, option, saved key and README line")


if __name__ == "__main__":
    main()
