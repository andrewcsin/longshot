"""The Disable low health audio row: nx2/oot_patches.py's skip of the low-health pulse block in Link's update (f_804caa80, the
beep HeartAlert and the state it restarts), host/oot_heart_alert.c behind it, and the Audio tab's row reaching the host and
the options file. No game.

python -I -B tests/test_heart_alert.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAIL: " + what)


# (the lift's text of the pulse's block, as the supported build's f_804caa80 has it: the state, the name, the call, the join)
STATE = ("    c->x[8] = 0xbf800000ULL;\n"
         "    c->x[8] &= 0xFFFFFFFFULL;\n"
         "    recomp_store32_sp(c,c->x[19] + 6252,c->x[8]);\n")
SETUP = ("    c->x[2] = 0x2ULL;\n"
         "    recomp_store32_sp(c,c->x[19] + 6240,c->x[8]);\n"
         "    { uint64_t _a=c->x[31], _b=40ULL; uint64_t _r=_a+_b; c->x[8]=_r; }\n")
BLOCK = (oot_patches.HEART_ALERT_LABEL + STATE + oot_patches.HEART_ALERT_NAME + SETUP + oot_patches.HEART_ALERT_CALL
         + oot_patches.HEART_ALERT_JOIN)
LIFTED = ('#include "a64.h"\n' + oot_patches.HEART_ALERT_HEAD + "    /* nop/hint */\n"
          "if ((uint32_t)c->x[20] != 0) { goto L_804d24b8; }\n"
          "L_804cd120:;\n    c->x[8]=recomp_load32(c,c->x[19] + 6244);\n"
          "c->x[30] = 0x804cb80cULL; f_806188c0(c);\n"
          + BLOCK + "L_804d24f0:;\n}\n"
          "void f_804cab00(Ctx *__restrict A64_NOESC c) {\n" + oot_patches.HEART_ALERT_CALL + "}\n")


def main():
    out = oot_patches.patch_heart_alert(LIFTED)
    check(out is not None, "Link's update was not patched")
    if out is not None:
        check(oot_patches.HEART_ALERT_LABEL + oot_patches.HEART_ALERT_HOOK + STATE in out,
              "the skip is not first in the pulse's block (the state it restarts would still be set)")
        check(oot_patches.HEART_ALERT_HOOK.strip().startswith("if (hos_low_health_audio_disabled()) goto L_804cd120;"),
              "the skip does not join the update where the block does")
        check(out.count(oot_patches.HEART_ALERT_DECL) == 1, "the host call is not declared once")
        check(oot_patches.patch_heart_alert(out) == out, "a second run changed a patched file")
        check(out.count("f_8045fbd0(c);") == 2 and out.count(oot_patches.HEART_ALERT_HOOK) == 1,
              "a call outside the pulse's block was touched")
    check(oot_patches.patch_heart_alert("void f_80000000(Ctx *c) {\n}\n") is None, "a file without the function was patched")
    other_call = LIFTED.replace(SETUP, SETUP + "c->x[30] = 0x804d24e8ULL; f_80000010(c);\n")
    check(oot_patches.patch_heart_alert(other_call) is None, "a block with another call in it was taken for the pulse's")
    check(oot_patches.patch_heart_alert(LIFTED.replace("_b=272ULL", "_b=264ULL")) is None,
          "a block with another name (InWater, 0x84b6e108) was taken for HeartAlert's")
    check(oot_patches.patch_heart_alert(LIFTED.replace("L_804cd120:;\n", "")) is None, "a skip to a join that is not there was made")
    patches = (ROOT / "nx2/oot_patches.py").read_text(encoding="utf-8")
    check('beep = patch_heart_alert(out) if protect_hearts else None' in patches, "patch_file does not make the skip")
    check('done["low health audio"] = 0' in patches, "the report does not warn when the skip's place is not found once")

    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    check("enum { HOS_OPT_DISABLE_LOW_HEALTH_AUDIO = 96 };" in api, "the option's id moved")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    check("if (id == HOS_OPT_DISABLE_LOW_HEALTH_AUDIO) return opts.disable_low_health_audio;" in replay, "the host cannot see the row")
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    check("int disable_low_health_audio = 0;" in header, "out of the box the game's beep and flash are not kept")
    menu = (ROOT / "gpu/vk/menu/volume.cpp").read_text(encoding="utf-8")
    check('.key = "disable_low_health_audio"' in menu and ".value = &opts.disable_low_health_audio," in menu and
          'menu::tab("audio")' in menu, "no Disable low health audio row on the Audio tab")
    host = (ROOT / "host/oot_heart_alert.c").read_text(encoding="utf-8")
    check("int hos_low_health_audio_disabled(void) {" in host, "the host function the patch calls is missing")
    check("rx_option(HOS_OPT_DISABLE_LOW_HEALTH_AUDIO, 0) != 0" in host, "without a menu the game's beep and flash are not kept")
    guide = (ROOT / "docs/user/graphics-and-controls.md").read_text(encoding="utf-8")
    check("| | Disable low health audio | Off, On | Off |" in guide, "the guide's option table has no Disable low health audio row")
    if failures:
        print("%d check(s) failed" % len(failures))
        sys.exit(1)
    print("low health audio: the skip, the host call, the row and its default as expected")


if __name__ == "__main__":
    main()
