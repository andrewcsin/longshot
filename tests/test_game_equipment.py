"""Native shortcut adapter over invented memory: confirm, presentation, native handoff and owner cleanup.
Run: python -I tests/test_game_equipment.py --cc clang
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
sys.path.insert(0, str(ROOT / "tests"))
from test_game_items import HOS_H, SITES_H
from sitecheck import site, check, engine_fn

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    confirm = site("items.shortcutConfirm", "f_833e98f0", "jump", 0x1c4)
    check(confirm.to == 0x1c8, "custom confirmation must skip only native equip")
    check(engine_fn(confirm) == "game_equipment_confirm", "worker confirmation is engine-owned")
    focus = site("items.customFocusMatch", "f_833e8c40", "jump", 0x204)
    check(focus.to == 0x2b4, "a custom name match must open the accepted row")
    site("items.customFocusCurrent", "f_833e8c40", "before", 0xbc)
    site("items.customHudTick", "f_802ef010")
    site("items.customHudCurrent", "f_802ef010", "before", 0xd0)
    site("items.customHudName", "f_80a95770", "before", 0xe4)
    with tempfile.TemporaryDirectory(prefix="equipment-test-") as folder:
        tmp = Path(folder)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H)
        (tmp / "game/sites.h").write_text(SITES_H)
        for name in ("equipment.c", "equipment.h", "flags.h", "game.h", "items.h", "pad.h", "state.h"):
            (tmp / "game" / name).write_text((ROOT / "host/game" / name).read_text())
        exe = tmp / "test.exe"
        subprocess.run([args.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
            str(ROOT / "tests/game_equipment_test.c"), str(tmp / "game/equipment.c"),
            "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)
        # Include the real translation unit so the test can reproduce the stale
        # active snapshot left by an overlapping update_active without timing luck.
        source = tmp / "pad-race.c"
        source.write_text(r'''#include <assert.h>
#include "game/pad.c"
int64_t hos_now_ns(void) { return 1000000; }
int main(void) {
    game_pad_item_use(1);
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    uint64_t buttons = 0x301;
    int32_t stick[4] = {0};
    assert(game_pad_active());
    game_pad_hook(1, &buttons, stick);
    assert(buttons == 1);
    game_pad_item_use(0);
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    buttons = 0x300;
    game_pad_hook(1, &buttons, stick);
    assert(buttons == 0);
    buttons = 0;
    game_pad_hook(1, &buttons, stick);
    assert(!game_pad_active());
    return 0;
}
''')
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)
        print("PASS: stale active snapshot cannot bypass equipment trigger guard")

if __name__ == "__main__":
    main()
