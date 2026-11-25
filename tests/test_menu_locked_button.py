"""A module's button that is locked does nothing when pressed (gpu/vk/vk_menu.cpp settings_decl_tick, #1633).

The menu system mod presses a row by its key (renderer_setting_press); the renderer runs the presses on its own thread
in settings_decl_tick, where a module's button runs its on_activate unless its locked() gives a reason. A locked button
must not run, nor fall through to another row's press.

    python -I -B tests/test_menu_locked_button.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SKIPS = "if (!st || !st->on_activate || (st->locked && st->locked())) continue;"
RUNS = "st->on_activate();"


def fail(why):
    raise SystemExit("FAIL: " + why)


def main():
    tick = block((ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8"), "void settings_decl_tick() {")
    for part in (SKIPS, RUNS):
        if tick.count(part) != 1:
            fail("settings_decl_tick: %r is not there once" % part)
    if not tick.index(SKIPS) < tick.index(RUNS):
        fail("settings_decl_tick: a module's button that is locked runs")
    print("PASS: a locked module button is skipped before its press runs")


if __name__ == "__main__":
    main()
