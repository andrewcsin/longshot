"""The keys' presses on Linux, for the renderer: what MkwVkHost.take_key_press hands the Insert menu and the script mods'
windows (gpu/vk/vk_menu.cpp menu_tick, gpu/vk/vk_modui.cpp modui_tick). On Windows the window's procedure notes each key
going down (host/display.c, hos_vk_note_key_press); on Linux the SDL window's keyboard state is read each pump
(host/posix/display_sdl.c keys_update). Without a press queue there, the renderer had none on Linux: a mod's window with
the input heard no key at all (no Esc to close it, no arrows, no Enter), and the menu read Esc's state itself and opened
over the window instead.

Cut out of the real sources (tests/srccut.py): host/rx_backend.c's press queue and its table entry, host/posix/
display_sdl.c's keys_update, built with stand-ins for SDL's keyboard. Checked: the host gives the renderer a
take_key_press; a key going down is one press, taken once; held, it is no second press; let go and pressed again, one
more; a key pressed while the window has no focus is none.

python -I -B tests/test_linux_key_presses.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the SDL window's keys are Linux's; Windows' window procedure notes its presses itself"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

TEST = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "windows.h"

volatile uint8_t hos_posix_keys[256];
volatile int hos_posix_window[4];
static uint8_t sdl_keys[512];
static const uint8_t *hos_sdl_keys(int *n) { *n = (int)sizeof sdl_keys; return sdl_keys; }
static uint32_t hos_sdl_mouse_buttons(void) { return 0; }

/* QUEUE */

/* KEYS_UPDATE */

static int fails;
static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    fails += !ok;
}
static int (*const take_press)(int) = host_take_key_press;   /* (as rx_backend.c's table holds it) */
static int take(int vk) { return take_press ? take_press(vk) : 0; }

int main(void) {
    check(take_press != NULL, "the host gives the renderer its keys' presses (MkwVkHost.take_key_press)");
    hos_posix_window[0] = 1;
    sdl_keys[41] = 1;   /* (Esc's scancode) */
    keys_update();
    check(take(VK_ESCAPE) == 1, "Esc going down is a press");
    check(take(VK_ESCAPE) == 0, "taken once: the menu does not see the press a mod's window took");
    keys_update();
    check(take(VK_ESCAPE) == 0, "held: no second press");
    sdl_keys[41] = 0;
    keys_update();
    sdl_keys[41] = 1;
    keys_update();
    check(take(VK_ESCAPE) == 1, "let go and pressed again: one more");
    sdl_keys[41] = 0;
    sdl_keys[65] = 1;   /* (F8's) */
    keys_update();
    check(take(VK_F8) == 1, "F8 too (a mod's key)");
    sdl_keys[65] = 0;
    keys_update();
    hos_posix_window[0] = 0;
    sdl_keys[65] = 1;
    keys_update();
    check(take(VK_F8) == 0, "a key down while the window has no focus is no press");
    return fails != 0;
}
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default="gcc")
    a = ap.parse_args()
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    sdl = (ROOT / "host/posix/display_sdl.c").read_text(encoding="utf-8")
    queue = between(backend, "static unsigned char menu_key_press[256];", "/* (longshot) the FPS counter's Breakdown")
    # (the queue as the host has it on this OS: an #ifdef _WIN32 just before it kept, read with _WIN32 not defined)
    at = backend.index("static unsigned char menu_key_press[256];")
    if backend[:at].rstrip().endswith("#ifdef _WIN32"):
        queue = "#ifdef _WIN32\n" + queue
    test = TEST.replace("/* QUEUE */", queue).replace("/* KEYS_UPDATE */", block(sdl, "static void keys_update(void) {"))
    with tempfile.TemporaryDirectory(prefix="linux-key-presses-") as tmp:
        src, exe = Path(tmp) / "keys.c", Path(tmp) / "keys"
        src.write_text(test, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-I", str(ROOT / "host/posix"),
                        str(src), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    print(out.stdout, end="")
    if out.returncode:
        raise SystemExit("FAIL: the renderer gets no key presses on Linux")
    print("linux key presses: ok")


if __name__ == "__main__":
    main()
