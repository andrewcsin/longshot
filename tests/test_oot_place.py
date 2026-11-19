"""Where Link is: the place line the host writes into the log and gives the Insert menu's Bug report.

host/oot_place.c (the line's format, when the log gets one, what the Bug report asks for) is compiled alone with a driver;
host/oot_state_tap.c's reader (hos_oot_place_read: the map, age, position, facing, the camera and the game's clock out of
bounded, synthetic guest memory) is cut out of the source by its text and compiled with the readers it uses. No number here is
a place in the game and nothing is taken from a dump. Checked:

- the line: map, age, the game's clock (HH:MM), "facing F", "camera YAW PITCH" and last "!pos X Y Z" (x y z one decimal, the
  angles whole degrees, a heading -180 to 179, the camera's pitch rounded and not wrapped); facing and camera are informational,
  each read whole or left out with its comma, and "!pos" is there only with a position; no negative zero, no unprintable byte of a
  map name, a short buffer cut and ended, the widest line fits; the grammar the docs give reads every line back, the examples in
  the docs, the issue form and the headers are lines of it, and the line cut from "!pos" to its end is accepted by a reference
  parser of the live input file's "!pos" command (three finite numbers and nothing else);
- the log's rule: a place: line when the map or age changed (at once, and once more 2 s later if the first line was read while Link
  was still being put in the map and no longer says where he stands: his position, facing or the camera), else when Link is 3
  units from the last line's place and 5 s have passed; walking 60 s at a run writes 13 lines, standing 10 minutes writes one, a
  facing, camera or clock change alone writes none; Bug report's live read is the newest place read, with its age, not the last
  one logged;
- the reader asks for the place at most twice a second, and never from a stale map: loading, or no map, is no place;
  a position that is not a number, a missing facing, a camera whose view cannot be read or is not a number, an age or a clock
  outside a day leave only that part out;
- a thread reading the live place while another writes it never sees a torn line (x, y and z of one sample);
- the wiring: Link's update reads and notes the place under its lock after the state tap, the host's table gives the renderer
  hos_oot_place_line after the last callback main has (the A/B's frame side), and the renderer's API (37) has it in the same place.

python -I -B tests/test_oot_place.py [--cc gcc]
"""
import argparse
import math
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

# the grammar the docs give (docs/dev/developing.md): every part after the age may be missing, in this order; "!pos" is last, so
# that the line cut from "!pos" to its end is the live input file's command
GRAMMAR = re.compile(r"(?P<map>[!-~]+) \((?P<age>child|adult|age not known)\)(?:, (?P<hour>\d\d):(?P<minute>\d\d))?"
                     r"(?:, facing (?P<facing>-?\d+))?(?:, camera (?P<camera>-?\d+) (?P<pitch>-?\d+))?"
                     r"(?:, !pos (?P<x>-?\d+\.\d) (?P<y>-?\d+\.\d) (?P<z>-?\d+\.\d))?")

NAN = float("nan")
INF = float("inf")
FULL = "KokiriForest_Child (child), 13:20, facing 90, camera 45 12, !pos -52.5 149.9 180.2"
# the widest line: the map's 63 bytes, "age not known", the clock, the widest facing and camera yaw (-180), a pitch that rounds to the
# widest number a camera pitch below 1e6 can (-999999.5 is read, and rounds to -1000000) and the widest coordinates (-1e8)
LONGEST = ("M" * 63 + " (age not known), 23:59, facing -180, camera -180 -1000000, "
           "!pos -100000000.0 -100000000.0 -100000000.0")
