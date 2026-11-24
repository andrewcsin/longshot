"""The left stick, and the keys bound to move, move the Insert menu as the D-pad and the arrows do.

The game's own menus read the stick; the Insert menu read the D-pad's bits only (host->pad_raw), so a controller player
had to reach for the D-pad there. host/nn_hid.c's stick_dirs turns the left stick (as the game has it: dead zone and rest
already applied, y up) into four directions past HOS_PAD_N, which hos_pad_raw adds to the pads' bits: the way it leans
most, once past half its travel, held until it comes back under 30 percent. They are no input the Controls page binds
and the game never sees them (pad_raw_now, which the game's buttons come from, does not hold them).

The keys bound to the Move rows (WASD by default) are the game's only while the menu is closed (host/nn_hid.c), so the
menu reads them itself, as the arrows: not in a text field (they are letters there), not while the Controls page waits
for a key, and a key that is one of the menu's own already (Q, E, an arrow) stays only that.

stick_dirs is compiled alone and driven; vk_menu.cpp is read for the presses, the repeats, a text field keeping the
D-pad and the letters its own, and the Controls page not binding a direction.

    python -I -B tests/test_menu_left_stick.py [--cxx clang++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    """The text from marker to the end of the brace block that follows it"""
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def need(text, pattern, what):
    if not re.search(pattern, text, re.S):
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")

    fixture = r'''#include "gpu/vk/vk_api.h"
#include <stdint.h>
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
''' + block(hid, "static uint32_t stick_dirs(") + r'''
enum { UP = 1u << HOS_PAD_STICK_UP, DOWN = 1u << HOS_PAD_STICK_DOWN, LEFT = 1u << HOS_PAD_STICK_LEFT,
       RIGHT = 1u << HOS_PAD_STICK_RIGHT };
int main(void) {
    /* (past the positions a Switch button can be bound to, below the touchpad's bit) */
    CHECK((int)HOS_PAD_STICK_UP >= (int)HOS_PAD_N && (int)HOS_PAD_STICK_RIGHT < (int)HOS_PAD_TOUCHPAD);
    CHECK(stick_dirs(0, 0, 0) == 0);
    /* (half the travel starts a direction; y up is Up) */
    CHECK(stick_dirs(0, 16384, 0) == UP);
    CHECK(stick_dirs(0, -16384, 0) == DOWN);
    CHECK(stick_dirs(-20000, 0, 0) == LEFT);
    CHECK(stick_dirs(32767, 0, 0) == RIGHT);
    /* (a little less does not) */
    CHECK(stick_dirs(0, 16000, 0) == 0);
    /* (held, it stays down to 30 percent, then lets go: a stick resting near the line does not flicker) */
    CHECK(stick_dirs(0, 12000, UP) == UP);
    CHECK(stick_dirs(0, 9000, UP) == 0);
    CHECK(stick_dirs(0, 12000, 0) == 0);
    /* (a diagonal: the way it leans most, one direction only) */
    CHECK(stick_dirs(20000, 25000, 0) == UP);
    CHECK(stick_dirs(-25000, 20000, 0) == LEFT);
    /* (held Up, pushed hard right: Right) */
    CHECK(stick_dirs(30000, 12000, UP) == RIGHT);
    printf("PASS: the left stick's directions start past half its travel, hold to 30 percent, one way at a time\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="menu-left-stick-") as tmp:
        src, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture.exe"
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-x", "c", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(src),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

    # (the directions reach the menu through hos_pad_raw, never through the bits the game's buttons come from)
    need(block(hid, "uint32_t hos_pad_raw("), r"pad_raw_now \| \(uint32_t\)pad_stick_dirs",
         "nn_hid.c: hos_pad_raw does not add the stick's directions")
    need(block(hid, "static void pads_read("), r"InterlockedExchange\(&pad_stick_dirs, \(LONG\)stick_dirs\(s\[0\], s\[1\],",
         "nn_hid.c: pads_read does not set the stick's directions from the left stick")
    if re.search(r"InterlockedExchange\(&pad_raw_now,[^;]*stick", hid):
        raise SystemExit("FAIL: nn_hid.c: the stick's directions are in pad_raw_now, which the game's buttons come from")
    tick = menu[menu.index("void menu_tick() {"):]
    for d in ("UP", "DOWN", "LEFT", "RIGHT"):
        need(tick, r"press\[\d\] \|= pad\(HOS_PAD_STICK_%s\)" % d, "vk_menu.cpp: the stick's %s is no press" % d.lower())
    need(tick, r"if \(!editing\)\s+press\[1\] \|= pad\(HOS_PAD_STICK_UP\)",
         "vk_menu.cpp: the stick moves the menu while a text field has the keyboard (its D-pad is the field's)")
    need(block(tick, "    {   // holding an arrow or the D-pad repeats it:"), r"raw >> sticks\[i\] & 1",
         "vk_menu.cpp: holding the stick does not repeat")
    need(tick, r"constexpr uint32_t bindable = \(1u << HOS_PAD_N\) - 1;.*?pad_press & [^;]*& bindable\)",
         "vk_menu.cpp: the Controls page binding can take a stick direction")
    print("PASS: the left stick moves the Insert menu as the D-pad, and is no binding")

    # (the movement keys as bound, WASD by default: the game has no keys while the menu is open, so they are the arrows there)
    moves = tick[tick.index("    bool move_down[5] = {};"):tick.index("    {   // holding an arrow or the D-pad repeats it:")]
    need(moves, r"host->binding\(HOS_BIND_KEY, HOS_KEY_MOVE_UP \+ d - 1, slot\)",
         "vk_menu.cpp: the menu does not read the keys bound to the Move rows")
    need(moves, r"const bool moves = open_now\.load\(\) && !editing && listening == 0;",
         "vk_menu.cpp: the movement keys move the menu while a text field types or a binding waits for its key")
    need(moves, r"skip = keys\[k\] == code", "vk_menu.cpp: a movement key that is one of the menu's own keys does both")
    need(moves, r"press\[d\] \|= pressed", "vk_menu.cpp: a movement key is no press")
    need(moves, r"take_key_press\(code\)", "vk_menu.cpp: a quick tap of a movement key, between two ticks, is lost")
    need(block(tick, "    {   // holding an arrow or the D-pad repeats it:"), r"held\[i\] \|\| move_down\[i\]",
         "vk_menu.cpp: holding a movement key does not repeat")
    need((ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8"),
         r"enum \{ HOS_KEY_MOVE_UP = HOS_SW_N, HOS_KEY_MOVE_DOWN, HOS_KEY_MOVE_LEFT, HOS_KEY_MOVE_RIGHT,",
         "vk_api.h: the Move rows are no longer up, down, left, right in order (the menu's presses 1 to 4 follow them)")
    print("PASS: the movement keys as bound move the Insert menu as the arrows, not in a text field or a binding")


if __name__ == "__main__":
    main()
