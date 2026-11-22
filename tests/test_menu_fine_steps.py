"""The Insert menu's number rows step by 1 (#710): gpu/vk/vk_menu.cpp's row_next, cut out of the source and run with a C++
compiler, moves a number row (more than two values, a step above 1) by 1 for a tap and for the first 1.5 s held, and by the
row's own step, to the next of its steps from lo, once held longer; any other row by its step. The arrows reach it, the
repeat keeps how long each arrow is held, and the player guide's table says so.

python -I -B tests/test_menu_fine_steps.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAIL: " + what)


HARNESS = r"""
#include <cstdint>
#include <cstdio>
namespace menu { struct Setting; }   // (Row.setting, a module's row: none here)
/* ROW */
/* NEXT */
static int failed;
static void expect(bool ok, const char* what) { if (!ok) { failed = 1; std::fprintf(stderr, "FAIL: %s\n", what); } }
static int next(Row r, int v, int dir, bool fast) { r.value = &v; return row_next(r, dir, fast); }
int main() {
    int dummy = 0;
    Row volume{0, "Volume", &dummy, 0, 100, 5, nullptr, nullptr};
    expect(next(volume, 50, 1, false) == 51 && next(volume, 50, -1, false) == 49, "a tap does not move a number by 1");
    expect(next(volume, 52, 1, true) == 55 && next(volume, 52, -1, true) == 50, "a long hold does not go to the next step");
    expect(next(volume, 55, 1, true) == 60 && next(volume, 55, -1, true) == 50, "a long hold from a step does not take a whole one");
    expect(next(volume, 100, 1, false) == 101 && next(volume, 0, -1, true) == -5, "row_next is not the arrow's alone (set_row has the ends)");
    Row sens{0, "Mouse sensitivity", &dummy, 10, 500, 10, nullptr, nullptr};
    expect(next(sens, 13, 1, true) == 20 && next(sens, 13, -1, true) == 10, "the steps are not counted from lo");
    Row peak{0, "HDR peak brightness", &dummy, 400, 4000, 100, nullptr, nullptr};
    expect(next(peak, 1000, 1, false) == 1001 && next(peak, 1001, 1, true) == 1100, "nits do not move by 1, then 100");
    Row list{0, "Text size", &dummy, 0, 4, 1, nullptr, nullptr};
    expect(next(list, 2, 1, true) == 3 && next(list, 2, -1, false) == 1, "a row of step 1 changed");
    Row halves{0, "Two", &dummy, 0, 10, 10, nullptr, nullptr};
    expect(next(halves, 0, 1, false) == 10, "a two-value row (hi - lo == step) moves by 1");
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    readme = (ROOT / "docs/user/graphics-and-controls.md").read_text(encoding="utf-8")

    # (the arrows: both places a press of Left or Right changes a row go through row_next with the hold's length)
    check("set_row(r, row_next(r, press[4] ? 1 : -1, arrow_fast(press[4] ? 1 : -1)), press[4] ? 1 : -1);" in menu,
          "the rows' arrows do not go through row_next")
    check("set_row(r, row_next(r, press[3] ? -1 : 1, arrow_fast(press[3] ? -1 : 1)), press[3] ? -1 : 1);" in menu,
          "the Controls page's own rows do not go through row_next")
    check("*r.value + (press[4] ? r.step : -r.step)" not in menu and "*r.value + (press[3] ? -r.step : r.step)" not in menu,
          "an arrow still moves a row by its whole step")
    repeat = between(menu, "// holding an arrow or the D-pad repeats it", "if (open_now.load() && listening != 1) {")
    check("arrow_held_ns[i] = t - held_since[i];" in repeat and "arrow_held_ns[i] = 0; continue; }" in repeat,
          "the repeat does not keep how long each arrow is held")
    check("bool arrow_fast(int dir) { return arrow_held_ns[dir > 0 ? 4 : 3] > 1500000000LL; }" in menu,
          "the whole steps do not start with the repeat's fast part (1.5 s)")
    check("int rumble_step(int v) { return std::min(std::max(v, 25), 200); }" in menu,
          "an options file's Vibration strength is still put on steps of 25")
    for row, says in (("Volume", "0 to 100%, in steps of 1 (5 while held)"), ("Field of view", "in steps of 1 (5 while held)"),
                      ("Mouse sensitivity", "0.10 to 5.00, in steps of 0.01 (0.10 while held)"),
                      ("Camera speed", "50% to 400%, in steps of 1 (25 while held)")):
        line = next((l for l in readme.split("\n") if ("| %s |" % row) in l), "")
        check(says in line, "the guide's %s row does not give its steps of 1" % row)
    check(not re.search(r"\| in steps of (5|10|25|100) \|", readme), "a guide row still gives only its old step")

    with tempfile.TemporaryDirectory(prefix="fine-steps-") as tmp:
        src = Path(tmp) / "t.cpp"
        exe = Path(tmp) / ("t.exe" if os.name == "nt" else "t")
        row = block(menu, "struct Row {") + ";"
        # (Row's tab is an enum of the menu's; an int stands in)
        row = row.replace("MenuTab tab;", "int tab;")
        fn = (block(menu, "int row_next(const Row& r, int dir, bool fast) {"))
        src.write_text(HARNESS.replace("/* ROW */", row).replace("/* NEXT */", fn), encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                            str(src), "-o", str(exe)], capture_output=True, text=True)
        check(r.returncode == 0, "row_next did not compile: " + r.stderr.strip()[:800])
        if r.returncode == 0:
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            check(r.returncode == 0, "row_next: " + r.stderr.strip())
    if failures:
        print("%d check(s) failed" % len(failures))
        sys.exit(1)
    print("menu: number rows step by 1, a long hold by their own steps")


if __name__ == "__main__":
    main()