ORIGIN = (0.0, 0.0, 0.0)
# (name, map, age 1 child 0 adult -1 not known, position, facing, camera (yaw, pitch), seconds of the day or -1, buffer size,
#  wanted line)
FORMAT_CASES = [
    ("full", "KokiriForest_Child", 1, (-52.46, 149.94, 180.2), 90.4, (45.4, 12.3), 48000, 160, FULL),
    ("adult, no negative zero", "HyruleField_Adult", 0, (-0.04, 0.0, 0.04), -0.3, (-0.4, -0.4), 0, 160,
     "HyruleField_Adult (adult), 00:00, facing 0, camera 0 0, !pos 0.0 0.0 0.0"),
    ("age not known", "Market_Child", -1, (1.0, 2.0, 3.0), 179.6, (180.0, -90.0), 86399, 160,
     "Market_Child (age not known), 23:59, facing -180, camera -180 -90, !pos 1.0 2.0 3.0"),
    ("no clock", "KokiriForest_Child", 1, (1.0, 2.0, 3.0), 90.4, (45.4, 12.3), -1, 160,
     "KokiriForest_Child (child), facing 90, camera 45 12, !pos 1.0 2.0 3.0"),
    ("position and facing, no camera", "KokiriForest_Child", 1, (1.0, 2.0, 3.0), 90.4, None, 48000, 160,
     "KokiriForest_Child (child), 13:20, facing 90, !pos 1.0 2.0 3.0"),
    ("position only, no clock", "KokiriForest_Child", 1, (1.0, 2.0, 3.0), None, None, -1, 160,
     "KokiriForest_Child (child), !pos 1.0 2.0 3.0"),
    ("a camera with no facing", "KokiriForest_Child", 1, (1.0, 2.0, 3.0), None, (10.0, 20.0), -1, 160,
     "KokiriForest_Child (child), camera 10 20, !pos 1.0 2.0 3.0"),
    ("facing and camera with no position: no !pos", "KokiriForest_Child", 1, None, 90.4, (45.0, 10.0), 48000, 160,
     "KokiriForest_Child (child), 13:20, facing 90, camera 45 10"),
    ("a facing with no position: no !pos", "KokiriForest_Child", 1, None, 90.4, None, 48000, 160,
     "KokiriForest_Child (child), 13:20, facing 90"),
    ("a camera with no position: no !pos", "KokiriForest_Child", 1, None, None, (45.0, 10.0), -1, 160,
     "KokiriForest_Child (child), camera 45 10"),
    ("the map alone", "Market_Child", 1, None, None, None, -1, 160, "Market_Child (child)"),
    ("facing -179.6", "A", 1, ORIGIN, -179.6, None, -1, 160, "A (child), facing -180, !pos 0.0 0.0 0.0"),
    ("facing 179.4", "A", 1, ORIGIN, 179.4, None, -1, 160, "A (child), facing 179, !pos 0.0 0.0 0.0"),
    ("facing 179.5", "A", 1, ORIGIN, 179.5, None, -1, 160, "A (child), facing -180, !pos 0.0 0.0 0.0"),
    ("facing -180", "A", 1, ORIGIN, -180.0, None, -1, 160, "A (child), facing -180, !pos 0.0 0.0 0.0"),
    ("facing 0.49", "A", 1, ORIGIN, 0.49, None, -1, 160, "A (child), facing 0, !pos 0.0 0.0 0.0"),
    ("facing -0.51", "A", 1, ORIGIN, -0.51, None, -1, 160, "A (child), facing -1, !pos 0.0 0.0 0.0"),
    ("camera yaw 180 wraps", "A", 1, ORIGIN, 0.0, (180.0, 0.0), -1, 160, "A (child), facing 0, camera -180 0, !pos 0.0 0.0 0.0"),
    ("camera yaw -179.6", "A", 1, ORIGIN, 0.0, (-179.6, 0.0), -1, 160, "A (child), facing 0, camera -180 0, !pos 0.0 0.0 0.0"),
    ("camera yaw 179.4", "A", 1, ORIGIN, 0.0, (179.4, 0.0), -1, 160, "A (child), facing 0, camera 179 0, !pos 0.0 0.0 0.0"),
    ("camera yaw 540.3 wraps", "A", 1, ORIGIN, 0.0, (540.3, 0.0), -1, 160, "A (child), facing 0, camera -180 0, !pos 0.0 0.0 0.0"),
    ("camera yaw -0.4 is 0, never -0", "A", 1, ORIGIN, 0.0, (-0.4, 0.0), -1, 160, "A (child), facing 0, camera 0 0, !pos 0.0 0.0 0.0"),
    ("camera yaw 0.51", "A", 1, ORIGIN, 0.0, (0.51, 0.0), -1, 160, "A (child), facing 0, camera 1 0, !pos 0.0 0.0 0.0"),
    ("camera pitch -0.4 is 0, never -0", "A", 1, ORIGIN, 0.0, (10.0, -0.4), -1, 160, "A (child), facing 0, camera 10 0, !pos 0.0 0.0 0.0"),
    ("camera pitch 0.4", "A", 1, ORIGIN, 0.0, (10.0, 0.4), -1, 160, "A (child), facing 0, camera 10 0, !pos 0.0 0.0 0.0"),
    ("camera pitch 0.5 rounds away from 0", "A", 1, ORIGIN, 0.0, (10.0, 0.5), -1, 160, "A (child), facing 0, camera 10 1, !pos 0.0 0.0 0.0"),
    ("camera pitch -0.5 rounds away from 0", "A", 1, ORIGIN, 0.0, (10.0, -0.5), -1, 160, "A (child), facing 0, camera 10 -1, !pos 0.0 0.0 0.0"),
    ("camera pitch 35.26", "A", 1, ORIGIN, 0.0, (45.0, 35.26), -1, 160, "A (child), facing 0, camera 45 35, !pos 0.0 0.0 0.0"),
    ("camera pitch -89.6", "A", 1, ORIGIN, 0.0, (45.0, -89.6), -1, 160, "A (child), facing 0, camera 45 -90, !pos 0.0 0.0 0.0"),
    ("a camera pitch is rounded, not wrapped", "A", 1, ORIGIN, 0.0, (0.0, 200.4), -1, 160, "A (child), facing 0, camera 0 200, !pos 0.0 0.0 0.0"),
    ("a clock past the day", "A", 1, None, None, None, 86400, 160, "A (child)"),
    ("a clock before it", "A", 1, None, None, None, -5, 160, "A (child)"),
    ("large coordinates", "A", 1, (123456.7, -7654.3, 0.04), None, None, -1, 160, "A (child), !pos 123456.7 -7654.3 0.0"),
    ("a position that is no number: the rest stays", "A", 1, (NAN, 1.0, 2.0), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("a position whose y is no number: the rest stays", "A", 1, (1.0, NAN, 2.0), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("a position whose z is no number: the rest stays", "A", 1, (1.0, 2.0, NAN), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("an infinite z", "A", 1, (1.0, 2.0, -INF), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("a position past 1e8: the rest stays", "A", 1, (2e8, 1.0, 2.0), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("a y past 1e8", "A", 1, (1.0, -2e8, 2.0), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("a z past 1e8", "A", 1, (1.0, 2.0, 2e8), 10.0, (1.0, 1.0), -1, 160, "A (child), facing 10, camera 1 1"),
    ("an infinite facing: the rest stays", "A", 1, ORIGIN, INF, (10.0, 10.0), -1, 160, "A (child), camera 10 10, !pos 0.0 0.0 0.0"),
    ("a facing of 1e6", "A", 1, ORIGIN, 1e6, (10.0, 10.0), -1, 160, "A (child), camera 10 10, !pos 0.0 0.0 0.0"),
    ("a facing of 999999 is wrapped", "A", 1, ORIGIN, 999999.0, None, -1, 160, "A (child), facing -81, !pos 0.0 0.0 0.0"),
    ("a camera yaw that is no number", "A", 1, ORIGIN, 90.0, (NAN, 10.0), -1, 160, "A (child), facing 90, !pos 0.0 0.0 0.0"),
    ("a camera pitch that is no number", "A", 1, ORIGIN, 90.0, (10.0, NAN), -1, 160, "A (child), facing 90, !pos 0.0 0.0 0.0"),
    ("an infinite camera pitch", "A", 1, ORIGIN, 90.0, (10.0, -INF), -1, 160, "A (child), facing 90, !pos 0.0 0.0 0.0"),
    ("a camera yaw of 1e6", "A", 1, ORIGIN, 90.0, (1e6, 10.0), -1, 160, "A (child), facing 90, !pos 0.0 0.0 0.0"),
    ("a camera pitch of -1e6", "A", 1, ORIGIN, 90.0, (10.0, -1e6), -1, 160, "A (child), facing 90, !pos 0.0 0.0 0.0"),
    ("unprintable bytes in the map", "Ka\x7f\x80ri", 1, None, None, None, -1, 160, "Ka??ri (child)"),
    ("no map, no line", "", 1, (1.0, 2.0, 3.0), 10.0, (1.0, 1.0), 100, 160, ""),
    ("the longest", "M" * 63, -1, (-1e8, -1e8, -1e8), -180.0, (-180.0, -999999.5), 86399, 176, LONGEST),
    ("the longest in a buffer of its size and a byte", "M" * 63, -1, (-1e8, -1e8, -1e8), -180.0, (-180.0, -999999.5), 86399, 167, LONGEST),
    ("a buffer one byte short of the longest", "M" * 63, -1, (-1e8, -1e8, -1e8), -180.0, (-180.0, -999999.5), 86399, 166, LONGEST[:165]),
    ("a short buffer", "KokiriForest_Child", 1, (-52.46, 149.94, 180.2), 90.4, (45.4, 12.3), 48000, 20, "KokiriForest_Child "),
    ("a buffer cut in the facing", "KokiriForest_Child", 1, (-52.46, 149.94, 180.2), 90.4, (45.4, 12.3), 48000, 40, FULL[:39]),
    ("a buffer cut in the camera", "KokiriForest_Child", 1, (-52.46, 149.94, 180.2), 90.4, (45.4, 12.3), 48000, 50, FULL[:49]),
    ("a buffer cut in a number of the !pos", "KokiriForest_Child", 1, (-52.46, 149.94, 180.2), 90.4, (45.4, 12.3), 48000, 74, FULL[:73]),
    ("a buffer of one", "KokiriForest_Child", 1, None, None, None, -1, 1, ""),
]

# (name, the last logged place (map, age, position or None, facing or None; facing 0 when left out, camera (yaw, pitch) when there
#  is one) or None, seconds since it, the new place (the same), wanted, and 1 when the last line was the arrival at a map or age:
#  it is settling, and the new place's clock in seconds of the day when it is not 0)
RULE_CASES = [
    ("the first place", None, 0, ("A", 1, (0, 0, 0)), 1),
    ("standing 60 s", ("A", 1, (0, 0, 0)), 60, ("A", 1, (0, 0, 0)), 0),
    ("2.9 units in 10 s", ("A", 1, (0, 0, 0)), 10, ("A", 1, (2.9, 0, 0)), 0),
    ("3 units in 4.9 s", ("A", 1, (0, 0, 0)), 4.9, ("A", 1, (3.0, 0, 0)), 0),
    ("3 units in 5 s", ("A", 1, (0, 0, 0)), 5, ("A", 1, (3.0, 0, 0)), 1),
    ("3 units up, in 5 s", ("A", 1, (0, 0, 0)), 5, ("A", 1, (0, 3.0, 0)), 1),
    ("3 units along z, in 5 s", ("A", 1, (0, 0, 0)), 5, ("A", 1, (0, 0, -3.0)), 1),
    ("a long way in 1 s (a warp)", ("A", 1, (0, 0, 0)), 1, ("A", 1, (1000, 0, 0)), 0),
    ("a long way in 5 s", ("A", 1, (0, 0, 0)), 5, ("A", 1, (1000, 0, 0)), 1),
    ("another map, at once", ("A", 1, (0, 0, 0)), 0.5, ("B", 1, (0, 0, 0)), 1),
    ("another age, at once", ("A", 1, (0, 0, 0)), 0.5, ("A", 0, (0, 0, 0)), 1),
    ("a position that was not read before", ("A", 1, None), 4, ("A", 1, (1, 2, 3)), 0),
    ("and 5 s after", ("A", 1, None), 5, ("A", 1, (1, 2, 3)), 1),
    ("a position that is not read now", ("A", 1, (0, 0, 0)), 60, ("A", 1, None), 0),
    # the arrival: a map's first line is read while Link is put there (his position still moves a little, his facing and the camera
    # are the last map's until his first update), so a second line follows 2 s later when it would say something else
    ("arrived 1.9 s ago, Link has moved", ("A", 1, (0, 0, 0), 0), 1.9, ("A", 1, (0.7, 0, 0), 90), 0, 1),
    ("arrived 2 s ago, Link has moved 0.7", ("A", 1, (0, 0, 0), 0), 2, ("A", 1, (0.7, 0, 0), 0), 1, 1),
    ("arrived 2 s ago, Link has turned", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, (0, 0, 0), -70), 1, 1),
    ("arrived 2 s ago, nothing has changed", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, (0, 0, 0), 90), 0, 1),
    ("arrived 2 s ago, the same tenth and degree", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, (0.04, 0.04, -0.04), 90.4), 0, 1),
    ("arrived 2 s ago, the next tenth", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, (0, 0.1, 0), 90), 1, 1),
    ("arrived 2 s ago, the next degree", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, (0, 0, 0), 91), 1, 1),
    ("arrived with no position, Link has one now", ("A", 1, None, 90), 2, ("A", 1, (1, 2, 3), 90), 1, 1),
    ("arrived with no facing, Link has one now", ("A", 1, (0, 0, 0), None), 2, ("A", 1, (0, 0, 0), 0), 1, 1),
    ("arrived 2 s ago, no position read now: no line without one", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, None, None), 0, 1),
    ("not arrived, moved 0.7 in 2 s: the 3 units' business", ("A", 1, (0, 0, 0), 0), 2, ("A", 1, (0.7, 0, 0), 90), 0, 0),
    ("arrived 0.5 s ago, another map", ("A", 1, (0, 0, 0), 0), 0.5, ("B", 1, (0, 0, 0), 0), 1, 1),
    ("arrived 2 s ago, the camera has turned", ("A", 1, (0, 0, 0), 90, (0, 10)), 2, ("A", 1, (0, 0, 0), 90, (40, 10)), 1, 1),
    ("arrived 2 s ago, the camera has tilted", ("A", 1, (0, 0, 0), 90, (0, 10)), 2, ("A", 1, (0, 0, 0), 90, (0, 20)), 1, 1),
    ("arrived 2 s ago, the same camera degrees", ("A", 1, (0, 0, 0), 90, (0, 10)), 2, ("A", 1, (0, 0, 0), 90, (0.4, 10.4)), 0, 1),
    ("arrived 2 s ago, the camera is read now", ("A", 1, (0, 0, 0), 90), 2, ("A", 1, (0, 0, 0), 90, (0, 10)), 1, 1),
    ("arrived 1.9 s ago, the camera has turned", ("A", 1, (0, 0, 0), 90, (0, 10)), 1.9, ("A", 1, (0, 0, 0), 90, (40, 10)), 0, 1),
    ("not arrived, the camera has turned: the 3 units' business", ("A", 1, (0, 0, 0), 90, (0, 10)), 60, ("A", 1, (0, 0, 0), 90, (40, 10)), 0, 0),
    ("a camera without a facing is in the line too: it counts", ("A", 1, (0, 0, 0), None, (0, 10)), 2, ("A", 1, (0, 0, 0), None, (40, 10)), 1, 1),
    ("arrived 2 s ago, the camera is gone now", ("A", 1, (0, 0, 0), 90, (0, 10)), 2, ("A", 1, (0, 0, 0), 90), 1, 1),
    ("arrived 2 s ago, only the game's clock has moved: the clock does not count", ("A", 1, (0, 0, 0), 90, (0, 10)), 2, ("A", 1, (0, 0, 0), 90, (0, 10)), 0, 1, 3600),
    ("arrived 2 s ago, a facing and no position: no line without a position", ("A", 1, None, 90), 2, ("A", 1, None, -70), 0, 1),
]

