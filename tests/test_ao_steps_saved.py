"""The Ray-traced ambient occlusion row's steps for options saved before them (gpu/vk/vk_menu.cpp menu_init), game-free.

The row was Off / On, and On (1) traced every pixel with all its rays: the Ultra step (4) now, where 1 is Low. A file from
before options_version 7 keeps its look: its 1 loads as 4, once, since save() writes options_version 7 or later from then on;
Off stays Off, and a file from version 7 on keeps whichever step it says. menu_init's line is compiled and run with each case,
then save()'s version and the row's names (1 Low, 4 Ultra) are checked.

    python -I -B tests/test_ao_steps_saved.py [--cc gcc]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static struct { int rt_ao; } opts;
static int loaded_as(int rt_ao, int version) {
    opts.rt_ao = rt_ao;
    MIGRATION
    return opts.rt_ao;
}
int main(void) {
    /* an older file (no options_version: 0, or 2 to 6): On is Ultra, Off stays Off */
    for (int v = 0; v < 7; v++) {
        CHECK(loaded_as(1, v) == 4);
        CHECK(loaded_as(0, v) == 0);
    }
    /* a file from version 7 on: each step as saved, Low included */
    for (int v = 7; v <= SAVED_VERSION; v++)
        for (int s = 0; s <= 4; s++) CHECK(loaded_as(s, v) == s);
    /* once: what an older file loaded as, saved at SAVED_VERSION and read again, stays */
    CHECK(loaded_as(loaded_as(1, 6), SAVED_VERSION) == 4);
    puts("ao steps saved: an old On loads as Ultra, once");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    init = menu[menu.index("void menu_init() {"):]
    load = init[:init.index("    first_start = !has_options;")]
    m = re.search(r"if \(version < (\d+) && opts\.rt_ao == 1\) opts\.rt_ao = 4;", load)
    if not m:
        raise SystemExit("FAIL: vk_menu.cpp: menu_init does not load an older file's Ray-traced ambient occlusion On as Ultra")
    if int(m.group(1)) != 7:
        raise SystemExit("FAIL: vk_menu.cpp: the AO's steps came with options_version 7, not %s" % m.group(1))
    saved = re.search(r'fprintf\(f, "options_version=(\d+)\\n"\);', menu[menu.index("void save() {"):])
    if not saved or int(saved.group(1)) < 7:
        raise SystemExit("FAIL: save() writes an options_version below 7: a Low chosen now would load as Ultra")
    row = re.search(r'\{TAB_GRAPHICS, "Ray-traced ambient occlusion", &opts\.rt_ao, 0, 4, 1, tx_ao_quality,', menu)
    names = re.search(r'tx_ao_quality\(int v\) \{[^}]*\{"Off", "Low", "Medium", "High", "Ultra"\}', menu)
    if not row or not names:
        raise SystemExit("FAIL: vk_menu.cpp: the row is not 0 Off to 4 Ultra with 1 Low")
    fixture = FIXTURE.replace("MIGRATION", m.group(0)).replace("SAVED_VERSION", saved.group(1))
    with tempfile.TemporaryDirectory(prefix="ao-steps-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the Ray-traced ambient occlusion row's old On loads as Ultra once, the steps after as saved")


if __name__ == "__main__":
    main()
