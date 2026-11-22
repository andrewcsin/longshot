"""The minimap toggle: nx2/oot_patches.py's gameplay mark at the head of Link's movement update, host/oot_minimap.c in the
controller read, and the Controls tab's two rows reaching the host and the options file. With a C compiler (--cc) the
button's press_step runs too: a hold switches the minimap, a tap reaches the game (the boots). No game.

python -I -B tests/test_minimap.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAIL: " + what)


LIFTED = ('#include "a64.h"\n' + oot_patches.MINIMAP_LINK_HEAD + "    /* nop/hint */\n}\n"
          "void f_804cab00(Ctx *__restrict A64_NOESC c) {\n}\n")


# (press_step, cut out of host/oot_minimap.c: reads every 4 ms, as the game's do at 250 Hz and up)
PRESS = r"""
#include <stdint.h>
#include <stdio.h>
/* TIMES */
/* PRESS */
#define MS 1000000ll
static int failed;
static void expect(int ok, const char *what) { if (!ok) { failed = 1; fprintf(stderr, "FAIL: %s\n", what); } }
/* held from `down` to `up` ms, gameplay until `game_end` ms; counts fires, and the game's view of the button */
static void run(int64_t down, int64_t up, int64_t game_end, int *fires, int *passed_while_held, int *passed_after, int64_t *last_pass) {
    Press p = {0};
    *fires = *passed_while_held = *passed_after = 0, *last_pass = -1;
    for (int64_t t = 0; t <= 1200; t += 4) {
        const int held = t >= down && t < up, pass_in = 0;
        int pass = pass_in;
        *fires += press_step(&p, held, t < game_end, t * MS, &pass);
        if (pass) *last_pass = t, held ? ++*passed_while_held : ++*passed_after;
    }
}
int main(void) {
    int f, ph, pa; int64_t lp;
    run(100, 180, 9999, &f, &ph, &pa, &lp);   /* a tap */
    expect(f == 0, "a tap switched the minimap");
    expect(ph == 0, "the game saw a tap while it was held (the boots changed and the minimap could too)");
    expect(pa > 0 && lp >= 180 && lp < 180 + 110, "a tap did not reach the game for TAP_NS after it ended");
    run(100, 700, 9999, &f, &ph, &pa, &lp);   /* a hold */
    expect(f == 1, "a hold did not switch the minimap exactly once");
    expect(ph == 0 && pa == 0, "the game saw a hold that switched the minimap");
    run(100, 180, 0, &f, &ph, &pa, &lp);     /* outside gameplay */
    expect(f == 0 && ph == 20 && pa == 0, "outside gameplay the button is not the game's as it is");
    run(100, 700, 300, &f, &ph, &pa, &lp);   /* a menu opened during the hold */
    expect(f == 0 && ph > 0 && pa == 0, "a hold cut by a menu switched the minimap or was kept from the game");
    return failed;
}
"""


def run_press(cc):
    host = (ROOT / "host/oot_minimap.c").read_text(encoding="utf-8")
    m = re.search(r"typedef struct \{[^}]*\} Press;\nstatic int press_step\(.*?\n\}\n", host, re.S)
    check(m is not None, "no press_step in host/oot_minimap.c")
    if not m:
        return
    with tempfile.TemporaryDirectory(prefix="minimap-press-") as tmp:
        src = Path(tmp) / "press.c"
        exe = Path(tmp) / ("press.exe" if os.name == "nt" else "press")
        times = re.findall(r"^#define (?:HOLD|TAP)_NS [0-9]+ll", host, re.M)
        check(len(times) == 2, "HOLD_NS or TAP_NS is not a plain #define in host/oot_minimap.c")
        src.write_text(PRESS.replace("/* TIMES */", "\n".join(times)).replace("/* PRESS */", m.group(0)), encoding="utf-8")
        if Path(cc).name.lower() in ("cl", "cl.exe", "clang-cl", "clang-cl.exe"):
            command = [cc, "/nologo", "/TC", str(src), "/Fo" + str(Path(tmp) / "press.obj"), "/Fe" + str(exe)]
        else:
            command = [cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)]
        r = subprocess.run(command, cwd=tmp, capture_output=True, text=True)
        check(r.returncode == 0, "press_step did not compile: " + r.stderr.strip())
        if r.returncode == 0:
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            check(r.returncode == 0, "press_step: " + r.stderr.strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=None)
    args = parser.parse_args()
    out = oot_patches.patch_minimap_link(LIFTED)
    check(out is not None, "Link's movement update was not patched")
    if out is not None:
        check(oot_patches.MINIMAP_LINK_HEAD + oot_patches.MINIMAP_LINK_CALL in out, "the mark is not first in Link's update")
        check(out.count(oot_patches.MINIMAP_LINK_DECL) == 1, "the host call is not declared once")
        check(oot_patches.patch_minimap_link(out) == out, "a second run changed a patched file")
    check(oot_patches.patch_minimap_link("void f_80000000(Ctx *c) {\n}\n") is None, "a file without the function was patched")

    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    check("enum { HOS_OPT_MINIMAP = 90, HOS_OPT_MINIMAP_BUTTON };" in api, "the options' ids moved")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    check("if (id == HOS_OPT_MINIMAP) return opts.minimap;" in replay, "the host cannot see the kept choice")
    check("if (id == HOS_OPT_MINIMAP_BUTTON) return opts.minimap_button;" in replay, "the host cannot see the Minimap button row")
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    check("int minimap = 0;" in header and "int minimap_button = 0;" in header,
          "out of the box the game no longer decides the minimap, or the button is on")
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    # (NX2navi's design: one row, the button; the shown or hidden choice it saves has no row)
    module = (ROOT / "gpu/vk/menu/minimap.cpp").read_text(encoding="utf-8")   # (the row: its module, #1633)
    check("&opts.minimap," not in menu + module and '.label = "Minimap",' not in module,
          "the choice the button saves has a row of its own")
    check('menu::tab("controls")' in module and '.key = "minimap_button"' in module and '.label = "Minimap button"' in module
          and ".value = &opts.minimap_button," in module and ".lo = 0, .hi = 1," in module, "no Minimap button row")
    check('key == "minimap" ||' in menu.split("bool mine = ", 1)[1].split(";", 1)[0], "the options file's minimap= line is dropped at the next save")
    check('fprintf(f, "minimap=%d\\n", opts.minimap);' in menu, "the kept choice is not written to the options file")
    check('if (!strcmp(line, "minimap")) opts.minimap = std::min(std::max(atoi(eq + 1), 0), 2);' in menu,
          "the kept choice is not read back from the options file")
    setter = menu[menu.index("void menu_option_set(int id, int value) {"):]
    setter = setter[:setter.index("\n}\n")]
    check("if (id == HOS_OPT_MINIMAP) {" in setter and "opts.minimap = std::min(std::max(value, 0), 2);" in setter
          and "save();" in setter, "the button's choice is not kept in the options file")
    hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    check("if (connected) buttons = hos_minimap_buttons(c, buttons);" in hid, "the controller read does not reach the toggle")
    host = (ROOT / "host/oot_minimap.c").read_text(encoding="utf-8")
    check("rx_option_set(HOS_OPT_MINIMAP, mode);" in host, "a press does not keep its choice")
    check("int mode = button ? rx_option(HOS_OPT_MINIMAP, MODE_GAME) : MODE_GAME;" in host,
          "with the button off the game no longer decides the minimap")
    check("#define B_DOWN 15" in host, "the button is not the D-pad's down")
    check("press_step(&press, held, gameplay, hos_now_ns(), &pass)" in host, "the button's press does not go through press_step")
    if args.cc:
        run_press(args.cc)
    if failures:
        print("%d check(s) failed" % len(failures))
        sys.exit(1)
    print("minimap: the mark, the controller read, the button row and the kept choice as expected")


if __name__ == "__main__":
    main()