# The live input file's "!pos" command as PR 1351's host/nn_hid.c reads it (is_pos_command and parse_pos, copied as they are there; keep
# them in step with that file): the reference for what pasting the end of a place line into the live input file does
REFERENCE = r"""static int is_pos_command(const char *line) {
    return !strncmp(line, "!pos", 4) && (!line[4] || line[4] == ' ' || line[4] == '\t' || line[4] == '\r' || line[4] == '\n');
}
static int parse_pos(const char *s, float v[3]) {
    float got[3];
    unsigned n = 0;
    for (;;) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (!*s) break;
        if (n == 3) return 0;
        char *end;
        const float f = strtof(s, &end);
        if (end == s || f - f != 0 || (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n')) return 0;
        got[n++] = f;
        s = end;
    }
    if (n != 3) return 0;
    memcpy(v, got, sizeof got);
    return 1;
}
/* what the live input file gets when a place line is cut at its "!pos" and pasted there: 1 and the numbers, or 0 (the line ends in
   the command, so the cut is from the last ", !pos " to the end, and nothing follows it) */
static int pasted(const char *place, float v[3]) {
    const char *at = strstr(place, ", !pos ");
    return at && is_pos_command(at + 2) && parse_pos(at + 2 + 4, v);
}
"""

DRIVER = r'''#include "oot_place.h"
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

@@REFERENCE@@

static int64_t fake_now;
static int quiet;
static unsigned lines;
int64_t hos_now_ns(void) { return __atomic_load_n(&fake_now, __ATOMIC_ACQUIRE); }
void hos_log(const char *fmt, ...) {
    char text[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(text, sizeof text, fmt, a);
    va_end(a);
    if (!strncmp(text, "place: ", 7)) __atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED);
    if (!quiet) printf("LOG %s\n", text);
}
static HosPlace place(const char *map, int age, const float *pos, int have_facing, float facing, int clock_s) {
    HosPlace p;
    memset(&p, 0, sizeof p);
    snprintf(p.map, sizeof p.map, "%s", map);
    p.age = age, p.have_pos = pos != NULL, p.have_facing = have_facing, p.facing = facing, p.clock_s = clock_s;
    if (pos) memcpy(p.pos, pos, sizeof p.pos);
    return p;
}
static HosPlace with_camera(HosPlace p, float yaw, float pitch) {
    p.have_camera = 1, p.camera_yaw = yaw, p.camera_pitch = pitch;
    return p;
}
#define S(sec) ((int64_t)((sec) * 1e9))

static void format_cases(void) {
@@FORMAT@@
}
static void rule_cases(void) {
@@RULE@@
}

/* a sample every half second, as the host takes them: i * 0.5 s from a start at 10 s */
static void sample(HosPlace *p, int i) {
    const int64_t t = S(10.0) + (int64_t)i * S(0.5);
    __atomic_store_n(&fake_now, t, __ATOMIC_RELEASE);
    if (hos_place_due(t)) hos_place_note(p, t);
}
static void walk(const char *name) {
    float pos[3] = {0, 0, 0};
    HosPlace p = place("KokiriForest_Child", 1, pos, 1, 0.0f, 48000);
    if (!strcmp(name, "cadence")) {
        const double at[] = {0.0, 0.4, 0.5, 0.9, 1.0, 1.0, 1.49, 1.5};
        for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) printf("DUE %g %d\n", at[i], hos_place_due(S(at[i])));
        return;
    }
    if (!strcmp(name, "title")) {   /* a save loaded, then back at the title, then a save loaded again (the same place) */
        char out[HOS_PLACE_LINE];
        int64_t age = 5;
        int got;
        sample(&p, 0);
        sample(&p, 1);
        hos_place_loaded(0);
        got = hos_oot_place_line(out, sizeof out, &age);
        printf("TITLE %d [%s] %lld\n", got, out, (long long)age);
        sample(&p, 2);   /* (nothing is noted while no save is loaded) */
        got = hos_oot_place_line(out, sizeof out, &age);
        printf("TITLE %d [%s] %lld\n", got, out, (long long)age);
        hos_place_loaded(1);
        sample(&p, 3);
        got = hos_oot_place_line(out, sizeof out, &age);
        printf("TITLE %d [%s] %lld\n", got, out, (long long)age);
        printf("LINES %u\n", __atomic_load_n(&lines, __ATOMIC_RELAXED));
        return;
    }
    if (!strcmp(name, "none")) {
        char out[HOS_PLACE_LINE] = "x";
        int64_t age = 7;
        const int got = hos_oot_place_line(out, sizeof out, &age);
        printf("LIVE %d [%s] %lld\n", got, out, (long long)age);
        return;
    }
    const int steps = !strcmp(name, "still") ? 1200 : 121;
    for (int i = 0; i < steps; i++) {
        if (!strcmp(name, "run") || !strcmp(name, "arrive-run")) pos[0] = 3.5f * (float)i;
        if (!strcmp(name, "crawl")) pos[0] = 0.25f * (float)i;   /* exact in binary: 3 units come after 12 samples, 6 s */
        if (!strcmp(name, "still") && i == 600) p.facing = 90.0f, p.clock_s = 50000;
        if (!strcmp(name, "map") && (i == 10 || i == 11)) snprintf(p.map, sizeof p.map, "%s", i == 10 ? "KokiriForest_Adult" : "KokiriForest_Child");
        if (!strcmp(name, "age") && i == 5) p.age = 0;
        if (!strncmp(name, "arrive", 6) && i >= 10) {   /* a load at 5 s: Link is first put at x 100, 0.5 s later at 100.7 and turned toward +x */
            snprintf(p.map, sizeof p.map, "HyruleField_Child");
            if (!strcmp(name, "arrive")) pos[0] = i == 10 ? 100.0f : 100.7f, p.facing = i == 10 ? 0.0f : 90.0f;
            if (!strcmp(name, "arrive-still")) pos[0] = i < 40 ? 100.0f : 101.0f;   /* (1 unit at 15 s: not 3) */
            if (!strcmp(name, "arrive-camera")) pos[0] = 100.0f, p.have_camera = 1, p.camera_yaw = i == 10 ? 0.0f : 90.0f, p.camera_pitch = 10.0f;   /* (the camera is the last map's until Link's first update) */
        }
        if (!strcmp(name, "latest") && i <= 8) pos[0] = (float)i;   /* 8 units in 4 s: nothing more to log */
        p.pos[0] = pos[0];
        if (!strcmp(name, "latest") && i > 8) break;
        sample(&p, i);
    }
    printf("LINES %u\n", __atomic_load_n(&lines, __ATOMIC_RELAXED));
    if (!strcmp(name, "latest")) {
        char out[HOS_PLACE_LINE], small[10];
        int64_t age = -1;
        __atomic_store_n(&fake_now, S(10.0) + S(4.0) + S(1.5), __ATOMIC_RELEASE);   /* 8 samples after the start, then 1.5 s */
        int got = hos_oot_place_line(out, sizeof out, &age);
        printf("LIVE %d [%s] %lld\n", got, out, (long long)age);
        got = hos_oot_place_line(small, (int)sizeof small, &age);
        printf("SMALL %d [%s]\n", got, small);
    }
}

/* one thread writes places whose x, y and z are one number; another reads them: a torn line shows as three numbers */
static volatile int writing = 1;
static unsigned long reads, torn, backwards;
static void *reader(void *arg) {
    (void)arg;
    float last = 0;
    while (__atomic_load_n(&writing, __ATOMIC_ACQUIRE)) {
        char out[HOS_PLACE_LINE];
        int64_t age;
        float v[3];
        if (!hos_oot_place_line(out, sizeof out, &age)) continue;
        reads++;
        if (!pasted(out, v) || v[0] != v[1] || v[1] != v[2]) torn++;   /* (the part from !pos to the end is a !pos command, of one sample) */
        else if (v[0] < last) backwards++;
        else last = v[0];
    }
    return NULL;
}
static void snapshot(void) {
    pthread_t t;
    quiet = 1;
    float pos[3] = {1.0f, 1.0f, 1.0f};
    HosPlace p = place("KokiriForest_Child", 1, pos, 1, 0.0f, 48000);
    pos[0] = pos[1] = pos[2] = 1.0f;
    memcpy(p.pos, pos, sizeof pos);
    hos_place_note(&p, 1);   /* (one sample, so the reader has something from its first read) */
    pthread_create(&t, NULL, reader, NULL);
    for (int i = 2; i <= 400000; i++) {
        p.pos[0] = p.pos[1] = p.pos[2] = (float)i;
        __atomic_store_n(&fake_now, (int64_t)i * 1000, __ATOMIC_RELEASE);   /* 1 us a sample: nothing is logged past the first */
        hos_place_note(&p, (int64_t)i * 1000);
    }
    __atomic_store_n(&writing, 0, __ATOMIC_RELEASE);
    pthread_join(t, NULL);
    printf("SNAPSHOT reads %lu torn %lu backwards %lu\n", reads, torn, backwards);
}

/* the lines on stdin as the live input file would get them when cut at their !pos and pasted: PASTE 1 x y z|line, or PASTE 0 ...|line */
static void paste_cases(void) {
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        float v[3] = {0, 0, 0};
        line[strcspn(line, "\n")] = 0;
        const int ok = pasted(line, v);
        printf("PASTE %d %.1f %.1f %.1f|%s\n", ok, v[0], v[1], v[2], line);
    }
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    if (!strcmp(what, "format")) format_cases();
    else if (!strcmp(what, "rule")) rule_cases();
    else if (!strcmp(what, "snapshot")) snapshot();
    else if (!strcmp(what, "paste")) paste_cases();
    else walk(what);
    return 0;
}
'''

