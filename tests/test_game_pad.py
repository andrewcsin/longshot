"""The script mods' hooks in the game's controller read and view (host/game/pad.c, host/game/camera.c; docs/dev/reference/mods-input.md,
docs/dev/reference/camera.md), game-free:

- tests/game_pad_test.c compiles both alone with a clock of its own: the pad's record of the player's read, the mods'
  replacement and consumed buttons, timed presses, the key names, and the camera's record and override, and nothing
  changed or recorded with nothing set (gate 5);
- the mods' side runs after update and before the frame's writes (host/modapi/loader.c), and a stopped mod's handles
  and claims are given back with its runtime (host/modapi/runtime.c);
- the hooks sit where docs/dev/reference/mods-input.md and docs/dev/reference/camera.md say: in host/nn_hid.c npad_states after the player's own settings
  (the frame-step stub) and before the stick directions; in host/hos_main.c hos_oot_free_view before the free camera;
  in host/oot_fov.c after the menu's scale, and with nothing watched and the menu at 100% no camera memory is read.

    python -I -B tests/test_game_pad.py [--cc gcc]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def check_sites():
    hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    npad = block(hid, "static void npad_states(Ctx *c)")
    hook = npad.find("game_pad_hook(connected, &buttons, stick);")
    check(hook >= 0, "host/nn_hid.c npad_states does not call game_pad_hook")
    check(npad.find("hos_frame_step_buttons(buttons);") < hook < npad.find("buttons |= stick_buttons(stick);"),
          "host/nn_hid.c: game_pad_hook is not after the player's settings and before the stick directions")
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    view = block(main, "void hos_oot_free_view(Ctx *c, uint64_t view)")
    check(view.find("oot_mod_view(c, view)") >= 0 and view.find("oot_mod_view(c, view)") <
          view.find("rx_option(HOS_OPT_CHEAT_CAMERA"), "host/hos_main.c: a mod's view is not looked at before the free camera")
    mod_view = block(main, "static int oot_mod_view(Ctx *c, uint64_t view)")
    check(mod_view.find("if (!game_camera_active()) return 0;") >= 0 and
          mod_view.find("if (!game_camera_active()) return 0;") < mod_view.find("A64_PTR"),
          "host/hos_main.c oot_mod_view reads the view before its one relaxed load says a mod watches")
    look = block(hid, "static int mouse_stick(")
    check("if (game_pointer_held()) dx = dy = 0, captured = 1;" in look,
          "host/nn_hid.c mouse_stick takes the mouse's motion while a mod's pointer capture has it")
    native = (ROOT / "host/mouse_native.c").read_text(encoding="utf-8")
    check("if (!game_pointer_held() && hos_mouse_take(&dx, &dy)" in native,
          "host/mouse_native.c takes the mouse's motion while a mod's pointer capture has it")
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(void *user, uint64_t frame) {")
    check(update.index("modrt_reap(on_gone);") < update.rindex("modrt_input_settle();") and
          update.index("modrt_input_settle();") < update.index("lsapi_fire_game_update(&frame_payload);"),
          "host/modapi/loader.c: the input is not settled after the reap, and with no mod left")
    check(update.index("lsapi_fire_game_update(&frame_payload);") < update.index("modrt_input_frame();")
          < update.index("modrt_writes_apply();"),
          "host/modapi/loader.c: the input's frame (actions, filters) is not after update and before the frame's writes")
    destroy = block((ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8"), "void modrt_destroy(ModRt *m) {")
    for gone in ("modrt_input_gone(m);", "modrt_camera_gone(m);", "modrt_claims_gone(m);"):
        check(0 <= destroy.index(gone) < destroy.index("JS_FreeContext(m->cx);"),
              "host/modapi/runtime.c: modrt_destroy does not call %s before its context goes" % gone)
    fov = block((ROOT / "host/oot_fov.c").read_text(encoding="utf-8"), "void hos_oot_fov(Ctx *c, uint64_t camera)")
    check("if ((percent == 100 && !mods) || !camera) return;" in fov,
          "host/oot_fov.c: with the menu at 100% and no mod, the hook does not return before reading the camera")
    check(fov.find("angle * ((float)percent / 100.0f)") < fov.find("game_camera_fov_hook(&angle)"),
          "host/oot_fov.c: a mod's angle is not put in after the menu's scale")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_sites()
    if not shutil.which(a.cc):
        print("PASS: the hooks' places (no %s: tests/game_pad_test.c not run)" % a.cc)
        return 0
    with tempfile.TemporaryDirectory(prefix="longshot-game-pad-") as tmp:
        exe = Path(tmp) / "game_pad_test"
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(ROOT / "tests/game_pad_test.c"), str(ROOT / "host/game/pad.c"), str(ROOT / "host/game/camera.c"),
                        "-pthread", "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True)
        if out.returncode:
            raise SystemExit("FAIL: " + out.stderr.strip())
        print(out.stdout.strip())
    print("PASS: the hooks' places in host/nn_hid.c, host/hos_main.c and host/oot_fov.c")
    return 0


if __name__ == "__main__":
    sys.exit(main())
