"""A fixed frame generation multiplier's frames at their times on the game's own timeline wherever the swapchain does not
wait for a refresh (V-Sync Off), whatever Frame pacing says.

With Frame pacing Off (its default) the display thread presented a set's frames as they came: within a millisecond of
each other at V-Sync Off, so the screen showed the game's frame and hardly the made ones, and DLSS Frame Gen 3x looked like
the game's own frame rate. The real fixed_dues, pace_lead, pace_delay and fixed_on_timeline of gpu/vk/vk_framegen.cpp:

- each shown frame of a 3x set is shown as far after the one before as its picture is after the one before's, across
  sets too, with the game's frames 15.5 to 22 ms apart (as at ~55 fps); the set's first frame is due when its game frame
  came, the next set's first one a third of a frame after this set's game frame;
- the GPU's delay rises until a set's first frame is on time with a millisecond to spare, with the sets still in flight
  made at older delays and without overshooting, then holds; it never passes two game frames, a hitch leaves it, and once
  the GPU has room it comes back down;
- only a set with its times on a swapchain that is not FIFO is shown at them, and RX_VK_FG_TIMELINE=0 turns it off.

The text checks: every fixed set with a frame before (blend) and a made frame gets its times, whatever Frame pacing says;
display_main decides from the swapchain's mode, presents such a set ahead (its copies at once) and feeds its need back.
python -I -B tests/test_framegen_fixed_pace.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

PREFIX = r'''#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
'''

MAIN = r'''
int main() {
    const int64_t ms = 1000000;
    /* the game's frames 15.5 to 22 ms apart, 3x: two made frames and the game's a set */
    const int64_t gaps[] = {16 * ms, 22 * ms, 15500000, 19 * ms, 21 * ms, 17 * ms, 22 * ms, 16 * ms};
    int64_t last = 1000 * ms, prev_due = 0, prev_content = 0;
    const int64_t delay = 13 * ms;
    for (int64_t g : gaps) {
        const int64_t now = last + g;
        int64_t due[8];
        fixed_dues(last, now, 2, delay, due);
        CHECK(due[2] == now + delay);                                  /* the game's frame one delay after it came */
        for (int k = 0; k < 3; k++) {
            const int64_t content = last + g * (k + 1) / 3;            /* where frame k's picture is between the two */
            CHECK(due[k] - content == delay);                          /* shown a fixed time after its picture */
            if (prev_due) {
                const int64_t shown = due[k] - prev_due, moved = content - prev_content;
                CHECK(shown == moved);                                 /* each shown frame moves as far as its time */
                CHECK(shown >= 5 * ms && shown <= 8 * ms);             /* a third of 15.5 to 22 ms: never together */
            }
            prev_due = due[k], prev_content = content;
        }
        last = now;
    }
    int64_t due[8];
    fixed_dues(0, 30 * ms, 1, 0, due);                                 /* 2x: the midpoint, then the game's frame */
    CHECK(due[0] == 15 * ms && due[1] == 30 * ms);
    fixed_dues(0, 40 * ms, 3, 5 * ms, due);                            /* 4x: quarters */
    CHECK(due[0] == 15 * ms && due[1] == 25 * ms && due[2] == 35 * ms && due[3] == 45 * ms);

    /* the lead: at the game's own frame time the set's first frame is due when its game frame came, no earlier */
    CHECK(pace_lead(18 * ms, 2) == 12 * ms && pace_lead(18 * ms, 1) == 9 * ms && pace_lead(20 * ms, 3) == 15 * ms);
    CHECK(pace_lead(18 * ms, 0) == 0);
    for (int made = 1; made <= 3; made++) {
        const int64_t frame = 18 * ms, now = 500 * ms;
        fixed_dues(now - frame, now, made, pace_lead(frame, made), due);
        CHECK(due[0] == now);
        CHECK(due[made] == now + frame * made / (made + 1));
        int64_t next[8];                                                /* the next set, a game frame later */
        fixed_dues(now, now + frame, made, pace_lead(frame, made), next);
        CHECK(next[0] - due[made] == frame / (made + 1));               /* its first frame one step after this game frame */
    }

    /* the GPU's delay: a set's frames done 12 ms after its game frame came (DLAA at 5120x2160); two sets in flight made
       at older delays, so each set's need is its own delay and how late it was (pace_delay's need) */
    const int64_t frame = 18 * ms, ready = 12 * ms;
    int64_t extra = 0, made_at[3] = {0, 0, 0};
    for (int i = 0; i < 40; i++) {
        const int64_t set_extra = made_at[i % 3];                       /* the delay the set shown now was made with */
        const int64_t late = ready - set_extra;                          /* its first frame due at extra past its game frame */
        extra = pace_delay(extra, set_extra + late + ms, frame);
        made_at[i % 3] = extra;                                          /* the set made now, shown three sets later */
        CHECK(extra >= 0 && extra <= ready + ms);                        /* never past what is needed: no overshoot */
    }
    CHECK(extra >= ready + ms - ms / 2 && extra <= ready + ms);         /* on time, a millisecond to spare */
    int64_t held = extra;
    for (int i = 0; i < 20; i++) held = pace_delay(held, ready + ms, frame);
    CHECK(held >= extra - ms / 2 && held <= extra + ms / 2);             /* and it holds there */
    CHECK(pace_delay(extra, 100 * ms, frame) == extra);                  /* a hitch (past four frames) leaves it */
    CHECK(pace_delay(extra, 5 * ms, 0) == extra);                        /* no frame time yet: as it was */
    int64_t big = 0;
    for (int i = 0; i < 40; i++) big = pace_delay(big, 3 * frame, frame);
    CHECK(big == 2 * frame);                                             /* never past two game frames */
    for (int i = 0; i < 400; i++) extra = pace_delay(extra, 0, frame);   /* the GPU with room again: early */
    CHECK(extra <= ms / 4);                                              /* back down: no lasting latency */
    CHECK(pace_delay(0, -10 * ms, frame) == 0);                          /* early with none: none */

    /* where a set is shown at its times: with them, on a swapchain that is not FIFO, unless RX_VK_FG_TIMELINE=0 */
    CHECK(fixed_on_timeline(true, false, false));
    CHECK(!fixed_on_timeline(true, true, false));                        /* V-Sync On: FIFO shows one a refresh */
    CHECK(!fixed_on_timeline(true, false, true));                        /* RX_VK_FG_TIMELINE=0 */
    CHECK(!fixed_on_timeline(false, false, false));                      /* no times: the first set, a hitch, no made frame */
    std::printf("PASS: a fixed multiplier's frames go out at their own times at V-Sync Off, and wait only as the GPU asks\n");
}
'''


def check_sources(source):
    record = block(source, "bool framegen_record(", where="gpu/vk/vk_framegen.cpp")
    display = block(source, "void display_main()", where="gpu/vk/vk_framegen.cpp")
    assert re.search(r"set->shown = -1;\s*set->by_time = false;", record), \
        "framegen_record: a reused set starts without times"
    m = re.search(r"if \(blend && set->made > 0 && set->made < kMaxMult && fg\.game_ns > 0\) \{(.*?)\n    \}", record, re.S)
    assert m, "framegen_record: every fixed set with a frame before and a made frame gets its times"
    body = m.group(1)
    for part in ("fixed_dues(before, now, set->made, pace_lead(fg.game_ns, set->made) + extra, set->due);",
                 "set->extra_ns = extra;", "set->by_time = true;", "set->game[k] = k == set->made;"):
        assert part in body, "framegen_record's times: " + part
    assert "set->shown" not in body, "framegen_record: a fixed set keeps shown < 0; display_main decides on its times"
    assert "opts.pace" not in body, "framegen_record: the times do not depend on Frame pacing"
    assert record.index("if (auto_rate)") < record.index("fixed_dues("), "framegen_record: Auto keeps its own slots"
    assert record.index("note_maker(maker);") < record.index("fixed_dues("), \
        "framegen_record: the set's made frames are known before its times"
    assert 'getenv("RX_VK_FG_TIMELINE")' in display, "display_main: RX_VK_FG_TIMELINE=0 turns the times off"
    assert re.search(r"fixed_on_timeline\(j\.set->by_time, dev\.swap_mode == VK_PRESENT_MODE_FIFO_KHR, timeline_off\)",
                     display), "display_main: the swapchain's mode decides, not Frame pacing"
    assert re.search(r"const bool timed = auto_timed \|\| line;", display), "display_main: such a set is shown at its times"
    assert re.search(r"int64_t due = timed \? j\.set->due\[k\]", display), "display_main: each frame at its own due time"
    assert re.search(r"present_ahead_wanted\(ahead_env, pace \|\| line,", display), \
        "display_main: such a set is presented ahead with Frame pacing Off too (its copies before the next game frame)"
    assert re.search(r"if \(line\) \{\s*stat\.by_time\+\+;\s*const int64_t late = now_ns\(\) - j\.set->due\[0\];\s*"
                     r"fg\.late_ns\.store\(pace_delay\(fg\.late_ns\.load\(std::memory_order_relaxed\), "
                     r"j\.set->extra_ns \+ late \+ 1000000,", display), \
        "display_main: each set on the timeline feeds back what it needed (its own delay and its lateness)"
    assert display.index("vkWaitForFences") < display.index("pace_delay("), \
        "display_main: the lateness is taken once the set's copies are done (presented ahead)"
    assert display.index("pace_delay(") < display.index("for (int k = 0; k < shown; k++) {\n            int64_t due"), \
        "display_main: the lateness is taken before the set's first present"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu" / "vk" / "vk_framegen.cpp").read_text(encoding="utf-8")
    check_sources(source)
    fixture = PREFIX + "\n".join(block(source, m, where="gpu/vk/vk_framegen.cpp") for m in (
        "void fixed_dues(", "int64_t pace_lead(", "int64_t pace_delay(", "bool fixed_on_timeline(")) + MAIN
    with tempfile.TemporaryDirectory(prefix="framegen-fixed-pace-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
