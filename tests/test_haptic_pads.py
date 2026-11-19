"""host/haptic.c's choice of pad and its status, compiled from the source with stubs and run.

The haptics serve one pad. Which one, and what the Haptic status row then says, decides whether a DualSense on a cable
gets its fine haptics; it was the last pad to arrive, so a second pad took them away, and when that pad left the row
said "No controller" with the DualSense still there. Here the module itself (everything after its includes) is compiled
with SDL, the log and the clock stubbed, and pads arrive and leave:

- a cabled DualSense is served whatever arrives or leaves around it; with no renhdrum.dll here (or off Windows) its
  status is the back end's absence, never "No controller" or the standard rumble;
- a DualShock 4 is not a DualSense: Sony's vendor id alone made it one, and it waited for ever for a four-channel endpoint
  its two-channel sound card never shows;
- a DualSense on Bluetooth says so, and outranks a Switch Pro Controller, which keeps its own HD rumble otherwise;
- once the served pad leaves, another open pad is served, and "No controller" only when none is open;
- Haptic feedback Off, Standard rumble and the Rumble strength's Off say so, and come back.

    python -I -B tests/test_haptic_pads.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import find   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

PRELUDE = r"""
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "haptic.h"
#ifdef _WIN32
#include "../third_party/renhdrum/include/renhdrum.h"
#endif
void hos_log(const char *fmt, ...) { (void)fmt; }
int64_t hos_now_ns(void) { return 0; }
int hos_sdl_audio_endpoints(uint32_t *ids, char (*names)[128], int *channels, int max) {
    (void)ids, (void)names, (void)channels, (void)max;
    return 0;
}
void *hos_sdl_audio_endpoint_open(uint32_t device, int freq, int channels, void (*pull)(void *, float *, int), void *user) {
    (void)device, (void)freq, (void)channels, (void)pull, (void)user;
    return NULL;
}
int hos_sdl_audio_endpoint_alive(void *stream) { (void)stream; return 0; }
void hos_sdl_audio_endpoint_close(void *stream) { (void)stream; }
void hos_sdl_pad_rumble(void *pad, uint16_t low, uint16_t high, uint32_t ms) { (void)pad, (void)low, (void)high, (void)ms; }
void hos_host_thread_register_self(const char *name) { (void)name; }
#ifndef _WIN32
/* (host/posix/win32_posix.c's: the worker is never started here, as no pad reaches DualSense haptics) */
void Sleep(DWORD ms) { (void)ms; }
HANDLE CreateThread(void *attr, SIZE_T stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id) {
    (void)attr, (void)stack, (void)fn, (void)arg, (void)flags, (void)id;
    return NULL;
}
BOOL CloseHandle(HANDLE h) { (void)h; return 1; }
DWORD WaitForSingleObject(HANDLE h, DWORD ms) { (void)h, (void)ms; return 0; }
#endif
"""

MAIN = r"""
static int failed;
#define EXPECT(what, want) do { const int got_ = hos_haptic_status(); \
    if (got_ != (want)) printf("FAIL: %s: status %d, want %d\n", what, got_, (want)), failed = 1; } while (0)
int main(void) {
    int a, b, c, d, e;
    void *xbox = &a, *ds4 = &b, *ds = &c, *ds_bt = &d, *pro = &e;
    hos_haptic_strength(100);
    EXPECT("nothing open", HOS_HAPTIC_NO_PAD);
    hos_haptic_pad_added(xbox, 0x045E, "Xbox Series X Controller", 0, 0);
    EXPECT("an Xbox pad", HOS_HAPTIC_STANDARD_RUMBLE);
    hos_haptic_pad_added(ds4, 0x054C, "PS4 Controller", 0, 0);
    EXPECT("a DualShock 4 on a cable is not a DualSense", HOS_HAPTIC_STANDARD_RUMBLE);
    hos_haptic_pad_added(ds, 0x054C, "DualSense Wireless Controller", 0, 0);
    EXPECT("a cabled DualSense is served (no renhdrum.dll here)", HOS_HAPTIC_UNAVAILABLE);
    hos_haptic_pad_removed(xbox);
    EXPECT("another pad leaves: the DualSense is still served", HOS_HAPTIC_UNAVAILABLE);
    hos_haptic_pad_added(xbox, 0x045E, "Xbox Series X Controller", 0, 0);
    EXPECT("another pad arrives: the DualSense is still served", HOS_HAPTIC_UNAVAILABLE);
    hos_haptic_pad_removed(ds);
    EXPECT("the DualSense leaves: another open pad is served", HOS_HAPTIC_STANDARD_RUMBLE);
    hos_haptic_pad_added(ds_bt, 0x054C, "DualSense Edge Wireless Controller", 1, 0);
    EXPECT("a DualSense on Bluetooth", HOS_HAPTIC_DS_BT);
    hos_haptic_pad_added(pro, 0x057E, "Nintendo Switch Pro Controller", 0, 1);
    EXPECT("a Switch Pro arrives beside a DualSense on Bluetooth", HOS_HAPTIC_DS_BT);
    hos_haptic_pad_removed(ds_bt);
    EXPECT("the Switch Pro keeps its HD rumble", HOS_HAPTIC_SWITCH_HD);
    hos_haptic_mode(HOS_HAPTIC_STANDARD);
    EXPECT("Standard rumble", HOS_HAPTIC_STANDARD_RUMBLE);
    hos_haptic_mode(HOS_HAPTIC_OFF);
    EXPECT("Haptic feedback Off", HOS_HAPTIC_DISABLED);
    hos_haptic_mode(HOS_HAPTIC_AUTO);
    EXPECT("Auto again", HOS_HAPTIC_SWITCH_HD);
    hos_haptic_strength(0);
    EXPECT("Rumble strength Off", HOS_HAPTIC_DISABLED);
    hos_haptic_strength(100);
    EXPECT("Rumble strength back", HOS_HAPTIC_SWITCH_HD);
    if (hos_haptic_owns(pro) || hos_haptic_owns(xbox)) printf("FAIL: a pad the haptics do not play is held back from its rumble\n"), failed = 1;
    hos_haptic_pad_removed(pro);
    hos_haptic_pad_removed(ds4);
    hos_haptic_pad_removed(xbox);
    EXPECT("every pad gone", HOS_HAPTIC_NO_PAD);
    hos_haptic_pad_added(ds, 0x054C, "DualSense Wireless Controller", -1, 0);
    EXPECT("a DualSense SDL cannot place is taken as cabled", HOS_HAPTIC_UNAVAILABLE);
    hos_haptic_shutdown();
    EXPECT("after the end", HOS_HAPTIC_NO_PAD);
    if (!failed) printf("haptic pads: ok\n");
    return failed;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    a = p.parse_args()
    src = (ROOT / "host" / "haptic.c").read_text(encoding="utf-8")
    body = src[find(src, "#define HAPTIC_FREQ_LOW"):]
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / "haptic_pads.c"
        c.write_text(PRELUDE + "#line 1 \"host/haptic.c (after its includes)\"\n" + body + MAIN, encoding="utf-8")
        exe = Path(d) / ("haptic_pads.exe" if os.name == "nt" else "haptic_pads")
        inc = ["-I", str(ROOT / "host")]
        if os.name != "nt":
            inc = ["-I", str(ROOT / "host" / "posix")] + inc
        libs = [] if os.name == "nt" else ["-lpthread"]
        subprocess.run([a.cxx, "-x", "c", "-std=gnu11", "-Wall", "-Wno-unused-function", str(c), "-x", "none", *inc,
                        "-o", str(exe), *libs], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
