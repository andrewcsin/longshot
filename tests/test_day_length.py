"""Gameplay's Day length (game/oot_day_length.c, the hook site frame.wholeTimeOfDay in game/oot_sites.c): the day and night last 1 to 5 times as long as
the game's own, whatever the Frame rate cap and Game speed.

The time of day (f_803edf70) adds (int)(2 * step) game seconds a frame: 120 game seconds a second of play at the console's 60
fps. Its cut goes to hos_oot_day_whole. At x1 that is hos_frame_whole as before (host/nn_vi.c: here a stand-in that carries
or cuts as told). Above x1 the amount is divided by the length and its fractions are always carried, per counter: a second of
play gives 120 / length game seconds at a cap of 30 (step 2), 60 (step 1, Per frame or Real time), 120 (step 0.5) and 144,
and at 46 fps under a cap of 60 with Real time (step 1.30), with the stand-in cutting (a cap of 60 with whole steps) or
carrying. Ten seconds keep the rate within a game second. Out-of-range rows are x1; a NaN or an amount below zero gives 0;
two counters keep their own remainders; a change of length applies at the next frame. The menu's row, its option and the
host's read are wired, and each of the row's texts is translated in every table.

python -I -B tests/test_day_length.py [--cc gcc]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static int fails;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); fails++; } } while (0)
static int option = 0, carry = 0, option_reads = 0, plain_calls = 0;
int rx_option(int id, int otherwise) { option_reads++; return id == HOS_OPT_DAY_LENGTH ? option : otherwise; }
/* (host/nn_vi.c's hos_frame_whole: carried while the frames' own time is the step, else cut as the game cuts it) */
static FrameWhole plain;
uint32_t hos_frame_whole(uint64_t at, uint32_t amount_bits) { plain_calls++; return frame_whole(&plain, at, amount_bits, carry); }
@HOST@
static uint32_t bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
/* (the game seconds `seconds` of play at `fps` frames a second hand the clock, each frame's amount 2 * the step) */
static uint32_t day(uint64_t at, int fps, float step, int seconds) {
    uint32_t n = 0;
    for (int i = 0; i < fps * seconds; i++) n += hos_oot_day_whole(at, bits(2.0f * step));
    return n;
}
static int near(uint32_t got, double want) { return fabs((double)got - want) <= 1.0; }
int main(void) {
    struct { int fps; float step; int carry; const char *what; } runs[] = {
        {60, 1.0f, 0, "cap 60, 60 fps"}, {30, 2.0f, 0, "cap 30"}, {120, 0.5f, 1, "cap 120"},
        {144, 60.0f / 144.0f, 1, "cap 144"}, {46, 60.0f / 46.0f, 1, "cap 60, Real time at 46 fps"},
        {46, 60.0f / 46.0f, 0, "cap 60, Real time at 46 fps, HOS_FRAME_CARRY=0"},
    };
    uint64_t at = 0x7100;
    for (unsigned r = 0; r < sizeof runs / sizeof runs[0]; r++) {
        carry = runs[r].carry;
        for (option = 1; option <= 4; option++) {
            const int length = option + 1;
            const uint32_t one = day(at, runs[r].fps, runs[r].step, 1), ten = day(at + 8, runs[r].fps, runs[r].step, 10);
            printf("%s, x%d: %u game seconds a second, %u in ten\n", runs[r].what, length, one, ten);
            CHECK(near(one, 120.0 / length));
            CHECK(near(ten, 1200.0 / length));
            at += 16;
        }
    }
    /* (x1: hos_frame_whole's, as without the row: 120 at 60 fps cut, 92 at 46 fps cut as the switch's off, 120 carried) */
    option = 0, carry = 0;
    plain_calls = 0;
    CHECK(day(0x8000, 60, 1.0f, 1) == 120 && plain_calls == 60);
    CHECK(day(0x8008, 46, 60.0f / 46.0f, 1) == 92);
    carry = 1;
    CHECK(near(day(0x8010, 144, 60.0f / 144.0f, 1), 120.0));
    CHECK(near(day(0x8018, 46, 60.0f / 46.0f, 1), 120.0));
    /* (anything but 0 to 4 is x1, the game's) */
    carry = 0;
    for (int v = -3; v <= 9; v += 12) {
        option = v, plain_calls = 0;
        CHECK(day(0x8020, 60, 1.0f, 1) == 120 && plain_calls == 60);
    }
    /* (a NaN, nothing or below zero: 0, at any length) */
    for (option = 0; option <= 4; option++) {
        CHECK(hos_oot_day_whole(0x8100, bits(NAN)) == 0);
        CHECK(hos_oot_day_whole(0x8100, bits(-2.0f)) == 0);
        CHECK(hos_oot_day_whole(0x8100, bits(0.0f)) == 0);
    }
    /* (two counters keep their own remainders: x3 at 60 fps, 2/3 a frame each) */
    option = 2;
    CHECK(hos_oot_day_whole(0x8200, bits(2.0f)) == 0 && hos_oot_day_whole(0x8300, bits(2.0f)) == 0);
    CHECK(hos_oot_day_whole(0x8200, bits(2.0f)) == 1 && hos_oot_day_whole(0x8300, bits(2.0f)) == 1);
    /* (the row read each frame: a change of length applies at once) */
    option = 4;
    CHECK(near(day(0x8400, 60, 1.0f, 1), 24.0));
    option = 1;
    CHECK(near(day(0x8400, 60, 1.0f, 1), 60.0));
    option = 0;
    CHECK(day(0x8400, 60, 1.0f, 1) == 120);
    if (!fails) printf("PASS: day length\n");
    return fails != 0;
}
'''

TEXTS = (
    "Day length",
    "How long a day and night last, in times the game's own. Changes apply at once, whatever the Game frame rate cap and Game "
    "speed.",
    "x1 (original)",
    "The game's own day: a whole day and night in about 12 minutes.",
    "Twice as long: about 24 minutes.", "Three times as long: about 36 minutes.",
    "Four times as long: about 48 minutes.", "Five times as long: about 60 minutes.",
)


def check_wiring():
    options = (ROOT / "game/options.h").read_text(encoding="utf-8")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8") + options
    ids = [int(v) for v in re.findall(r"HOS_OPT_\w+ = (\d+)", api)]
    assert "enum { HOS_OPT_DAY_LENGTH = 160 };" in options
    assert ids.count(160) == 1, "160 is another option's too"
    rows = (ROOT / "game/menu/rows.c").read_text(encoding="utf-8")
    row = rows[rows.index('{.key = "day_length",'):]
    row = row[:row.index("},\n    {")]
    for part in ('.label = "Day length"', ".option = HOS_OPT_DAY_LENGTH", ".lo = 0, .hi = 4", ".choices = day_lengths",
                 ".hints = day_length_hints", '.tab = "gameplay"'):
        assert part in row, part
    assert '{"x1 (original)", "x2", "x3", "x4", "x5"}' in rows
    host = (ROOT / "game/oot_day_length.c").read_text(encoding="utf-8")
    assert "rx_option(HOS_OPT_DAY_LENGTH, 0)" in host
    sites = (ROOT / "game/oot_sites.c").read_text(encoding="utf-8")
    body = sites[sites.index("int hos_site_whole_time_of_day("):]
    body = body[:body.index("}")]
    assert "c->x[8] = hos_oot_day_whole(c->x[19] + 60, (uint32_t)c->vreg[0][0]);" in body
    src = (ROOT / "gpu/vk/menu_i18n.h").read_text(encoding="utf-8")
    tables = re.findall(r'inline constexpr Entry (k\w+)\[\] = \{\n(.*?)\n\};', src, re.S)
    assert len(tables) == 13
    for name, body in tables:
        pairs = dict(re.findall(r'^    \{"((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\},$', body, re.M))
        for text in TEXTS:
            assert text in pairs, "%s: %r is not translated" % (name, text)
            assert text == "x1 (original)" or pairs[text] != text, "%s: %r left in English" % (name, text)
    flat = re.sub(r'"\s*\n\s*"', "", rows)
    for text in TEXTS:
        assert text in flat, text


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_wiring()
    host = (ROOT / "game/oot_day_length.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="day-length-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        head = '#include <stdint.h>\n#include <string.h>\n#include "options.h"\n#include "frame_whole.h"\n'
        rest = host[host.index("/* (the row's 0 to 4"):]
        c.write_text(head + FIXTURE.replace("@HOST@", rest), encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(ROOT / "host"),
                        "-I", str(ROOT / "game"), str(c), "-o", str(exe), "-lm"], check=True)
        run = subprocess.run([str(exe)], text=True, capture_output=True, timeout=60)
        print(run.stdout + run.stderr, end="")
        return run.returncode


if __name__ == "__main__":
    sys.exit(main())
