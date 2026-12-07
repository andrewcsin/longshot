"""The Keyboard layout setting's Auto reads the keyboard the player types with (host/nn_hid.c hos_keyboard_layout).

Windows names a letter key by the layout of the thread whose input it is: the game's keys (GetAsyncKeyState) by the
layout of the window in front. hos_keyboard_layout runs at the start on the settings' thread, which has no window and
keeps the default input language: with French and US installed, US the default and AZERTY the one in use, its own
layout (MapVirtualKeyW) said QWERTY. It reads the foreground window's thread's layout instead (MapVirtualKeyExW), the
calling thread's only with no window in front.

hos_keyboard_layout is cut out of nn_hid.c and compiled against stand-ins for user32: two threads, the caller on the
default input language and the window in front on another, each layout's keys at the US Q, W, E, R and Y places. The
compiler is run_all.py's, else gcc.

    python -I -B tests/test_keyboard_layout_detect.py [--cc CC]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#define _WIN32 1   /* (the Windows half of the cut: user32 is the stand-ins below) */
#endif
typedef unsigned int UINT;
typedef unsigned long DWORD;
typedef struct Window *HWND;
typedef void *HKL;
#define MAPVK_VSC_TO_VK 1u
#define VK_OEM_COMMA 0xBCu
#define VK_OEM_PERIOD 0xBEu
#define VK_OEM_7 0xDEu
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
/* the keys at scan codes 0x10 to 0x15 (the US Q W E R T Y places) of US, AZERTY, QWERTZ, Dvorak and Colemak */
static const UINT layouts[5][6] = {
    {'Q', 'W', 'E', 'R', 'T', 'Y'},
    {'A', 'Z', 'E', 'R', 'T', 'Y'},
    {'Q', 'W', 'E', 'R', 'T', 'Z'},
    {VK_OEM_7, VK_OEM_COMMA, VK_OEM_PERIOD, 'P', 'Y', 'F'},
    {'Q', 'W', 'F', 'P', 'G', 'J'},
};
struct Window { DWORD thread; };
static struct Window window = {7};
static HWND front;             /* (the window in front; NULL none) */
static int caller_layout;      /* (the calling thread's: the default input language) */
static int front_layout;       /* (the window in front's thread's) */
static HKL hkl_of(int layout) { return (HKL)(&layouts[layout]); }
static UINT key_at(UINT scan, HKL hkl) {
    const UINT (*l)[6] = (const UINT (*)[6])hkl;
    return scan >= 0x10 && scan <= 0x15 ? (*l)[scan - 0x10] : 0;
}
static HWND GetForegroundWindow(void) { return front; }
static DWORD GetWindowThreadProcessId(HWND w, DWORD *pid) {
    if (pid) *pid = 1;
    return w ? w->thread : 0;
}
static HKL GetKeyboardLayout(DWORD thread) { return hkl_of(thread == 7 ? front_layout : caller_layout); }
static UINT MapVirtualKeyExW(UINT code, UINT map, HKL hkl) { return map == MAPVK_VSC_TO_VK ? key_at(code, hkl) : 0; }
static UINT MapVirtualKeyW(UINT code, UINT map) { return MapVirtualKeyExW(code, map, hkl_of(caller_layout)); }
@CUT@
int main(void) {
    (void)MapVirtualKeyW, (void)MapVirtualKeyExW, (void)GetForegroundWindow, (void)GetWindowThreadProcessId;
    (void)GetKeyboardLayout;   /* (the stand-ins the cut may leave unused) */
    for (int l = 0; l < 5; l++) {
        caller_layout = l, front = NULL;
        CHECK(hos_keyboard_layout() == l);   /* (no window in front: the caller's) */
    }
    /* (French and US installed, US the default input language, AZERTY in use in the window in front) */
    caller_layout = 0, front_layout = 1, front = &window;
    CHECK(hos_keyboard_layout() == 1);
    for (int l = 0; l < 5; l++) {
        front_layout = l;
        CHECK(hos_keyboard_layout() == l);
    }
    caller_layout = 1, front_layout = 0;
    CHECK(hos_keyboard_layout() == 0);
    printf("PASS: Auto reads the keyboard of the window in front\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    cut = block(hid, "int hos_keyboard_layout(void) {")
    with tempfile.TemporaryDirectory(prefix="keyboard-layout-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture"
        c.write_text(FIXTURE.replace("@CUT@", cut), encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