READER = r'''#include "oot_place.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
int64_t hos_now_ns(void) { return 0; }   /* (oot_place.c's clock and log, which the reader does not use) */
void hos_log(const char *fmt, ...) { (void)fmt; }
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
static unsigned char slots[0x100000], heap[0x100000];
static void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return NULL;
}
@@REFERENCE@@
@@CUT@@

static void w64(uint64_t a, uint64_t v) { CHECK(hos_guest_range(a, 8)); memcpy(hos_guest_range(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { CHECK(hos_guest_range(a, 4)); memcpy(hos_guest_range(a, 4), &v, 4); }
static void w8(uint64_t a, uint8_t v) { CHECK(hos_guest_range(a, 1)); memcpy(hos_guest_range(a, 1), &v, 1); }
static void wf(uint64_t a, float v) { CHECK(hos_guest_range(a, 4)); memcpy(hos_guest_range(a, 4), &v, 4); }
static void wd(uint64_t a, double v) { CHECK(hos_guest_range(a, 8)); memcpy(hos_guest_range(a, 8), &v, 8); }
static uint64_t r32(uint64_t a) { uint32_t v; CHECK(hos_guest_range(a, 4)); memcpy(&v, hos_guest_range(a, 4), 4); return v; }
static uint64_t r64(uint64_t a) { uint64_t v; CHECK(hos_guest_range(a, 8)); memcpy(&v, hos_guest_range(a, 8), 8); return v; }
static uint64_t heap_next = HEAP + 0x1000;
static uint64_t alloc(uint64_t n) {
    const uint64_t a = heap_next;
    heap_next += (n + 15) & ~15ull;
    CHECK(heap_next < HEAP + sizeof heap);
    return a;
}
static uint64_t text(const char *s) {
    const uint64_t a = alloc(64);
    CHECK(strlen(s) <= 63);
    memcpy(hos_guest_range(a, 64), s, strlen(s) + 1);
    return a;
}
static void container(uint64_t mgr, int kind, uint32_t size) {
    const uint64_t b = mgr + state_kind[kind].at;
    w64(b + 16, alloc((uint64_t)state_kind[kind].stride * size));
    w64(b + 24, alloc(16ull * size));
    w32(b + 36, size);
    w32(b + 8, 0);
}
static uint64_t flag(uint64_t mgr, int kind, uint32_t hash) {
    const uint64_t b = mgr + state_kind[kind].at, table = r64(b + 24);
    const uint32_t size = (uint32_t)r32(b + 36), count = (uint32_t)r32(b + 8);
    uint32_t slot = hash % size;
    CHECK(hash && count < size);
    while (r32(table + slot * 8ull)) slot = (slot + 1) % size;
    w32(table + slot * 8ull, hash);
    w32(table + slot * 8ull + 4, count);
    w32(b + 8, count + 1);
    return r64(b + 16) + (uint64_t)count * state_kind[kind].stride + state_kind[kind].value;
}

static uint64_t mgr, actor, map_value, loading, child, rotation, clock_block, cameras_holder, cameras_mgr, view;
static void setup(void) {
    const uint64_t holder = alloc(16), world_holder = alloc(16), world = alloc(0x800);
    mgr = alloc(0x800);
    w64(STATE_GAMEDATA_SLOT, holder), w64(holder, mgr);
    for (int k = 0; k < KINDS; k++) container(mgr, k, 64);
    map_value = flag(mgr, KIND_TEXT, STATE_MAP);
    w64(map_value, text("KokiriForest_Child"));
    loading = flag(mgr, KIND_BOOL, STATE_LOADING), child = flag(mgr, KIND_BOOL, STATE_CHILD);
    w8(loading, 0), w8(child, 1);
    rotation = flag(mgr, KIND_FLOAT, STATE_ROT);
    wf(rotation, -71.43f);
    actor = alloc(0x400);
    wf(actor + STATE_LINK_POS, -20.1f), wf(actor + STATE_LINK_POS + 4, 5.5f), wf(actor + STATE_LINK_POS + 8, 6.8f);
    clock_block = alloc(0x80);
    w64(STATE_WORLD_SLOT, world_holder), w64(world_holder, world), w64(world + STATE_WORLD_CLOCK, clock_block);
    w32(clock_block + STATE_CLOCK_SECONDS, 48000);
    const uint64_t cameras = alloc(16), camera = alloc(128);   /* the camera manager's chain, as tests/test_oot_state_tap.py builds it */
    cameras_holder = alloc(16), cameras_mgr = alloc(64), view = alloc(160);
    w64(STATE_CAMERAS_SLOT, cameras_holder), w64(cameras_holder, cameras_mgr), w32(cameras_mgr + 32, 1), w64(cameras_mgr + 40, cameras);
    w64(cameras, camera), w64(camera + 120, view), w64(view, STATE_VIEW_VTABLE);
    wd(view + 96, 0.0), wd(view + 104, 5.0), wd(view + 112, 0.0);   /* the eye */
    wd(view + 120, 1.0), wd(view + 128, 4.0), wd(view + 136, 1.0);   /* the target: 45 degrees, looking down 35.26 */
}

/* a place read with no camera has no camera part in its line, and the line still ends in the command to paste */
static void no_camera(const HosPlace *p) {
    char l[HOS_PLACE_LINE];
    float v[3];
    CHECK(!p->have_camera && p->have_pos && hos_place_format(p, l, sizeof l) && !strstr(l, "camera") && pasted(l, v));
}

int main(void) {
    HosPlace p;
    setup();
    memset(&p, 0x55, sizeof p);
    CHECK(hos_oot_place_read(actor, &p) == 1);
    CHECK(!strcmp(p.map, "KokiriForest_Child") && p.age == 1);
    CHECK(p.have_pos && fabsf(p.pos[0] + 20.1f) < 1e-4f && p.pos[1] == 5.5f && fabsf(p.pos[2] - 6.8f) < 1e-4f);
    CHECK(p.have_facing && fabsf(p.facing - 108.57f) < 1e-3f);   /* (the bridge's facing: the rotation + 180, wrapped) */
    CHECK(p.clock_s == 48000);
    char line[HOS_PLACE_LINE];
    float v[3];
    CHECK(hos_place_format(&p, line, sizeof line) && !strcmp(line, "KokiriForest_Child (child), 13:20, facing 109, camera 45 35, !pos -20.1 5.5 6.8"));
    CHECK(pasted(line, v) && v[0] == -20.1f && v[1] == 5.5f && v[2] == 6.8f);   /* (what follows the clock's comma, from !pos on, is the live input file's command) */
    printf("LINE %s\n", line);

    w8(child, 0);   /* the adult */
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.age == 0);
    w8(child, 1);

    w8(loading, 1);   /* a map loading: Link's position and the map's name are not of one map */
    CHECK(hos_oot_place_read(actor, &p) == 0);
    w8(loading, 0);

    w64(map_value, text(""));   /* no map */
    CHECK(hos_oot_place_read(actor, &p) == 0);
    w64(map_value, text("KokiriForest_Child"));

    wf(actor + STATE_LINK_POS + 4, NAN);   /* a position that is not a number: the rest is still the place */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_pos && p.have_facing && p.clock_s == 48000);
    CHECK(hos_place_format(&p, line, sizeof line) && !strcmp(line, "KokiriForest_Child (child), 13:20, facing 109, camera 45 35"));   /* (no !pos part: no position) */
    CHECK(!pasted(line, v));
    wf(actor + STATE_LINK_POS + 4, 5.5f);

    CHECK(hos_oot_place_read(0, &p) == 1 && !p.have_pos && p.have_facing && p.have_camera);   /* (no actor: no position) */
    CHECK(hos_place_format(&p, line, sizeof line) && !strcmp(line, "KokiriForest_Child (child), 13:20, facing 109, camera 45 35") && !pasted(line, v));

    wf(rotation, NAN);   /* a facing that is not a number */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_facing && p.have_pos && p.have_camera);
    CHECK(hos_place_format(&p, line, sizeof line) && !strcmp(line, "KokiriForest_Child (child), 13:20, camera 45 35, !pos -20.1 5.5 6.8"));
    CHECK(pasted(line, v) && v[0] == -20.1f && v[1] == 5.5f && v[2] == 6.8f);
    printf("LINE %s\n", line);
    wf(rotation, -71.43f);

    CHECK(hos_oot_place_read(actor, &p) == 1 && p.have_camera && fabsf(p.camera_yaw - 45.0f) < 1e-3f &&
          fabsf(p.camera_pitch - 35.264f) < 1e-2f);   /* (the bridge's camera and camera_pitch: the view's eye to its target, a positive pitch looks down) */
    wd(view + 104, 4.0), wd(view + 128, 5.0);   /* eye (0, 4, 0), target (1, 5, 1): looking up is a negative pitch */
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.have_camera && fabsf(p.camera_yaw - 45.0f) < 1e-3f &&
          fabsf(p.camera_pitch + 35.264f) < 1e-2f);
    wd(view + 104, 5.0), wd(view + 128, 4.0), wd(view + 120, -3.0), wd(view + 136, 0.0);   /* eye (0, 5, 0), target (-3, 4, 0): toward -x */
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.have_camera && fabsf(p.camera_yaw + 90.0f) < 1e-3f &&
          fabsf(p.camera_pitch - 18.435f) < 1e-2f);
    wd(view + 120, 0.0), wd(view + 128, 5.0), wd(view + 136, -1.0);   /* eye (0, 5, 0), target (0, 5, -1): toward -z, level */
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.have_camera && fabsf(fabsf(p.camera_yaw) - 180.0f) < 1e-3f &&
          fabsf(p.camera_pitch) < 1e-3f);
    wd(view + 120, 1.0), wd(view + 128, 4.0), wd(view + 136, 1.0);

    w64(view, 0);   /* a view that cannot be read: no camera, the rest is still the place */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing && p.clock_s == 48000);
    CHECK(hos_place_format(&p, line, sizeof line) && !strcmp(line, "KokiriForest_Child (child), 13:20, facing 109, !pos -20.1 5.5 6.8"));
    CHECK(pasted(line, v) && v[0] == -20.1f && v[1] == 5.5f && v[2] == 6.8f);
    printf("LINE %s\n", line);
    no_camera(&p);
    w64(view, STATE_VIEW_VTABLE);
    wd(view + 96, NAN);   /* an eye that is not a number */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing);
    no_camera(&p);
    wd(view + 96, 0.0), wd(view + 104, NAN);   /* and one whose height is not */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing);
    no_camera(&p);
    wd(view + 104, 5.0), wd(view + 128, INFINITY);   /* a target that is not finite */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing);
    no_camera(&p);
    wd(view + 128, 4.0), wd(view + 120, 0.0), wd(view + 136, 0.0);   /* looking straight down: the eye and the target on one line up */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing);
    no_camera(&p);
    wd(view + 120, 1.0), wd(view + 136, 1.0);
    w32(cameras_mgr + 32, 0);   /* no camera in the manager */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing);
    no_camera(&p);
    w32(cameras_mgr + 32, 1);
    w64(STATE_CAMERAS_SLOT, 0);   /* no camera manager yet */
    CHECK(hos_oot_place_read(actor, &p) == 1 && !p.have_camera && p.have_pos && p.have_facing);
    no_camera(&p);
    w64(STATE_CAMERAS_SLOT, cameras_holder);
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.have_camera);

    w32(clock_block + STATE_CLOCK_SECONDS, 86400);   /* a clock outside a day */
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.clock_s == -1);
    w32(clock_block + STATE_CLOCK_SECONDS, 86399);
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.clock_s == 86399);
    w32(clock_block + STATE_CLOCK_SECONDS, 0);
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.clock_s == 0);

    w64(STATE_WORLD_SLOT, 0);   /* no world manager yet */
    CHECK(hos_oot_place_read(actor, &p) == 1 && p.clock_s == -1);

    w64(STATE_GAMEDATA_SLOT, 0);   /* no game data: no map, no place */
    CHECK(hos_oot_place_read(actor, &p) == 0);
    puts("READER ok");
    return 0;
}
'''

