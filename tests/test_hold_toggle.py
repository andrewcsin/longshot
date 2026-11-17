"""Press edges latch once; menu/focus/pause reset requires release before rearming."""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    menu = (ROOT / "game/oot_menu.c").read_text(encoding="utf-8")
    linux_menu = menu[menu.rindex("#else") + len("#else"):menu.rindex("#endif")]
    code = r'''
#include "host/hold_toggle.h"
#include <assert.h>
#include <stdio.h>
typedef struct { int unused; } Ctx;
static int clears, page_focuses;
void hos_input_clear_toggles(void) { clears++; }
static void sprint_menu_tick(uint64_t screen) { (void)screen; }   /* (oot_menu.c's, above its #if: it reads guest memory) */
/* (the System page's two calls, defined above the systems' parts of oot_menu.c: tests/test_pad_panel.py) */
static void system_page_focus(uint64_t screen, uint64_t pane) { (void)screen, (void)pane; page_focuses++; }
static void system_page_tick(uint64_t screen) { (void)screen; }
// LINUX_MENU
int main(void) {
    hos_oot_menu_focus(0, 0, 0, 0);
    assert(clears == 1); /* the real Linux pause focus hook drops the latch */
    assert(page_focuses == 1); /* and still tells the System page's tracker of the pane */
    hos_oot_menu_tick(0, 0);
    HoldToggle s = {0};
    const uint64_t r = 1 << 7, zl = 1 << 8;
    assert(hold_toggle_apply(&s, r, r, 0) == r);
    assert(hold_toggle_apply(&s, r, r, 0) == r); /* repeat is not a new press */
    assert(hold_toggle_apply(&s, 0, r, 0) == r);
    assert(hold_toggle_apply(&s, r, r, 0) == 0);
    hold_toggle_apply(&s, 0, r, 0);
    assert(hold_toggle_apply(&s, r | zl, r | zl, 0) == (r | zl));
    assert(hold_toggle_apply(&s, 0, r | zl, 1) == 0); /* menu hides physical input */
    assert(hold_toggle_apply(&s, r | zl, r | zl, 0) == 0); /* still held at resume */
    hold_toggle_apply(&s, 0, r | zl, 0);
    assert(hold_toggle_apply(&s, r, r | zl, 0) == r);
    assert(hold_toggle_apply(&s, 0, 0, 0) == 0); /* disabling drops the latch */
    assert(hold_toggle_apply(&s, r, 0, 0) == r); /* Off is ordinary input */
    assert(hold_toggle_apply(&s, 0, 0, 0) == 0);
    puts("toggle: press=down repeat=down release=down press=up; reset=up held-after-reset=up");
}'''
    code = code.replace("// LINUX_MENU", linux_menu)
    with tempfile.TemporaryDirectory(prefix="hold-toggle-") as tmp:
        source, exe = Path(tmp) / "toggle.c", Path(tmp) / "toggle.exe"
        source.write_text(code, encoding="utf-8")
        subprocess.run([args.cc, "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
