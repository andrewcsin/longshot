"""A trigger counts as pressed only once it has been seen let go since its pad was opened, and the log says which pad's
trigger reads held (host/pad_sdl.c, #2327).

A device whose trigger axes read held for good (a ShanWan USB receiver, 2563:0575, whose full-range trigger axes sat at
about 16384) held ZL and ZR from every pad, kept the Controls page from ever listening for a binding (it waits for every
input to be let go) and, once the Insert menu closed, kept the player's own triggers from the game (host/nn_hid.c: an
input down at the close waits to be let go). The sticks already had this rule (tests/test_stick_rest.py).

The lines of host/pad_sdl.c's poll that turn the trigger axes into HOS_PAD_LTRIGGER and HOS_PAD_RTRIGGER, and
trigger_say (what the log says of them), are cut out and compiled over a stand-in pad, polled every 4 ms as the pad
thread does, then checked:

- a trigger read as held from the start (16384, 32767) never presses, however long it stays;
- a trigger at rest when the pad opens presses from its first pull, and lets go below the same threshold;
- one held when the pad opens presses once it has been let go;
- each trigger is judged on its own, and the sticks' rest bits are left alone;
- the threshold is unchanged: 8000 is let go, 8001 pressed;
- the log: a trigger still held 3 s after its pad opened is said once, with the pad's name and the reading (not before
  3 s, not again); its being let go later is said once; a counted trigger held 30 s without a break is said once (a
  device that reads let go at first and then held, and a player's own long pull); a pad at rest and short pulls say
  nothing.

python -I -B tests/test_trigger_rest.py [--cc clang]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between  # noqa: E402
from compiler_command import parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
TOUCHPAD = "if (hos_sdl_pad_button(gc, BTN_TOUCHPAD)) b |= 1ULL << HOS_PAD_TOUCHPAD;"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
    axes = between(src, "enum { AX_LX", ";") + ";"
    # (what the log says of a trigger: its flags' enum and trigger_say, up to the poll)
    say = between(src, "enum { TRIG_SAID_HELD", "/* one poll: controllers plugged in or gone")
    # (the poll's lines after the touchpad's, up to the sticks': the triggers' bits)
    triggers = between(src, TOUCHPAD, "const int inv_x = rx_option(16, 0);")[len(TOUCHPAD):]
    fixture = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
''' + axes + r'''
#define HOS_PAD_LTRIGGER 15
#define HOS_PAD_RTRIGGER 16
#define LT (1ULL << HOS_PAD_LTRIGGER)
#define RT (1ULL << HOS_PAD_RTRIGGER)
static struct {
    void *gc;
    unsigned rested;
    signed char held[4];
    int64_t opened_ns;
    int64_t trig_held_ns[2];
    uint8_t trig_said;
} pads[1];
static int16_t axis[AX_RT + 1];
static int16_t hos_sdl_pad_axis(void *gc, int a) { (void)gc; return axis[a]; }
static const char *hos_sdl_pad_name(void *gc) { (void)gc; return "Retro Controller"; }
static char said[16][256];   /* (what hos_log was given, in order) */
static int said_n;
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (said_n < 16) vsnprintf(said[said_n], sizeof said[0], fmt, ap);
    said_n++;
    va_end(ap);
}
''' + say + r'''
static int64_t clock_ns = 1000000000LL;
/* one poll of pad 0 with its triggers at lt and rt, 4 ms after the last: the trigger bits it gives */
static uint64_t poll(int lt, int rt) {
    const int i = 0;
    void *gc = NULL;
    uint64_t b = 0;
    const int64_t now = clock_ns;
    clock_ns += 4000000;
    axis[AX_LT] = (int16_t)lt, axis[AX_RT] = (int16_t)rt;
''' + triggers + r'''
    (void)i, (void)gc, (void)now;
    return b;
}
/* polls for ms milliseconds at lt and rt: the last poll's bits */
static uint64_t hold(int lt, int rt, int ms) {
    uint64_t b = 0;
    for (int n = 0; n < ms / 4; n++) b = poll(lt, rt);
    return b;
}
/* (pad_sdl.c's open: rested, the trigger times and what was said cleared, opened now) */
static void open_pad(void) {
    memset(pads, 0, sizeof pads);
    pads[0].opened_ns = clock_ns;
    said_n = 0;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
#define SAID(k, text) (said_n > (k) && strstr(said[k], text) != NULL)
int main(void) {
    /* a device whose triggers read held from the start (#2327's receiver: about 16384) never presses them */
    open_pad();
    for (int n = 0; n < 1000; n++) CHECK(poll(16384, 16384) == 0);
    open_pad();
    for (int n = 0; n < 1000; n++) CHECK(poll(32767, 32767) == 0);
    /* a real trigger rests when its pad opens: its first pull presses, and it lets go */
    open_pad();
    CHECK(poll(0, 0) == 0);
    CHECK(poll(30000, 0) == LT);
    CHECK(poll(0, 32767) == RT);
    CHECK(poll(32767, 32767) == (LT | RT));
    CHECK(poll(0, 0) == 0);
    /* rest is seen on the same poll as the pad opens: a pull on the next one counts */
    open_pad();
    CHECK(poll(-32768, -32768) == 0);
    CHECK(poll(20000, 20000) == (LT | RT));
    /* the threshold: 8000 is let go, 8001 pressed */
    open_pad();
    CHECK(poll(0, 0) == 0);
    CHECK(poll(8000, 8001) == RT);
    CHECK(poll(8001, 8000) == LT);
    /* a trigger held as the pad opens presses once it has been let go */
    open_pad();
    for (int n = 0; n < 10; n++) CHECK(poll(32767, 0) == 0);
    CHECK(poll(0, 0) == 0);
    CHECK(poll(32767, 0) == LT);
    /* each trigger on its own: a left one held for good leaves the right one free */
    open_pad();
    CHECK(poll(16384, 0) == 0);
    CHECK(poll(16384, 25000) == RT);
    for (int n = 0; n < 100; n++) CHECK(poll(16384, 0) == 0);
    /* the sticks' rest bits (0 to 3, tests/test_stick_rest.py) are not the triggers' */
    CHECK((pads[0].rested & 0xFu) == 0);
    /* a pad opened again is judged again */
    open_pad();
    CHECK(poll(16384, 16384) == 0);

    /* the log: both triggers held from the start are said once each, at 3 s, with the pad's name and the reading */
    open_pad();
    CHECK(hold(16384, 16384, 2900) == 0);
    CHECK(said_n == 0);
    CHECK(hold(16384, 16384, 200) == 0);
    CHECK(said_n == 2);
    CHECK(SAID(0, "\"Retro Controller\": its left trigger has read held (16384 of 32767) since it was opened"));
    CHECK(SAID(1, "its right trigger has read held (16384 of 32767)"));
    CHECK(hold(16384, 16384, 60000) == 0);   /* (not again; not counted, so no 30 s line either) */
    CHECK(said_n == 2);
    /* the left let go later: said once, and it presses from then on */
    CHECK(poll(0, 16384) == 0);
    CHECK(said_n == 3 && SAID(2, "its left trigger was let go (0 of 32767): it counts from now"));
    CHECK(poll(30000, 16384) == LT);
    CHECK(hold(0, 16384, 1000) == 0);
    CHECK(said_n == 3);
    /* a pad at rest, and pulls shorter than 30 s, say nothing */
    open_pad();
    CHECK(hold(0, 0, 5000) == 0);
    CHECK(hold(30000, 0, 10000) == LT);
    CHECK(hold(0, 20000, 29000) == RT);
    CHECK(hold(0, 0, 1000) == 0);
    CHECK(said_n == 0);
    /* a counted trigger held 30 s without a break: said once, however often it happens again */
    CHECK(hold(0, 25000, 30100) == RT);
    CHECK(said_n == 1 && SAID(0, "its right trigger has read held (25000 of 32767) for 30 s without a break"));
    CHECK(hold(0, 25000, 60000) == RT);
    CHECK(hold(0, 0, 100) == 0);
    CHECK(hold(0, 25000, 31000) == RT);
    CHECK(said_n == 1);
    /* a device that reads let go as it opens, then held: it presses (it was seen let go), and the 30 s line says so */
    open_pad();
    CHECK(poll(0, 0) == 0);
    CHECK(hold(16384, 0, 31000) == LT);
    CHECK(said_n == 1 && SAID(0, "its left trigger has read held (16384 of 32767) for 30 s without a break"));
    printf("PASS: triggers press once seen let go; a trigger held for good never does; the log says which, once\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="trigger-rest-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run(parse_compiler(a.cc) + ["-std=gnu11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_trigger_rest: failed")


if __name__ == "__main__":
    main()