# lines the reference parser must refuse, and one it must accept (so that the check above has teeth)
REFUSED = [
    "A (child), 13:20, !pos 1.0 2.0 3.0 90",
    "A (child), 13:20, !pos 1.0 2.0 3.0 90 45 12",
    "A (child), !pos 1.0 2.0",
    "A (child), !pos 1.0 2.0 nan",
    "A (child), !pos 1.0 inf 3.0",
    "A (child), 13:20, !pos 1.0 2.0 3.0, facing 90",
    "A (child), 13:20, facing 90, camera 45 12",
]
ACCEPTED = "A (child), !pos 1.0 2.0 3.0"



def check(ok, why):
    if not ok:
        raise SystemExit("oot place: " + why)


def c_float(v):
    if v is None or math.isnan(v):
        return "NAN"
    if math.isinf(v):
        return "INFINITY" if v > 0 else "-INFINITY"
    return repr(float(v)) + "f"


def c_string(s):
    return '"' + "".join(c if " " <= c <= "~" and c not in '"\\' else "\\%03o" % ord(c) for c in s) + '"'


def format_c():
    out = []
    for name, map_name, age, pos, facing, camera, clock, cap, want in FORMAT_CASES:
        position = "(float[3]){%s, %s, %s}" % tuple(c_float(v) for v in pos) if pos else "NULL"
        added = "p = with_camera(p, %s, %s); " % (c_float(camera[0]), c_float(camera[1])) if camera else ""
        out.append('    { HosPlace p = place(%s, %d, %s, %d, %s, %d); %schar out[%d]; memset(out, 0x7e, sizeof out);\n'
                   '      size_t n = hos_place_format(&p, out, %d);\n'
                   '      printf("CASE %s|%%zu|%%s|%%d\\n", n, out, out[%d] == 0x7e); }' %
                   (c_string(map_name), age, position, facing is not None, c_float(facing), clock, added, max(cap, 8), cap,
                    name.replace('"', ""), max(cap, 8) - 1))
    return "\n".join(out)


