"""host/vibration.h: what plays each controller's vibration, and what the Controls page says about it. Compiled and run.

The rule, case by case: Off plays nothing and Basic the motors, on every pad. Auto plays every pad RenHDrum knows
through it, when it is ready: a DualSense on a cable through its sound card when that is there, over Bluetooth through
its HID device, an Xbox pad's four motors, a Switch pad's HD rumble, a Steam Controller (2026)'s grips (by its USB ids,
through its HID device; under Steam Input, with HOS_STEAM_CONTROLLER_HAPTICS=1 and its stand-in known for certain,
the real controller's own beside Steam's stand-in pad, which then stays quiet, and a stand-in never tries grips on its
own node). Without RenHDrum, or without what it needs, a pad plays as before and the page says why (no
sound card yet, a Bluetooth DualSense's HID device): a Switch pad our HD rumble when it takes it, the others
their motors. A DualShock 4 is not a DualSense (Sony's, but two channels and no voice coils). =motors plays the motors
everywhere; =hd keeps RenHDrum out (pad_sdl.c never starts it then). SDL2's and SDL3's type numbers are told apart, and
the status packs the pad's kind and what it says into one number and back.

    python -I -B tests/test_vibration_pick.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

TEST = r"""
#include <stdio.h>
#include "vibration.h"
static int failed;
#define CHECK(x) do { if (!(x)) printf("FAIL %d: %s\n", __LINE__, #x), failed = 1; } while (0)
/* (pick for one pad: mode, force, kind, wireless, hd, rh, ds_usb, ds_hid) */
#define PICK vibration_pick
int main(void) {
    enum { A = VIB_MODE_AUTO, B = VIB_MODE_BASIC, O = VIB_MODE_OFF, FA = VIB_FORCE_AUTO, FR = VIB_FORCE_RENHDRUM };
    /* the switch */
    CHECK(vibration_force(NULL) == FA && vibration_force("") == FA && vibration_force("auto") == FA);
    CHECK(vibration_force("motors") == VIB_FORCE_MOTORS && vibration_force("hd") == VIB_FORCE_HD && vibration_force("renhdrum") == FR);
    CHECK(vibration_force("RenHDrum") == FA);   /* (anything else: Auto) */
    /* the pads, from SDL3's and SDL2's numbers */
    CHECK(vibration_pad_kind(3, 6, "x", 0, 0) == VIB_PAD_DUALSENSE && vibration_pad_kind(2, 7, "x", 0, 0) == VIB_PAD_DUALSENSE);
    CHECK(vibration_pad_kind(3, 3, "x", 0, 0) == VIB_PAD_XBOX && vibration_pad_kind(2, 2, "x", 0, 0) == VIB_PAD_XBOX);
    CHECK(vibration_pad_kind(3, 2, "Xbox 360 Controller", 0, 0) == VIB_PAD_OTHER);   /* (no trigger motors) */
    CHECK(vibration_pad_kind(3, 7, "x", 0, 0) == VIB_PAD_SWITCH && vibration_pad_kind(3, 10, "x", 0, 0) == VIB_PAD_SWITCH);
    CHECK(vibration_pad_kind(2, 5, "x", 0, 0) == VIB_PAD_SWITCH && vibration_pad_kind(2, 13, "x", 0, 0) == VIB_PAD_SWITCH);
    CHECK(vibration_pad_kind(3, 5, "PS4 Controller", 0, 0) == VIB_PAD_OTHER && vibration_pad_kind(2, 4, "PS4 Controller", 0, 0) == VIB_PAD_OTHER);
    CHECK(vibration_pad_kind(3, 7, "x", 0, 0) != vibration_pad_kind(2, 7, "x", 0, 0));   /* (7: SDL3's Switch Pro, SDL2's PS5) */
    CHECK(vibration_pad_kind(0, 0, "DualSense Edge Wireless Controller", 0, 0) == VIB_PAD_DUALSENSE);   /* (an SDL with no type) */
    CHECK(vibration_pad_kind(0, 0, "Generic pad", 0, 0) == VIB_PAD_OTHER && vibration_pad_kind(0, 0, NULL, 0, 0) == VIB_PAD_OTHER);
    /* a Steam Controller (2026) by its ids, whatever SDL calls it; Steam's stand-in pad and the 2015 one are others */
    CHECK(vibration_pad_kind(3, 1, "Steam Controller", 0x28de, 0x1302) == VIB_PAD_STEAM);
    CHECK(vibration_pad_kind(3, 3, "x", 0x28de, 0x1303) == VIB_PAD_STEAM && vibration_pad_kind(2, 0, "x", 0x28de, 0x1304) == VIB_PAD_STEAM);
    CHECK(vibration_pad_kind(3, 0, "x", 0x28de, 0x1305) == VIB_PAD_STEAM && vibration_pad_kind(3, 0, "x", 0x28de, 0x1306) == VIB_PAD_OTHER);
    CHECK(vibration_pad_kind(3, 1, "Steam Virtual Gamepad", 0x28de, 0x11ff) == VIB_PAD_OTHER);
    CHECK(vibration_pad_kind(3, 1, "Steam Controller", 0x28de, 0x1102) == VIB_PAD_OTHER);
    CHECK(vibration_pad_kind(3, 1, "x", 0x045e, 0x1302) == VIB_PAD_OTHER);
    /* Off and Basic, on every pad */
    for (int k = VIB_PAD_OTHER; k <= VIB_PAD_STEAM; k++) {
        CHECK(PICK(O, FR, k, 0, 1, 1, 1, 1) == VIB_NONE);
        CHECK(PICK(B, FR, k, 0, 1, 1, 1, 1) == VIB_MOTORS);
        CHECK(PICK(A, VIB_FORCE_MOTORS, k, 0, 1, 1, 1, 1) == VIB_MOTORS);
    }
    /* a DualSense, Auto */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 0, 0, 1, 1, 1) == VIB_RH_DS_USB);
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, -1, 0, 1, 1, 1) == VIB_RH_DS_USB);   /* (SDL2: placed by its sound card) */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 0, 0, 1, 0, 1) == VIB_MOTORS);       /* (no sound card yet) */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 0, 0, 0, 1, 1) == VIB_MOTORS);       /* (RenHDrum not ready) */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 1, 0, 1, 1, 1) == VIB_RH_DS_BT);     /* (Bluetooth: its HID device) */
    CHECK(PICK(A, FR, VIB_PAD_DUALSENSE, 1, 0, 1, 0, 1) == VIB_RH_DS_BT);
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 1, 0, 1, 0, 0) == VIB_MOTORS);       /* (no HID device to write) */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 0, 0, 1, 0, 1) == VIB_MOTORS);       /* (on a cable: its sound card, not HID) */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, -1, 0, 1, 0, 1) == VIB_MOTORS);      /* (SDL can't say: not Bluetooth's report) */
    CHECK(PICK(A, FR, VIB_PAD_DUALSENSE, -1, 0, 1, 0, 1) == VIB_RH_DS_BT);    /* (testers: Bluetooth's report then) */
    CHECK(PICK(A, FA, VIB_PAD_DUALSENSE, 1, 0, 0, 0, 1) == VIB_MOTORS);       /* (RenHDrum not ready) */
    /* a Switch 2 Pro by its ids (its HD Rumble 2 is asked for, host/pad_sdl.c), and what the page says of it */
    CHECK(vibration_switch2_pro(0x057e, 0x2069) && !vibration_switch2_pro(0x057e, 0x2009) && !vibration_switch2_pro(0x054c, 0x2069));
    CHECK(vibration_say(VIB_RH_SWITCH2, VIB_PAD_SWITCH, 0, 1, A) == VIB_SAY_HD_RH);
    /* an Xbox pad, a Switch pad, a Steam Controller (2026), another pad */
    CHECK(PICK(A, FA, VIB_PAD_XBOX, 0, 0, 1, 0, 0) == VIB_RH_XBOX);
    CHECK(PICK(A, FA, VIB_PAD_XBOX, 1, 0, 1, 0, 0) == VIB_RH_XBOX);
    CHECK(PICK(A, FA, VIB_PAD_XBOX, 1, 0, 0, 0, 0) == VIB_MOTORS);           /* (RenHDrum not ready) */
    CHECK(PICK(A, FA, VIB_PAD_SWITCH, 0, 1, 1, 0, 0) == VIB_RH_SWITCH);
    CHECK(PICK(A, FA, VIB_PAD_SWITCH, 0, 1, 0, 0, 0) == VIB_HD);             /* (RenHDrum not ready: our HD rumble) */
    CHECK(PICK(A, FA, VIB_PAD_SWITCH, 0, 0, 0, 0, 0) == VIB_MOTORS);          /* (and SDL refused HD rumble) */
    CHECK(PICK(A, VIB_FORCE_HD, VIB_PAD_SWITCH, 0, 1, 0, 0, 0) == VIB_HD);    /* (=hd: RenHDrum is never loaded) */
    CHECK(PICK(A, FR, VIB_PAD_SWITCH, 1, 1, 1, 0, 0) == VIB_RH_SWITCH);
    CHECK(PICK(A, FA, VIB_PAD_STEAM, 0, 0, 1, 0, 1) == VIB_RH_STEAM);
    CHECK(PICK(A, FA, VIB_PAD_STEAM, 1, 0, 1, 0, 0) == VIB_MOTORS);           /* (no HID device to write) */
    CHECK(PICK(A, FA, VIB_PAD_STEAM, 1, 0, 0, 0, 1) == VIB_MOTORS);           /* (RenHDrum not ready) */
    CHECK(PICK(A, FR, VIB_PAD_OTHER, 0, 0, 1, 1, 1) == VIB_MOTORS);
    /* under Steam Input */
    enum { GO = VIB_STEAM_GRIPS_ONLY, NH = VIB_STEAM_NOT_HERE, NG = VIB_STEAM_NO_GRIPS, Q = VIB_STEAM_QUIET, AA = VIB_STEAM_AS_ALWAYS };
    /* (kind, stand_in, motion_only, haptics, paired, grips_play) */
    CHECK(vibration_steam_input(VIB_PAD_STEAM, 0, 1, 1, 1, 0) == GO && vibration_steam_input(VIB_PAD_STEAM, 0, 1, 1, 1, 1) == GO);
    CHECK(vibration_steam_input(VIB_PAD_STEAM, 0, 1, 0, 1, 0) == NH);   /* (the switch off, the default: Steam's, as before) */
    CHECK(vibration_steam_input(VIB_PAD_STEAM, 0, 1, 1, 0, 0) == NH);   /* (no certain stand-in: Steam's) */
    CHECK(vibration_steam_input(VIB_PAD_OTHER, 0, 1, 1, 1, 1) == NH);   /* (another real Valve pad: Steam's) */
    CHECK(vibration_steam_input(VIB_PAD_STEAM, 1, 0, 1, 1, 0) == NG && vibration_steam_input(VIB_PAD_STEAM, 1, 0, 1, 1, 1) == Q);
    CHECK(vibration_steam_input(VIB_PAD_STEAM, 1, 0, 0, 0, 0) == NG);   /* (its node is not the controller's, switch or not) */
    CHECK(vibration_steam_input(VIB_PAD_STEAM, 1, 0, 1, 0, 1) == NG);   /* (another controller's grips play: Steam's motors) */
    CHECK(vibration_steam_input(VIB_PAD_OTHER, 1, 0, 1, 1, 1) == Q);    /* (the pair's stand-in without the ids, 28de:11ff) */
    CHECK(vibration_steam_input(VIB_PAD_OTHER, 1, 0, 1, 1, 0) == AA);   /* (it, no grips playing: Steam plays it) */
    CHECK(vibration_steam_input(VIB_PAD_OTHER, 1, 0, 1, 0, 1) == AA);   /* (a stand-in for another pad: Steam plays it) */
    CHECK(vibration_steam_input(VIB_PAD_DUALSENSE, 1, 0, 1, 0, 1) == AA && vibration_steam_input(VIB_PAD_STEAM, 0, 0, 1, 0, 1) == AA);
    /* the pair (kinds, stand-ins, real Steam Controllers): one real one, and the stand-in with its ids or the only one */
    {
        int r;
        const int k1[] = {VIB_PAD_STEAM, VIB_PAD_STEAM}, s1[] = {1, 0}, m1[] = {0, 1};
        CHECK(vibration_steam_pair(2, k1, s1, m1, &r) == 0 && r == 1);
        const int k2[] = {VIB_PAD_OTHER, VIB_PAD_STEAM}, s2[] = {1, 0}, m2[] = {0, 1};   /* (28de:11ff: the only stand-in) */
        CHECK(vibration_steam_pair(2, k2, s2, m2, &r) == 0 && r == 1);
        const int k3[] = {VIB_PAD_STEAM, VIB_PAD_OTHER, VIB_PAD_STEAM}, s3[] = {1, 1, 0}, m3[] = {0, 0, 1};
        CHECK(vibration_steam_pair(3, k3, s3, m3, &r) == 0 && r == 2);   /* (beside a DualSense's stand-in, 11ff or not) */
        const int k4[] = {VIB_PAD_OTHER, VIB_PAD_OTHER, VIB_PAD_STEAM}, s4[] = {1, 1, 0}, m4[] = {0, 0, 1};
        CHECK(vibration_steam_pair(3, k4, s4, m4, &r) == -1 && r == -1);   /* (two stand-ins, neither with its ids) */
        const int k5[] = {VIB_PAD_STEAM, VIB_PAD_STEAM, VIB_PAD_STEAM, VIB_PAD_STEAM}, s5[] = {1, 1, 0, 0},
                  m5[] = {0, 0, 1, 1};
        CHECK(vibration_steam_pair(4, k5, s5, m5, &r) == -1 && r == -1);   /* (two Steam Controllers: Steam plays both) */
        const int k6[] = {VIB_PAD_STEAM, VIB_PAD_STEAM, VIB_PAD_STEAM}, s6[] = {1, 1, 0}, m6[] = {0, 0, 1};
        CHECK(vibration_steam_pair(3, k6, s6, m6, &r) == -1);   /* (two stand-ins with the ids, one real controller) */
        const int k7[] = {VIB_PAD_STEAM}, s7[] = {1}, m7[] = {0};
        CHECK(vibration_steam_pair(1, k7, s7, m7, &r) == -1);   /* (no real controller: SDL can't open it) */
        const int k8[] = {VIB_PAD_DUALSENSE, VIB_PAD_STEAM}, s8[] = {1, 0}, m8[] = {0, 0};
        CHECK(vibration_steam_pair(2, k8, s8, m8, &r) == -1);   /* (no Steam Input: nothing to pair) */
    }
    CHECK(vibration_steam_pick(GO, VIB_RH_STEAM) == VIB_RH_STEAM);
    CHECK(vibration_steam_pick(GO, VIB_MOTORS) == VIB_NONE && vibration_steam_pick(GO, VIB_NONE) == VIB_NONE);   /* (Basic, Off, no HID) */
    CHECK(vibration_steam_pick(NH, VIB_MOTORS) == VIB_NONE && vibration_steam_pick(Q, VIB_MOTORS) == VIB_NONE);
    CHECK(vibration_steam_pick(NG, VIB_RH_STEAM) == VIB_MOTORS && vibration_steam_pick(NG, VIB_NONE) == VIB_NONE);
    for (int w = VIB_NONE; w <= VIB_RH_SWITCH2; w++) CHECK(vibration_steam_pick(AA, w) == w);
    /* what the page says */
    CHECK(vibration_say(VIB_NONE, VIB_PAD_XBOX, 0, 1, O) == VIB_SAY_OFF);
    CHECK(vibration_say(VIB_RH_DS_USB, VIB_PAD_DUALSENSE, 0, 1, A) == VIB_SAY_FINE_USB);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_DUALSENSE, 0, 1, A) == VIB_SAY_WAITING);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_DUALSENSE, -1, 0, A) == VIB_SAY_MOTORS);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_DUALSENSE, 1, 1, A) == VIB_SAY_BLUETOOTH);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_DUALSENSE, 1, 0, A) == VIB_SAY_MOTORS);
    CHECK(vibration_say(VIB_RH_STEAM, VIB_PAD_STEAM, 0, 1, A) == VIB_SAY_GRIPS);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_XBOX, 0, 0, A) == VIB_SAY_MOTORS);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_XBOX, 0, 0, B) == VIB_SAY_MOTORS);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_DUALSENSE, 0, 1, B) == VIB_SAY_MOTORS);   /* (Basic asked for the motors) */
    CHECK(vibration_say(VIB_HD, VIB_PAD_SWITCH, 0, 0, A) == VIB_SAY_HD);
    CHECK(vibration_say(VIB_RH_XBOX, VIB_PAD_XBOX, 0, 1, A) == VIB_SAY_FOUR);
    CHECK(vibration_say(VIB_MOTORS, VIB_PAD_OTHER, 0, 0, A) == VIB_SAY_MOTORS);
    for (int k = VIB_PAD_OTHER; k <= VIB_PAD_STEAM; k++)
        for (int s = VIB_SAY_NO_PAD; s <= VIB_SAY_GRIPS; s++) {
            const int st = vibration_status(k, s);
            CHECK(vibration_status_kind(st) == k && vibration_status_say(st) == s);
        }
    CHECK(VIB_SAY_GRIPS < 16);   /* (the say fits beside the kind) */
    /* the strength as a gain */
    CHECK(vibration_gain(0) == 0.0f && vibration_gain(-5) == 0.0f && vibration_gain(100) == 1.0f);
    CHECK(vibration_gain(25) == 0.25f && vibration_gain(200) == 2.0f && vibration_gain(999) == 2.0f);
    if (!failed) printf("vibration pick: ok\n");
    return failed;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / "vibration_pick.c"
        c.write_text(TEST, encoding="utf-8")
        exe = Path(d) / ("vibration_pick.exe" if os.name == "nt" else "vibration_pick")
        subprocess.run([a.cxx, "-I", str(ROOT / "host"), "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o",
                        str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
