"""The log says which pad's trigger reads held, and how, while the triggers press as before (host/pad_sdl.c,
trigger_note, #2327).

A device whose trigger reads held (a ShanWan USB receiver, 2563:0575, beside the player's pad) held ZL and ZR for every
pad, kept the Controls page from listening for a binding and, once the Insert menu closed, kept the player's own
triggers from the game. Nothing in the log said which pad, or how its trigger read. trigger_note is logging only.

trigger_note and the poll's trigger lines are cut out of host/pad_sdl.c and compiled over a stand-in pad, polled every
4 ms as the pad thread does, then checked:

- the triggers press as on main: past 8000, from the first reading, whatever the log says;
- a trigger that has not read let go for a second without a break 3 s after its pad opened is said once, with the pad's
  name, the reading and the button it holds (not before 3 s, not again), also when it read let go for a moment as the
  pad opened; its reading let go for a second later is said once;
- a trigger held 30 s without a break is said once, however often it happens again;
- a pad at rest, and pulls shorter than 30 s, say nothing;
- at debug: each trigger's first reading and its changes between let go and held, nine lines at most, with their time
  since the pad opened.

python -I -B tests/test_trigger_log.py [--cc clang]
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
    # (trigger_note, its flags first, up to the poll)
    note = between(src, "enum { TRIG_SAID_HELD", "/* one poll: controllers plugged in or gone")
    # (the poll's lines after the touchpad's, up to the sticks': the triggers' bits and the note)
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
enum { HOS_LOG_ERROR, HOS_LOG_WARN, HOS_LOG_INFO, HOS_LOG_DEBUG, HOS_LOG_TRACE };
static struct {
    void *gc;
    int64_t opened_ns;
    int64_t trig_held_ns[2];
    int64_t trig_rest_ns[2];
    uint8_t trig_rested, trig_said, trig_changes[2];
} pads[1];
static int16_t axis[AX_RT + 1];
static int16_t hos_sdl_pad_axis(void *gc, int a) { (void)gc; return axis[a]; }
static const char *hos_sdl_pad_name(void *gc) { (void)gc; return "Retro Controller"; }
static char said[16][256], dbg[32][256];   /* (what hos_log, and hos_log_at at debug, were given, in order) */
static int said_n, dbg_n;
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (said_n < 16) vsnprintf(said[said_n], sizeof said[0], fmt, ap);
    said_n++;
    va_end(ap);
}
static void hos_log_at(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (level == HOS_LOG_DEBUG && dbg_n < 32) vsnprintf(dbg[dbg_n], sizeof dbg[0], fmt, ap);
    dbg_n += level == HOS_LOG_DEBUG;
    va_end(ap);
}
''' + note + r'''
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
/* (pad_sdl.c's open: the trigger times and what was said cleared, opened now) */
static void open_pad(void) {
    memset(pads, 0, sizeof pads);
    pads[0].opened_ns = clock_ns;
    said_n = dbg_n = 0;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
#define SAID(k, text) (said_n > (k) && strstr(said[k], text) != NULL)
#define DBG(k, text) (dbg_n > (k) && strstr(dbg[k], text) != NULL)
int main(void) {
    /* the triggers press as on main: past 8000, from the first reading, logged or not */
    open_pad();
    CHECK(poll(16384, 16384) == (LT | RT));
    CHECK(hold(16384, 16384, 10000) == (LT | RT));
    open_pad();
    CHECK(poll(30000, 0) == LT);
    CHECK(poll(8000, 8001) == RT);
    CHECK(poll(8001, 8000) == LT);
    CHECK(poll(0, 0) == 0);

    /* not let go for a second 3 s after the pad opened: said once each, with the name, the reading and the button,
       also when it read let go for a moment as it opened (#2327's receiver, likely) */
    open_pad();
    CHECK(poll(0, 0) == 0);
    CHECK(hold(16384, 16384, 2900) == (LT | RT));
    CHECK(said_n == 0);
    CHECK(hold(16384, 16384, 200) == (LT | RT));
    CHECK(said_n == 2);
    CHECK(SAID(0, "\"Retro Controller\": its left trigger reads 16384 of 32767 and has not read let go for a second "
                  "since it was opened (past 8000 it holds ZL for every pad)"));
    CHECK(SAID(1, "its right trigger reads 16384 of 32767") && SAID(1, "it holds ZR"));
    /* held on: the 30 s line once each, and nothing again */
    CHECK(hold(16384, 16384, 27000) == (LT | RT));
    CHECK(said_n == 4);
    CHECK(SAID(2, "its left trigger has read held (16384 of 32767) for 30 s without a break"));
    CHECK(SAID(3, "its right trigger has read held (16384 of 32767) for 30 s without a break"));
    CHECK(hold(16384, 16384, 60000) == (LT | RT));
    CHECK(said_n == 4);
    /* the left let go for a second later: said once */
    CHECK(hold(0, 16384, 996) == RT);
    CHECK(said_n == 4);
    CHECK(hold(0, 16384, 100) == RT);
    CHECK(said_n == 5 && SAID(4, "its left trigger has read let go for a second (0 of 32767)"));
    CHECK(hold(0, 16384, 5000) == RT);
    CHECK(said_n == 5);
    /* a pad at rest, and pulls shorter than 30 s, say nothing */
    open_pad();
    CHECK(hold(0, 0, 5000) == 0);
    CHECK(hold(30000, 0, 10000) == LT);
    CHECK(hold(0, 20000, 29000) == RT);
    CHECK(hold(0, 0, 1000) == 0);
    CHECK(said_n == 0);
    /* a trigger held 30 s without a break: said once, however often it happens again */
    CHECK(hold(0, 25000, 30100) == RT);
    CHECK(said_n == 1 && SAID(0, "its right trigger has read held (25000 of 32767) for 30 s without a break"));
    CHECK(hold(0, 25000, 60000) == RT);
    CHECK(hold(0, 0, 100) == 0);
    CHECK(hold(0, 25000, 31000) == RT);
    CHECK(said_n == 1);
    /* debug: each trigger's first reading, then its changes between let go and held, nine lines at most */
    open_pad();
    CHECK(poll(0, 0) == 0);
    CHECK(dbg_n == 2);
    CHECK(DBG(0, "\"Retro Controller\": its left trigger reads 0 of 32767 (let go), 0.000 s after it was opened"));
    CHECK(DBG(1, "its right trigger reads 0 of 32767 (let go), 0.000 s"));
    CHECK(poll(16384, 0) == LT);
    CHECK(dbg_n == 3 && DBG(2, "its left trigger reads 16384 of 32767 (held), 0.004 s after it was opened"));
    CHECK(hold(16384, 0, 1000) == LT);
    CHECK(dbg_n == 3);   /* (no change, nothing more) */
    for (int k = 0; k < 20; k++) {
        poll(0, 0);
        poll(16384, 0);
    }
    CHECK(dbg_n == 10);   /* (the left's nine and the right's first) */
    printf("PASS: triggers press as before; the log says which pad's trigger reads held, and how, once\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="trigger-log-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run(parse_compiler(a.cc) + ["-std=gnu11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_trigger_log: failed")


if __name__ == "__main__":
    main()