def rule_c():
    out = []
    for name, last, seconds, new, want, *settling in RULE_CASES:
        def make(spec, clock=0):
            map_name, age, pos, *rest = spec
            position = "(float[3]){%s, %s, %s}" % tuple(c_float(v) for v in pos) if pos else "NULL"
            heading = rest[0] if rest else 0.0
            camera = rest[1] if len(rest) > 1 else None
            made = "place(%s, %d, %s, %d, %s, %d)" % (c_string(map_name), age, position, heading is not None, c_float(heading or 0.0), clock)
            return "with_camera(%s, %s, %s)" % (made, c_float(camera[0]), c_float(camera[1])) if camera else made
        if last is None:
            out.append('    { HosPlace n = %s; printf("RULE %s|%%d\\n", hos_place_worth_logging(NULL, 0, 0, &n, S(100))); }' %
                       (make(new), name))
        else:
            out.append('    { HosPlace l = %s, n = %s; printf("RULE %s|%%d\\n", hos_place_worth_logging(&l, S(100), %d, &n, S(100) + S(%r))); }' %
                       (make(last), make(new, settling[1] if len(settling) > 1 else 0), name, settling[0] if settling else 0, float(seconds)))
    return "\n".join(out)


def build(cc, tmp, name, source, extra, libs=()):
    src = tmp / (name + ".c")
    exe = tmp / (name + (".exe" if sys.platform == "win32" else ""))
    src.write_text(source, encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-D_GNU_SOURCE",
                    "-D_CRT_SECURE_NO_WARNINGS", "-I", str(ROOT / "host"), str(src), *extra, "-o", str(exe), *libs, "-lm"],
                   check=True)
    return exe


def run(exe, *args, stdin=None):
    out = subprocess.run([str(exe), *args], capture_output=True, text=True, encoding="utf-8", timeout=120, input=stdin)
    if out.returncode:
        raise SystemExit("oot place driver %s failed (%d):\n%s%s" % (args, out.returncode, out.stdout, out.stderr))
    return out.stdout.splitlines()


def wiring():
    main_c = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    lift = block(main_c, "void hos_oot_lift_player(Ctx *c, uint64_t actor) {")
    took, tap = lift.find("TryAcquireSRWLockExclusive(&cheats_lock)"), lift.find("hos_oot_state_tap(actor);")
    read, due, note = lift.find("hos_oot_place_read(actor"), lift.find("hos_place_due("), lift.find("hos_place_note(")
    gave = lift.find("ReleaseSRWLockExclusive(&cheats_lock)")
    check(0 <= took < tap < due < read < note < gave,
          "Link's update does not take the place under its lock, after the state tap (due %d, read %d, note %d)" % (due, read, note))
    refresh = block(main_c, "static void oot_inventory_refresh(")
    check(refresh.find("loaded = count >= 0") >= 0 and refresh.find("loaded = count >= 0") < refresh.find("hos_place_loaded(loaded);"),
          "the inventory refresh does not tell the place module whether a save is loaded")
    backend = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    table = between(backend, "MKWVK_API_VERSION, host_log,", "};")
    check(re.search(r"hos_cheat_set,\s*(/\*.*?\*/\s*)?hos_oot_place_line,", table, re.S) is not None,
          "the host's table does not give hos_oot_place_line right after hos_cheat_set (the last callback main has)")
    check("int hos_oot_place_line(char *out, int cap, int64_t *age_ms);" in backend, "rx_backend.c does not declare hos_oot_place_line")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    check(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 37, "the renderer's API is not version 37 or later")
    host = between(api, "typedef struct MkwVkHost {", "} MkwVkHost;")
    check(re.search(r"void \(\*cheat_set\)\(int i, int on\);\s*(/\*.*?\*/\s*)?"
                    r"int \(\*place\)\(char \*out, int cap, int64_t \*age_ms\);", host, re.S) is not None,
          "MkwVkHost does not have place(char *out, int cap, int64_t *age_ms) right after cheat_set (the last callback main has)")
    place_c = (ROOT / "host" / "oot_place.c").read_text(encoding="utf-8")
    check('hos_log("place: %s"' in place_c, "the host does not write the place: line")
    check('hos_log("map: %s", line)' in main_c, "the host's map: line (the crash window's stage, hos_crash_dialog.h) is gone")
    development = (ROOT / "docs" / "dev" / "developing.md").read_text(encoding="utf-8")
    example = re.search(r"^`?(KokiriForest_Child \(child\), [^`\n]*?)`?$", development, re.M)
    check(example, "docs/dev/developing.md has no example place line")
    examples = [("docs/dev/developing.md", example.group(1))]
    # where the line is quoted besides (the issue form's Where field and the Bug report's header, which tests/test_bug_report.py requires
    # to carry it): every quoted line is a line of the grammar too
    form = (ROOT / ".forgejo" / "ISSUE_TEMPLATE" / "1-game-problem.yml").read_text(encoding="utf-8")
    examples += [(".forgejo/ISSUE_TEMPLATE/1-game-problem.yml", q)
                 for q in re.findall(r"for example `(KokiriForest_Child \(child\)[^`\n]*)`", form)]
    for header in ("gpu/vk/vk_api.h", "host/oot_place.h"):
        quoted = re.findall(r'"(KokiriForest_Child \(child\)[^"\n]*)"', (ROOT / header).read_text(encoding="utf-8"))
        check(quoted, header + " has no example place line (on one line, in quotes)")
        examples += [(header, q) for q in quoted]
    examples += [("gpu/vk/vk_bug_report.h", q) for q in
                 re.findall(r'"(KokiriForest_Child \(child\)[^"\n]*)"', (ROOT / "gpu" / "vk" / "vk_bug_report.h").read_text(encoding="utf-8"))]
    for where, line in examples:   # (the whole form, with its facing, camera and position: the one the docs describe)
        m = GRAMMAR.fullmatch(line)
        check(m and all(m.group(g) is not None for g in ("facing", "camera", "pitch", "x")),
              "%s: %r is not a line of the grammar with its facing, camera and position" % (where, line))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    wiring()
    tap = (ROOT / "host" / "oot_state_tap.c").read_text(encoding="utf-8")
    cut = "\n".join([between(tap, "#define STATE_GAMEDATA_SLOT", "enum { KIND_BOOL"),
                     between(tap, "enum { KIND_BOOL", "/* ---- the line */"),
                     block(tap, "static int state_text("), block(tap, "static int state_number("),
                     block(tap, "static int state_float("), block(tap, "static double state_wrap("),
                     block(tap, "static int state_camera("), block(tap, "int hos_oot_place_read(")])
    libs = ["-lpthread"]
    with tempfile.TemporaryDirectory(prefix="oot-place-") as folder:
        tmp = Path(folder)
        driver = DRIVER.replace("@@REFERENCE@@", REFERENCE).replace("@@FORMAT@@", format_c()).replace("@@RULE@@", rule_c())
        exe = build(a.cc, tmp, "place", driver, [str(ROOT / "host" / "oot_place.c")], libs)

        # the line
        got = {}
        for ln in run(exe, "format"):
            if ln.startswith("CASE "):
                name, length, text, untouched = ln[5:].rsplit("|", 3)
                got[name] = (int(length), text, untouched == "1")
        pasted_lines = []
        for name, map_name, age, pos, facing, camera, clock, cap, want in FORMAT_CASES:
            check(name in got, "no result for the format case " + name)
            length, text, untouched = got[name]
            check(text == want and length == len(want), "%s: wrote %r (%d), wanted %r" % (name, text, length, want))
            if cap > 1:
                check(untouched or len(want) == max(cap, 8) - 1, "%s: wrote past the buffer" % name)
            whole = not name.startswith(("a buffer", "a short buffer"))   # (a line cut by a short buffer is not a line of the grammar)
            if want and whole:
                m = GRAMMAR.fullmatch(want)
                check(m is not None, "%s: the grammar does not read %r" % (name, want))
            if "!pos " in want and whole:   # (what is cut from the last ", !pos " to the end is pasted into the live input file: below)
                pasted_lines.append(want)
        full = GRAMMAR.fullmatch(FULL)
        check(full and full.groupdict() == {"map": "KokiriForest_Child", "age": "child", "hour": "13", "minute": "20", "x": "-52.5",
                                            "y": "149.9", "z": "180.2", "facing": "90", "camera": "45", "pitch": "12"},
              "the grammar's groups")
        widest = max((c for c in FORMAT_CASES), key=lambda c: len(c[-1]))
        header = (ROOT / "host" / "oot_place.h").read_text(encoding="utf-8")
        limit = int(re.search(r"#define HOS_PLACE_LINE (\d+)", header).group(1))
        check(widest[0] == "the longest" and len(widest[-1]) < limit,
              "the longest line is %d bytes, HOS_PLACE_LINE is %d" % (len(widest[-1]), limit))
        check("the widest line is %d bytes" % len(widest[-1]) in (ROOT / "host" / "oot_place.c").read_text(encoding="utf-8"),
              "host/oot_place.c does not say the widest line is %d bytes" % len(widest[-1]))
        check("(%d bytes; see oot_place.c)" % len(widest[-1]) in header, "host/oot_place.h does not say the widest line is %d bytes" % len(widest[-1]))

        # the line cut from "!pos" to its end, pasted into the live input file, is accepted by the command's own parser (PR 1351's: three
        # finite numbers and nothing else, REFERENCE) with Link's position; the parser refuses a facing or a camera after the numbers
        # (the form this branch had before), fewer or other numbers, and a place line without its position
        answers = run(exe, "paste", stdin="\n".join(pasted_lines + [l for l in REFUSED] + [ACCEPTED]) + "\n")
        check(len(answers) == len(pasted_lines) + len(REFUSED) + 1, "the paste driver answered %d lines" % len(answers))
        for line, answer in zip(pasted_lines, answers):
            g = GRAMMAR.fullmatch(line)
            check(answer == "PASTE 1 %s %s %s|%s" % (g.group("x"), g.group("y"), g.group("z"), line),
                  "pasting the end of %r into the live input file: %r" % (line, answer))
        for line, answer in zip(REFUSED, answers[len(pasted_lines):]):
            check(answer.startswith("PASTE 0 ") and answer.endswith("|" + line), "the reference parser takes %r: %r" % (line, answer))
        check(answers[-1].startswith("PASTE 1 1.0 2.0 3.0|"), "the reference parser refuses a plain !pos X Y Z: %r" % answers[-1])

        # the rule
        decisions = {ln[5:].rsplit("|", 1)[0]: ln.rsplit("|", 1)[1] for ln in run(exe, "rule") if ln.startswith("RULE ")}
        for name, last, seconds, new, want, *settling in RULE_CASES:
            check(decisions.get(name) == str(want), "rule %r: %s, wanted %d" % (name, decisions.get(name), want))

        # when the host reads one, and what it writes while Link walks, runs, stands and changes map or age
        due = [ln.split()[1:] for ln in run(exe, "cadence")]
        check(due == [["0", "1"], ["0.4", "0"], ["0.5", "1"], ["0.9", "0"], ["1", "1"], ["1", "0"], ["1.49", "0"], ["1.5", "1"]],
              "the sampling cadence: %s" % due)
        for scenario, wanted_lines in (("run", 13), ("crawl", 11), ("still", 1), ("map", 3), ("age", 2), ("latest", 1),
                                       ("arrive", 3), ("arrive-still", 2), ("arrive-run", 13), ("arrive-camera", 3)):
            out = run(exe, scenario)
            logged = [ln[4:] for ln in out if ln.startswith("LOG ")]
            check(("LINES %d" % wanted_lines) in out, "%s writes %s, wanted %d lines" % (scenario, [ln for ln in out if ln.startswith("LINES")], wanted_lines))
            check(all(ln.startswith("place: ") and GRAMMAR.fullmatch(ln[7:]) for ln in logged), "%s: a line off the grammar: %s" % (scenario, logged))
            if scenario in ("run", "crawl", "arrive-run"):   # (never closer in time than 5 s, never nearer than 3 units: the rule's two halves)
                xs = [float(GRAMMAR.fullmatch(ln[7:]).group("x")) for ln in logged]
                check(all(b - a >= 3.0 for a, b in zip(xs, xs[1:])), "%s: lines nearer than 3 units: %s" % (scenario, xs))
            if scenario == "map":
                check(["KokiriForest_Child", "KokiriForest_Adult", "KokiriForest_Child"] == [ln[7:].split()[0] for ln in logged], "map: %s" % logged)
            if scenario == "age":
                check("(adult)" in logged[1] and "(child)" in logged[0], "age: %s" % logged)
            if scenario == "arrive":   # (the load's own line has Link where the load put him and the last map's facing; 2 s later he is placed and turned)
                check([ln[7:] for ln in logged[1:]] == ["HyruleField_Child (child), 13:20, facing 0, !pos 100.0 0.0 0.0",
                                                        "HyruleField_Child (child), 13:20, facing 90, !pos 100.7 0.0 0.0"], "arrive: %s" % logged)
            if scenario == "arrive-camera":   # (the camera is the last map's too: the second line says what it is 2 s later, nothing else moved)
                check([ln[7:] for ln in logged[1:]] == ["HyruleField_Child (child), 13:20, facing 0, camera 0 10, !pos 100.0 0.0 0.0",
                                                        "HyruleField_Child (child), 13:20, facing 0, camera 90 10, !pos 100.0 0.0 0.0"], "arrive-camera: %s" % logged)
            if scenario == "arrive-still":   # (nothing changed in the 2 s, and a unit at 15 s is nothing: no line, and none later for the arrival)
                check(len(logged) == 2 and logged[1].endswith("!pos 100.0 0.0 0.0"), "arrive-still: %s" % logged)
            if scenario == "arrive-run":   # (the arrival's line at 5 s, one more at 7 s, then every 5 s of running)
                check(xs[:4] == [0.0, 35.0, 49.0, 84.0], "arrive-run: %s" % xs)
            if scenario == "latest":   # (what the Bug report asks for is the newest place read, 1.5 s old, not the last one logged)
                live = next(ln for ln in out if ln.startswith("LIVE "))
                check(live == "LIVE 1 [KokiriForest_Child (child), 13:20, facing 0, !pos 8.0 0.0 0.0] 1500", "latest: %s" % live)
                check("SMALL 1 [KokiriFor]" in out, "a small buffer: %s" % [ln for ln in out if ln.startswith("SMALL")])
        check("LIVE 0 [] 7" in run(exe, "none"), "before any place the host has none: %s" % run(exe, "none"))

        # back at the title (no save loaded): the place is forgotten, nothing is noted until a save is loaded, and the first place
        # of the next load is written even when it is the one before
        title = run(exe, "title")
        check([ln for ln in title if ln.startswith("TITLE ")] ==
              ["TITLE 0 [] 5", "TITLE 0 [] 5", "TITLE 1 [KokiriForest_Child (child), 13:20, facing 0, !pos 0.0 0.0 0.0] 0"] and
              "LINES 2" in title, "the title: %s" % title)

        # a reader of the live place while another thread writes it
        line = run(exe, "snapshot")[-1]
        reads, torn, backwards = (int(v) for v in re.fullmatch(r"SNAPSHOT reads (\d+) torn (\d+) backwards (\d+)", line).groups())
        check(torn == 0 and backwards == 0 and reads > 100, "the live place read torn or backwards, or hardly read: " + line)

        # the reader, cut out of host/oot_state_tap.c
        reader = READER.replace("@@REFERENCE@@", REFERENCE).replace("@@CUT@@", cut)
        exe = build(a.cc, tmp, "reader", reader, [str(ROOT / "host" / "oot_place.c")], libs)
        check("READER ok" in run(exe), "the reader of the place")
    print("oot place: ok (the line and its grammar, the log's rule, the live read, the reader, the wiring)")


if __name__ == "__main__":
    main()
